package io.github.doesthings.meshwise.ui.panels

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.Undo
import androidx.compose.material.icons.rounded.AutoFixHigh
import androidx.compose.material.icons.rounded.ChangeHistory
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.ExpandLess
import androidx.compose.material.icons.rounded.ExpandMore
import androidx.compose.material.icons.rounded.FilterNone
import androidx.compose.material.icons.rounded.Flip
import androidx.compose.material.icons.rounded.Grain
import androidx.compose.material.icons.rounded.Hub
import androidx.compose.material.icons.rounded.PanoramaFishEye
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.TripOrigin
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.data.Units
import io.github.doesthings.meshwise.engine.MeshCheck
import io.github.doesthings.meshwise.engine.RepairKind
import io.github.doesthings.meshwise.engine.RepairResult
import io.github.doesthings.meshwise.engine.RepairScan
import io.github.doesthings.meshwise.engine.RepairStage
import io.github.doesthings.meshwise.ui.components.PillButton
import io.github.doesthings.meshwise.ui.components.Segmented
import io.github.doesthings.meshwise.ui.components.SwitchRow
import io.github.doesthings.meshwise.ui.components.ValueRow
import io.github.doesthings.meshwise.ui.theme.ValueStyle
import io.github.doesthings.meshwise.util.Fmt
import io.github.doesthings.meshwise.viewer.RepairUi
import io.github.doesthings.meshwise.viewer.RepairView
import io.github.doesthings.meshwise.viewer.Tool
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import kotlinx.coroutines.delay
import kotlinx.coroutines.withTimeoutOrNull
import java.util.Locale
import kotlin.math.abs

// Severity colours (shared look with the printability check).
internal val RepairOk = Color(0xFF59CC4D)
internal val RepairWarning = Color(0xFFF5A524)
internal val RepairCritical = Color(0xFFE5484D)

/** Analyze > Repair: what is wrong with the mesh, the one-tap repair, and what it changed. */
@Composable
internal fun RepairContent(vm: ViewerViewModel) {
    val ui by vm.repair.ui.collectAsStateWithLifecycle()
    val check by vm.meshCheck.collectAsStateWithLifecycle()
    val print by vm.print.collectAsStateWithLifecycle()
    val settings by vm.settings.collectAsStateWithLifecycle()
    val units = settings.units
    // A print turn or scale rebuilding the model (or this repair's rebuild) holds everything else.
    val busy = print.busy
    val scan = ui.scan
    val result = ui.result
    val scanError = ui.scanError
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        when {
            result != null -> ResultBody(vm, ui, result, busy, units)
            scanError != null -> ScanFailed(scanError) { vm.repair.retryScan() }
            scan == null -> Scanning(ui.scanProgress)
            scan.healthy -> HealthyBody(scan)
            else -> ProblemsBody(vm, ui, scan, busy)
        }
        ui.error?.let { RepairError(it) }
        // With a repair in place the check's numbers are for the model as loaded: wait for the shown model's.
        if (scan != null || result != null) Details(if (result == null) scan else null, check)
    }
}

// ---------------------------------------------------------------------------------- states

@Composable
private fun Scanning(progress: Float) {
    // A quick check would only flash: show the progress once it takes a moment.
    var show by remember { mutableStateOf(false) }
    LaunchedEffect(Unit) {
        delay(150)
        show = true
    }
    if (!show) return
    Column(Modifier.fillMaxWidth().semantics(mergeDescendants = true) {}, verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
            Spacer(Modifier.width(10.dp))
            Text(stringResource(R.string.repair_scanning), style = MaterialTheme.typography.bodyLarge)
        }
        LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth())
    }
}

@Composable
private fun ScanFailed(message: String, onRetry: () -> Unit) {
    val title = stringResource(R.string.repair_scan_failed)
    Headline(Icons.Rounded.Error, RepairCritical, title, subtitle = message.ifBlank { null })
    PillButton(stringResource(R.string.repair_retry), icon = Icons.Rounded.Refresh, onClick = onRetry)
}

@Composable
private fun HealthyBody(scan: RepairScan) {
    val stats = statsLine(scan.triangles, scan.shells, scan.watertight)
    val title = stringResource(if (scan.watertight) R.string.repair_healthy else R.string.repair_healthy_open)
    Column(
        Modifier.fillMaxWidth().padding(vertical = 4.dp).semantics(mergeDescendants = true) { liveRegion = LiveRegionMode.Polite },
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Icon(Icons.Rounded.CheckCircle, null, tint = RepairOk, modifier = Modifier.size(44.dp))
        Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold, textAlign = TextAlign.Center)
        Text(stats, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center)
    }
}

@Composable
private fun ProblemsBody(vm: ViewerViewModel, ui: RepairUi, scan: RepairScan, busy: Boolean) {
    val kinds = scan.kinds
    val large = scan.found(RepairKind.LargeHoles)
    val onlyLarge = kinds == listOf(RepairKind.LargeHoles)
    Headline(
        if (scan.watertight) Icons.Rounded.Warning else Icons.Rounded.Error,
        if (scan.watertight) RepairWarning else RepairCritical,
        pluralStringResource(R.plurals.repair_problems_found, kinds.size, kinds.size),
        subtitle = stringResource(if (scan.watertight) R.string.repair_problems_closed else R.string.repair_problems_open),
    )
    if (ui.running) {
        RepairProgress(ui.progress, stageLabel(ui.progress)) { vm.repair.cancel() }
    } else {
        PrimaryAction(
            stringResource(if (onlyLarge) R.string.repair_fill_large else R.string.repair_all),
            Icons.Rounded.AutoFixHigh, enabled = !busy,
        ) { vm.repair.repairAll() }
    }
    if (large > 0 && !onlyLarge) {
        SwitchRow(
            stringResource(R.string.repair_also_large), ui.fillLarge, vm.repair::setFillLarge,
            summary = pluralStringResource(R.plurals.repair_also_large_summary, large, large),
        )
    }
    val selectedKind = ui.spots.getOrNull(ui.selected)?.kind
    kinds.forEach { k ->
        val of = ui.spots.count { it.kind == k }
        val place = if (k == selectedKind) ui.spots.subList(0, ui.selected + 1).count { it.kind == k } else 0
        ProblemRow(k, scan.found(k), place, of, enabled = of > 0) { vm.repair.showNext(k) }
    }
    SwitchRow(stringResource(R.string.highlight_problems), ui.highlight, vm.repair::setHighlight)
}

@Composable
private fun ResultBody(vm: ViewerViewModel, ui: RepairUi, r: RepairResult, busy: Boolean, units: Units) {
    val kinds = r.kinds
    val problems = kinds.size
    val repaired = kinds.count { r.applied(it) && r.fixed(it) >= r.found(it) }
    val largeLeft = if (r.applied(RepairKind.LargeHoles)) 0 else r.found(RepairKind.LargeHoles)
    val none = kinds.none { r.applied(it) && r.fixed(it) > 0 }
    val title = when {
        none -> stringResource(R.string.repair_none_applied)
        repaired == problems && r.watertight -> stringResource(R.string.repair_done_watertight)
        largeLeft > 0 -> pluralStringResource(R.plurals.repair_done_large_left, largeLeft, largeLeft, repaired, problems)
        repaired < problems -> stringResource(R.string.repair_done_partly, repaired, problems)
        else -> stringResource(R.string.repair_done_not_watertight)
    }
    val (icon, tint) = if (!none && r.watertight) Icons.Rounded.CheckCircle to RepairOk else Icons.Rounded.Warning to RepairWarning
    val undoLabel = stringResource(R.string.repair_undo_all)
    Headline(icon, tint, title, subtitle = if (none) stringResource(R.string.repair_none_applied_hint) else null) {
        if (ui.running) {
            HeaderButton(Icons.Rounded.Close, stringResource(R.string.cancel)) { vm.repair.cancel() }
        } else {
            HeaderButton(Icons.AutoMirrored.Rounded.Undo, undoLabel, enabled = !busy) { vm.repair.undoAll() }
        }
    }
    if (ui.running && ui.toggling != null) {
        // The row shows the progress; this line says what is going on for everyone.
        Text(
            stringResource(R.string.repair_working), style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite },
        )
    }
    if (r.rebuilt) BeforeAfter(ui.view, vm.repair::setView)
    val selectedKind = ui.spots.getOrNull(ui.selected)?.kind
    kinds.forEach { k ->
        val of = ui.spots.count { it.kind == k }
        val place = if (k == selectedKind) ui.spots.subList(0, ui.selected + 1).count { it.kind == k } else 0
        StepRow(
            k, applied = r.applied(k), count = if (r.applied(k)) r.fixed(k) else r.found(k),
            place = place, of = of,
            working = ui.running && ui.toggling == k, progress = ui.progress,
            enabled = !ui.running && !busy,
            onLocate = { vm.repair.showNext(k) },
            onToggle = { vm.repair.setApplied(k, it) },
        )
    }
    if (!none) {
        Stats(r, units)
        SwitchRow(stringResource(R.string.repair_highlight_changes), ui.highlight, vm.repair::setHighlight)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                stringResource(R.string.repair_keep_hint), style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.weight(1f),
            )
            Spacer(Modifier.width(8.dp))
            PillButton(stringResource(R.string.repair_save), icon = Icons.Rounded.Save) { vm.selectTool(Tool.Save) }
        }
    }
}

// ---------------------------------------------------------------------------------- pieces

/** Icon, headline and an optional line below; announced when it changes. [trailing]: actions. */
@Composable
private fun Headline(icon: ImageVector, tint: Color, title: String, subtitle: String? = null, trailing: (@Composable () -> Unit)? = null) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Row(
            Modifier.weight(1f).semantics(mergeDescendants = true) {
                liveRegion = LiveRegionMode.Polite
                heading()
            },
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Icon(icon, null, tint = tint, modifier = Modifier.size(28.dp))
            Spacer(Modifier.width(10.dp))
            Column {
                Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
                if (subtitle != null) {
                    Text(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
        }
        if (trailing != null) {
            Spacer(Modifier.width(8.dp))
            trailing()
        }
    }
}

/**
 * Before | After. A tap on Before switches to it; holding it shows the model as loaded only
 * while the finger is down, then goes back (a quick look without losing the place).
 */
@Composable
private fun BeforeAfter(view: RepairView, onSelect: (RepairView) -> Unit) {
    val before = stringResource(R.string.repair_before)
    val after = stringResource(R.string.repair_after)
    val desc = stringResource(R.string.repair_view_desc)
    val current by rememberUpdatedState(view)
    val select by rememberUpdatedState(onSelect)
    Box(Modifier.fillMaxWidth()) {
        Segmented(
            listOf(RepairView.Before, RepairView.After), view,
            label = { if (it == RepairView.Before) before else after },
            onSelect = onSelect,
            modifier = Modifier.semantics { contentDescription = desc },
        )
        // Over the Before half only; the tabs keep their own accessibility actions.
        Row(Modifier.matchParentSize()) {
            Box(
                Modifier
                    .weight(1f)
                    .fillMaxHeight()
                    .pointerInput(Unit) {
                        detectTapGestures(onPress = {
                            val was = current
                            // A tap switches; a hold peeks until the finger lifts; a scroll that
                            // starts here does neither.
                            when (withTimeoutOrNull(PEEK_MS) { tryAwaitRelease() }) {
                                true -> select(RepairView.Before)
                                false -> Unit
                                null -> {
                                    select(RepairView.Before)
                                    tryAwaitRelease()
                                    select(was)
                                }
                            }
                        })
                    },
            )
            Spacer(Modifier.weight(1f))
        }
    }
}

private const val PEEK_MS = 250L

/** A round icon action with a full 48 dp touch target. */
@Composable
private fun HeaderButton(icon: ImageVector, label: String, enabled: Boolean = true, onClick: () -> Unit) {
    val fg = MaterialTheme.colorScheme.onSurface
    Box(
        Modifier
            .size(48.dp)
            .clip(CircleShape)
            .clickable(enabled = enabled, role = Role.Button, onClickLabel = label, onClick = onClick)
            .semantics { contentDescription = label },
        contentAlignment = Alignment.Center,
    ) {
        Box(Modifier.size(36.dp).clip(CircleShape).background(fg.copy(alpha = 0.08f)), contentAlignment = Alignment.Center) {
            Icon(icon, null, tint = fg.copy(alpha = if (enabled) 1f else 0.4f), modifier = Modifier.size(20.dp))
        }
    }
}

/** The one obvious action: a full-width button in the theme's primary colour. */
@Composable
private fun PrimaryAction(text: String, icon: ImageVector, enabled: Boolean, onClick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 48.dp)
            .clip(RoundedCornerShape(24.dp))
            .background(if (enabled) scheme.primary else scheme.onSurface.copy(alpha = 0.12f))
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick)
            .padding(horizontal = 16.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.Center,
    ) {
        val fg = if (enabled) scheme.onPrimary else scheme.onSurface.copy(alpha = 0.38f)
        Icon(icon, null, tint = fg, modifier = Modifier.size(20.dp))
        Spacer(Modifier.width(8.dp))
        Text(text, color = fg, style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.Bold)
    }
}

/** Determinate progress with what is happening, and a way out. */
@Composable
private fun RepairProgress(progress: Float, label: String, onCancel: () -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f).semantics(mergeDescendants = true) {}, verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(label, style = MaterialTheme.typography.bodyMedium, modifier = Modifier.weight(1f))
                Text("${(progress * 100).toInt()} %", style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth())
        }
        Spacer(Modifier.width(10.dp))
        PillButton(stringResource(R.string.cancel), icon = Icons.Rounded.Close, onClick = onCancel)
    }
}

/** One kind of problem: what it is, how many, why it matters. Tapping shows the places one by one. */
@Composable
private fun ProblemRow(kind: RepairKind, count: Int, place: Int, of: Int, enabled: Boolean, onClick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val name = stringResource(kindName(kind))
    val why = stringResource(kindWhy(kind))
    val placeText = if (place > 0) stringResource(R.string.repair_place_of, place, of) else null
    val color = if (kind == RepairKind.Holes || kind == RepairKind.NonManifold || kind == RepairKind.LargeHoles) RepairCritical else RepairWarning
    Row(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(12.dp))
            .clickable(enabled = enabled, onClickLabel = stringResource(R.string.repair_show_on_model), role = Role.Button, onClick = onClick)
            .semantics(mergeDescendants = true) {
                contentDescription = listOfNotNull("$name: ${Fmt.count(count.toLong())}.", why, placeText).joinToString(" ")
            }
            .heightIn(min = 48.dp)
            .padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        KindIcon(kind, color)
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(name, style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.Medium)
            Text(why, style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant)
            if (placeText != null) Text(placeText, style = MaterialTheme.typography.labelMedium, color = scheme.primary)
        }
        Spacer(Modifier.width(8.dp))
        Text(Fmt.count(count.toLong()), style = ValueStyle.copy(fontSize = 18.sp), color = color)
    }
}

/** One repair in the result: what it did, and a switch to undo or redo just that repair. */
@Composable
private fun StepRow(
    kind: RepairKind, applied: Boolean, count: Int, place: Int, of: Int, working: Boolean, progress: Float, enabled: Boolean,
    onLocate: () -> Unit, onToggle: (Boolean) -> Unit,
) {
    val scheme = MaterialTheme.colorScheme
    val title = stringResource(if (applied) kindDone(kind) else kindLeft(kind))
    val placeText = if (place > 0) stringResource(R.string.repair_place_of, place, of) else null
    val stateText = stringResource(if (applied) R.string.repair_applied else R.string.repair_undone)
    val toggleDesc = stringResource(R.string.repair_toggle_desc, stringResource(kindDone(kind)))
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Row(
            Modifier
                .weight(1f)
                .clip(RoundedCornerShape(12.dp))
                .clickable(enabled = of > 0, onClickLabel = stringResource(R.string.repair_show_on_model), role = Role.Button, onClick = onLocate)
                .semantics(mergeDescendants = true) {
                    contentDescription = listOfNotNull(
                        "$title: ${Fmt.count(count.toLong())}.", placeText,
                    ).joinToString(" ")
                }
                .heightIn(min = 48.dp)
                .padding(vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            KindIcon(kind, if (applied) RepairOk else RepairWarning)
            Spacer(Modifier.width(10.dp))
            Column(Modifier.weight(1f)) {
                Text(title, style = MaterialTheme.typography.bodyLarge, color = if (applied) scheme.onSurface else scheme.onSurfaceVariant)
                if (placeText != null) Text(placeText, style = MaterialTheme.typography.labelMedium, color = scheme.primary)
            }
            Spacer(Modifier.width(8.dp))
            Text(Fmt.count(count.toLong()), style = ValueStyle.copy(fontSize = 18.sp))
        }
        Spacer(Modifier.width(8.dp))
        Box(Modifier.size(width = 52.dp, height = 48.dp), contentAlignment = Alignment.Center) {
            if (working) {
                CircularProgressIndicator(progress = { progress }, modifier = Modifier.size(24.dp), strokeWidth = 3.dp)
            } else {
                Switch(
                    checked = applied, onCheckedChange = onToggle, enabled = enabled,
                    modifier = Modifier.semantics {
                        contentDescription = toggleDesc
                        stateDescription = stateText
                    },
                )
            }
        }
    }
}

@Composable
private fun KindIcon(kind: RepairKind, color: Color) {
    Box(Modifier.size(32.dp).clip(CircleShape).background(color.copy(alpha = 0.16f)), contentAlignment = Alignment.Center) {
        Icon(kindIcon(kind), null, tint = color, modifier = Modifier.size(18.dp))
    }
}

/** Triangles, volume and watertightness before and after. */
@Composable
private fun Stats(r: RepairResult, units: Units) {
    val yes = stringResource(R.string.repair_yes)
    val no = stringResource(R.string.repair_no)
    ValueRow(
        stringResource(R.string.repair_stat_triangles),
        stringResource(R.string.repair_stat_change, grouped(r.trianglesBefore), grouped(r.trianglesAfter)),
    )
    ValueRow(
        stringResource(R.string.repair_stat_volume),
        stringResource(R.string.repair_stat_change, Fmt.volume(abs(r.volumeBefore), units), Fmt.volume(abs(r.volumeAfter), units)),
    )
    ValueRow(stringResource(R.string.repair_stat_watertight), if (r.watertight) yes else no, highlight = !r.watertight)
}

/** The mesh check numbers of the shown model (as the old Mesh check tab had them). */
@Composable
private fun Details(scan: RepairScan?, check: MeshCheck?) {
    var open by rememberSaveable { mutableStateOf(false) }
    val scheme = MaterialTheme.colorScheme
    val label = stringResource(R.string.repair_details)
    val action = stringResource(if (open) R.string.repair_details_hide else R.string.repair_details_show)
    val state = stringResource(if (open) R.string.repair_expanded else R.string.repair_collapsed)
    Row(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(12.dp))
            .clickable(onClickLabel = action, role = Role.Button) { open = !open }
            .semantics(mergeDescendants = true) { stateDescription = state }
            .heightIn(min = 48.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(label, style = MaterialTheme.typography.labelLarge, color = scheme.primary, modifier = Modifier.weight(1f))
        Icon(if (open) Icons.Rounded.ExpandLess else Icons.Rounded.ExpandMore, null, tint = scheme.primary)
    }
    AnimatedVisibility(open) {
        Column {
            if (check == null && scan == null) {
                Row(Modifier.heightIn(min = 32.dp), verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.size(16.dp), strokeWidth = 2.dp)
                    Spacer(Modifier.width(10.dp))
                    Text(stringResource(R.string.analyzing), style = MaterialTheme.typography.bodyMedium)
                }
                return@Column
            }
            val open0 = check?.openEdges ?: scan?.openEdges ?: 0L
            val nm = check?.nonManifoldEdges ?: scan?.nonManifoldEdges ?: 0L
            val flipped = check?.flippedEdges ?: scan?.flippedEdges ?: 0L
            ValueRow(stringResource(R.string.open_edges), open0.toString(), highlight = open0 > 0)
            ValueRow(stringResource(R.string.non_manifold_edges), nm.toString(), highlight = nm > 0)
            ValueRow(stringResource(R.string.flipped_edges), flipped.toString(), highlight = flipped > 0)
            if (check != null) {
                ValueRow(stringResource(R.string.degenerate_faces), (check.degenerateFaces + check.droppedFaces).toString())
                ValueRow(stringResource(R.string.shells), check.shells.toString())
            } else if (scan != null) {
                ValueRow(stringResource(R.string.shells), scan.shells.toString())
            }
            Text(
                stringResource(R.string.repair_not_repaired), style = MaterialTheme.typography.bodySmall,
                color = scheme.onSurfaceVariant, modifier = Modifier.padding(top = 4.dp),
            )
        }
    }
}

@Composable
private fun RepairError(message: String) {
    Row(
        Modifier.fillMaxWidth().semantics(mergeDescendants = true) { liveRegion = LiveRegionMode.Polite },
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(Icons.Rounded.Error, null, tint = RepairCritical, modifier = Modifier.size(20.dp))
        Spacer(Modifier.width(8.dp))
        Text(
            stringResource(R.string.repair_failed, message.ifBlank { "—" }),
            style = MaterialTheme.typography.bodyMedium, color = RepairCritical,
        )
    }
}

// ---------------------------------------------------------------------------------- text

@Composable
private fun statsLine(triangles: Long, pieces: Int, watertight: Boolean): String = stringResource(
    R.string.repair_stats_line,
    pluralStringResource(R.plurals.repair_triangles, triangles.coerceAtMost(Int.MAX_VALUE.toLong()).toInt(), grouped(triangles)),
    pluralStringResource(R.plurals.repair_pieces, pieces, pieces),
    stringResource(if (watertight) R.string.repair_watertight_lower else R.string.repair_not_watertight_lower),
)

@Composable
private fun stageLabel(progress: Float): String = stringResource(
    when (RepairStage.of(progress)) {
        RepairStage.Reading -> R.string.repair_stage_reading
        RepairStage.Faces -> R.string.repair_stage_faces
        RepairStage.Edges -> R.string.repair_stage_edges
        RepairStage.Orientation -> R.string.repair_stage_orientation
        RepairStage.Holes -> R.string.repair_stage_holes
        RepairStage.Pieces -> R.string.repair_stage_pieces
        RepairStage.Rebuilding -> R.string.repair_stage_rebuilding
    },
)

private fun grouped(n: Long) = "%,d".format(Locale.US, n)

internal fun kindName(k: RepairKind): Int = when (k) {
    RepairKind.Degenerate -> R.string.repair_kind_degenerate
    RepairKind.Duplicates -> R.string.repair_kind_duplicates
    RepairKind.NonManifold -> R.string.repair_kind_nonmanifold
    RepairKind.Normals -> R.string.repair_kind_normals
    RepairKind.Holes -> R.string.repair_kind_holes
    RepairKind.LargeHoles -> R.string.repair_kind_large_holes
    RepairKind.Shells -> R.string.repair_kind_shells
}

private fun kindWhy(k: RepairKind): Int = when (k) {
    RepairKind.Degenerate -> R.string.repair_why_degenerate
    RepairKind.Duplicates -> R.string.repair_why_duplicates
    RepairKind.NonManifold -> R.string.repair_why_nonmanifold
    RepairKind.Normals -> R.string.repair_why_normals
    RepairKind.Holes -> R.string.repair_why_holes
    RepairKind.LargeHoles -> R.string.repair_why_large_holes
    RepairKind.Shells -> R.string.repair_why_shells
}

private fun kindDone(k: RepairKind): Int = when (k) {
    RepairKind.Degenerate -> R.string.repair_done_degenerate
    RepairKind.Duplicates -> R.string.repair_done_duplicates
    RepairKind.NonManifold -> R.string.repair_done_nonmanifold
    RepairKind.Normals -> R.string.repair_done_normals
    RepairKind.Holes -> R.string.repair_done_holes
    RepairKind.LargeHoles -> R.string.repair_done_large_holes
    RepairKind.Shells -> R.string.repair_done_shells
}

private fun kindLeft(k: RepairKind): Int = if (k == RepairKind.LargeHoles) R.string.repair_left_large_holes else kindName(k)

private fun kindIcon(k: RepairKind): ImageVector = when (k) {
    RepairKind.Degenerate -> Icons.Rounded.ChangeHistory
    RepairKind.Duplicates -> Icons.Rounded.FilterNone
    RepairKind.NonManifold -> Icons.Rounded.Hub
    RepairKind.Normals -> Icons.Rounded.Flip
    RepairKind.Holes -> Icons.Rounded.TripOrigin
    RepairKind.LargeHoles -> Icons.Rounded.PanoramaFishEye
    RepairKind.Shells -> Icons.Rounded.Grain
}
