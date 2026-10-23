package io.github.doesthings.meshwise.ui.viewer

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.engine.RepairKind
import io.github.doesthings.meshwise.ui.panels.RepairOk
import io.github.doesthings.meshwise.ui.panels.RepairWarning
import io.github.doesthings.meshwise.viewer.AnalyzeTab
import io.github.doesthings.meshwise.viewer.RepairManager
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel

/**
 * Markers on the model for Analyze > Repair: where the problems are (amber diamonds) and, after a
 * repair, what was fixed (green discs with a tick). The selected one is larger and labelled.
 * Taps on markers are handled by [RepairManager.onTap], so dragging across them still turns the
 * model.
 */
@Composable
internal fun RepairOverlay(vm: ViewerViewModel) {
    val tool by vm.tool.collectAsStateWithLifecycle()
    val tab by vm.analyzeTab.collectAsStateWithLifecycle()
    val ui by vm.repair.ui.collectAsStateWithLifecycle()
    if (tool != Tool.Analyze || tab != AnalyzeTab.Repair || !ui.highlight) return
    val camera by vm.camera.collectAsStateWithLifecycle()
    val print by vm.print.collectAsStateWithLifecycle()
    val parts by vm.parts.collectAsStateWithLifecycle()
    val explode by vm.explode.collectAsStateWithLifecycle()
    val model by vm.model.collectAsStateWithLifecycle()
    val insets by vm.viewInsets.collectAsStateWithLifecycle()
    val spots = ui.spots
    if (spots.isEmpty()) return
    val before = ui.showingBefore
    val shown = remember(ui) { RepairManager.markerSpots(ui) }
    // World positions change with the print transform, exploded parts and the model; not with the camera.
    val world = remember(shown, spots, before, print.transform, parts, explode, model) {
        shown.associateWith { vm.repair.worldOf(spots[it], before) }
    }
    val measurer = rememberTextMeasurer()
    val res = LocalContext.current.resources
    val selected = spots.getOrNull(ui.selected)
    val label = selected?.let {
        val name = res.getString(markerName(it.kind))
        if (it.fixed && !before) res.getString(R.string.repair_marker_fixed, name) else name
    }
    Canvas(Modifier.fillMaxSize()) {
        if (camera.width < 2f) return@Canvas
        // Only in the part of the view the panels leave free (they can be see-through).
        val top = insets.first
        val bottom = size.height - insets.second
        fun visible(o: Offset) = o.y in top..bottom
        for (i in shown) {
            if (i == ui.selected) continue
            val o = camera.project(world[i] ?: continue)?.takeIf(::visible) ?: continue
            // While going through one kind's places, the other kinds step back.
            val dim = selected != null && spots[i].kind != selected.kind
            drawMarker(o, fixed = spots[i].fixed && !before, big = false, alpha = if (dim) 0.4f else 1f)
        }
        if (selected != null) {
            val o = camera.project(world[ui.selected] ?: return@Canvas)?.takeIf(::visible) ?: return@Canvas
            drawMarker(o, fixed = selected.fixed && !before, big = true)
            if (label != null) labelBox(measurer, label, Offset(o.x, o.y - 30.dp.toPx()), if (selected.fixed && !before) RepairOk else RepairWarning)
        }
    }
}

/** Fixed: a green disc with a tick. Still a problem: an amber diamond with a dot (shape, not just colour). */
private fun DrawScope.drawMarker(o: Offset, fixed: Boolean, big: Boolean, alpha: Float = 1f) {
    val r = (if (big) 10.dp else 5.5.dp).toPx()
    val outline = 1.5.dp.toPx()
    val shadow = Color.Black.copy(alpha = 0.35f * alpha)
    val white = Color.White.copy(alpha = alpha)
    if (fixed) {
        drawCircle(shadow, r + outline + 1.dp.toPx(), o)
        drawCircle(white, r + outline, o)
        drawCircle(RepairOk.copy(alpha = alpha), r, o)
        val tick = Path().apply {
            moveTo(o.x - r * 0.45f, o.y + r * 0.02f)
            lineTo(o.x - r * 0.1f, o.y + r * 0.38f)
            lineTo(o.x + r * 0.5f, o.y - r * 0.32f)
        }
        drawPath(tick, white, style = Stroke(width = r * 0.28f, cap = StrokeCap.Round))
    } else {
        fun diamond(d: Float) = Path().apply {
            moveTo(o.x, o.y - d)
            lineTo(o.x + d, o.y)
            lineTo(o.x, o.y + d)
            lineTo(o.x - d, o.y)
            close()
        }
        val d = r * 1.25f
        drawPath(diamond(d + outline * 1.4f + 1.dp.toPx()), shadow)
        drawPath(diamond(d + outline * 1.4f), white)
        drawPath(diamond(d), RepairWarning.copy(alpha = alpha))
        drawCircle(Color(0xFF3A2A00).copy(alpha = alpha), r * 0.22f, o)
    }
    if (big) drawCircle(Color.White.copy(alpha = 0.9f), r * 1.9f, o, style = Stroke(outline))
}

private fun markerName(k: RepairKind): Int = when (k) {
    RepairKind.Degenerate -> R.string.repair_marker_degenerate
    RepairKind.Duplicates -> R.string.repair_marker_duplicates
    RepairKind.NonManifold -> R.string.repair_marker_nonmanifold
    RepairKind.Normals -> R.string.repair_marker_normals
    RepairKind.Holes -> R.string.repair_marker_hole
    RepairKind.LargeHoles -> R.string.repair_marker_large_hole
    RepairKind.Shells -> R.string.repair_marker_shell
}
