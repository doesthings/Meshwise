package io.github.doesthings.meshwise.viewer

import android.net.Uri
import android.util.Log
import androidx.lifecycle.viewModelScope
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.cad.CadCrashException
import io.github.doesthings.meshwise.cad.CadUnavailableException
import io.github.doesthings.meshwise.data.LoadStage
import io.github.doesthings.meshwise.data.LoadedModel
import io.github.doesthings.meshwise.data.ModelSource
import io.github.doesthings.meshwise.engine.ChangeRegion
import io.github.doesthings.meshwise.engine.CompareNative
import io.github.doesthings.meshwise.engine.CompareSummary
import io.github.doesthings.meshwise.engine.DeviationHistogram
import io.github.doesthings.meshwise.engine.HoleKind
import io.github.doesthings.meshwise.engine.HolePair
import io.github.doesthings.meshwise.engine.NativeProgress
import io.github.doesthings.meshwise.engine.RenderOptions
import io.github.doesthings.meshwise.engine.ShadingMode
import io.github.doesthings.meshwise.engine.Vec3
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.abs

/** What the Compare tab shows on the model. */
enum class CompareView { Differences, Overlay, Other }

/** How the other version is placed: lined up automatically, or where its file puts it. */
enum class CompareAlign { Auto, FilePositions }

enum class CompareStage { Reading, Converting, Unpacking, Preparing, LiningUp, Measuring }

/** The other version's file. */
data class OtherFile(val name: String, val format: String = "", val triangles: Long = 0)

/** A list item picked in the panel or by tapping its marker. */
sealed interface CompareSelection {
    /** Index into [CompareUi.regions]. */
    data class Region(val index: Int) : CompareSelection

    /** Index into [CompareUi.holes]. */
    data class Hole(val index: Int) : CompareSelection
}

data class CompareUi(
    val other: OtherFile? = null,
    /** Reading the other file or comparing. */
    val busy: Boolean = false,
    val stage: CompareStage = CompareStage.Reading,
    val progress: Float = 0f,
    val result: CompareSummary? = null,
    val regions: List<ChangeRegion> = emptyList(),
    val regionTotal: Int = 0,
    val holes: List<HolePair> = emptyList(),
    val histogram: DeviationHistogram? = null,
    /** The shown model changed since [result] (it is being or will be compared again). */
    val stale: Boolean = false,
    /** mm; differences up to this count as the same. */
    val tolerance: Float = DEFAULT_TOLERANCE,
    val view: CompareView = CompareView.Differences,
    val align: CompareAlign = CompareAlign.Auto,
    /** Extra scale for the other version (25.4 when its file is in inches). */
    val scaleOther: Float = 1f,
    val selected: CompareSelection? = null,
    val error: String? = null,
    /** Finished comparisons (tests check that a tolerance change does not compare again). */
    val runs: Int = 0,
) {
    /** A result that belongs to the model on screen. */
    val current: CompareSummary? get() = result?.takeIf { !stale }

    /** Fraction of the compared surface within the tolerance. */
    val within: Float get() = histogram?.within(tolerance) ?: 1f

    /** Nothing differs by more than the tolerance. */
    val same: Boolean get() = result != null && result.maxAdded <= tolerance && result.maxMissing <= tolerance

    /** The heat map's colour range (mm). */
    val range: Float get() = result?.range(tolerance) ?: (3f * tolerance)

    /** Holes worth listing (changed, new or removed) for the current tolerance, with their [holes] index. */
    fun holeChanges(): List<IndexedValue<HolePair>> = holes.withIndex().filter { it.value.kind(tolerance) != HoleKind.Same }

    fun holesUnchanged(): Int = holes.count { it.kind(tolerance) == HoleKind.Same }

    companion object {
        const val DEFAULT_TOLERANCE = 0.1f

        /** Tolerance slider stops (mm), roughly logarithmic. */
        val TOLERANCES = listOf(0.02f, 0.03f, 0.05f, 0.075f, 0.1f, 0.15f, 0.2f, 0.3f, 0.5f, 0.75f, 1f)
    }
}

/**
 * Compares the shown model with another version of it (Analyze > Compare).
 *
 * The other file is read with the app's opener (in the tab, not the full-screen loader) and handed
 * to the engine's compare slot, which keeps it until the comparison is closed or another file is
 * shown. Comparing runs natively off the main thread with progress and Cancel; the tolerance only
 * regroups the last result. Turning or repairing the model makes the result stale: it is compared
 * again on its own while the tab is open, or when the tab opens next.
 */
internal class CompareManager(private val vm: ViewerViewModel) : ModelFeature {
    private val _ui = MutableStateFlow(CompareUi())
    val ui: StateFlow<CompareUi> = _ui.asStateFlow()

    private var loadJob: Job? = null
    private var runJob: Job? = null
    private var regionJob: Job? = null
    private var highlightJob: Job? = null

    // Bumped whenever the other version is dropped or replaced, so a native clear deferred until
    // stopped jobs finish never drops a newer file.
    private var generation = 0

    // Settings of the last finished comparison (put back when a newer one is cancelled).
    private var ranAlign = CompareAlign.Auto
    private var ranScale = 1f

    // Identifies our per-vertex values in the engine (see ViewerViewModel.claimScalars).
    private val scalarsToken = Any()

    init {
        // Two CAD files converting at once share the converter process (cancelling one can
        // cancel the other), so the other version stops loading when the main model starts.
        vm.viewModelScope.launch {
            vm.loading.collect { if (it != null && loadJob?.isActive == true) close() }
        }
    }

    private val handle: Long get() = vm.engine.handle

    /** The Compare tab is on screen with a model. */
    private val visible: Boolean
        get() = vm._tool.value == Tool.Analyze && vm._analyzeTab.value == AnalyzeTab.Compare && vm._model.value != null

    private val working: Boolean get() = loadJob?.isActive == true || runJob?.isActive == true

    // ------------------------------------------------------------------ actions

    /** Opens the other version picked by the user and compares it straight away. */
    fun open(uri: Uri) = openSource(ModelSource.FromUri(uri))

    internal fun openSource(source: ModelSource) {
        if (vm._model.value == null) return
        if (vm.loading.value != null) {
            vm.emit(vm.app.getString(R.string.compare_wait_for_model))
            return
        }
        val stopped = stopJobs()
        val gen = ++generation
        releaseView()
        vm.dropScalars(scalarsToken)
        _ui.update { CompareUi(tolerance = it.tolerance, align = it.align, busy = true, other = OtherFile(""), runs = it.runs) }
        if (visible) vm.applyAnalyzeMode()
        val opener = vm.app.opener
        loadJob = vm.viewModelScope.launch {
            // Native work on the previous file must stop before the slot changes.
            stopped.forEach { it.join() }
            CompareNative.nativeClear(handle)
            var loaded: LoadedModel? = null
            var name = source.displayName()
            try {
                withContext(Dispatchers.IO) { runCatching { opener.meta(source) }.getOrNull() }?.let { name = it.name }
                _ui.update { it.copy(other = OtherFile(name)) }
                withContext(Dispatchers.Default) {
                    // Assigned inside the block so a cancel racing the end of loading still frees it.
                    loaded = opener.open(source) { stage, p -> progress(stage.toCompareStage(), LOAD_SHARE * p.coerceIn(0f, 1f)) }
                }
                val l = loaded ?: return@launch
                if (vm._model.value == null || gen != generation) return@launch
                _ui.update { it.copy(other = OtherFile(l.displayName, l.format.label, l.info.triangles)) }
                CompareNative.nativeSetOther(handle, l.take())
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                Log.w(TAG, "could not open the other version", e)
                val msg = when (e) {
                    is CadCrashException -> vm.app.getString(R.string.cad_crashed)
                    is CadUnavailableException -> vm.app.getString(R.string.cad_unavailable)
                    else -> vm.app.getString(R.string.compare_open_failed, name, reason(e))
                }
                _ui.update { it.copy(busy = false, error = msg, other = null) }
                return@launch
            } finally {
                loaded?.dispose()
            }
            // The user asked to compare: go straight on (as its own job, so a model change while
            // it runs is handled like any other).
            startRun(0, LOAD_SHARE)
        }
    }

    /** Compares again (the shown model or the settings changed). */
    fun compareAgain(delayMs: Long = 0) {
        if (_ui.value.other == null || loadJob?.isActive == true) return
        startRun(delayMs, 0f)
    }

    private fun startRun(delayMs: Long, base: Float) {
        val prev = runJob
        prev?.cancel()
        regionJob?.cancel()
        highlightJob?.cancel()
        _ui.update { it.copy(busy = true, stage = if (base > 0f) it.stage else CompareStage.Preparing, progress = base, error = null) }
        runJob = vm.viewModelScope.launch {
            val self = currentCoroutineContext()[Job]
            try {
                prev?.join()
                if (delayMs > 0) delay(delayMs)
                compare(base)
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                Log.w(TAG, "compare failed", e)
                _ui.update { it.copy(busy = false, error = vm.app.getString(R.string.compare_failed, reason(e))) }
            } finally {
                // Stopped without a newer run taking over (e.g. the model changed off screen).
                if (runJob === self && loadJob?.isActive != true) _ui.update { if (it.busy) it.copy(busy = false) else it }
            }
        }
    }

    // Runs the comparison in the calling coroutine; progress after `base` of the bar.
    private suspend fun compare(base: Float) {
        val st = _ui.value
        val tol = st.tolerance
        val align = st.align
        val scale = st.scaleOther
        val placement = vm._print.value.transform.m.copyOf()
        val h = handle
        val job = currentCoroutineContext()[Job]
        val model = vm._model.value
        progress(CompareStage.Preparing, base)
        val parsed = withContext(Dispatchers.Default) {
            val progress = NativeProgress { f ->
                progress(stageOf(f), base + (1f - base) * f.coerceIn(0f, 1f))
                job?.isActive != false
            }
            val summary = CompareNative.nativeRun(h, align.ordinal, tol, scale, placement, progress)?.let(CompareSummary::parse)
                ?: return@withContext null
            val (regions, total) = ChangeRegion.parse(CompareNative.nativeRegions(h, tol))
            Parsed(summary, regions, total, HolePair.parse(CompareNative.nativeHoles(h)), DeviationHistogram.parse(CompareNative.nativeHistogram(h)))
        }
        currentCoroutineContext().ensureActive()
        if (parsed == null) {
            // The model or the other version went away meanwhile (whoever did that resets us).
            _ui.update { it.copy(busy = false) }
            return
        }
        ranAlign = align
        ranScale = scale
        _ui.update {
            it.copy(
                busy = false, result = parsed.summary, regions = parsed.regions, regionTotal = parsed.total, holes = parsed.holes,
                histogram = parsed.histogram, stale = false, selected = null, error = null, runs = it.runs + 1,
            )
        }
        vm.dropScalars(scalarsToken)
        if (vm._model.value !== model) {
            // Turned or repaired while comparing: this result is for the old shape.
            _ui.update { it.copy(stale = true) }
            if (visible) startRun(RERUN_DELAY_MS, 0f)
            return
        }
        // A tolerance moved while comparing gets its regions now.
        if (_ui.value.tolerance != tol) regroup(force = true)
        applyView()
    }

    private class Parsed(
        val summary: CompareSummary,
        val regions: List<ChangeRegion>,
        val total: Int,
        val holes: List<HolePair>,
        val histogram: DeviationHistogram?,
    )

    // Progress from any thread; small steps are skipped so the panel isn't rebuilt thousands of times.
    private fun progress(stage: CompareStage, p: Float) {
        _ui.update { if (it.stage == stage && abs(it.progress - p) < 0.004f) it else it.copy(stage = stage, progress = p) }
    }

    /** Stops reading or comparing. Cancelling a newer comparison leaves the last one shown. */
    fun cancel() {
        val keep = _ui.value.result != null && loadJob?.isActive != true
        if (!keep) {
            close()
            return
        }
        runJob?.cancel()
        _ui.update { it.copy(busy = false, align = ranAlign, scaleOther = ranScale) }
        applyView()
    }

    /** Ends the comparison: frees the other version and puts the view back. */
    fun close() {
        val stopped = stopJobs()
        val gen = ++generation
        _ui.update { CompareUi(tolerance = it.tolerance, align = it.align, runs = it.runs) }
        releaseView()
        vm.dropScalars(scalarsToken)
        clearNativeAfter(stopped, gen)
        if (visible) vm.applyAnalyzeMode()
        vm.requestRender()
    }

    fun clearError() = _ui.update { it.copy(error = null) }

    fun setView(v: CompareView) {
        if (_ui.value.view == v) return
        _ui.update { it.copy(view = v) }
        applyView()
    }

    fun setAlign(a: CompareAlign) {
        if (_ui.value.align == a) return
        _ui.update { it.copy(align = a) }
        compareAgain()
    }

    /** Scales the other version by the units factor the comparison suggested (and compares again). */
    fun applyUnitHint() {
        val hint = _ui.value.current?.unitHint ?: return
        if (hint <= 0f || _ui.value.busy) return
        _ui.update { it.copy(scaleOther = it.scaleOther * hint) }
        compareAgain()
    }

    /** Back to the other version's own size. */
    fun resetScale() {
        if (_ui.value.scaleOther == 1f) return
        _ui.update { it.copy(scaleOther = 1f) }
        compareAgain()
    }

    /** Changes the tolerance: the colours and percentages follow at once, the changes list right after. */
    fun setTolerance(t: Float) {
        val v = t.coerceIn(CompareUi.TOLERANCES.first(), CompareUi.TOLERANCES.last())
        if (_ui.value.tolerance == v) return
        _ui.update { it.copy(tolerance = v, selected = null) }
        highlight()
        if (visible) vm.applyAnalyzeMode()
        regroup()
    }

    // Regroups the changes for the current tolerance (cheap: no new measuring).
    private fun regroup(force: Boolean = false) {
        if (_ui.value.current == null || !force && working) return
        regionJob?.cancel()
        val h = handle
        regionJob = vm.viewModelScope.launch {
            delay(REGROUP_DELAY_MS) // coalesces slider moves
            val tol = _ui.value.tolerance
            val parsed = try {
                withContext(Dispatchers.Default) { ChangeRegion.parse(CompareNative.nativeRegions(h, tol)) }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                Log.w(TAG, "regrouping the changes failed", e)
                return@launch
            }
            val (regions, total) = parsed
            _ui.update { if (it.tolerance == tol && it.current != null) it.copy(regions = regions, regionTotal = total, selected = null) else it }
        }
    }

    /** Picks a change or a hole (null: none): the camera flies there, its marker grows and its row shows. */
    fun select(sel: CompareSelection?) {
        _ui.update { it.copy(selected = sel) }
        highlight()
        val p = sel?.let { positionOf(_ui.value, it) } ?: return
        vm.engine.focusPoint(p, FOCUS_ZOOM)
        vm.requestRender()
    }

    // ------------------------------------------------------------------ view

    /** Shading for the Compare tab: the deviation heat map once a comparison is shown. */
    fun shading(o: RenderOptions): RenderOptions {
        val st = _ui.value
        val r = st.current ?: return o
        if (st.view == CompareView.Overlay || vm._tool.value != Tool.Analyze) return o
        if (st.view == CompareView.Differences) {
            // Upload before the mode changes, so no frame colours other values as differences.
            var ok = true
            vm.claimScalars(scalarsToken) { CompareNative.nativeShowScalars(handle).also { ok = it } }
            if (!ok) return o
        }
        val range = r.range(st.tolerance)
        return o.copy(mode = ShadingMode.Deviation, threshold = st.tolerance, scalarMin = -range, scalarMax = range)
    }

    // Puts the current view (heat map, ghost or the other version) on the model.
    private fun applyView() {
        if (!visible) return
        val st = _ui.value
        if (st.current == null) {
            releaseView()
            vm.applyAnalyzeMode()
            return
        }
        vm.claimView(this)
        val e = vm.engine
        when (st.view) {
            CompareView.Differences -> {
                e.clearOverlay()
                e.setHideMain(false)
            }
            CompareView.Overlay -> {
                CompareNative.nativeShowOverlay(handle, CompareNative.OVERLAY_GHOST, GHOST_ARGB, false)
                e.setHideMain(false)
            }
            CompareView.Other -> {
                val ok = CompareNative.nativeShowOverlay(handle, CompareNative.OVERLAY_SOLID, OTHER_ARGB, true)
                e.setHideMain(ok)
            }
        }
        highlight()
        vm.applyAnalyzeMode()
        vm.requestRender()
    }

    // Tints the selected change in the Overlay view, where nothing else colours it (the heat map
    // already does in the other views).
    private fun highlight() {
        highlightJob?.cancel()
        if (!vm.ownsView(this)) return
        val st = _ui.value
        val sel = st.selected as? CompareSelection.Region
        val region = sel?.let { st.regions.getOrNull(it.index) }
        if (!visible || st.current == null || st.view != CompareView.Overlay || region == null || regionJob?.isActive == true) {
            vm.engine.clearHighlight()
            vm.requestRender()
            return
        }
        val h = handle
        val tol = st.tolerance
        val argb = if (region.added) ADDED_ARGB else MISSING_ARGB
        highlightJob = vm.viewModelScope.launch {
            val ok = try {
                withContext(Dispatchers.Default) { CompareNative.nativeHighlightRegion(h, tol, sel.index, argb) }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                false
            }
            if (!ok) vm.engine.clearHighlight()
            vm.requestRender()
        }
    }

    private fun releaseView() {
        highlightJob?.cancel()
        if (vm.ownsView(this)) vm.claimView(null)
    }

    // Cancels every job and returns them, to be joined before the native slot changes.
    private fun stopJobs(): List<Job> {
        val jobs = listOfNotNull(loadJob, runJob, regionJob, highlightJob)
        jobs.forEach { it.cancel() }
        return jobs
    }

    // Frees the other version once the stopped jobs are done, unless a newer file came meanwhile.
    private fun clearNativeAfter(stopped: List<Job>, gen: Int) {
        if (stopped.all { it.isCompleted }) {
            CompareNative.nativeClear(handle)
            return
        }
        vm.viewModelScope.launch {
            stopped.forEach { it.join() }
            if (gen == generation) CompareNative.nativeClear(handle)
        }
    }

    // ------------------------------------------------------------------ hooks

    override fun onModelInstalled() = close()

    override fun onModelClosed() = close()

    override fun onModelChanged() {
        val st = _ui.value
        if (st.other == null || st.result == null && !st.busy) return
        if (loadJob?.isActive == true) return // compares the new geometry once it is loaded
        _ui.update { it.copy(stale = true, selected = null) }
        releaseView()
        vm.dropScalars(scalarsToken)
        if (visible) compareAgain(RERUN_DELAY_MS) else runJob?.cancel()
    }

    override fun onViewChanged() {
        if (!visible) {
            releaseView()
            return
        }
        val st = _ui.value
        when {
            st.stale && !st.busy && st.other != null -> compareAgain()
            st.current != null -> applyView()
        }
    }

    override fun onBack(): Boolean {
        // Back from the overlay views returns to the heat map before it leaves the tool.
        if (!visible || _ui.value.view == CompareView.Differences || _ui.value.current == null) return false
        setView(CompareView.Differences)
        return true
    }

    override fun onTap(x: Float, y: Float): Boolean {
        if (!visible) return false
        val st = _ui.value
        if (st.current == null) return false
        val cam = vm.camera.value
        val reach = TAP_DP * vm.density
        var best: CompareSelection? = null
        var bestD = reach * reach
        fun consider(sel: CompareSelection, p: Vec3) {
            val o = cam.project(p) ?: return
            val d = (o.x - x) * (o.x - x) + (o.y - y) * (o.y - y)
            if (d < bestD) {
                bestD = d
                best = sel
            }
        }
        st.regions.forEachIndexed { i, r -> consider(CompareSelection.Region(i), r.centroid) }
        st.holeChanges().forEach { (i, h) -> consider(CompareSelection.Hole(i), h.at.center) }
        val hit = best
        if (hit == null) {
            if (st.selected != null) {
                _ui.update { it.copy(selected = null) }
                highlight()
            }
            return false
        }
        _ui.update { it.copy(selected = if (it.selected == hit) null else hit) }
        highlight()
        return true
    }

    override fun jobs(): List<Job> = listOfNotNull(loadJob, runJob, regionJob, highlightJob)

    companion object {
        private const val TAG = "Meshwise"

        // The share of the progress bar for reading the other file, when it is compared after.
        private const val LOAD_SHARE = 0.4f
        private const val RERUN_DELAY_MS = 250L
        private const val REGROUP_DELAY_MS = 60L
        private const val TAP_DP = 26f
        private const val FOCUS_ZOOM = 1.8f

        /** The other version as a see-through ghost: a neutral blue-grey. */
        const val GHOST_ARGB = 0x8C8FA6BF.toInt()

        /** The other version shown on its own (coloured by its differences with the Deviation shading). */
        const val OTHER_ARGB = 0xFFC8CCD2.toInt()

        /** Tints for the selected change in the Overlay view (the Deviation "far" colours). */
        const val ADDED_ARGB = 0xD9B2182B.toInt()
        const val MISSING_ARGB = 0xD92166AC.toInt()

        fun stageOf(f: Float) = when {
            f < CompareNative.LINING_UP -> CompareStage.Preparing
            f < CompareNative.MEASURING -> CompareStage.LiningUp
            else -> CompareStage.Measuring
        }

        private fun LoadStage.toCompareStage() = when (this) {
            LoadStage.Reading, LoadStage.Processing -> CompareStage.Reading
            LoadStage.Cad -> CompareStage.Converting
            LoadStage.Unpacking -> CompareStage.Unpacking
        }

        private fun ModelSource.displayName(): String = when (this) {
            is ModelSource.FromFile -> file.name
            is ModelSource.FromAsset -> path.substringAfterLast('/')
            is ModelSource.FromUri -> uri.lastPathSegment?.substringAfterLast('/') ?: ""
        }

        private fun reason(e: Throwable): String = e.message?.takeIf { it.isNotBlank() } ?: e.javaClass.simpleName

        /** Where a list item sits on the model. */
        fun positionOf(st: CompareUi, sel: CompareSelection): Vec3? = when (sel) {
            is CompareSelection.Region -> st.regions.getOrNull(sel.index)?.centroid
            is CompareSelection.Hole -> st.holes.getOrNull(sel.index)?.at?.center
        }
    }
}
