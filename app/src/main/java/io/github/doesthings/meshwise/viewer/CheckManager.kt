package io.github.doesthings.meshwise.viewer

import android.util.Log
import androidx.lifecycle.viewModelScope
import io.github.doesthings.meshwise.data.Printer
import io.github.doesthings.meshwise.data.Printers
import io.github.doesthings.meshwise.data.SettingsValues
import io.github.doesthings.meshwise.engine.Affine
import io.github.doesthings.meshwise.engine.CheckIssue
import io.github.doesthings.meshwise.engine.CheckKind
import io.github.doesthings.meshwise.engine.CheckNative
import io.github.doesthings.meshwise.engine.CheckReport
import io.github.doesthings.meshwise.engine.CheckRequest
import io.github.doesthings.meshwise.engine.DensityPreset
import io.github.doesthings.meshwise.engine.EstimateSettings
import io.github.doesthings.meshwise.engine.Filament
import io.github.doesthings.meshwise.engine.FilamentTraits
import io.github.doesthings.meshwise.engine.MeshCheck
import io.github.doesthings.meshwise.engine.ModelInfo
import io.github.doesthings.meshwise.engine.NativeProgress
import io.github.doesthings.meshwise.engine.Severity
import io.github.doesthings.meshwise.engine.Supports
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.abs
import kotlin.math.asin
import kotlin.math.atan2
import kotlin.math.max
import kotlin.math.min

/** What a report was worked out for: shown on the input chips and in the all-clear line. */
data class CheckInputs(
    val printer: Printer?,          // null: none chosen
    val nozzle: Float,
    val lineWidth: Float,           // the outer wall's line width for this nozzle (mm)
    val material: DensityPreset,    // the filament checked
    val substituted: Boolean,       // the chosen material isn't printed from filament, so PLA was checked
    val traits: FilamentTraits,
    val layerHeight: Float,
    val supports: Boolean,
)

/** Something an issue card offers to do about it. */
sealed interface CheckAction {
    data object ScaleToFit : CheckAction
    data object Turn90 : CheckAction
    data object SupportsOn : CheckAction
    data object BetterOrientation : CheckAction
    data object RepairMesh : CheckAction
    data object ChoosePrinter : CheckAction
    data class Nozzle(val mm: Float) : CheckAction
    data class Layers(val mm: Float) : CheckAction
}

data class CheckUi(
    val running: Boolean = false,
    val report: CheckReport? = null,
    val inputs: CheckInputs? = null,    // what [report] is for
    /** The report matches the shown geometry and the current settings. */
    val current: Boolean = false,
    /** The report's places are on the shown geometry (markers and highlights are valid). */
    val onModel: Boolean = false,
    val selected: Int = -1,             // index into report.issues
    /** The selected issue's faces are highlighted on the model. */
    val highlighted: Boolean = false,
    val failed: String? = null,
    /** The user asked for a check on this model: changes to it or the settings re-run it. */
    val auto: Boolean = false,
)

/**
 * The printability report for the chosen printer, nozzle, material and layer height (Print >
 * Check). It runs when asked; after that, changes to the model or the settings re-run it while the
 * tab is open. Leaving the tab stops a run. The selected issue is highlighted on the model.
 */
internal class CheckManager(private val vm: ViewerViewModel) : ModelFeature {
    private val _state = MutableStateFlow(CheckUi())
    val state: StateFlow<CheckUi> = _state.asStateFlow()

    // Kept apart from [state] so the issue list doesn't recompose with every percent.
    private val _progress = MutableStateFlow(0f)
    /** How far the running check is (0–1). */
    val progress: StateFlow<Float> = _progress.asStateFlow()

    private var job: Job? = null
    @Volatile private var token = 0          // the newest run; only it may publish
    private var shownToken = 0               // the run whose report is shown
    private var shownKey: Key? = null        // what the shown report is for
    private var runningKey: Key? = null
    private var nativeReport: CheckReport? = null  // as the native check returned it (no mesh issue)
    private var watching = false

    /** Everything a report depends on. Settings that only change time and material are left out. */
    private class Key(val info: ModelInfo, val settings: EstimateSettings, val request: CheckRequest, val parts: List<Boolean>?, val inputs: CheckInputs) {
        fun sameModel(o: Key?) = o != null && o.info === info
        fun sameAs(o: Key?) = sameModel(o) && o!!.settings == settings && o.request == request && o.parts == parts
    }

    private val tabOpen: Boolean get() = vm._tool.value == Tool.Print && vm._print.value.tab == PrintTab.Check

    private fun key(): Key? {
        val info = vm._model.value ?: return null
        val s = vm.settings.value
        val chosen = DensityPreset.entries.getOrElse(s.density) { DensityPreset.PLA }
        val material = if (FilamentTraits.of(chosen) != null) chosen else DensityPreset.PLA
        val traits = FilamentTraits.of(material)!!
        val filament = Filament.of(material)!!
        // Infill and filament settings change time and material, not what prints: keep them fixed.
        val settings = Printers.estimateSettings(s, filament).copy(
            infillDensity = 0.15f, infillPattern = EstimateSettings().infillPattern, filamentDiameter = 1.75f, flowRatio = 1f, maxFlow = 15f,
        )
        val printer = Printers.of(s)
        val supports = s.supports != Supports.Off.ordinal
        val request = CheckRequest(s.nozzle, printer?.x ?: 0f, printer?.y ?: 0f, printer?.z ?: 0f, traits, supports)
        val parts = vm._parts.value.takeIf { p -> p.size == info.parts.size && p.any { !it.visible } }?.map { it.visible }
        val inputs = CheckInputs(printer, s.nozzle, settings.outerWidth, material, material != chosen, traits, s.layerHeight, supports)
        return Key(info, settings, request, parts, inputs)
    }

    // ------------------------------------------------------------------ running

    /** "Check printability": runs now, and keeps the report up to date from then on. */
    fun run() {
        if (vm._model.value == null) return
        watch()
        _state.update { it.copy(auto = true, failed = null) }
        start(0, force = true)
    }

    /** The Cancel button: stops the run and the automatic re-runs; a report for older inputs is dropped. */
    fun cancel() {
        stop()
        _state.update { if (it.current) it.copy(auto = false) else CheckUi() }
        if (!_state.value.current) dropReport()
    }

    private fun start(delayMs: Long, force: Boolean = false) {
        val key = key() ?: return
        if (!force && _state.value.running && key.sameAs(runningKey)) return  // already on its way
        job?.cancel()
        val my = nextToken()
        runningKey = key
        _progress.value = 0f
        _state.update { it.copy(running = true, failed = null) }
        job = vm.viewModelScope.launch(Dispatchers.Default) {
            if (delayMs > 0) delay(delayMs)  // settle while the user is still changing things
            val self = coroutineContext[Job]
            var shown = -1
            val report = try {
                CheckNative.run(vm.engine, key.settings, key.parts?.toBooleanArray(), key.request, my, NativeProgress { f ->
                    val pct = (f * 100).toInt()
                    if (pct != shown && token == my) {
                        shown = pct
                        _progress.value = f
                    }
                    self?.isActive != false
                })
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                Log.w("Meshwise", "printability check failed", e)
                withContext(Dispatchers.Main) {
                    if (token == my) {
                        runningKey = null
                        _state.update { it.copy(running = false, failed = e.message ?: e.javaClass.simpleName) }
                    }
                }
                return@launch
            }
            withContext(Dispatchers.Main) {
                if (token != my) return@withContext  // a newer run or a cancel came in meanwhile
                runningKey = null
                if (report == null || vm._model.value !== key.info) _state.update { it.copy(running = false) }
                else publish(report, key, my)
            }
        }
    }

    private fun nextToken(): Int {
        token = if (token >= Int.MAX_VALUE - 1) 1 else token + 1
        return token
    }

    /** Stops a run without touching the report. */
    private fun stop() {
        job?.cancel()
        job = null
        runningKey = null
        nextToken()  // a run that can't stop in time won't publish
        _state.update { it.copy(running = false) }
    }

    private fun publish(r: CheckReport, key: Key, tok: Int) {
        CheckNative.keep(vm.engine, tok)
        nativeReport = r
        shownToken = tok
        shownKey = key
        _state.update {
            it.copy(running = false, report = withMesh(r, vm._meshCheck.value), inputs = key.inputs, current = true,
                onModel = true, selected = -1, highlighted = false, failed = null)
        }
        if (vm.ownsView(this)) vm.engine.clearHighlight()
        vm.requestRender()
    }

    private fun dropReport() {
        CheckNative.clear(vm.engine)
        nativeReport = null
        shownKey = null
        shownToken = 0
    }

    /** Compares the inputs with the shown report's, and re-runs when they differ (after a first run, with the tab open). */
    private fun refresh(delayMs: Long) {
        val key = key() ?: return
        val current = key.sameAs(shownKey)
        _state.update { it.copy(current = current && it.report != null, onModel = it.report != null && key.sameModel(shownKey)) }
        val st = _state.value
        when {
            current -> if (st.running && !key.sameAs(runningKey)) stop()  // back to what is shown
            st.auto && tabOpen -> start(delayMs)
        }
    }

    private fun watch() {
        if (watching) return
        watching = true
        vm.viewModelScope.launch { vm.settings.collect { refresh(DEBOUNCE_MS) } }
        vm.viewModelScope.launch {
            vm.meshCheck.collect { mc ->
                val r = nativeReport ?: return@collect
                val sel = _state.value.report?.issues?.getOrNull(_state.value.selected)
                val merged = withMesh(r, mc)
                _state.update { it.copy(report = merged, selected = if (sel == null) -1 else merged.issues.indexOfFirst { i -> sameIssue(i, sel) }) }
            }
        }
    }

    // ------------------------------------------------------------------ selection

    /** Selects issue [i] of the report: highlights it, and flies the camera there. Selecting it again ([toggle]) clears it. */
    fun select(i: Int, toggle: Boolean = true) {
        val st = _state.value
        val issue = st.report?.issues?.getOrNull(i)
        val next = if (issue == null || (toggle && i == st.selected)) -1 else i
        _state.update { it.copy(selected = next) }
        showHighlight()
        if (issue != null && next >= 0 && st.onModel) focus(issue)
        vm.requestRender()
    }

    private fun showHighlight() {
        if (!vm.ownsView(this)) {
            _state.update { it.copy(highlighted = false) }
            return
        }
        val st = _state.value
        val issue = st.report?.issues?.getOrNull(st.selected)
        val shown = issue != null && issue.native >= 0 && st.onModel &&
            CheckNative.showIssue(vm.engine, shownToken, issue.native, highlightColor(issue.severity))
        if (!shown) vm.engine.clearHighlight()
        _state.update { it.copy(highlighted = shown) }
    }

    /** Frames the issue: the whole model for issues about all of it, else the place, seen from the side it faces. */
    private fun focus(issue: CheckIssue) {
        val info = vm._model.value ?: return
        if (!issue.located || issue.kind == CheckKind.BuildVolume || issue.kind == CheckKind.Stability || issue.kind == CheckKind.Warping) {
            if (issue.located) vm.engine.fitView(true)
            return
        }
        val cam = vm.engine.camera()
        val modelR = info.bounds.radius.coerceAtLeast(1f)
        val boxR = issue.box.radius.takeIf { it.isFinite() } ?: 0f
        val distance = max(boxR * 3f, modelR * 0.45f).coerceAtMost(modelR * 3f)
        var yaw = cam.yaw
        var pitch = cam.pitch
        val f = vm.camera.value.forward
        if (issue.oriented && issue.normal.dot(f) > -0.15f) {
            // It faces away from the camera: swing round to look at it (blended with the current view so it stays familiar).
            val d = (-issue.normal * 1f + f * 0.45f).normalized()
            pitch = asin((-d.z).coerceIn(-1f, 1f)).coerceIn(-1.35f, 1.35f)
            yaw = atan2(-d.x, d.y)
            val turn = (2 * Math.PI).toFloat()
            while (yaw - cam.yaw > Math.PI) yaw -= turn
            while (cam.yaw - yaw > Math.PI) yaw += turn
        }
        vm.engine.setCamera(cam.copy(target = issue.position, distance = distance, yaw = yaw, pitch = pitch), true)
    }

    /** A tap on the 3D view on Print > Check: selects the marker under it, if any. */
    override fun onTap(x: Float, y: Float): Boolean {
        if (!tabOpen) return false
        val st = _state.value
        val r = st.report ?: return false
        if (!st.onModel) return false
        val cam = vm.camera.value
        val reach = TAP_RADIUS_DP * vm.density
        var best = -1
        var bestD = reach * reach
        for (i in markers(r)) {
            val p = cam.project(r.issues[i].position) ?: continue
            val d = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y)
            if (d <= bestD) {
                bestD = d
                best = i
            }
        }
        if (best < 0) return false
        select(best, toggle = false)
        return true
    }

    // ------------------------------------------------------------------ actions

    /** Up to two things an issue's card offers to do about it (all of them change something real). */
    fun actions(issue: CheckIssue, inputs: CheckInputs?): List<CheckAction> {
        val inp = inputs ?: return emptyList()
        val list = mutableListOf<CheckAction>()
        fun nozzleFor(passes: (lineWidth: Float) -> Boolean) {
            // The biggest nozzle smaller than the current one with which this would pass.
            Printers.nozzles.filter { it < inp.nozzle - 1e-3f && passes(inp.lineWidth / inp.nozzle * it) }.maxOrNull()?.let { list += CheckAction.Nozzle(it) }
        }
        when (issue.kind) {
            CheckKind.BuildVolume -> when (issue.variant) {
                0, 2 -> list += CheckAction.ScaleToFit
                1, 3 -> list += CheckAction.Turn90
            }
            CheckKind.LayerSettings -> layerFor(inp.nozzle)?.takeIf { abs(it - inp.layerHeight) > 1e-3f }?.let { list += CheckAction.Layers(it) }
            CheckKind.ThinWall -> nozzleFor { w -> issue.value >= w }
            CheckKind.SmallDetail -> if (issue.variant == 0) nozzleFor { w -> issue.value >= w }
            CheckKind.SmallHole -> if (issue.severity != Severity.Tip) nozzleFor { w -> issue.value >= 2 * w }
            CheckKind.Island, CheckKind.Overhang -> {
                if (!inp.supports) list += CheckAction.SupportsOn
                list += CheckAction.BetterOrientation
            }
            CheckKind.Bridge -> if (!inp.supports) list += CheckAction.SupportsOn
            CheckKind.Stability -> if (issue.variant != 3) list += CheckAction.BetterOrientation
            CheckKind.Mesh -> list += CheckAction.RepairMesh
            CheckKind.NoPrinter -> list += CheckAction.ChoosePrinter
            CheckKind.ThinPlate, CheckKind.Warping -> Unit
        }
        return list.take(2)
    }

    fun apply(action: CheckAction) {
        when (action) {
            CheckAction.ScaleToFit -> {
                val printer = Printers.of(vm.settings.value) ?: return
                val sz = vm._model.value?.bounds?.size ?: return
                val (scale, turn) = fitScale(printer, sz.x, sz.y, sz.z) ?: return
                // One step (one undo), turned on the bed when that lets it stay bigger.
                val a = if (turn) Affine.scale(scale) * Affine.rotation(2, 90f) else Affine.scale(scale)
                vm.applyTransform(a * vm._print.value.transform, record = true, placeOnBed = true)
            }
            CheckAction.Turn90 -> vm.rotateModel(2, 90f)
            CheckAction.SupportsOn -> vm.updateSettings { it.copy(supports = Supports.Normal.ordinal) }
            CheckAction.BetterOrientation -> {
                vm.setPrintTab(PrintTab.Orient)
                vm.suggestOrientations()
            }
            CheckAction.RepairMesh -> {
                vm.selectTool(Tool.Analyze)
                vm.setAnalyzeTab(AnalyzeTab.Repair)
            }
            CheckAction.ChoosePrinter -> vm.setPrintTab(PrintTab.Printer)
            is CheckAction.Nozzle -> vm.updateSettings { it.copy(nozzle = action.mm) }
            is CheckAction.Layers -> vm.updateSettings { it.copy(layerHeight = action.mm) }
        }
    }

    // ------------------------------------------------------------------ inputs (the chips)

    fun setPrinter(name: String) = vm.updateSettings { it.copy(printer = name) }
    fun setNozzle(mm: Float) = vm.updateSettings { it.copy(nozzle = mm) }
    fun setMaterial(m: DensityPreset) = vm.updateSettings { it.copy(density = m.ordinal) }
    fun setLayerHeight(mm: Float) = vm.updateSettings { it.copy(layerHeight = mm) }
    fun setSupports(on: Boolean) = vm.updateSettings { s: SettingsValues ->
        s.copy(supports = if (!on) Supports.Off.ordinal else if (s.supports != Supports.Off.ordinal) s.supports else Supports.Normal.ordinal)
    }

    // ------------------------------------------------------------------ hooks

    override fun onModelInstalled() = reset()

    override fun onModelClosed() = reset()

    override fun onModelChanged() {
        // The reports point at the replaced geometry (and would keep it in memory).
        CheckNative.clear(vm.engine)
        shownToken = 0
        _state.update { it.copy(selected = -1, highlighted = false, onModel = false, current = false) }
        if (_state.value.auto && tabOpen) start(DEBOUNCE_MS)
    }

    override fun onViewChanged() {
        if (tabOpen) {
            vm.claimView(this)
            showHighlight()
            if (_state.value.auto) watch()
            refresh(0)  // the settings or the visible parts may have changed while it was closed
        } else {
            if (vm.ownsView(this)) vm.claimView(null)
            _state.update { it.copy(highlighted = false) }
            if (_state.value.running) stop()  // like the estimate: work stops when its tab is left
        }
    }

    override fun jobs(): List<Job> = listOfNotNull(job)

    private fun reset() {
        stop()
        dropReport()
        _state.value = CheckUi()
    }

    companion object {
        const val DEBOUNCE_MS = 250L
        const val MAX_MARKERS = 40
        const val TAP_RADIUS_DP = 28f

        // Severity colours (critical, warning, tip) and the "all fine" green.
        const val CRITICAL = 0xFFE5484D.toInt()
        const val WARNING = 0xFFF5A524.toInt()
        const val TIP = 0xFF3E9BFF.toInt()
        const val OK = 0xFF59CC4D.toInt()

        fun color(s: Severity): Int = when (s) {
            Severity.Critical -> CRITICAL
            Severity.Warning -> WARNING
            Severity.Tip -> TIP
        }

        /** The highlight on the model: the severity colour at about 55 % opacity. */
        fun highlightColor(s: Severity): Int = (color(s) and 0x00FFFFFF) or (0x8C shl 24)

        /** Report indices that get a marker on the model: located issues, most severe first, capped. */
        fun markers(r: CheckReport): List<Int> = r.issues.indices.filter { r.issues[it].located }.take(MAX_MARKERS)

        /** Room a brim or skirt needs around the model on each side (mm); the native check warns below it. */
        const val EDGE_ROOM = 3f

        /**
         * The uniform scale that makes a model of this size fit [p] with [EDGE_ROOM] to spare on each
         * side, and whether it should be turned 90° on the bed for that; null for an empty size.
         */
        fun fitScale(p: Printer, sx: Float, sy: Float, sz: Float): Pair<Float, Boolean>? {
            if (sx <= 0f || sy <= 0f || sz <= 0f) return null
            val x = (p.x - 2 * EDGE_ROOM).coerceAtLeast(1f)
            val y = (p.y - 2 * EDGE_ROOM).coerceAtLeast(1f)
            val straight = min(x / sx, y / sy)
            val turned = min(y / sx, x / sy)
            val turn = turned > straight * 1.001f
            return min(max(straight, turned), p.z / sz) * 0.995f to turn
        }

        /** A layer height from the usual choices within 25–75 % of the nozzle, near half of it. */
        fun layerFor(nozzle: Float): Float? = LAYER_HEIGHTS.filter { it >= 0.25f * nozzle - 1e-4f && it <= 0.75f * nozzle + 1e-4f }
            .minByOrNull { abs(it - 0.5f * nozzle) }

        /** The layer heights the app offers (EstimatePanel, Check). */
        val LAYER_HEIGHTS = listOf(0.12f, 0.16f, 0.2f, 0.24f, 0.28f)

        /** Native order of kinds within a severity (print_check.cpp kindOrder). */
        private val ORDER = listOf(
            CheckKind.BuildVolume, CheckKind.LayerSettings, CheckKind.Island, CheckKind.ThinPlate, CheckKind.ThinWall, CheckKind.SmallDetail,
            CheckKind.SmallHole, CheckKind.Stability, CheckKind.Overhang, CheckKind.Bridge, CheckKind.Warping, CheckKind.Mesh, CheckKind.NoPrinter,
        )

        /** The native report plus what the mesh check says (it arrives on its own, and again after every change). */
        fun withMesh(r: CheckReport, mc: MeshCheck?): CheckReport {
            val base = r.issues.filter { it.kind != CheckKind.Mesh || it.native >= 0 }
            if (mc == null) return r.copy(issues = base, checked = r.checked and (1 shl CheckKind.Mesh.ordinal).inv())
            val issue = when {
                mc.openEdges > 0 -> CheckIssue(CheckKind.Mesh, Severity.Warning, variant = 0, value = mc.openEdges.toFloat())
                mc.nonManifoldEdges > 0 -> CheckIssue(CheckKind.Mesh, Severity.Warning, variant = 1, value = mc.nonManifoldEdges.toFloat())
                else -> null
            }
            val issues = if (issue == null) base else (base + issue).sortedWith(compareBy({ it.severity.ordinal }, { ORDER.indexOf(it.kind) }))
            return r.copy(issues = issues, checked = r.checked or (1 shl CheckKind.Mesh.ordinal))
        }

        fun sameIssue(a: CheckIssue, b: CheckIssue) = a.native == b.native && a.kind == b.kind && a.variant == b.variant
    }
}
