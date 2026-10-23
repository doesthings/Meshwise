package io.github.doesthings.meshwise

import androidx.test.core.app.ApplicationProvider
import io.github.doesthings.meshwise.TestSupport.awaitUntil
import io.github.doesthings.meshwise.data.ModelSource
import io.github.doesthings.meshwise.engine.Engine
import io.github.doesthings.meshwise.engine.RepairKind
import io.github.doesthings.meshwise.engine.RepairNative
import io.github.doesthings.meshwise.engine.RepairStage
import io.github.doesthings.meshwise.engine.Vec3
import io.github.doesthings.meshwise.viewer.AnalyzeTab
import io.github.doesthings.meshwise.viewer.RepairView
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs

/** Mesh repair through the view model and the real engine. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class RepairTest {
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

    // ------------------------------------------------------------------ meshes

    private fun tri(out: MutableList<FloatArray>, a: Vec3, b: Vec3, c: Vec3) {
        out.add(floatArrayOf(a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z))
    }

    /** A closed box whose faces are split into n x n squares (12 n² triangles), facing out. */
    private fun gridBox(mn: Vec3, mx: Vec3, n: Int): MutableList<FloatArray> {
        val out = mutableListOf<FloatArray>()
        fun face(o: Vec3, u: Vec3, v: Vec3) {
            for (i in 0 until n) for (j in 0 until n) {
                val a = o + u * (i.toFloat() / n) + v * (j.toFloat() / n)
                val b = o + u * ((i + 1f) / n) + v * (j.toFloat() / n)
                val c = o + u * ((i + 1f) / n) + v * ((j + 1f) / n)
                val d = o + u * (i.toFloat() / n) + v * ((j + 1f) / n)
                tri(out, a, b, c)
                tri(out, a, c, d)
            }
        }
        val s = mx - mn
        val x = Vec3(s.x, 0f, 0f)
        val y = Vec3(0f, s.y, 0f)
        val z = Vec3(0f, 0f, s.z)
        face(mn, y, x)
        face(Vec3(mn.x, mn.y, mx.z), x, y)
        face(mn, x, z)
        face(Vec3(mn.x, mx.y, mn.z), z, x)
        face(mn, z, y)
        face(Vec3(mx.x, mn.y, mn.z), y, z)
        return out
    }

    private fun flip(t: FloatArray) = floatArrayOf(t[0], t[1], t[2], t[6], t[7], t[8], t[3], t[4], t[5])

    /** A 20 mm box with a missing triangle, a turned triangle and a stray sliver of two triangles far away. */
    private fun brokenBox(): List<FloatArray> {
        val box = gridBox(Vec3(0f, 0f, 0f), Vec3(20f, 20f, 20f), 4)
        box.removeAt(5)
        box[40] = flip(box[40])
        tri(box, Vec3(40f, 0f, 0f), Vec3(41f, 0f, 0f), Vec3(40f, 1f, 0f))
        tri(box, Vec3(41f, 0f, 0f), Vec3(41f, 1f, 0f), Vec3(40f, 1f, 0f))
        return box
    }

    private fun binaryStl(tris: List<FloatArray>): File {
        val buf = ByteBuffer.allocate(84 + 50 * tris.size).order(ByteOrder.LITTLE_ENDIAN)
        buf.position(80)
        buf.putInt(tris.size)
        for (t in tris) {
            repeat(3) { buf.putFloat(0f) }
            t.forEach { buf.putFloat(it) }
            buf.putShort(0)
        }
        return temp("broken", ".stl").apply { writeBytes(buf.array()) }
    }

    /** One solid per part. */
    private fun asciiStl(parts: List<Pair<String, List<FloatArray>>>): File {
        val sb = StringBuilder()
        for ((name, tris) in parts) {
            sb.append("solid ").append(name).append('\n')
            for (t in tris) {
                sb.append(" facet normal 0 0 0\n  outer loop\n")
                for (k in 0 until 3) sb.append("   vertex ${t[k * 3]} ${t[k * 3 + 1]} ${t[k * 3 + 2]}\n")
                sb.append("  endloop\n endfacet\n")
            }
            sb.append("endsolid ").append(name).append('\n')
        }
        return temp("parts", ".stl").apply { writeText(sb.toString()) }
    }

    private fun temp(prefix: String, suffix: String) = File.createTempFile(prefix, suffix).also { files += it }

    // ------------------------------------------------------------------ helpers

    private fun open(file: File) {
        vm.open(ModelSource.FromFile(file))
        awaitUntil { vm.model.value != null && vm.loading.value == null }
        awaitUntil { vm.analysisReady.value }
        vm.onFrameRendered()
    }

    private fun openRepairTab() {
        vm.selectTool(Tool.Analyze)
        vm.setAnalyzeTab(AnalyzeTab.Repair)
        awaitUntil { vm.repair.ui.value.scan != null }
    }

    /** Waits for a repair (and the rebuilt model's analysis) to finish. */
    private fun settle() = awaitUntil { !vm.repair.ui.value.running && !vm.print.value.busy && vm.analysisReady.value }

    private val check get() = vm.meshCheck.value!!

    // ------------------------------------------------------------------ tests

    @Test
    fun cleanModelIsReadyToPrint() {
        vm.openSample("samples/spur_gear.stl")
        awaitUntil { vm.model.value != null && vm.loading.value == null }
        awaitUntil { vm.analysisReady.value }
        openRepairTab()
        val scan = vm.repair.ui.value.scan!!
        assertTrue(scan.healthy)
        assertTrue(scan.watertight)
        assertEquals(vm.model.value!!.triangles, scan.triangles)
        assertTrue(vm.repair.ui.value.spots.isEmpty())
        assertTrue(vm.ownsView(vm.repair))
    }

    @Test
    fun checkFindsTheProblems() {
        open(binaryStl(brokenBox()))
        // Nothing runs before the tab opens.
        assertNull(vm.repair.ui.value.scan)
        openRepairTab()
        val scan = vm.repair.ui.value.scan!!
        assertFalse(scan.healthy)
        assertFalse(scan.watertight)
        assertEquals(1, scan.found(RepairKind.Holes))
        assertEquals(1, scan.found(RepairKind.Normals))
        assertEquals(1, scan.found(RepairKind.Shells))
        assertEquals(0, scan.found(RepairKind.LargeHoles))
        assertEquals(listOf(RepairKind.Normals, RepairKind.Holes, RepairKind.Shells), scan.kinds)
        assertTrue(scan.problemTriangles > 0)
        assertTrue(scan.spots.any { it.kind == RepairKind.Holes && !it.fixed })
        // Tapping a kind selects its places in turn.
        vm.repair.showNext(RepairKind.Shells)
        val sel = vm.repair.ui.value.selected
        assertEquals(RepairKind.Shells, vm.repair.ui.value.spots[sel].kind)
        vm.repair.showNext(RepairKind.Holes)
        assertEquals(RepairKind.Holes, vm.repair.ui.value.spots[vm.repair.ui.value.selected].kind)
    }

    @Test
    fun repairAllUndoOneStepAndUndoAll() {
        open(binaryStl(brokenBox()))
        val before = check
        val triangles0 = vm.model.value!!.triangles
        assertFalse(before.watertight)
        openRepairTab()

        vm.repair.repairAll()
        assertTrue(vm.print.value.busy)  // Print's turns wait for the repair
        settle()
        val r = vm.repair.ui.value.result!!
        assertEquals(RepairKind.DEFAULT, r.mask)
        assertTrue(r.watertight)
        assertEquals(1, r.fixed(RepairKind.Holes))
        assertEquals(1, r.fixed(RepairKind.Normals))
        assertEquals(1, r.fixed(RepairKind.Shells))
        assertTrue(r.rebuilt)
        assertTrue(r.changedTriangles > 0)
        assertTrue(check.watertight)
        assertEquals(0L, check.flippedEdges)
        assertEquals(1, check.shells)
        assertEquals(1, vm.model.value!!.parts.size)
        assertEquals(triangles0 + 1 - 2, vm.model.value!!.triangles)  // one patch triangle in, two stray ones out
        assertEquals(8000.0, abs(vm.model.value!!.volume), 1.0)
        assertEquals(vm.model.value!!.triangles, r.trianglesAfter)

        // Switching hole filling off brings just the hole back.
        vm.repair.setApplied(RepairKind.Holes, false)
        settle()
        val r2 = vm.repair.ui.value.result!!
        assertFalse(r2.applied(RepairKind.Holes))
        assertEquals(1, r2.found(RepairKind.Holes))
        assertEquals(0, r2.fixed(RepairKind.Holes))
        assertTrue(check.openEdges > 0)
        assertEquals(0L, check.flippedEdges)
        assertEquals(1, check.shells)

        // ...and on again.
        vm.repair.setApplied(RepairKind.Holes, true)
        settle()
        assertTrue(check.watertight)

        // Undo all: the file as it was loaded.
        vm.repair.undoAll()
        settle()
        assertNull(vm.repair.ui.value.result)
        assertEquals(before.openEdges, check.openEdges)
        assertEquals(before.flippedEdges, check.flippedEdges)
        assertEquals(before.shells, check.shells)
        assertEquals(triangles0, vm.model.value!!.triangles)
    }

    @Test
    fun repairSurvivesPrintTransforms() {
        open(binaryStl(brokenBox()))
        openRepairTab()
        vm.repair.repairAll()
        settle()
        val repaired = vm.model.value!!.triangles
        assertTrue(check.watertight)

        // Turn it in Print: rebuilt from the repaired base, so still repaired.
        vm.selectTool(Tool.Print)
        vm.rotateModel(0, 90f)
        settle()
        assertTrue(check.watertight)
        assertEquals(repaired, vm.model.value!!.triangles)
        assertEquals(0f, vm.model.value!!.bounds.min.z, 1e-3f)
        assertNotNull(vm.repair.ui.value.result)  // the result is still the one in place

        // Undoing the turn keeps the repair too.
        vm.undoTransform()
        settle()
        assertTrue(check.watertight)
        assertEquals(repaired, vm.model.value!!.triangles)

        // A repair after a turn keeps the turn.
        vm.rotateModel(1, 90f)
        settle()
        val turned = vm.print.value.transform
        vm.selectTool(Tool.Analyze)
        vm.setAnalyzeTab(AnalyzeTab.Repair)
        vm.repair.setApplied(RepairKind.Shells, false)
        settle()
        // Same turn (the bed placement moves: the loose piece is back in the bounds).
        val linear = listOf(0, 1, 2, 4, 5, 6, 8, 9, 10)
        assertTrue(linear.all { abs(vm.print.value.transform.m[it] - turned.m[it]) < 1e-4f })
        assertEquals(2, check.shells)
        assertEquals(0f, vm.model.value!!.bounds.min.z, 1e-3f)
    }

    @Test
    fun partsKeepTheirCountAndNames() {
        val holed = gridBox(Vec3(0f, 0f, 0f), Vec3(10f, 10f, 10f), 2).also { it.removeAt(3) }
        val turned = gridBox(Vec3(20f, 0f, 0f), Vec3(30f, 10f, 10f), 2).map(::flip)
        open(asciiStl(listOf("bracket" to holed, "cover" to turned)))
        val names = vm.model.value!!.parts.map { it.name }
        assertEquals(2, names.size)
        openRepairTab()
        vm.repair.repairAll()
        settle()
        val m = vm.model.value!!
        assertEquals(names, m.parts.map { it.name })
        assertEquals(2, vm.parts.value.size)
        assertTrue(check.watertight)
        m.parts.forEach { assertEquals(1000.0, it.volume, 0.5) }
        // Every spot knows its part: the hole in the first, the turned faces in the second.
        val spots = vm.repair.ui.value.result!!.spots
        assertTrue(spots.filter { it.kind == RepairKind.Holes }.all { it.part == 0 })
        assertTrue(spots.filter { it.kind == RepairKind.Normals }.all { it.part == 1 })
    }

    @Test
    fun largeHolesOnlyWhenAsked() {
        // An open-top box: one large opening (a 4 x 4 grid of edges is still small, so use a wide rim).
        val box = gridBox(Vec3(0f, 0f, 0f), Vec3(30f, 30f, 30f), 30)
        val top = box.filter { t -> t[2] > 29.99f && t[5] > 29.99f && t[8] > 29.99f }
        val open = box - top.toSet()
        open(binaryStl(open))
        openRepairTab()
        val scan = vm.repair.ui.value.scan!!
        assertEquals(1, scan.found(RepairKind.LargeHoles))
        assertEquals(listOf(RepairKind.LargeHoles), scan.kinds)
        // With nothing else to fix, "Repair all" fills it (the button says so).
        vm.repair.repairAll()
        settle()
        val r = vm.repair.ui.value.result!!
        assertEquals(1, r.fixed(RepairKind.LargeHoles))
        assertTrue(check.watertight)
        // Switching it off leaves it open again.
        vm.repair.setApplied(RepairKind.LargeHoles, false)
        settle()
        assertTrue(check.openEdges > 0)
    }

    @Test
    fun beforeAndAfterViewsAndMarkers() {
        open(binaryStl(brokenBox()))
        openRepairTab()
        vm.repair.repairAll()
        settle()
        assertEquals(RepairView.After, vm.repair.ui.value.view)
        vm.repair.setView(RepairView.Before)
        assertTrue(vm.repair.ui.value.showingBefore)
        assertTrue(vm.ownsView(vm.repair))
        // Back leaves the "Before" view first, then the tool.
        assertTrue(vm.back())
        assertEquals(RepairView.After, vm.repair.ui.value.view)
        assertEquals(Tool.Analyze, vm.tool.value)

        // A tap on a marker selects it; a tap on empty space does not.
        vm.onFrameRendered()
        val ui = vm.repair.ui.value
        val i = ui.spots.indexOfFirst { it.kind == RepairKind.Holes }
        val p = vm.camera.value.project(vm.repair.worldOf(ui.spots[i], before = false))!!
        assertTrue(vm.repair.onTap(p.x + 3f, p.y - 3f))
        assertEquals(i, vm.repair.ui.value.selected)
        assertFalse(vm.repair.onTap(-500f, -500f))

        // Leaving the tab lets go of the view; coming back takes it again.
        vm.setAnalyzeTab(AnalyzeTab.Thickness)
        assertFalse(vm.ownsView(vm.repair))
        vm.setAnalyzeTab(AnalyzeTab.Repair)
        assertTrue(vm.ownsView(vm.repair))
        vm.selectTool(Tool.None)
        assertFalse(vm.ownsView(vm.repair))
    }

    @Test
    fun cancelLeavesTheModelAsItWas() {
        open(binaryStl(brokenBox()))
        openRepairTab()
        val triangles0 = vm.model.value!!.triangles
        vm.repair.repairAll()
        vm.repair.cancel()
        settle()
        assertNull(vm.repair.ui.value.result)
        assertFalse(vm.print.value.busy)
        assertEquals(triangles0, vm.model.value!!.triangles)
        assertFalse(check.watertight)
        // It can run again afterwards.
        vm.repair.repairAll()
        settle()
        assertTrue(check.watertight)
    }

    @Test
    fun anotherFileStartsOver() {
        open(binaryStl(brokenBox()))
        openRepairTab()
        vm.repair.repairAll()
        settle()
        assertNotNull(vm.repair.ui.value.result)
        val old = vm.model.value
        vm.openSample("samples/spur_gear.stl")
        awaitUntil { vm.model.value !== old && vm.model.value?.parts?.size == 1 && vm.loading.value == null && !vm.print.value.busy }
        awaitUntil { vm.repair.ui.value.scan != null }
        assertNull(vm.repair.ui.value.result)
        assertTrue(vm.repair.ui.value.scan!!.healthy)
        // The old repair can't be put in place on the new file.
        assertEquals(RepairNative.Applied.Stale, RepairNative.apply(vm.engine.handle, fakeResult(ticket = 1)))
    }

    @Test
    fun stagesFollowProgress() {
        assertEquals(RepairStage.Reading, RepairStage.of(0f))
        assertEquals(RepairStage.Holes, RepairStage.of(0.4f))
        assertEquals(RepairStage.Rebuilding, RepairStage.of(1f))
        assertEquals(RepairKind.ALL and RepairKind.LargeHoles.bit.inv(), RepairKind.DEFAULT)
    }

    @Test
    fun everyCallIsSafeAfterRelease() {
        val e = Engine()
        e.release()
        val h = e.handle
        assertNull(RepairNative.scan(h, null))
        assertNull(RepairNative.repair(h, RepairKind.ALL, 35f, true, null))
        assertEquals(RepairNative.Applied.Stale, RepairNative.apply(h, fakeResult(ticket = 1)))
        RepairNative.nativeDiscard(h, 1)
        assertFalse(RepairNative.nativeRestore(h))
        RepairNative.nativeReset(h)
        assertFalse(RepairNative.nativeShowBefore(h, null, 0, 0))
        assertFalse(RepairNative.nativeShowAfter(h, 0))
        assertFalse(RepairNative.nativeShowProblems(h, 0))
    }

    private fun fakeResult(ticket: Long) = io.github.doesthings.meshwise.engine.RepairResult(
        mask = 0, found = List(7) { 0 }, fixed = List(7) { 0 }, trianglesBefore = 0, trianglesAfter = 0, volumeBefore = 0.0,
        volumeAfter = 0.0, watertight = false, changedTriangles = 0, problemTriangles = 0, rebuilt = false, ticket = ticket, spots = emptyList(),
    )
}
