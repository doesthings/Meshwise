package io.github.doesthings.meshwise.ui.viewer

import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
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
import io.github.doesthings.meshwise.engine.CameraFrame
import io.github.doesthings.meshwise.engine.CheckIssue
import io.github.doesthings.meshwise.engine.Vec3
import io.github.doesthings.meshwise.ui.panels.describe
import io.github.doesthings.meshwise.viewer.CheckManager
import io.github.doesthings.meshwise.viewer.PrintTab
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import kotlin.math.cos
import kotlin.math.sin

/**
 * Markers on the model for Print > Check: one per located issue (at most [CheckManager.MAX_MARKERS]),
 * in the severity colour and numbered like the list. The selected one is bigger, pulses briefly and
 * carries its title. Markers on surfaces facing away are faded. Taps reach them through
 * [CheckManager.onTap], so they never block turning the model.
 */
@Composable
internal fun CheckOverlay(vm: ViewerViewModel) {
    val tool by vm.tool.collectAsStateWithLifecycle()
    val print by vm.print.collectAsStateWithLifecycle()
    if (tool != Tool.Print || print.tab != PrintTab.Check) return
    val st by vm.check.state.collectAsStateWithLifecycle()
    val r = st.report ?: return
    if (!st.onModel) return
    val camera by vm.camera.collectAsStateWithLifecycle()
    val settings by vm.settings.collectAsStateWithLifecycle()
    val model by vm.model.collectAsStateWithLifecycle()
    val measurer = rememberTextMeasurer()
    val markers = remember(r) { CheckManager.markers(r) }
    val selected = st.selected
    val res = LocalContext.current.resources
    // Prepared here: string resources are not available inside the draw scope.
    val label = r.issues.getOrNull(selected)?.let { describe(it, r, st.inputs, settings.units, model, res).title }
    val pulse = remember { Animatable(0f) }
    LaunchedEffect(selected) {
        pulse.snapTo(0f)
        if (selected >= 0) repeat(3) {
            pulse.snapTo(0f)
            pulse.animateTo(1f, tween(700))
        }
        pulse.snapTo(0f)
    }
    val p = pulse.value

    Canvas(Modifier.fillMaxSize()) {
        if (camera.width < 2f) return@Canvas
        val forward = camera.forward
        // The selected marker last, so it is drawn on top.
        val order = markers.filter { it != selected } + markers.filter { it == selected }
        for (i in order) {
            val issue = r.issues[i]
            val at = camera.project(issue.position) ?: continue
            val away = i != selected && issue.oriented && issue.normal.dot(forward) > 0.1f
            drawMarker(camera, issue, at, Color(CheckManager.color(issue.severity)), i + 1, i == selected, if (away) 0.4f else 1f, p, measurer)
        }
        if (label != null && selected in markers) {
            camera.project(r.issues[selected].position)?.let { at ->
                labelBox(measurer, label, at + Offset(0f, -34.dp.toPx()), Color(CheckManager.color(r.issues[selected].severity)))
            }
        }
    }
}

private val numberStyle = TextStyle(color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold)

private fun DrawScope.drawMarker(
    cam: CameraFrame, issue: CheckIssue, at: Offset, color: Color, number: Int, selected: Boolean, alpha: Float, pulse: Float,
    measurer: TextMeasurer,
) {
    val r = (if (selected) 14.dp else 10.dp).toPx()
    // A ring lying on the surface shows which way it faces.
    if (issue.oriented) drawSurfaceRing(cam, issue.position, issue.normal, r * 1.7f, color.copy(alpha = 0.55f * alpha))
    if (selected && pulse > 0f) drawCircle(color.copy(alpha = (1f - pulse) * 0.6f), r * (1f + 1.2f * pulse), at, style = Stroke(3.dp.toPx()))
    drawCircle(Color.Black.copy(alpha = 0.35f * alpha), r + 2.dp.toPx(), at)
    drawCircle(color.copy(alpha = alpha), r, at)
    drawCircle(Color.White.copy(alpha = alpha), r, at, style = Stroke((if (selected) 2.5f else 1.5f).dp.toPx()))
    val layout = measurer.measure("$number", numberStyle.copy(color = Color.White.copy(alpha = alpha), fontSize = if (selected) 13.sp else 11.sp))
    drawText(layout, topLeft = Offset(at.x - layout.size.width / 2f, at.y - layout.size.height / 2f))
}

/** A circle of [radiusPx] (at the point) lying in the plane through [p] with normal [n]. */
private fun DrawScope.drawSurfaceRing(cam: CameraFrame, p: Vec3, n: Vec3, radiusPx: Float, color: Color) {
    val ppu = pixelsPerUnit(cam, p, cam.right).coerceAtLeast(1e-6f)
    val rw = radiusPx / ppu
    val nn = n.normalized()
    val u = (if (kotlin.math.abs(nn.z) < 0.9f) nn.cross(Vec3(0f, 0f, 1f)) else nn.cross(Vec3(1f, 0f, 0f))).normalized()
    val v = nn.cross(u)
    val path = Path()
    var started = false
    for (k in 0..32) {
        val a = k / 32f * 2f * Math.PI.toFloat()
        val q = cam.project(p + u * (rw * cos(a)) + v * (rw * sin(a))) ?: continue
        if (!started) {
            path.moveTo(q.x, q.y)
            started = true
        } else {
            path.lineTo(q.x, q.y)
        }
    }
    path.close()
    drawPath(path, color, style = Stroke(2.dp.toPx()))
}
