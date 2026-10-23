package io.github.doesthings.meshwise.viewer

import android.util.Log
import androidx.lifecycle.viewModelScope
import io.github.doesthings.meshwise.engine.NativeProgress
import io.github.doesthings.meshwise.engine.RepairKind
import io.github.doesthings.meshwise.engine.RepairNative
import io.github.doesthings.meshwise.engine.RepairResult
import io.github.doesthings.meshwise.engine.RepairScan
import io.github.doesthings.meshwise.engine.RepairSpot
import io.github.doesthings.meshwise.engine.Vec3
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.max

/** Which model Analyze > Repair shows once a repair is in place. */
enum class RepairView { Before, After }

/** Analyze > Repair state. */
data class RepairUi(
    val scanning: Boolean = false,
    val scanProgress: Float = 0f,
    val scan: RepairScan? = null,          // what the model as loaded needs
    val scanError: String? = null,         // non-null: the check failed (may be empty)
    val running: Boolean = false,          // a repair is being worked out
    val progress: Float = 0f,
    val toggling: RepairKind? = null,      // the repair being switched on or off (progress on its row)
    val result: RepairResult? = null,      // the repair in place (its mask may be 0: all switched off)
    val fillLarge: Boolean = false,        // "Repair all" also fills large holes
    val view: RepairView = RepairView.After,
    val highlight: Boolean = true,         // tint problems or changes and show markers on the model
    val selected: Int = -1,                // index into [spots]
    val error: String? = null,             // the last repair failed
) {
    /** Places shown on the model: the repair's when there is one, else the check's. */
    val spots: List<RepairSpot> get() = result?.spots ?: scan?.spots.orEmpty()

    /** The model as loaded is shown in place of the repaired one. */
    val showingBefore: Boolean get() = result?.rebuilt == true && view == RepairView.Before
}

/**
 * One-tap mesh repair with per-repair undo and a before/after view (Analyze > Repair).
 *
 * Repairs always start from the model as loaded, so switching one repair off re-runs the others
 * from there and nothing drifts. A finished repair replaces the base model that print transforms
 * start from, and the shown model is rebuilt with the current transform, so turning or scaling
 * afterwards keeps the repair and the Print undo list stays valid.
 */
internal class RepairManager(private val vm: ViewerViewModel) : ModelFeature {
    private val _ui = MutableStateFlow(RepairUi())
    val ui: StateFlow<RepairUi> = _ui.asStateFlow()

    private var scanJob: Job? = null
    private var repairJob: Job? = null
    // This manager set PrintState.busy for a repair and has to clear it again.
    private var holdingBusy = false
    // The shown model is being rebuilt after a repair; its triangles don't match the base yet.
    private var swapPending = false

    private val active: Boolean
        get() = vm._tool.value == Tool.Analyze && vm._analyzeTab.value == AnalyzeTab.Repair && vm._model.value != null

    // ------------------------------------------------------------------ hooks

    override fun onModelInstalled() = reset()

    override fun onModelClosed() = reset()

    /** A print transform or this repair rebuilt the shown model: the result still holds (it is for the base model). */
    override fun onModelChanged() {
        swapPending = false
        applyView()
    }

    override fun onViewChanged() {
        if (active) {
            if (_ui.value.scan == null && _ui.value.scanError == null) startScan()
        } else if (scanJob?.isActive == true) {
            // Leaving the tab stops the check (it runs again when the tab opens); a repair the
            // user started carries on.
            scanJob?.cancel()
            scanJob = null
            _ui.update { it.copy(scanning = false) }
        }
        applyView()
    }

    /** Back from the "Before" view returns to the repaired model first. */
    override fun onBack(): Boolean {
        if (!active || !_ui.value.showingBefore) return false
        setView(RepairView.After)
        return true
    }

    /** Taps on a marker select it. */
    override fun onTap(x: Float, y: Float): Boolean {
        if (!active) return false
        val u = _ui.value
        if (!u.highlight) return false
        val cam = vm.camera.value
        if (cam.width < 2f) return false
        val reach = MARKER_TAP_DP * vm.density
        val (top, bottom) = vm.viewInsets.value
        var best = -1
        var bestD = reach * reach
        markerSpots(u).forEach { i ->
            val o = cam.project(worldOf(u.spots[i], u.showingBefore)) ?: return@forEach
            if (o.y < top || o.y > cam.height - bottom) return@forEach  // not drawn (under a panel)
            val d = (o.x - x) * (o.x - x) + (o.y - y) * (o.y - y)
            if (d < bestD) {
                bestD = d
                best = i
            }
        }
        if (best < 0) return false
        select(best)
        return true
    }

    override fun jobs(): List<Job> = listOfNotNull(scanJob, repairJob)

    // ------------------------------------------------------------------ checking

    /** Checks the model as loaded (fast; runs when the tab opens, and again on [retryScan]). */
    private fun startScan() {
        if (scanJob?.isActive == true || vm._model.value == null) return
        val h = vm.engine.handle
        _ui.update { it.copy(scanning = true, scanProgress = 0f, scanError = null) }
        scanJob = vm.viewModelScope.launch {
            val self = coroutineContext[Job]
            try {
                val scan = withContext(Dispatchers.Default) {
                    RepairNative.scan(h, NativeProgress { f ->
                        _ui.update { it.copy(scanProgress = f) }
                        self?.isActive != false
                    })
                }
                _ui.update { it.copy(scanning = false, scan = scan, scanError = if (scan == null) "" else null, selected = -1) }
                applyView()
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                Log.w(TAG, "mesh check failed", e)
                _ui.update { it.copy(scanning = false, scanError = e.message.orEmpty()) }
            }
        }
    }

    fun retryScan() {
        _ui.update { it.copy(scanError = null) }
        startScan()
    }

    // ------------------------------------------------------------------ repairing

    /** Runs every repair the check asks for (large holes too when [RepairUi.fillLarge] is on, or when they are all there is). */
    fun repairAll() {
        val u = _ui.value
        val scan = u.scan ?: return
        val onlyLarge = scan.kinds == listOf(RepairKind.LargeHoles)
        run(if (u.fillLarge || onlyLarge) RepairKind.ALL else RepairKind.DEFAULT, toggling = null)
    }

    /** Switches one repair on or off; the others stay as they are. */
    fun setApplied(kind: RepairKind, on: Boolean) {
        val r = _ui.value.result ?: return
        val mask = if (on) r.mask or kind.bit else r.mask and kind.bit.inv()
        if (mask != r.mask) run(mask, toggling = kind)
    }

    /** Back to the model as loaded. */
    fun undoAll() {
        if (_ui.value.running || vm._print.value.busy || vm._model.value == null) return
        val changed = RepairNative.nativeRestore(vm.engine.handle)
        _ui.update { it.copy(result = null, view = RepairView.After, selected = -1, error = null) }
        if (changed) rebuild() else applyView()
    }

    /** Stops the repair being worked out; the model stays as it was. */
    fun cancel() {
        repairJob?.cancel()
    }

    fun setFillLarge(on: Boolean) = _ui.update { it.copy(fillLarge = on) }

    fun setView(v: RepairView) {
        if (_ui.value.view == v) return
        _ui.update { it.copy(view = v) }
        applyView()
    }

    /** Problem tints, open edges and markers on the model. */
    fun setHighlight(on: Boolean) {
        _ui.update { it.copy(highlight = on) }
        if (vm.showProblems != on) vm.setShowProblems(on)
        applyView()
    }

    private fun run(mask: Int, toggling: RepairKind?) {
        if (_ui.value.running || vm._print.value.busy || vm._model.value == null) return
        val h = vm.engine.handle
        val s = vm.settings.value
        // Print's turn, scale and undo wait for the repair (they rebuild the model too).
        vm._print.update { it.copy(busy = true) }
        holdingBusy = true
        _ui.update { it.copy(running = true, progress = 0f, toggling = toggling, error = null) }
        repairJob = vm.viewModelScope.launch {
            val self = coroutineContext[Job]
            var ticket = 0L
            try {
                val r = withContext(Dispatchers.Default) {
                    RepairNative.repair(h, mask, s.creaseAngle, s.smoothShading, NativeProgress { f ->
                        _ui.update { it.copy(progress = f) }
                        self?.isActive != false
                    })?.also { ticket = it.ticket }
                }
                if (r == null) {
                    _ui.update { it.copy(error = "") }
                    return@launch
                }
                val applied = RepairNative.apply(h, r)
                ticket = 0L
                if (applied == RepairNative.Applied.Stale) return@launch
                releaseBusy()
                _ui.update {
                    it.copy(
                        running = false, toggling = null, result = r, selected = -1,
                        view = if (r.rebuilt) it.view else RepairView.After,
                    )
                }
                if (applied == RepairNative.Applied.Rebuild) rebuild() else applyView()
            } catch (e: CancellationException) {
                if (ticket != 0L) RepairNative.nativeDiscard(h, ticket)
                throw e
            } catch (e: Throwable) {
                Log.w(TAG, "repair failed", e)
                _ui.update { it.copy(error = e.message.orEmpty()) }
            } finally {
                releaseBusy()
                if (repairJob === self) {
                    repairJob = null
                    _ui.update { it.copy(running = false, toggling = null, progress = 0f) }
                }
            }
        }
    }

    private fun releaseBusy() {
        if (!holdingBusy) return
        holdingBusy = false
        vm._print.update { it.copy(busy = false) }
    }

    /** Rebuilds the shown model from the new base with the current print transform, keeping the camera. */
    private fun rebuild() {
        val t = vm._print.value.transform
        swapPending = true
        applyView()
        vm.applyTransform(t, record = false, placeOnBed = !t.isIdentity, fit = false)
    }

    private fun reset() {
        scanJob?.cancel()
        repairJob?.cancel()
        scanJob = null
        repairJob = null
        releaseBusy()
        swapPending = false
        RepairNative.nativeReset(vm.engine.handle)
        _ui.value = RepairUi(highlight = _ui.value.highlight)
    }

    // ------------------------------------------------------------------ the view

    /** Puts the tints, the overlay and the hidden model in place for the current state (or lets go of them). */
    internal fun applyView() {
        if (!active) {
            if (vm.ownsView(this)) vm.claimView(null)
            return
        }
        vm.claimView(this)
        val u = _ui.value
        val h = vm.engine.handle
        val r = u.result
        when {
            u.showingBefore -> RepairNative.nativeShowBefore(h, vm._print.value.transform.m, BEFORE_ARGB, if (u.highlight) PROBLEM_ARGB else 0)
            swapPending || !u.highlight -> clearView()
            r != null -> RepairNative.nativeShowAfter(h, CHANGED_ARGB)
            else -> RepairNative.nativeShowProblems(h, PROBLEM_ARGB)
        }
        vm.requestRender()
    }

    private fun clearView() {
        vm.engine.clearOverlay()
        vm.engine.clearHighlight()
        vm.engine.setHideMain(false)
    }

    /** Selects a place (index into [RepairUi.spots]) and flies the camera there. */
    fun select(index: Int) {
        val s = _ui.value.spots.getOrNull(index)
        _ui.update { it.copy(selected = if (s != null) index else -1) }
        if (s != null) focus(s)
    }

    /** Selects the next place of [kind] (round and round) and flies there. */
    fun showNext(kind: RepairKind) {
        val u = _ui.value
        val of = u.spots.indices.filter { u.spots[it].kind == kind }
        if (of.isEmpty()) return
        select(of[(of.indexOf(u.selected) + 1) % of.size])
    }

    /** Where a place is in the view: the print transform, plus the part's explode offset unless the model as loaded stands in. */
    internal fun worldOf(s: RepairSpot, before: Boolean): Vec3 {
        val p = vm._print.value.transform.apply(s.center)
        return if (before || s.part >= (vm._model.value?.parts?.size ?: 0)) p else p + vm.partOffset(s.part)
    }

    private fun focus(s: RepairSpot) {
        val p = worldOf(s, _ui.value.showingBefore)
        val r = s.radius * vm._print.value.transform.scale
        // Close enough to see the spot with some surface around it, never so close the model is lost.
        val want = max(r * 8f, vm._sceneBounds.value.radius * 0.25f).coerceAtLeast(1e-3f)
        val dist = vm.engine.camera().distance
        vm.engine.focusPoint(p, (dist / want).coerceIn(0.2f, 50f))
        vm.requestRender()
    }

    companion object {
        private const val TAG = "Meshwise"
        /** Markers on the model at most (the biggest places of each kind come first). */
        const val MAX_MARKERS = 48
        const val MARKER_TAP_DP = 24f
        // Tints: problems (warning amber), changes (ok green), the model as loaded (light grey).
        const val PROBLEM_ARGB = 0xB3F5A524.toInt()
        const val CHANGED_ARGB = 0xA659CC4D.toInt()
        const val BEFORE_ARGB = 0xFFC9CED4.toInt()

        /** Indices into [RepairUi.spots] that get a marker. */
        fun markerSpots(u: RepairUi): List<Int> {
            val spots = u.spots
            if (spots.size <= MAX_MARKERS) return spots.indices.toList()
            // Holes first (most worth seeing), then the rest in order, and always the selected one.
            val order = spots.indices.sortedBy { if (spots[it].kind == RepairKind.Holes || spots[it].kind == RepairKind.LargeHoles) 0 else 1 }
            val picked = order.take(MAX_MARKERS).toMutableList()
            if (u.selected in spots.indices && u.selected !in picked) picked[picked.size - 1] = u.selected
            return picked
        }
    }
}
