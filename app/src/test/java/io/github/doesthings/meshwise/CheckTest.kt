package io.github.doesthings.meshwise

import android.content.Context
import androidx.test.core.app.ApplicationProvider
import io.github.doesthings.meshwise.TestSupport.awaitUntil
import io.github.doesthings.meshwise.data.ModelSource
import io.github.doesthings.meshwise.data.Printers
import io.github.doesthings.meshwise.data.Units
import io.github.doesthings.meshwise.engine.BedAdhesion
import io.github.doesthings.meshwise.engine.CheckIssue
import io.github.doesthings.meshwise.engine.CheckKind
import io.github.doesthings.meshwise.engine.CheckNative
import io.github.doesthings.meshwise.engine.CheckReport
import io.github.doesthings.meshwise.engine.CheckRequest
import io.github.doesthings.meshwise.engine.DensityPreset
import io.github.doesthings.meshwise.engine.Engine
import io.github.doesthings.meshwise.engine.EstimateSettings
import io.github.doesthings.meshwise.engine.FilamentTraits
import io.github.doesthings.meshwise.engine.MeshCheck
import io.github.doesthings.meshwise.engine.Severity
import io.github.doesthings.meshwise.engine.Supports
import io.github.doesthings.meshwise.engine.Vec3
import io.github.doesthings.meshwise.ui.panels.actionLabel
import io.github.doesthings.meshwise.ui.panels.describe
import io.github.doesthings.meshwise.ui.panels.inputsSentence
import io.github.doesthings.meshwise.ui.panels.passedChecks
import io.github.doesthings.meshwise.ui.panels.verdictOf
import io.github.doesthings.meshwise.viewer.AnalyzeTab
import io.github.doesthings.meshwise.viewer.CheckAction
import io.github.doesthings.meshwise.viewer.CheckInputs
import io.github.doesthings.meshwise.viewer.CheckManager
import io.github.doesthings.meshwise.viewer.PrintTab
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel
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

/** The printability report through the view model and the real engine. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class CheckTest {
    private lateinit var vm: ViewerViewModel

    private val bambu = "Bambu Lab P1S / P1P / X1C"

    @Before
    fun setUp() {
        assumeTrue("JVM build of libmeshwise.so missing", TestSupport.nativeAvailable())
        vm = ViewerViewModel(ApplicationProvider.getApplicationContext())
        vm.engine.onSurfaceChanged(1080, 2400)
        vm.updateSettings {
            it.copy(printer = bambu, nozzle = 0.4f, layerHeight = 0.2f, density = DensityPreset.PLA.ordinal, supports = Supports.Off.ordinal)
        }
    }

    private fun open(source: ModelSource) {
        vm.open(source)
        awaitUntil { vm.model.value != null && vm.loading.value == null }
        awaitUntil { vm.analysisReady.value }
        vm.onFrameRendered()
        if (vm.tool.value != Tool.Print) vm.selectTool(Tool.Print)
        vm.setPrintTab(PrintTab.Check)
    }

    private fun load(asset: String) = open(ModelSource.FromAsset(asset))

    private val st get() = vm.check.state.value

    /** Waits for the report that matches the model and settings as they are now. */
    private fun settled(): CheckReport {
        awaitUntil { true }  // let settings collectors and posted work run first
        awaitUntil(60_000) { !vm.print.value.busy && !st.running && (st.failed != null || (st.report != null && st.current)) }
        assertNull(st.failed)
        return st.report!!
    }

    private fun check(): CheckReport {
        vm.check.run()
        return settled()
    }

    private fun CheckReport.of(kind: CheckKind) = issues.filter { it.kind == kind }

    @Test
    fun gearIsReadyToPrintOnABambu() {
        load("samples/spur_gear.stl")
        assertTrue(vm.ownsView(vm.check))
        assertNull(st.report)
        assertFalse(st.running)  // nothing runs before it is asked for
        val r = check()
        assertEquals(0, r.count(Severity.Critical))
        assertTrue(r.ran(CheckKind.BuildVolume) && r.ran(CheckKind.ThinWall) && r.ran(CheckKind.Mesh))
        assertTrue(r.of(CheckKind.NoPrinter).isEmpty())
        assertTrue(r.layers in 60..80)
        val res = ApplicationProvider.getApplicationContext<Context>().resources
        val inputs = st.inputs!!
        assertEquals(DensityPreset.PLA, inputs.material)
        assertEquals("$bambu, 0.4 mm nozzle, PLA, 0.20 mm layers", inputsSentence(inputs, res))
        assertTrue(passedChecks(r).isNotEmpty())

        // Without a printer the build volume isn't checked, and a tip says so.
        vm.updateSettings { it.copy(printer = "") }
        val none = settled()
        assertEquals(1, none.of(CheckKind.NoPrinter).size)
        assertFalse(none.ran(CheckKind.BuildVolume))
        assertEquals(listOf(CheckAction.ChoosePrinter), vm.check.actions(none.of(CheckKind.NoPrinter)[0], st.inputs))
    }

    @Test
    fun tooBigForATinyPrinterScalesToFit() {
        load("samples/spur_gear.stl")
        vm.updateSettings { it.copy(printer = Printers.CUSTOM, bedX = 50f, bedY = 50f, bedZ = 50f) }
        val r = check()
        val bv = r.of(CheckKind.BuildVolume).single()
        assertEquals(Severity.Critical, bv.severity)
        assertEquals("Won't print as it is", verdictText(r))
        val actions = vm.check.actions(bv, st.inputs)
        assertEquals(CheckAction.ScaleToFit, actions.first())
        vm.check.apply(CheckAction.ScaleToFit)
        // The model changes, and the check follows by itself while its tab is open.
        awaitUntil { vm.print.value.busy || st.running || !st.current }
        val after = settled()
        assertTrue(after.of(CheckKind.BuildVolume).isEmpty())
        val size = vm.model.value!!.bounds.size
        assertTrue("$size", size.x <= 44.01f && size.y <= 44.01f)
        assertTrue(vm.print.value.undo.size == 1)  // one step to undo
    }

    @Test
    fun bigNozzleFindsThinWalls() {
        load("samples/twisted_vase.stl")
        vm.updateSettings { it.copy(nozzle = 0.8f) }
        val r = check()
        val walls = r.of(CheckKind.ThinWall)
        assertTrue(walls.isNotEmpty())
        val w = walls.first()
        assertTrue(w.located && w.triangles > 0)
        assertTrue(w.value < st.inputs!!.lineWidth)
        // A smaller nozzle that would print it is offered, and choosing it re-checks.
        val nozzle = vm.check.actions(w, st.inputs).filterIsInstance<CheckAction.Nozzle>().single()
        assertTrue(nozzle.mm < 0.8f)
        vm.check.apply(nozzle)
        val again = settled()
        assertEquals(nozzle.mm, st.inputs!!.nozzle, 1e-6f)
        assertTrue(again.of(CheckKind.ThinWall).isEmpty())
    }

    @Test
    fun floatingPartsSupportsAndSelection() {
        load("samples/trefoil_knot.stl")
        val r = check()
        val island = r.issues.indexOfFirst { it.kind == CheckKind.Island }
        assertTrue(island >= 0)
        assertEquals(Severity.Critical, r.issues[island].severity)
        assertTrue(CheckAction.SupportsOn in vm.check.actions(r.issues[island], st.inputs))

        // Selecting an issue highlights its faces; selecting it again clears it.
        vm.check.select(island)
        assertEquals(island, st.selected)
        assertTrue(st.highlighted)
        vm.check.select(island)
        assertEquals(-1, st.selected)
        assertFalse(st.highlighted)

        // A tap on a marker selects its issue.
        vm.onFrameRendered()
        val marker = CheckManager.markers(r).first()
        val at = vm.camera.value.project(r.issues[marker].position)!!
        vm.onTap(at.x, at.y)
        assertEquals(marker, st.selected)

        // Supports on: the floating part becomes a tip.
        vm.check.apply(CheckAction.SupportsOn)
        val on = settled()
        assertEquals(Severity.Tip, on.of(CheckKind.Island).first().severity)
        assertEquals(0, on.count(Severity.Critical))
        assertTrue(st.inputs!!.supports)
    }

    @Test
    fun leavingTheTabReleasesTheViewAndStops() {
        load("samples/trefoil_knot.stl")
        val r = check()
        vm.check.select(r.issues.indexOfFirst { it.triangles > 0 })
        assertTrue(st.highlighted)
        vm.setPrintTab(PrintTab.Orient)
        assertFalse(vm.ownsView(vm.check))
        assertFalse(st.highlighted)
        vm.setPrintTab(PrintTab.Check)
        assertTrue(vm.ownsView(vm.check))
        assertTrue(st.highlighted)  // the selection comes back

        // Settings change while away: the check runs again on return, and leaving stops it.
        vm.setPrintTab(PrintTab.Orient)
        vm.updateSettings { it.copy(layerHeight = 0.12f) }
        awaitUntil { true }
        assertFalse(st.running)
        vm.setPrintTab(PrintTab.Check)
        assertTrue(st.running)
        vm.selectTool(Tool.None)
        assertFalse(st.running)
        assertFalse(vm.ownsView(vm.check))
        vm.selectTool(Tool.Print)
        vm.setPrintTab(PrintTab.Check)
        settled()
        assertEquals(0.12f, st.inputs!!.layerHeight, 1e-6f)
    }

    @Test
    fun cancelStopsAndForgets() {
        load("samples/twisted_vase.stl")
        vm.check.run()
        assertTrue(st.running)
        vm.check.cancel()
        assertFalse(st.running)
        assertNull(st.report)
        assertFalse(st.auto)
        // Nothing comes back later.
        Thread.sleep(400)
        awaitUntil { true }
        assertNull(st.report)
        vm.updateSettings { it.copy(nozzle = 0.6f) }
        awaitUntil { true }
        assertFalse(st.running)
    }

    @Test
    fun followsTheModelAndTheMeshCheck() {
        load("samples/keychain.3mf")
        val first = check()
        val modelBefore = vm.model.value
        vm.rotateModel(0, 90f)
        awaitUntil { vm.model.value !== modelBefore }
        val turned = settled()
        assertTrue(st.onModel && st.current)
        assertTrue(turned.height > first.height + 1f)  // stands up now

        // A model with a hole in its surface: the mesh issue and the way to repair it.
        val file = File(ApplicationProvider.getApplicationContext<Context>().cacheDir, "open_box.stl")
        file.writeBytes(openBox())
        open(ModelSource.FromFile(file))
        assertNull(st.report)  // a new file starts over
        val r = check()
        val mesh = r.of(CheckKind.Mesh).single()
        assertEquals(Severity.Warning, mesh.severity)
        assertTrue(mesh.value >= 3f)
        assertEquals(listOf(CheckAction.RepairMesh), vm.check.actions(mesh, st.inputs))
        vm.check.apply(CheckAction.RepairMesh)
        assertEquals(Tool.Analyze, vm.tool.value)
        assertEquals(AnalyzeTab.Repair, vm.analyzeTab.value)
        assertFalse(vm.ownsView(vm.check))
    }

    @Test
    fun meshIssueMergesInOrder() {
        val base = CheckReport(
            listOf(
                CheckIssue(CheckKind.Island, Severity.Critical, native = 0),
                CheckIssue(CheckKind.Overhang, Severity.Warning, native = 1),
                CheckIssue(CheckKind.SmallHole, Severity.Tip, native = 2),
            ),
            0, 0, 10, 0f, 0.13f, 100f, 10f, 10f, 10f, Vec3.ZERO, 0f, 600f,
        )
        val none = CheckManager.withMesh(base, null)
        assertEquals(3, none.issues.size)
        assertFalse(none.ran(CheckKind.Mesh))
        val clean = CheckManager.withMesh(base, MeshCheck(0, 0, 1, 0, 0, 18, 0))
        assertEquals(3, clean.issues.size)
        assertTrue(clean.ran(CheckKind.Mesh))
        val open = CheckManager.withMesh(base, MeshCheck(6, 0, 1, 0, 0, 18, 0))
        assertEquals(listOf(CheckKind.Island, CheckKind.Overhang, CheckKind.Mesh, CheckKind.SmallHole), open.issues.map { it.kind })
        assertEquals(6f, open.issues[2].value)
        // Merging again doesn't add it twice.
        assertEquals(4, CheckManager.withMesh(open, MeshCheck(6, 0, 1, 0, 0, 18, 0)).issues.size)
    }

    @Test
    fun everyIssueReadsWell() {
        val res = ApplicationProvider.getApplicationContext<Context>().resources
        val traits = FilamentTraits.of(DensityPreset.PLA)!!
        assertEquals(BedAdhesion.Low, traits.adhesion)
        val inputs = CheckInputs(Printers.presets[0], 0.4f, 0.42f, DensityPreset.PLA, false, traits, 0.2f, false)
        val report = CheckReport(emptyList(), 0, 0, 1, 0f, 0.13f, 0f, 0f, 0f, 0f, Vec3.ZERO, 0f, 0f)
        val model = vm.model.value
        for (kind in CheckKind.entries) for (variant in 0..3) for (sev in Severity.entries) for (count in listOf(1, 5)) for (units in Units.entries) {
            val issue = CheckIssue(kind, sev, variant, value = 0.3f, limit = 0.42f, extra = 0.5f, count = count, located = true, position = Vec3(1f, 2f, 3f))
            val t = describe(issue, report, inputs, units, model, res)
            assertTrue("$kind $variant", t.title.isNotBlank() && t.value.isNotBlank())
            for (text in listOfNotNull(t.title, t.value, t.where, t.why, t.fix)) assertFalse("$kind $variant: $text", leftover.containsMatchIn(text))
        }
        val actions = listOf(
            CheckAction.ScaleToFit, CheckAction.Turn90, CheckAction.SupportsOn, CheckAction.BetterOrientation, CheckAction.RepairMesh,
            CheckAction.ChoosePrinter, CheckAction.Nozzle(0.2f), CheckAction.Layers(0.12f),
        )
        actions.forEach { assertTrue(actionLabel(it, res).isNotBlank()) }
        assertEquals("Use 0.2 mm nozzle", actionLabel(CheckAction.Nozzle(0.2f), res))
    }

    @Test
    fun layerAndFitHelpers() {
        assertEquals(0.2f, CheckManager.layerFor(0.4f)!!, 1e-6f)
        assertEquals(0.12f, CheckManager.layerFor(0.2f)!!, 1e-6f)
        assertEquals(0.28f, CheckManager.layerFor(0.8f)!!, 1e-6f)
        val printer = Printers.presets.first { it.name == bambu }
        val (scale, turn) = CheckManager.fitScale(printer, 500f, 100f, 100f)!!
        assertFalse(turn)
        assertEquals((256f - 6f) / 500f * 0.995f, scale, 1e-4f)
        val narrow = io.github.doesthings.meshwise.data.Printer("n", 300f, 100f, 100f)
        assertTrue(CheckManager.fitScale(narrow, 50f, 400f, 10f)!!.second)  // turned it stays bigger
        assertNull(CheckManager.fitScale(printer, 0f, 1f, 1f))
        assertEquals(0x8CE5484D.toInt(), CheckManager.highlightColor(Severity.Critical))
    }

    @Test
    fun packedReportIsCheckedAndReleasedEngineIsSafe() {
        assertNull(CheckReport.parse(FloatArray(3)))
        assertNull(CheckReport.parse(FloatArray(16).also { it[0] = 2f }))
        assertNull(CheckReport.parse(FloatArray(16).also { it[0] = 1f; it[1] = 2f }))  // issues missing
        assertNotNull(CheckReport.parse(FloatArray(16).also { it[0] = 1f }))
        val e = Engine()
        e.release()
        val traits = FilamentTraits.of(DensityPreset.PLA)!!
        assertNull(CheckNative.run(e, EstimateSettings(), null, CheckRequest(0.4f, 0f, 0f, 0f, traits, false), 1, null))
        assertFalse(CheckNative.showIssue(e, 1, 0, 0))
        CheckNative.keep(e, 1)
        CheckNative.clear(e)
        assertNull(CheckNative.nativeRunCheck(0, FloatArray(0), IntArray(0), null, FloatArray(0), IntArray(0), 1, null))
    }

    private fun verdictText(r: CheckReport): String {
        val res = ApplicationProvider.getApplicationContext<Context>().resources
        return res.getString(
            when (verdictOf(r)) {
                Severity.Critical -> R.string.check_verdict_critical
                Severity.Warning -> R.string.check_verdict_warning
                else -> R.string.check_verdict_ok
            },
        )
    }

    /** A format argument that was not filled in. */
    private val leftover = Regex("%[0-9]*\\$?[sdf]")

    /** A 20 mm cube missing one triangle (binary STL). */
    private fun openBox(): ByteArray {
        val v = listOf(
            Vec3(0f, 0f, 0f), Vec3(20f, 0f, 0f), Vec3(20f, 20f, 0f), Vec3(0f, 20f, 0f),
            Vec3(0f, 0f, 20f), Vec3(20f, 0f, 20f), Vec3(20f, 20f, 20f), Vec3(0f, 20f, 20f),
        )
        val faces = listOf(
            intArrayOf(0, 2, 1), intArrayOf(0, 3, 2), intArrayOf(4, 5, 6), intArrayOf(4, 6, 7),
            intArrayOf(0, 1, 5), intArrayOf(0, 5, 4), intArrayOf(1, 2, 6), intArrayOf(1, 6, 5),
            intArrayOf(2, 3, 7), intArrayOf(2, 7, 6), intArrayOf(3, 0, 4),  // the last side is open
        )
        val buf = ByteBuffer.allocate(84 + faces.size * 50).order(ByteOrder.LITTLE_ENDIAN)
        buf.position(80)
        buf.putInt(faces.size)
        for (f in faces) {
            repeat(3) { buf.putFloat(0f) }
            for (i in f) {
                buf.putFloat(v[i].x)
                buf.putFloat(v[i].y)
                buf.putFloat(v[i].z)
            }
            buf.putShort(0)
        }
        return buf.array()
    }
}
