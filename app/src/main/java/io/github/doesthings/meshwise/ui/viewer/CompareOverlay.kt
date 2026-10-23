package io.github.doesthings.meshwise.ui.viewer

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextMeasurer
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.engine.CameraFrame
import io.github.doesthings.meshwise.engine.HoleInfo
import io.github.doesthings.meshwise.engine.HoleKind
import io.github.doesthings.meshwise.engine.HolePair
import io.github.doesthings.meshwise.engine.Vec3
import io.github.doesthings.meshwise.ui.panels.DevAddedFar
import io.github.doesthings.meshwise.ui.panels.DevMissingFar
import io.github.doesthings.meshwise.util.Fmt
import io.github.doesthings.meshwise.viewer.AnalyzeTab
import io.github.doesthings.meshwise.viewer.CompareSelection
import io.github.doesthings.meshwise.viewer.CompareUi
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import kotlin.math.cos
import kotlin.math.sin

private val HoleChanged = Color(0xFFF5A524)
private const val MAX_MARKERS = 40

/** Markers on the model for Analyze > Compare: numbered changes and the rims of changed holes. */
@Composable
internal fun CompareOverlay(vm: ViewerViewModel) {
    val tool by vm.tool.collectAsStateWithLifecycle()
    val tab by vm.analyzeTab.collectAsStateWithLifecycle()
    val st by vm.compare.ui.collectAsStateWithLifecycle()
    if (tool != Tool.Analyze || tab != AnalyzeTab.Compare || st.current == null) return
    val camera by vm.camera.collectAsStateWithLifecycle()
    val settings by vm.settings.collectAsStateWithLifecycle()
    val insets by vm.viewInsets.collectAsStateWithLifecycle()
    val units = settings.units
    val res = LocalContext.current.resources
    val measurer = rememberTextMeasurer()
    val tol = st.tolerance
    val holes = st.holeChanges()
    // Label texts are prepared here: string resources are not available inside the draw scope.
    val selectedLabel = when (val sel = st.selected) {
        is CompareSelection.Region -> st.regions.getOrNull(sel.index)?.let { g ->
            res.getString(if (g.added) R.string.compare_added else R.string.compare_missing, Fmt.length(g.maxAbs.toDouble(), units))
        }
        is CompareSelection.Hole -> st.holes.getOrNull(sel.index)?.let { h ->
            val here = h.here
            val other = h.other
            when {
                here != null && other != null ->
                    res.getString(R.string.compare_hole_label, Fmt.length(other.diameter.toDouble(), units), Fmt.length(here.diameter.toDouble(), units))
                here != null -> res.getString(R.string.compare_hole_new, Fmt.length(here.diameter.toDouble(), units))
                other != null -> res.getString(R.string.compare_hole_removed, Fmt.length(other.diameter.toDouble(), units))
                else -> null
            }
        }
        null -> null
    }
    val numberStyle = TextStyle(color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold)

    Canvas(Modifier.fillMaxSize()) {
        if (camera.width < 2f) return@Canvas
        // Only in the band of the view the panels leave free (they are see-through).
        clipRect(top = insets.first, bottom = (size.height - insets.second).coerceAtLeast(insets.first)) {
            drawMarkers(camera, st, holes, tol, selectedLabel, measurer, numberStyle)
        }
    }
}

private fun DrawScope.drawMarkers(
    camera: CameraFrame,
    st: CompareUi,
    holes: List<IndexedValue<HolePair>>,
    tol: Float,
    selectedLabel: String?,
    measurer: TextMeasurer,
    numberStyle: TextStyle,
) {
    var label: (() -> Unit)? = null  // the selected item's label, drawn over every marker
    // Holes: the rim facing the camera, coloured by kind; the selected one shows both ends of
    // this model's hole (solid) and the other's (dashed).
    val dashed = PathEffect.dashPathEffect(floatArrayOf(12f, 9f))
    holes.take(MAX_MARKERS).forEach { (i, h) ->
        val selected = st.selected == CompareSelection.Hole(i)
        val color = when (h.kind(tol)) {
            HoleKind.New -> DevMissingFar
            HoleKind.Removed -> DevAddedFar
            else -> HoleChanged
        }
        val width = (if (selected) 3.5f else 2.2f).dp.toPx()
        h.here?.let { drawHole(camera, it, color, width, null, both = selected) }
        h.other?.let { if (selected || h.here == null) drawHole(camera, it, color, width, dashed, both = selected) }
        if (selected && selectedLabel != null) camera.project(h.at.center)?.let { o ->
            label = { labelBox(measurer, selectedLabel, o + Offset(0f, -34.dp.toPx()), color) }
        }
    }
    // Changes: numbered discs, red for added and blue for missing material; faded when the
    // surface faces away (overlays have no depth test).
    val forward = camera.forward
    st.regions.take(MAX_MARKERS).forEachIndexed { i, g ->
        val o = camera.project(g.centroid) ?: return@forEachIndexed
        val selected = st.selected == CompareSelection.Region(i)
        val away = g.normal.dot(forward) > 0.25f
        val alpha = if (away && !selected) 0.45f else 1f
        val base = if (g.added) DevAddedFar else DevMissingFar
        val r = (if (selected) 15f else 11f).dp.toPx()
        drawCircle(Color.Black.copy(alpha = 0.35f * alpha), r + 2.5.dp.toPx(), o)
        drawCircle(Color.White.copy(alpha = alpha), r + 1.5.dp.toPx(), o)
        drawCircle(base.copy(alpha = alpha), r, o)
        val text = measurer.measure("${i + 1}", numberStyle.copy(color = Color.White.copy(alpha = alpha)))
        drawText(text, topLeft = o - Offset(text.size.width / 2f, text.size.height / 2f))
        if (selected && selectedLabel != null) label = { labelBox(measurer, selectedLabel, o + Offset(0f, -r - 22.dp.toPx()), base) }
    }
    label?.invoke()
}

// A hole's rim at the end of its wall facing the camera, or at both ends.
private fun DrawScope.drawHole(cam: CameraFrame, h: HoleInfo, color: Color, width: Float, effect: PathEffect?, both: Boolean) {
    val axis = h.axis.normalized()
    val u = (if (kotlin.math.abs(axis.z) < 0.9f) axis.cross(Vec3(0f, 0f, 1f)) else axis.cross(Vec3(1f, 0f, 0f))).normalized()
    val v = axis.cross(u)
    val near = if (axis.dot(cam.forward) > 0f) -0.5f else 0.5f
    for (end in if (both) listOf(-0.5f, 0.5f) else listOf(near)) {
        val c = h.center + axis * (h.depth * end)
        val path = Path()
        var started = false
        for (k in 0..48) {
            val a = k / 48f * 2f * Math.PI.toFloat()
            val q = cam.project(c + u * (h.radius * cos(a)) + v * (h.radius * sin(a))) ?: continue
            if (!started) {
                path.moveTo(q.x, q.y)
                started = true
            } else path.lineTo(q.x, q.y)
        }
        drawPath(path, Color.Black.copy(alpha = 0.35f), style = Stroke(width + 2.dp.toPx(), pathEffect = effect))
        drawPath(path, color, style = Stroke(width, pathEffect = effect))
    }
}
