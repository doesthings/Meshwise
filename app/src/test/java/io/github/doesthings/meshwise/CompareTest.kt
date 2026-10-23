package io.github.doesthings.meshwise

import android.os.Looper
import androidx.test.core.app.ApplicationProvider
import io.github.doesthings.meshwise.data.ModelSource
import io.github.doesthings.meshwise.engine.ChangeRegion
import io.github.doesthings.meshwise.engine.CompareNative
import io.github.doesthings.meshwise.engine.CompareSummary
import io.github.doesthings.meshwise.engine.DeviationHistogram
import io.github.doesthings.meshwise.engine.HolePair
import io.github.doesthings.meshwise.engine.HoleKind
import io.github.doesthings.meshwise.engine.ShadingMode
import io.github.doesthings.meshwise.viewer.AnalyzeTab
import io.github.doesthings.meshwise.viewer.CompareAlign
import io.github.doesthings.meshwise.viewer.CompareSelection
import io.github.doesthings.meshwise.viewer.CompareUi
import io.github.doesthings.meshwise.viewer.CompareView
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.time.Duration

/** Model version comparison through the view model and the real engine. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class CompareTest {
    private lateinit var vm: ViewerViewModel
    private val files = mutableListOf<File>()

    @Before
    fun setUp() {
        assumeTrue("JVM build of libmeshwise.so missing", TestSupport.nativeAvailable())
        vm = ViewerViewModel(ApplicationProvider.getApplicationContext())
        vm.engine.onSurfaceChanged(1080, 2400)
    }

    @After
    fun tearDown() {
        files.forEach { it.delete() }
    }

    // Like TestSupport.awaitUntil, but the main looper's clock moves on too, so delays posted
    // to the main thread (the re-run debounce) come due.
    private fun await(timeoutMs: Long = 30_000, cond: () -> Boolean) {
        val looper = shadowOf(Looper.getMainLooper())
        val end = System.currentTimeMillis() + timeoutMs
        while (!cond()) {
            looper.idleFor(Duration.ofMillis(20))
            if (System.currentTimeMillis() > end) throw AssertionError("Timed out waiting for condition")
            Thread.sleep(10)
        }
        looper.idle()
    }

    private fun load(asset: String) {
        vm.openSample(asset)
        await { vm.model.value != null && vm.loading.value == null }
        await { vm.analysisReady.value }
        vm.selectTool(Tool.Analyze)
        vm.setAnalyzeTab(AnalyzeTab.Compare)
        vm.onFrameRendered()
    }

    private val ui: CompareUi get() = vm.compare.ui.value

    /** Compares the shown model with [file] and waits for the result. */
    private fun compareWith(file: File): CompareUi {
        val runs = ui.runs
        vm.compare.openSource(ModelSource.FromFile(file))
        assertTrue(ui.busy)
        await { !ui.busy && (ui.runs > runs || ui.error != null) }
        assertNull(ui.error)
        return ui
    }

    // [overlay shown, shown model hidden, highlight shown]
    private fun viewState(): BooleanArray = CompareNative.nativeViewState(vm.engine.handle)!!

    // The gear sample as a binary STL with every vertex moved by [f].
    private fun gear(name: String, f: (FloatArray) -> FloatArray): File {
        val app = ApplicationProvider.getApplicationContext<android.content.Context>()
        val bytes = app.assets.open("samples/spur_gear.stl").use { it.readBytes() }
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val n = buf.getInt(80)
        for (t in 0 until n) {
            val o = 84 + 50 * t
            for (k in 0..2) buf.putFloat(o + 4 * k, 0f) // the loader works the normals out
            for (v in 0..2) {
                val p = o + 12 + 12 * v
                val q = f(floatArrayOf(buf.getFloat(p), buf.getFloat(p + 4), buf.getFloat(p + 8)))
                for (k in 0..2) buf.putFloat(p + 4 * k, q[k])
            }
        }
        return File(app.cacheDir, name).also {
            it.writeBytes(bytes)
            files += it
        }
    }

    private fun sameGear() = gear("gear_same.stl") { it }

    @Test
    fun aModelAgainstItselfHasNoDifferences() {
        load("samples/spur_gear.stl")
        val st = compareWith(sameGear())
        val r = st.result!!
        assertTrue(st.same)
        assertTrue(r.filePositions)
        assertFalse(r.mirrored)
        assertEquals(0f, r.unitHint)
        assertEquals(0f, r.maxAdded, 1e-4f)
        assertEquals(0f, r.maxMissing, 1e-4f)
        assertEquals(1f, st.within, 1e-6f)
        assertTrue(st.regions.isEmpty())
        assertEquals(7, st.holes.size) // six bolt holes and the bore
        assertTrue(st.holes.all { it.kind(st.tolerance) == HoleKind.Same })
        assertEquals(r.volumeThis, r.volumeOther, 1e-6 * r.volumeThis)
        assertEquals("gear_same.stl", st.other!!.name)
        assertEquals(6708L, st.other!!.triangles)

        // The heat map is on, with the tolerance as its neutral band.
        val o = vm.options.value
        assertEquals(ShadingMode.Deviation, o.mode)
        assertEquals(st.tolerance, o.threshold)
        assertEquals(st.range, o.scalarMax)
        assertArrayEquals(booleanArrayOf(false, false, false), viewState())
    }

    @Test
    fun aScaledCopyDiffersAndTheToleranceDoesNotCompareAgain() {
        load("samples/spur_gear.stl")
        val k = 1.02f
        val st = compareWith(gear("gear_102.stl") { p -> FloatArray(3) { p[it] * k } })
        val r = st.result!!
        assertFalse(st.same)
        assertFalse(r.filePositions) // the identity doesn't fit, so it was lined up
        assertEquals(k * k * k.toDouble(), r.volumeOther / r.volumeThis, 1e-3)
        assertEquals(k, r.boundsOther.size.z / r.boundsThis.size.z, 2e-3f)
        assertTrue(st.regions.isNotEmpty())
        assertTrue(r.maxAdded > 0.1f || r.maxMissing > 0.1f)
        // Every hole of the bigger copy is 2 % wider: smaller here.
        val holes = st.holeChanges()
        assertTrue(holes.isNotEmpty())
        assertTrue(holes.all { it.value.kind(st.tolerance) == HoleKind.Changed && it.value.dDiameter < 0f })

        // The tolerance regroups and recolours without measuring again.
        val runs = st.runs
        val within = st.within
        vm.compare.setTolerance(1f)
        assertEquals(1f, vm.options.value.threshold)
        assertTrue(ui.within > within)
        await { ui.regions.size < st.regions.size || ui.regions.isEmpty() }
        assertEquals(runs, ui.runs)
        vm.compare.setTolerance(0.02f)
        await { ui.regions.isNotEmpty() }
        assertTrue(ui.within < within)
        assertEquals(runs, ui.runs)
    }

    @Test
    fun viewsOverlayAndHighlightAndClosing() {
        load("samples/spur_gear.stl")
        compareWith(gear("gear_101.stl") { p -> FloatArray(3) { p[it] * 1.01f } })
        assertTrue(ui.regions.isNotEmpty())

        vm.compare.setView(CompareView.Overlay)
        assertArrayEquals(booleanArrayOf(true, false, false), viewState())
        assertEquals(ShadingMode.Shaded, vm.options.value.mode)
        // Picking a change in the Overlay view tints its triangles.
        vm.compare.select(CompareSelection.Region(0))
        await { viewState()[2] }
        vm.compare.select(null)
        await { !viewState()[2] }

        vm.compare.setView(CompareView.Other)
        assertArrayEquals(booleanArrayOf(true, true, false), viewState())
        assertEquals(ShadingMode.Deviation, vm.options.value.mode)
        // Back returns to the heat map first.
        assertTrue(vm.back())
        assertEquals(CompareView.Differences, ui.view)
        assertArrayEquals(booleanArrayOf(false, false, false), viewState())

        // Leaving the tab gives the view back; returning shows the comparison again.
        vm.compare.setView(CompareView.Other)
        vm.setAnalyzeTab(AnalyzeTab.Thickness)
        assertArrayEquals(booleanArrayOf(false, false, false), viewState())
        assertNotEquals(ShadingMode.Deviation, vm.options.value.mode)
        vm.setAnalyzeTab(AnalyzeTab.Compare)
        assertArrayEquals(booleanArrayOf(true, true, false), viewState())
        vm.selectTool(Tool.None)
        assertArrayEquals(booleanArrayOf(false, false, false), viewState())
        assertEquals(ShadingMode.Shaded, vm.options.value.mode)
        vm.selectTool(Tool.Analyze)
        assertEquals(ShadingMode.Deviation, vm.options.value.mode)

        // Closing frees the other version and puts the plain model back.
        vm.compare.close()
        assertNull(ui.result)
        assertNull(ui.other)
        assertArrayEquals(booleanArrayOf(false, false, false), viewState())
        assertEquals(ShadingMode.Shaded, vm.options.value.mode)
        await { !CompareNative.nativeHasOther(vm.engine.handle) }
    }

    @Test
    fun tappingAMarkerSelectsItsChange() {
        load("samples/spur_gear.stl")
        compareWith(gear("gear_103.stl") { p -> FloatArray(3) { p[it] * 1.03f } })
        vm.onFrameRendered()
        val target = ui.regions.indices.firstNotNullOfOrNull { i -> vm.camera.value.project(ui.regions[i].centroid)?.let { i to it } }
        assertNotNull(target)
        val (i, at) = target!!
        vm.onTap(at.x, at.y)
        assertEquals(CompareSelection.Region(i), ui.selected)
        vm.onTap(at.x, at.y) // again: unselects
        assertNull(ui.selected)
    }

    @Test
    fun linesUpATurnedCopyAndFollowsTheModelWhenItTurns() {
        load("samples/spur_gear.stl")
        // Turned 90° about X and moved: lined up automatically, nothing differs.
        val st = compareWith(gear("gear_turned.stl") { p -> floatArrayOf(p[0] + 30f, -p[2] + 5f, p[1] - 12f) })
        assertFalse(st.result!!.filePositions)
        assertTrue(st.result!!.alignRms < 0.01f)
        assertTrue(st.same)

        // File positions: left where the file puts it, everything differs.
        vm.compare.setAlign(CompareAlign.FilePositions)
        await { !ui.busy && ui.runs > st.runs }
        assertTrue(ui.result!!.filePositions)
        assertFalse(ui.same)
        vm.compare.setAlign(CompareAlign.Auto)
        await { !ui.busy && ui.runs > st.runs + 1 }
        assertTrue(ui.same)

        // Turning the shown model makes the result stale; with the tab open it compares again.
        val runs = ui.runs
        vm.rotateModel(0, 90f)
        await { !vm.print.value.busy }
        await { ui.runs > runs && !ui.busy && !ui.stale }
        assertTrue(ui.same)
    }

    @Test
    fun spotsInchesAndScalesOnRequest() {
        load("samples/spur_gear.stl")
        val st = compareWith(gear("gear_inch.stl") { p -> FloatArray(3) { p[it] / 25.4f } })
        assertEquals(25.4f, st.result!!.unitHint, 1e-3f)
        vm.compare.applyUnitHint()
        await { !ui.busy && ui.runs > st.runs }
        assertEquals(25.4f, ui.scaleOther, 1e-4f)
        assertEquals(0f, ui.result!!.unitHint)
        assertTrue(ui.same)
        vm.compare.resetScale()
        await { !ui.busy && ui.runs > st.runs + 1 }
        assertEquals(1f, ui.scaleOther)
        assertFalse(ui.same)
    }

    @Test
    fun cancelAndBadFilesLeaveAUsableTab() {
        load("samples/spur_gear.stl")
        // Cancelled before the result: back to the empty tab, nothing kept.
        vm.compare.openSource(ModelSource.FromFile(sameGear()))
        vm.compare.cancel()
        assertFalse(ui.busy)
        assertNull(ui.other)
        await { !CompareNative.nativeHasOther(vm.engine.handle) }

        // A file that isn't a model: an error with a way out, no result.
        val junk = File(ApplicationProvider.getApplicationContext<android.content.Context>().cacheDir, "junk.stl").also {
            it.writeBytes(ByteArray(10) { 1 })
            files += it
        }
        vm.compare.openSource(ModelSource.FromFile(junk))
        await { !ui.busy }
        assertNotNull(ui.error)
        assertNull(ui.result)
        assertNull(ui.other)

        // A good file afterwards works, and cancelling a newer run keeps the last result.
        compareWith(sameGear())
        val runs = ui.runs
        vm.compare.setAlign(CompareAlign.FilePositions)
        vm.compare.cancel()
        assertFalse(ui.busy)
        assertEquals(CompareAlign.Auto, ui.align)
        assertNotNull(ui.result)
        assertEquals(runs, ui.runs)
        assertEquals(ShadingMode.Deviation, vm.options.value.mode)
    }

    @Test
    fun anotherFileOrClosingTheModelEndsTheComparison() {
        load("samples/spur_gear.stl")
        compareWith(sameGear())
        assertTrue(CompareNative.nativeHasOther(vm.engine.handle))
        vm.openSample("samples/twisted_vase.stl")
        await { vm.model.value?.name == "twisted_vase.stl" && vm.loading.value == null }
        assertNull(ui.result)
        assertNull(ui.other)
        await { !CompareNative.nativeHasOther(vm.engine.handle) }
        assertNotEquals(ShadingMode.Deviation, vm.options.value.mode)

        compareWith(sameGear()) // a different shape: lined up as well as it goes, big differences
        assertFalse(ui.same)
        vm.closeModel()
        assertNull(ui.result)
        await { !CompareNative.nativeHasOther(vm.engine.handle) }
    }

    @Test
    fun resultLayoutsAreReadSafely() {
        // Half the surface under 0.01 mm, the rest spread evenly (in log steps) up to 1 mm.
        val bins = FloatArray(8) { 0.5f / 8 }
        val h = DeviationHistogram(0.01f, 1f, 0.5f, bins)
        assertEquals(0.5f, h.within(0.005f), 1e-6f)
        assertEquals(0.75f, h.within(0.1f), 1e-4f) // halfway in log space
        assertEquals(1f, h.within(2f), 1e-6f)
        var last = 0f
        for (t in CompareUi.TOLERANCES) {
            val w = h.within(t)
            assertTrue(w >= last)
            last = w
        }
        assertEquals(0.1f, h.quantile(0.75f), 1e-3f)
        assertEquals(0.01f, h.quantile(0.2f), 1e-6f)
        assertNull(DeviationHistogram.parse(floatArrayOf(1f)))

        // Truncated or inconsistent arrays give nothing rather than a crash.
        assertTrue(HolePair.parse(null).isEmpty())
        assertTrue(HolePair.parse(floatArrayOf(2f, 0f, 1f)).isEmpty())
        assertTrue(ChangeRegion.parse(floatArrayOf(5f, 3f)).first.isEmpty())
        assertNull(CompareSummary.parse(DoubleArray(10)))
        // A pair pointing at a hole that isn't there keeps the other side.
        val one = floatArrayOf(1f, 0f, 1f, 0f, 1f, 2f, 3f, 0f, 0f, 1f, 3f, 5f, 1f, 2f, 0f, 9f, 0.2f, 0f, 0f)
        val pairs = HolePair.parse(one)
        assertEquals(1, pairs.size)
        assertEquals(HoleKind.New, pairs[0].kind(0.1f))
        assertEquals(6f, pairs[0].here!!.diameter)
    }

    @Test
    fun everyCallIsSafeWithoutAnEngine() {
        assertNull(CompareNative.nativeRun(0, 0, 0.1f, 1f, null, null))
        assertNull(CompareNative.nativeRegions(0, 0.1f))
        assertNull(CompareNative.nativeHoles(0))
        assertNull(CompareNative.nativeHistogram(0))
        assertNull(CompareNative.nativeViewState(0))
        assertFalse(CompareNative.nativeShowScalars(0))
        assertFalse(CompareNative.nativeShowOverlay(0, 0, 0, false))
        assertFalse(CompareNative.nativeHighlightRegion(0, 0.1f, 0, 0))
        assertFalse(CompareNative.nativeHasOther(0))
        CompareNative.nativeClear(0)
        CompareNative.nativeSetOther(0, 0)
        // Without another version nothing is compared.
        load("samples/spur_gear.stl")
        assertNull(CompareNative.nativeRun(vm.engine.handle, 0, 0.1f, 1f, null, null))
        assertFalse(CompareNative.nativeShowOverlay(vm.engine.handle, 0, 0, false))
    }
}
