package io.github.doesthings.meshwise.ui.panels

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.CompareArrows
import androidx.compose.material.icons.rounded.AddCircleOutline
import androidx.compose.material.icons.rounded.CenterFocusStrong
import androidx.compose.material.icons.rounded.ChangeCircle
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.ErrorOutline
import androidx.compose.material.icons.rounded.Flip
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.RemoveCircleOutline
import androidx.compose.material.icons.rounded.Straighten
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.data.Units
import io.github.doesthings.meshwise.engine.Bounds
import io.github.doesthings.meshwise.engine.ChangeRegion
import io.github.doesthings.meshwise.engine.CompareSummary
import io.github.doesthings.meshwise.engine.HoleKind
import io.github.doesthings.meshwise.engine.HolePair
import io.github.doesthings.meshwise.engine.Vec3
import io.github.doesthings.meshwise.ui.components.PillButton
import io.github.doesthings.meshwise.ui.components.RoundIconButton
import io.github.doesthings.meshwise.ui.components.Segmented
import io.github.doesthings.meshwise.ui.components.SectionLabel
import io.github.doesthings.meshwise.util.Fmt
import io.github.doesthings.meshwise.viewer.CompareAlign
import io.github.doesthings.meshwise.viewer.CompareSelection
import io.github.doesthings.meshwise.viewer.CompareStage
import io.github.doesthings.meshwise.viewer.CompareUi
import io.github.doesthings.meshwise.viewer.CompareView
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import kotlin.math.abs
import kotlin.math.roundToInt

// The Deviation shading's colours (ColorBrewer RdBu, colour-blind safe); the renderer uses the same.
internal val DevNeutral = Color(0xFFCFCFCF)
internal val DevAddedNear = Color(0xFFF4A582)
internal val DevAddedFar = Color(0xFFB2182B)
internal val DevAddedBeyond = Color(0xFF67001F)
internal val DevMissingNear = Color(0xFF92C5DE)
internal val DevMissingFar = Color(0xFF2166AC)
internal val DevMissingBeyond = Color(0xFF053061)

// Text and icon colours for "more here" / "less here" values (readable on light and dark panels).
private val MoreText = Color(0xFFE5484D)
private val LessText = Color(0xFF3E9BFF)
private val OkGreen = Color(0xFF59CC4D)
private val WarnAmber = Color(0xFFF5A524)

/** Analyze > Compare: pick another version of the model, align it and show what changed. */
@Composable
internal fun CompareContent(vm: ViewerViewModel) {
    val st by vm.compare.ui.collectAsStateWithLifecycle()
    val s by vm.settings.collectAsStateWithLifecycle()
    val loading by vm.loading.collectAsStateWithLifecycle()
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> if (uri != null) vm.compare.open(uri) }
    val pick = { picker.launch(arrayOf("*/*")) }
    val u = s.units
    val r = st.result
    when {
        r == null && st.busy -> ProgressCard(st) { vm.compare.cancel() }
        r == null && st.error != null -> ErrorCard(st.error!!, retry = if (st.other != null) ({ vm.compare.compareAgain() }) else null, onPick = pick)
        r == null -> EmptyState(enabled = loading == null, onPick = pick)
        else -> ResultBody(vm, st, r, u, pick)
    }
}

@Composable
private fun EmptyState(enabled: Boolean, onPick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    Column(Modifier.fillMaxWidth().padding(vertical = 4.dp), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Box(Modifier.size(52.dp).clip(CircleShape).background(scheme.primaryContainer), contentAlignment = Alignment.Center) {
            Icon(Icons.AutoMirrored.Rounded.CompareArrows, null, tint = scheme.onPrimaryContainer, modifier = Modifier.size(28.dp))
        }
        Text(
            stringResource(R.string.compare_title), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold,
            textAlign = TextAlign.Center, modifier = Modifier.semantics { heading() },
        )
        Text(stringResource(R.string.compare_help), style = MaterialTheme.typography.bodyMedium, color = scheme.onSurfaceVariant, textAlign = TextAlign.Center)
        PrimaryAction(stringResource(R.string.compare_open), Icons.Rounded.FolderOpen, enabled, onPick)
        Text(
            stringResource(if (enabled) R.string.compare_formats else R.string.compare_wait_for_model),
            style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant, textAlign = TextAlign.Center,
        )
    }
}

/** The one obvious action of a state: a full-width filled button. */
@Composable
private fun PrimaryAction(text: String, icon: ImageVector, enabled: Boolean = true, onClick: () -> Unit) {
    Button(
        onClick = onClick, enabled = enabled, shape = RoundedCornerShape(26.dp),
        modifier = Modifier.fillMaxWidth().heightIn(min = 52.dp),
        colors = ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.primaryContainer, contentColor = MaterialTheme.colorScheme.onPrimaryContainer),
    ) {
        Icon(icon, null, modifier = Modifier.size(20.dp))
        Spacer(Modifier.width(8.dp))
        Text(text, style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.Bold)
    }
}

@Composable
private fun ProgressCard(st: CompareUi, onCancel: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val name = st.other?.name.orEmpty()
    val label = when (st.stage) {
        CompareStage.Reading -> stringResource(R.string.compare_stage_reading, name)
        CompareStage.Converting -> stringResource(R.string.compare_stage_converting, name)
        CompareStage.Unpacking -> stringResource(R.string.compare_stage_unpacking, name)
        CompareStage.Preparing -> stringResource(R.string.compare_stage_preparing)
        CompareStage.LiningUp -> stringResource(R.string.compare_stage_lining_up)
        CompareStage.Measuring -> stringResource(R.string.compare_stage_measuring)
    }
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(scheme.primaryContainer.copy(alpha = 0.35f)).padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(label, style = MaterialTheme.typography.bodyLarge, maxLines = 2, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f))
            Text(stringResource(R.string.compare_progress, (st.progress * 100).roundToInt()), style = MaterialTheme.typography.labelLarge, color = scheme.primary)
        }
        LinearProgressIndicator(progress = { st.progress }, modifier = Modifier.fillMaxWidth().height(6.dp).clip(RoundedCornerShape(3.dp)))
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
            PillButton(stringResource(R.string.cancel), modifier = Modifier.heightIn(min = 48.dp), icon = Icons.Rounded.Close, onClick = onCancel)
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ErrorCard(message: String, retry: (() -> Unit)?, onPick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(scheme.errorContainer.copy(alpha = 0.45f)).padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Row(verticalAlignment = Alignment.Top, modifier = Modifier.semantics(mergeDescendants = true) { liveRegion = LiveRegionMode.Polite }) {
            Icon(Icons.Rounded.ErrorOutline, null, tint = scheme.error, modifier = Modifier.size(22.dp))
            Spacer(Modifier.width(8.dp))
            Text(message, style = MaterialTheme.typography.bodyMedium)
        }
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            if (retry != null) PillButton(stringResource(R.string.compare_try_again), Modifier.heightIn(min = 48.dp), icon = Icons.Rounded.Refresh, selected = true, onClick = retry)
            PillButton(stringResource(R.string.compare_choose_another), Modifier.heightIn(min = 48.dp), icon = Icons.Rounded.FolderOpen, onClick = onPick)
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ResultBody(vm: ViewerViewModel, st: CompareUi, r: CompareSummary, u: Units, pick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val tol = st.tolerance
    val tolText = tolerance(tol, u)
    val otherName = st.other?.name.orEmpty()
    val withinPct = (st.within * 100f).let { if (it > 99.5f && it < 100f) 99 else it.roundToInt() }

    // Headline (announced when a comparison finishes).
    val headline = if (st.same) stringResource(R.string.compare_same, tolText)
    else stringResource(R.string.compare_max, Fmt.length(r.maxAdded.toDouble(), u), Fmt.length(r.maxMissing.toDouble(), u))
    val sentence = if (st.same) stringResource(R.string.compare_same_a11y, tolText, otherName)
    else stringResource(R.string.compare_max_a11y, Fmt.length(r.maxAdded.toDouble(), u), Fmt.length(r.maxMissing.toDouble(), u), otherName, withinPct, tolText)
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(scheme.primaryContainer.copy(alpha = 0.35f)).padding(start = 12.dp, top = 8.dp, bottom = 8.dp, end = 6.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Row(
                Modifier.weight(1f).semantics(mergeDescendants = true) {
                    contentDescription = sentence
                    liveRegion = LiveRegionMode.Polite
                },
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(
                    if (st.same) Icons.Rounded.CheckCircle else Icons.AutoMirrored.Rounded.CompareArrows, null,
                    tint = if (st.same) OkGreen else scheme.primary, modifier = Modifier.size(26.dp),
                )
                Spacer(Modifier.width(10.dp))
                Column(Modifier.alpha(if (st.busy || st.stale) 0.5f else 1f)) {
                    Text(headline, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold, maxLines = 2)
                    val sub = buildList {
                        if (!st.same) add(stringResource(R.string.compare_within, withinPct, tolText))
                        if (otherName.isNotEmpty()) add(stringResource(R.string.compare_vs, otherName))
                    }.joinToString(" · ")
                    Text(sub, style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis)
                }
            }
            RoundIconButton(Icons.Rounded.Close, stringResource(R.string.compare_close)) { vm.compare.close() }
        }
    }
    if (st.busy) ProgressCard(st) { vm.compare.cancel() }
    st.error?.let { ErrorCard(it, retry = { vm.compare.compareAgain() }, onPick = pick) }
    if (st.stale && !st.busy) Notice(Icons.Rounded.Info, scheme.primary, stringResource(R.string.compare_stale), stringResource(R.string.compare_again)) { vm.compare.compareAgain() }

    // Warnings about the other file.
    if (r.unitHint > 0f) {
        val text = when {
            abs(r.unitHint - 25.4f) < 0.01f -> stringResource(R.string.compare_units_inch)
            abs(r.unitHint - 10f) < 0.01f -> stringResource(R.string.compare_units_cm)
            else -> stringResource(R.string.compare_units_other, factor(1f / r.unitHint), factor(r.unitHint))
        }
        Notice(Icons.Rounded.Straighten, WarnAmber, text, stringResource(R.string.compare_scale_action, factor(r.unitHint))) { vm.compare.applyUnitHint() }
    }
    if (st.scaleOther != 1f) {
        Notice(Icons.Rounded.Straighten, scheme.primary, stringResource(R.string.compare_scaled, factor(st.scaleOther)), stringResource(R.string.compare_scale_undo)) {
            vm.compare.resetScale()
        }
    }
    if (r.mirrored) Notice(Icons.Rounded.Flip, WarnAmber, stringResource(R.string.compare_mirrored), null) {}

    // What the model shows.
    val viewLabels = mapOf(
        CompareView.Differences to stringResource(R.string.compare_view_differences),
        CompareView.Overlay to stringResource(R.string.compare_view_overlay),
        CompareView.Other to stringResource(R.string.compare_view_other),
    )
    Segmented(CompareView.entries, st.view, label = { viewLabels.getValue(it) }, onSelect = vm.compare::setView)
    when (st.view) {
        CompareView.Differences -> Legend(tol, st.range, u)
        CompareView.Overlay -> Hint(stringResource(R.string.compare_view_overlay_help))
        CompareView.Other -> {
            Legend(tol, st.range, u)
            Hint(stringResource(R.string.compare_view_other_help))
        }
    }

    // Tolerance: colours and percentages follow at once.
    val index = CompareUi.TOLERANCES.indexOfFirst { it >= tol - 1e-6f }.let { if (it < 0) CompareUi.TOLERANCES.lastIndex else it }
    val tolLabel = stringResource(R.string.compare_tolerance)
    Row(verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(stringResource(R.string.compare_tolerance), style = MaterialTheme.typography.bodyLarge)
            Text(stringResource(R.string.compare_tolerance_help), style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant)
        }
        Text("±$tolText", style = MaterialTheme.typography.titleMedium, fontFamily = FontFamily.Monospace)
    }
    Slider(
        value = index.toFloat(),
        onValueChange = { vm.compare.setTolerance(CompareUi.TOLERANCES[it.roundToInt().coerceIn(0, CompareUi.TOLERANCES.lastIndex)]) },
        valueRange = 0f..CompareUi.TOLERANCES.lastIndex.toFloat(), steps = CompareUi.TOLERANCES.size - 2,
        modifier = Modifier.semantics {
            contentDescription = tolLabel
            stateDescription = "±$tolText"
        },
    )

    // How the other version was placed.
    val alignText = when {
        st.align == CompareAlign.FilePositions -> stringResource(R.string.compare_align_file)
        r.filePositions -> stringResource(R.string.compare_align_kept)
        else -> stringResource(R.string.compare_align_moved)
    }
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.semantics(mergeDescendants = true) {}) {
        Icon(Icons.Rounded.CenterFocusStrong, null, tint = scheme.onSurfaceVariant, modifier = Modifier.size(20.dp))
        Spacer(Modifier.width(8.dp))
        Column(Modifier.weight(1f)) {
            Text(alignText, style = MaterialTheme.typography.bodyMedium)
            Text(stringResource(R.string.compare_align_fit, Fmt.length(r.alignRms.toDouble(), u, 3)), style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant)
        }
    }
    val alignLabels = mapOf(CompareAlign.Auto to stringResource(R.string.compare_align_auto), CompareAlign.FilePositions to stringResource(R.string.compare_align_file_short))
    Segmented(CompareAlign.entries, st.align, label = { alignLabels.getValue(it) }, onSelect = vm.compare::setAlign)

    // Changes, largest first.
    SectionLabel(stringResource(R.string.compare_changes))
    if (st.regions.isEmpty()) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Icon(Icons.Rounded.CheckCircle, null, tint = OkGreen, modifier = Modifier.size(20.dp))
            Spacer(Modifier.width(8.dp))
            Text(stringResource(R.string.compare_no_changes, tolText), style = MaterialTheme.typography.bodyMedium)
        }
    } else {
        st.regions.forEachIndexed { i, g ->
            val sel = CompareSelection.Region(i)
            ChangeRow(i, g, r.boundsThis, u, st.selected == sel) { vm.compare.select(if (st.selected == sel) null else sel) }
        }
        if (st.regionTotal > st.regions.size) Hint(stringResource(R.string.compare_more_changes, st.regions.size, st.regionTotal))
    }

    // Holes.
    if (st.holes.isNotEmpty()) {
        SectionLabel(stringResource(R.string.compare_holes))
        val changes = st.holeChanges()
        changes.forEach { (i, h) ->
            val sel = CompareSelection.Hole(i)
            HoleRow(h, tol, u, st.selected == sel) { vm.compare.select(if (st.selected == sel) null else sel) }
        }
        val same = st.holesUnchanged()
        if (same > 0) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Icon(Icons.Rounded.CheckCircle, null, tint = OkGreen, modifier = Modifier.size(20.dp))
                Spacer(Modifier.width(8.dp))
                Text(
                    if (changes.isEmpty()) pluralStringResource(R.plurals.compare_holes_all_same, same, same)
                    else pluralStringResource(R.plurals.compare_holes_same, same, same),
                    style = MaterialTheme.typography.bodyMedium,
                )
            }
        }
    }

    // Sizes.
    SectionLabel(stringResource(R.string.compare_size))
    SizeTable(r, u)
    Hint(
        stringResource(R.string.compare_size_note) +
            if (!r.closedThis || !r.closedOther) " " + stringResource(R.string.compare_not_watertight) else "",
    )

    FlowRow(Modifier.fillMaxWidth().padding(top = 4.dp), horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        PillButton(stringResource(R.string.compare_open_another), Modifier.heightIn(min = 48.dp), icon = Icons.Rounded.FolderOpen, onClick = pick)
        PillButton(stringResource(R.string.compare_close), Modifier.heightIn(min = 48.dp), icon = Icons.Rounded.Close) { vm.compare.close() }
    }
}

@Composable
private fun Hint(text: String) {
    Text(text, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
}

/** A one-line notice with an optional action pill. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Notice(icon: ImageVector, tint: Color, text: String, action: String?, onAction: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(scheme.onSurface.copy(alpha = 0.06f)).padding(10.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Row(verticalAlignment = Alignment.Top, modifier = Modifier.semantics(mergeDescendants = true) {}) {
            Icon(icon, null, tint = tint, modifier = Modifier.size(20.dp))
            Spacer(Modifier.width(8.dp))
            Text(text, style = MaterialTheme.typography.bodyMedium)
        }
        if (action != null) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
                PillButton(action, Modifier.heightIn(min = 48.dp), selected = true, onClick = onAction)
            }
        }
    }
}

/** The heat map's colour scale with its tolerance band and range, and a spoken description. */
@Composable
private fun Legend(tol: Float, range: Float, u: Units) {
    val scheme = MaterialTheme.colorScheme
    val t = (tol / range.coerceAtLeast(1e-6f)).coerceIn(0.02f, 0.98f)
    val rangeText = Fmt.length(range.toDouble(), u)
    val tolText = tolerance(tol, u)
    val desc = stringResource(R.string.compare_legend_a11y, rangeText, tolText, rangeText)
    Column(Modifier.fillMaxWidth().semantics(mergeDescendants = true) { contentDescription = desc }, verticalArrangement = Arrangement.spacedBy(3.dp)) {
        Row(Modifier.fillMaxWidth().height(14.dp).clip(RoundedCornerShape(7.dp))) {
            Box(Modifier.weight(0.06f).height(14.dp).background(DevMissingBeyond))
            Box(Modifier.weight(0.44f * (1f - t)).height(14.dp).background(Brush.horizontalGradient(listOf(DevMissingFar, DevMissingNear))))
            Box(Modifier.weight(0.88f * t).height(14.dp).background(DevNeutral))
            Box(Modifier.weight(0.44f * (1f - t)).height(14.dp).background(Brush.horizontalGradient(listOf(DevAddedNear, DevAddedFar))))
            Box(Modifier.weight(0.06f).height(14.dp).background(DevAddedBeyond))
        }
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.Top) {
            Column(Modifier.weight(1f)) {
                Text("−$rangeText", style = MaterialTheme.typography.labelSmall, fontFamily = FontFamily.Monospace)
                Text(stringResource(R.string.compare_legend_missing), style = MaterialTheme.typography.labelMedium, color = LessText)
            }
            Text("±$tolText", style = MaterialTheme.typography.labelSmall, fontFamily = FontFamily.Monospace, color = scheme.onSurfaceVariant)
            Column(Modifier.weight(1f), horizontalAlignment = Alignment.End) {
                Text("+$rangeText", style = MaterialTheme.typography.labelSmall, fontFamily = FontFamily.Monospace)
                Text(stringResource(R.string.compare_legend_added), style = MaterialTheme.typography.labelMedium, color = MoreText)
            }
        }
    }
}

@Composable
private fun ChangeRow(index: Int, g: ChangeRegion, box: Bounds, u: Units, selected: Boolean, onClick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val title = if (g.added) stringResource(R.string.compare_added, Fmt.length(g.maxAbs.toDouble(), u)) else stringResource(R.string.compare_missing, Fmt.length(g.maxAbs.toDouble(), u))
    val parts = buildList {
        add(Fmt.area(g.area, u))
        if (g.volume >= 0.5) add(stringResource(R.string.compare_change_volume, Fmt.volume(g.volume, u)))
        add(stringResource(near(g.centroid, box)))
        if (g.onOther) add(stringResource(R.string.compare_on_other))
    }
    val detail = parts.joinToString(" · ")
    val desc = stringResource(R.string.compare_change_a11y, index + 1, title, detail)
    ListRow(selected, desc, onClick) {
        Box(Modifier.size(28.dp).clip(CircleShape).background(if (g.added) DevAddedFar else DevMissingFar), contentAlignment = Alignment.Center) {
            Text("${index + 1}", color = Color.White, style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.Bold)
        }
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold, color = if (g.added) MoreText else LessText)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
    }
}

@Composable
private fun HoleRow(h: HolePair, tol: Float, u: Units, selected: Boolean, onClick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val kind = h.kind(tol)
    val here = h.here
    val other = h.other
    val lines = mutableListOf<String>()
    val title = when {
        kind == HoleKind.New && here != null -> stringResource(R.string.compare_hole_new, Fmt.length(here.diameter.toDouble(), u))
        kind == HoleKind.Removed && other != null -> stringResource(R.string.compare_hole_removed, Fmt.length(other.diameter.toDouble(), u))
        here != null && other != null -> {
            val resized = stringResource(R.string.compare_hole_resized, number(other.diameter, u), Fmt.length(here.diameter.toDouble(), u), signed(h.dDiameter, u))
            val moved = stringResource(R.string.compare_hole_moved, Fmt.length(h.moved.toDouble(), u))
            val depth = stringResource(R.string.compare_hole_depth, number(other.depth, u), Fmt.length(here.depth.toDouble(), u))
            val changes = buildList {
                if (h.diameterChanged(tol)) add(resized)
                if (h.movedFar(tol)) add(moved)
                if (h.depthChanged(tol)) add(depth)
            }
            changes.drop(1).forEach { lines += stringResource(R.string.compare_hole_also, it.replaceFirstChar { c -> c.lowercase() }) }
            changes.firstOrNull() ?: resized
        }
        else -> ""
    }
    h.at.through.let { t -> if (t == 1) lines += stringResource(R.string.compare_hole_through) else if (t == 0) lines += stringResource(R.string.compare_hole_blind) }
    val word = stringResource(
        when (kind) {
            HoleKind.New -> R.string.compare_hole_new_word
            HoleKind.Removed -> R.string.compare_hole_removed_word
            else -> R.string.compare_hole_changed_word
        },
    )
    val (icon, tint) = when (kind) {
        HoleKind.New -> Icons.Rounded.AddCircleOutline to LessText    // a new hole takes material away
        HoleKind.Removed -> Icons.Rounded.RemoveCircleOutline to MoreText
        else -> Icons.Rounded.ChangeCircle to WarnAmber
    }
    val detail = lines.joinToString(" · ")
    ListRow(selected, listOf(word, title, detail).filter { it.isNotEmpty() }.joinToString(". "), onClick) {
        Icon(icon, null, tint = tint, modifier = Modifier.size(26.dp))
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyLarge, maxLines = 2)
            if (detail.isNotEmpty()) Text(detail, style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant, maxLines = 2)
        }
    }
}

/** A tappable list row that reads as one sentence and scrolls into view when picked on the model. */
@Composable
private fun ListRow(selected: Boolean, description: String, onClick: () -> Unit, content: @Composable RowScope.() -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val requester = remember { BringIntoViewRequester() }
    LaunchedEffect(selected) { if (selected) requester.bringIntoView() }
    val show = stringResource(R.string.compare_show_on_model)
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 52.dp)
            .bringIntoViewRequester(requester)
            .clip(RoundedCornerShape(12.dp))
            .background(if (selected) scheme.primaryContainer.copy(alpha = 0.55f) else scheme.onSurface.copy(alpha = 0.04f))
            .clickable(role = Role.Button, onClickLabel = show, onClick = onClick)
            .semantics(mergeDescendants = true) {
                contentDescription = description
                this.selected = selected
            }
            .padding(horizontal = 8.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        content()
    }
}

@Composable
private fun SizeTable(r: CompareSummary, u: Units) {
    val scheme = MaterialTheme.colorScheme
    val a = r.boundsThis.size
    val b = r.boundsOther.size
    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Row(Modifier.fillMaxWidth()) {
            Spacer(Modifier.weight(1.25f))
            listOf(R.string.compare_col_this, R.string.compare_col_other, R.string.compare_col_change).forEach {
                Text(stringResource(it), style = MaterialTheme.typography.labelMedium, color = scheme.onSurfaceVariant, textAlign = TextAlign.End, modifier = Modifier.weight(1f))
            }
        }
        val rows = listOf(R.string.compare_row_x, R.string.compare_row_y, R.string.compare_row_z)
        for (axis in 0..2) {
            SizeRow(stringResource(rows[axis], u.suffix), number(a[axis], u), number(b[axis], u), a[axis] - b[axis], signed(a[axis] - b[axis], u))
        }
        val (volThis, volUnit) = split(Fmt.volume(r.volumeThis, u))
        val dv = r.volumeThis - r.volumeOther
        val pct = if (r.volumeOther > 0) " (%+.1f %%)".format(java.util.Locale.US, 100.0 * dv / r.volumeOther).replace('-', '−') else ""
        SizeRow(stringResource(R.string.compare_row_volume, volUnit), volThis, split(Fmt.volume(r.volumeOther, u)).first, dv.toFloat(),
            (if (dv >= 0) "+" else "−") + split(Fmt.volume(abs(dv), u)).first + pct)
        val (areaThis, areaUnit) = split(Fmt.area(r.areaThis, u))
        val da = r.areaThis - r.areaOther
        SizeRow(stringResource(R.string.compare_row_area, areaUnit), areaThis, split(Fmt.area(r.areaOther, u)).first, da.toFloat(),
            (if (da >= 0) "+" else "−") + split(Fmt.area(abs(da), u)).first)
        val dt = r.trianglesThis - r.trianglesOther
        SizeRow(stringResource(R.string.compare_row_triangles), Fmt.count(r.trianglesThis), Fmt.count(r.trianglesOther), 0f,
            (if (dt >= 0) "+" else "−") + Fmt.count(abs(dt)))
    }
}

@Composable
private fun SizeRow(label: String, here: String, other: String, delta: Float, deltaText: String) {
    val scheme = MaterialTheme.colorScheme
    val desc = stringResource(R.string.compare_row_a11y, label, here, other, deltaText)
    val style = MaterialTheme.typography.labelLarge.copy(fontFamily = FontFamily.Monospace)
    Row(Modifier.fillMaxWidth().heightIn(min = 28.dp).semantics(mergeDescendants = true) { contentDescription = desc }, verticalAlignment = Alignment.CenterVertically) {
        Text(label, style = MaterialTheme.typography.bodyMedium, color = scheme.onSurfaceVariant, modifier = Modifier.weight(1.25f))
        Text(here, style = style, textAlign = TextAlign.End, modifier = Modifier.weight(1f))
        Text(other, style = style, textAlign = TextAlign.End, color = scheme.onSurfaceVariant, modifier = Modifier.weight(1f))
        Text(
            deltaText, style = style, textAlign = TextAlign.End, modifier = Modifier.weight(1f),
            color = when {
                delta > 0f -> MoreText
                delta < 0f -> LessText
                else -> scheme.onSurface
            },
        )
    }
}

// ---------------------------------------------------------------- formatting

/** Digits for a tolerance so small ones don't round to zero. */
private fun tolerance(mm: Float, u: Units): String {
    val v = mm * u.factor
    val digits = when {
        v < 0.01 -> 4
        v < 0.1 -> 3
        else -> 2
    }
    return Fmt.length(mm.toDouble(), u, digits)
}

/** A length without its unit (the unit is in the label). */
private fun number(mm: Float, u: Units): String = Fmt.number(mm * u.factor, Fmt.decimals)

/** A signed length without unit: "+0.50", "−0.25". */
private fun signed(mm: Float, u: Units): String {
    val text = Fmt.number(abs(mm) * u.factor, Fmt.decimals)
    val zero = text.all { it == '0' || it == '.' }
    return if (zero) text else (if (mm >= 0f) "+" else "−") + text
}

/** "×25.4", "×0.0394". */
private fun factor(f: Float): String = when {
    f >= 10f -> "%.1f".format(java.util.Locale.US, f)
    f >= 1f -> "%.2f".format(java.util.Locale.US, f).trimEnd('0').trimEnd('.')
    else -> "%.4f".format(java.util.Locale.US, f).trimEnd('0').trimEnd('.')
}

/** Splits "12.34 cm³" into ("12.34", "cm³"). */
private fun split(s: String): Pair<String, String> {
    val i = s.lastIndexOf(' ')
    return if (i < 0) s to "" else s.substring(0, i) to s.substring(i + 1)
}

/** A coarse position word for a point of the model: top, bottom, front, back, left, right or middle. */
private fun near(p: Vec3, b: Bounds): Int {
    val c = b.center
    val h = b.size * 0.5f
    val rel = floatArrayOf(
        if (h.x > 0f) (p.x - c.x) / h.x else 0f,
        if (h.y > 0f) (p.y - c.y) / h.y else 0f,
        if (h.z > 0f) (p.z - c.z) / h.z else 0f,
    )
    var axis = -1
    var best = 0.33f
    for (i in 0..2) if (abs(rel[i]) > best) {
        best = abs(rel[i])
        axis = i
    }
    return when (axis) {
        0 -> if (rel[0] > 0) R.string.compare_near_right else R.string.compare_near_left
        1 -> if (rel[1] > 0) R.string.compare_near_back else R.string.compare_near_front
        2 -> if (rel[2] > 0) R.string.compare_near_top else R.string.compare_near_bottom
        else -> R.string.compare_near_middle
    }
}
