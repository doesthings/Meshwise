package io.github.doesthings.meshwise.ui.panels

import android.content.res.Resources
import androidx.compose.animation.animateContentSize
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.FactCheck
import androidx.compose.material.icons.rounded.ArrowDropDown
import androidx.compose.material.icons.rounded.Check
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.ExpandLess
import androidx.compose.material.icons.rounded.ExpandMore
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Lightbulb
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.data.Printer
import io.github.doesthings.meshwise.data.Printers
import io.github.doesthings.meshwise.data.Units
import io.github.doesthings.meshwise.engine.BedAdhesion
import io.github.doesthings.meshwise.engine.CheckIssue
import io.github.doesthings.meshwise.engine.CheckKind
import io.github.doesthings.meshwise.engine.CheckReport
import io.github.doesthings.meshwise.engine.DensityPreset
import io.github.doesthings.meshwise.engine.ModelInfo
import io.github.doesthings.meshwise.engine.Severity
import io.github.doesthings.meshwise.engine.Supports
import io.github.doesthings.meshwise.ui.components.PillButton
import io.github.doesthings.meshwise.ui.components.RoundIconButton
import io.github.doesthings.meshwise.ui.components.Segmented
import io.github.doesthings.meshwise.util.Fmt
import io.github.doesthings.meshwise.viewer.CheckAction
import io.github.doesthings.meshwise.viewer.CheckInputs
import io.github.doesthings.meshwise.viewer.CheckManager
import io.github.doesthings.meshwise.viewer.ViewerViewModel
import java.util.Locale
import kotlin.math.abs
import kotlin.math.floor

/** Print > Check, pinned above the scrolling body: the verdict and issue counts, or the progress. */
@Composable
internal fun CheckSummary(vm: ViewerViewModel) {
    val st by vm.check.state.collectAsStateWithLifecycle()
    val progress by vm.check.progress.collectAsStateWithLifecycle()
    val r = st.report
    if (r == null && !st.running) return
    val scheme = MaterialTheme.colorScheme
    val tint = if (r == null) scheme.primaryContainer.copy(alpha = 0.35f) else Color(verdictOf(r)?.let { CheckManager.color(it) } ?: CheckManager.OK).copy(alpha = 0.16f)
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(tint)
            .padding(start = 12.dp, end = 8.dp, top = 8.dp, bottom = 8.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            if (r != null) {
                val v = verdictOf(r)
                val title = stringResource(
                    when (v) {
                        Severity.Critical -> R.string.check_verdict_critical
                        Severity.Warning -> R.string.check_verdict_warning
                        else -> R.string.check_verdict_ok
                    },
                )
                val counts = countsText(r)
                Icon(
                    severityIcon(v), null, tint = Color(v?.let { CheckManager.color(it) } ?: CheckManager.OK),
                    modifier = Modifier.size(26.dp).alpha(if (st.current) 1f else 0.5f),
                )
                Spacer(Modifier.width(10.dp))
                Column(
                    Modifier.weight(1f).alpha(if (st.current) 1f else 0.5f).semantics(mergeDescendants = true) {
                        // TalkBack reads the new verdict when a check finishes.
                        liveRegion = LiveRegionMode.Polite
                    },
                ) {
                    Text(title, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold, maxLines = 2)
                    Text(counts, style = MaterialTheme.typography.labelMedium, color = scheme.onSurfaceVariant, maxLines = 2)
                }
            } else {
                Text(
                    stringResource(R.string.check_progress, (progress * 100).toInt()), style = MaterialTheme.typography.bodyLarge,
                    fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f).padding(vertical = 4.dp),
                )
            }
            if (st.running) {
                Spacer(Modifier.width(8.dp))
                RoundIconButton(Icons.Rounded.Close, stringResource(R.string.check_cancel)) { vm.check.cancel() }
            }
        }
        if (st.running) LinearProgressIndicator({ progress }, Modifier.fillMaxWidth().height(4.dp).clip(RoundedCornerShape(2.dp)))
    }
}

/** Print > Check: the printability report for the chosen printer, nozzle, material and layer height. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun CheckContent(vm: ViewerViewModel) {
    val st by vm.check.state.collectAsStateWithLifecycle()
    val s by vm.settings.collectAsStateWithLifecycle()
    val model by vm.model.collectAsStateWithLifecycle()
    val print by vm.print.collectAsStateWithLifecycle()
    val scheme = MaterialTheme.colorScheme
    val res = LocalContext.current.resources
    val info = model ?: return

    val r = st.report
    val material = DensityPreset.entries.getOrElse(s.density) { DensityPreset.PLA }
    val supports = s.supports != Supports.Off.ordinal
    // Before the first run the inputs are chips to look over; with a report they fold into one
    // line above the issues (tap to change them).
    var editInputs by rememberSaveable { mutableStateOf(false) }
    if (r != null) {
        InputsLine(inputsLine(Printers.of(s), s.printer, s.nozzle, material, s.layerHeight, supports, res), editInputs) { editInputs = !editInputs }
    }
    if (r == null || editInputs) InputChips(vm, s.printer, Printers.of(s), s.nozzle, material, s.layerHeight, supports)

    if (r == null) {
        if (!st.running) {
            Button(onClick = { vm.check.run() }, modifier = Modifier.fillMaxWidth().heightIn(min = 52.dp)) {
                Icon(Icons.AutoMirrored.Rounded.FactCheck, null, modifier = Modifier.size(20.dp))
                Spacer(Modifier.width(8.dp))
                Text(stringResource(R.string.check_run), style = MaterialTheme.typography.titleSmall)
            }
            st.failed?.let { Failed(it) }
        }
        Text(stringResource(R.string.check_help), style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant)
        return
    }

    if (!st.current && !st.running) {
        Row(
            Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(scheme.tertiaryContainer.copy(alpha = 0.5f)).padding(10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Icon(Icons.Rounded.Info, null, tint = scheme.tertiary, modifier = Modifier.size(18.dp))
            Spacer(Modifier.width(8.dp))
            Text(stringResource(R.string.check_stale), style = MaterialTheme.typography.bodyMedium, modifier = Modifier.weight(1f))
            Spacer(Modifier.width(8.dp))
            PillButton(stringResource(R.string.check_again), selected = true) { vm.check.run() }
        }
    }
    st.failed?.let { Failed(it) }
    val inputs = st.inputs
    if (inputs?.substituted == true) {
        Text(
            stringResource(R.string.check_material_substituted, DensityPreset.entries.getOrElse(s.density) { DensityPreset.PLA }.label),
            style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant,
        )
    }

    if (r.issues.isEmpty()) AllClear(inputs, res)
    val markers = CheckManager.markers(r)
    r.issues.forEachIndexed { i, issue ->
        val text = describe(issue, r, inputs, s.units, info, res)
        val actions = vm.check.actions(issue, inputs).map { a -> actionLabel(a, res) to { vm.check.apply(a) } }
        IssueCard(
            issue, text, marker = if (st.onModel && i in markers) i + 1 else null, selected = i == st.selected, enabled = st.onModel,
            actions = actions, actionsEnabled = !print.busy && !st.running,
        ) { vm.check.select(i) }
    }
    if (r.dropped > 0) {
        Text(pluralStringResource(R.plurals.check_dropped, r.dropped, r.dropped), style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant)
    }
    Passed(r)
    Text(
        stringResource(R.string.check_note, r.layers, len(r.cell.coerceAtLeast(0.01f), s.units)),
        style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant,
    )
}

@Composable
private fun Failed(message: String) {
    val scheme = MaterialTheme.colorScheme
    Row(verticalAlignment = Alignment.CenterVertically) {
        Icon(Icons.Rounded.Error, null, tint = scheme.error, modifier = Modifier.size(18.dp))
        Spacer(Modifier.width(8.dp))
        Text(stringResource(R.string.check_failed, message), style = MaterialTheme.typography.bodyMedium, color = scheme.error)
    }
}

private enum class Editing { Nozzle, Layers }

/** The inputs as chips: each opens its editor (a menu, or a row of choices below the chips). */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun InputChips(vm: ViewerViewModel, printerSetting: String, printer: Printer?, nozzle: Float, material: DensityPreset, layer: Float, supports: Boolean) {
    var editing by rememberSaveable { mutableStateOf<Editing?>(null) }
    var printerMenu by remember { mutableStateOf(false) }
    var materialMenu by remember { mutableStateOf(false) }
    FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Box {
            InputChip(printerLabel(printer, printerSetting), stringResource(R.string.check_change_printer), printerMenu) { printerMenu = true }
            DropdownMenu(expanded = printerMenu, onDismissRequest = { printerMenu = false }) {
                DropdownMenuItem(text = { Text(stringResource(R.string.printer_none)) }, onClick = { vm.check.setPrinter(""); printerMenu = false })
                Printers.presets.forEach { p ->
                    DropdownMenuItem(
                        text = { Text("${p.name}  ·  ${p.x.toInt()}×${p.y.toInt()}×${p.z.toInt()}") },
                        onClick = { vm.check.setPrinter(p.name); printerMenu = false },
                    )
                }
                DropdownMenuItem(text = { Text(stringResource(R.string.printer_custom)) }, onClick = { vm.check.setPrinter(Printers.CUSTOM); printerMenu = false })
            }
        }
        InputChip(stringResource(R.string.check_nozzle_chip, mm(nozzle, 1)), stringResource(R.string.check_change_nozzle), editing == Editing.Nozzle) {
            editing = if (editing == Editing.Nozzle) null else Editing.Nozzle
        }
        Box {
            InputChip(material.label, stringResource(R.string.check_change_material), materialMenu) { materialMenu = true }
            DropdownMenu(expanded = materialMenu, onDismissRequest = { materialMenu = false }) {
                DensityPreset.entries.filter { it.fdm }.forEach { d ->
                    DropdownMenuItem(text = { Text(d.label) }, onClick = { vm.check.setMaterial(d); materialMenu = false })
                }
            }
        }
        InputChip(stringResource(R.string.check_layers_chip, mm(layer, 2)), stringResource(R.string.check_change_layers), editing == Editing.Layers) {
            editing = if (editing == Editing.Layers) null else Editing.Layers
        }
        val on = stringResource(R.string.check_on)
        val off = stringResource(R.string.check_off)
        InputChip(
            stringResource(if (supports) R.string.check_supports_on else R.string.check_supports_off), stringResource(R.string.check_change_supports),
            supports, dropdown = false, state = if (supports) on else off,
        ) { vm.check.setSupports(!supports) }
    }
    when (editing) {
        Editing.Nozzle -> Segmented(
            Printers.nozzles, Printers.nozzles.minBy { abs(it - nozzle) }, label = { mm(it, 1) }, onSelect = { vm.check.setNozzle(it) },
        )
        Editing.Layers -> Segmented(
            LayerHeights, LayerHeights.minBy { abs(it - layer) }, label = { "%.2f".format(Locale.US, it) }, onSelect = { vm.check.setLayerHeight(it) },
        )
        null -> Unit
    }
    if (printerSetting == Printers.CUSTOM) {
        Text(stringResource(R.string.check_custom_note), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** The inputs folded into one line, with the way to change them. */
@Composable
private fun InputsLine(text: String, open: Boolean, onToggle: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val label = stringResource(R.string.check_change_inputs)
    val state = stringResource(if (open) R.string.check_expanded else R.string.check_collapsed)
    Row(
        Modifier.fillMaxWidth().heightIn(min = 40.dp).clip(RoundedCornerShape(12.dp))
            .clickable(role = Role.Button, onClickLabel = label, onClick = onToggle)
            .semantics { stateDescription = state }
            .padding(start = 4.dp, end = 2.dp, top = 4.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(Icons.Rounded.Tune, null, tint = scheme.primary, modifier = Modifier.size(18.dp))
        Spacer(Modifier.width(8.dp))
        Text(text, style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f))
        Icon(if (open) Icons.Rounded.ExpandLess else Icons.Rounded.ExpandMore, null, tint = scheme.primary, modifier = Modifier.size(22.dp))
    }
}

@Composable
private fun InputChip(text: String, clickLabel: String, active: Boolean, dropdown: Boolean = true, state: String? = null, onClick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    Row(
        Modifier.heightIn(min = 40.dp).widthIn(max = 220.dp).clip(RoundedCornerShape(20.dp))
            .background(if (active) scheme.primaryContainer else scheme.onSurface.copy(alpha = 0.08f))
            .clickable(role = if (state != null) Role.Switch else Role.Button, onClickLabel = clickLabel, onClick = onClick)
            .then(if (state != null) Modifier.semantics { stateDescription = state } else Modifier)
            .padding(start = 14.dp, end = if (dropdown) 8.dp else 14.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        val fg = if (active) scheme.onPrimaryContainer else scheme.onSurface
        Text(text, color = fg, style = MaterialTheme.typography.labelLarge, maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f, fill = false))
        if (dropdown) Icon(Icons.Rounded.ArrowDropDown, null, tint = fg, modifier = Modifier.size(18.dp))
    }
}

@Composable
private fun printerLabel(p: Printer?, setting: String): String = when {
    p == null -> stringResource(R.string.check_no_printer)
    setting == Printers.CUSTOM -> stringResource(R.string.check_printer_custom, "${p.x.toInt()}×${p.y.toInt()}×${p.z.toInt()}")
    else -> p.name
}

@OptIn(ExperimentalLayoutApi::class, ExperimentalFoundationApi::class)
@Composable
private fun IssueCard(
    issue: CheckIssue,
    text: IssueText,
    marker: Int?,
    selected: Boolean,
    enabled: Boolean,
    actions: List<Pair<String, () -> Unit>>,
    actionsEnabled: Boolean,
    onSelect: () -> Unit,
) {
    val scheme = MaterialTheme.colorScheme
    val color = Color(CheckManager.color(issue.severity))
    val word = stringResource(severityWord(issue.severity))
    val sentence = stringResource(R.string.check_issue_cd, word, text.title, listOfNotNull(text.value, if (selected) text.where else null).joinToString(". "))
    val showLabel = stringResource(R.string.check_show_on_model)
    val shownState = stringResource(R.string.check_selected)
    val bring = remember { BringIntoViewRequester() }
    // A marker tapped on the model selects its card: scroll it into view.
    val top = with(LocalDensity.current) { 140.dp.toPx() }
    LaunchedEffect(selected) { if (selected) bring.bringIntoView(Rect(0f, 0f, 1f, top)) }
    Column(
        Modifier.fillMaxWidth().bringIntoViewRequester(bring).clip(RoundedCornerShape(14.dp))
            .background(if (selected) color.copy(alpha = 0.16f) else scheme.onSurface.copy(alpha = 0.05f)).animateContentSize(),
    ) {
        Row(
            Modifier.fillMaxWidth().height(IntrinsicSize.Min).clickable(enabled = enabled, role = Role.Button, onClickLabel = showLabel, onClick = onSelect)
                .clearAndSetSemantics {
                    contentDescription = sentence
                    role = Role.Button
                    this.selected = selected
                    if (selected) stateDescription = shownState
                    if (enabled) onClick(showLabel) { onSelect(); true }
                },
        ) {
            Box(Modifier.width(5.dp).fillMaxHeight().background(color))
            Column(Modifier.weight(1f).padding(start = 10.dp, end = 10.dp, top = 8.dp, bottom = 8.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Icon(severityIcon(issue.severity), null, tint = color, modifier = Modifier.size(16.dp))
                    Spacer(Modifier.width(6.dp))
                    Text(word, style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.Bold, color = scheme.onSurfaceVariant, modifier = Modifier.weight(1f))
                    if (marker != null) {
                        Box(Modifier.size(22.dp).clip(CircleShape).background(color), contentAlignment = Alignment.Center) {
                            Text("$marker", style = MaterialTheme.typography.labelSmall, fontWeight = FontWeight.Bold, color = Color.White)
                        }
                    }
                }
                Text(text.title, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
                Text(text.value, style = MaterialTheme.typography.bodyMedium)
                if (selected) {
                    text.where?.let { Text(it, style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant) }
                    text.why?.let { Text(stringResource(R.string.check_why, it), style = MaterialTheme.typography.bodySmall, color = scheme.onSurfaceVariant) }
                    text.fix?.let { Text(stringResource(R.string.check_fix, it), style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium) }
                }
            }
        }
        if (actions.isNotEmpty()) {
            FlowRow(
                Modifier.padding(start = 15.dp, end = 10.dp, bottom = 10.dp),
                horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                actions.forEachIndexed { k, (label, run) -> PillButton(label, selected = k == 0, enabled = actionsEnabled, onClick = run) }
            }
        }
    }
}

@Composable
private fun AllClear(inputs: CheckInputs?, res: Resources) {
    val green = Color(CheckManager.OK)
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(green.copy(alpha = 0.12f)).padding(14.dp)
            .semantics(mergeDescendants = true) {},
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Icon(Icons.Rounded.CheckCircle, null, tint = green, modifier = Modifier.size(44.dp))
        Text(stringResource(R.string.check_all_clear), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
        if (inputs != null) {
            Text(
                stringResource(R.string.check_for, inputsSentence(inputs, res)), style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center,
            )
        }
    }
}

/** The checks that found nothing, in a compact row of ticks. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Passed(r: CheckReport) {
    val passed = passedChecks(r)
    if (passed.isEmpty()) return
    val green = Color(CheckManager.OK)
    val scheme = MaterialTheme.colorScheme
    Text(stringResource(R.string.check_passed), style = MaterialTheme.typography.labelLarge, color = scheme.onSurfaceVariant)
    FlowRow(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        passed.forEach { id ->
            Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.semantics(mergeDescendants = true) {}) {
                Icon(Icons.Rounded.Check, null, tint = green, modifier = Modifier.size(16.dp))
                Spacer(Modifier.width(3.dp))
                Text(stringResource(id), style = MaterialTheme.typography.labelMedium)
            }
        }
    }
}

// ---------------------------------------------------------------------- texts (no Compose, for tests)

/** What a card says about an issue. */
internal data class IssueText(val title: String, val value: String, val where: String?, val why: String?, val fix: String?)

/** The worst severity in the report; null when it has no issues at all. */
internal fun verdictOf(r: CheckReport): Severity? = r.issues.minByOrNull { it.severity.ordinal }?.severity?.takeIf { it != Severity.Tip }

@Composable
private fun countsText(r: CheckReport): String {
    val parts = listOf(
        R.plurals.check_count_critical to r.count(Severity.Critical),
        R.plurals.check_count_warning to r.count(Severity.Warning),
        R.plurals.check_count_tip to r.count(Severity.Tip),
    ).filter { it.second > 0 }.map { (id, n) -> pluralStringResource(id, n, n) }
    return if (parts.isEmpty()) stringResource(R.string.check_count_none) else parts.joinToString(" · ")
}

private fun severityIcon(s: Severity?): ImageVector = when (s) {
    Severity.Critical -> Icons.Rounded.Error
    Severity.Warning -> Icons.Rounded.Warning
    Severity.Tip -> Icons.Rounded.Lightbulb
    null -> Icons.Rounded.CheckCircle
}

internal fun severityWord(s: Severity): Int = when (s) {
    Severity.Critical -> R.string.check_severity_critical
    Severity.Warning -> R.string.check_severity_warning
    Severity.Tip -> R.string.check_severity_tip
}

internal fun passedChecks(r: CheckReport): List<Int> = buildList {
    fun pass(id: Int, vararg kinds: CheckKind) {
        if (kinds.all { r.ran(it) } && !r.has(*kinds)) add(id)
    }
    pass(R.string.check_pass_build, CheckKind.BuildVolume)
    pass(R.string.check_pass_layers, CheckKind.LayerSettings)
    pass(R.string.check_pass_walls, CheckKind.ThinWall, CheckKind.SmallDetail, CheckKind.ThinPlate)
    pass(R.string.check_pass_holes, CheckKind.SmallHole)
    pass(R.string.check_pass_islands, CheckKind.Island)
    pass(R.string.check_pass_overhangs, CheckKind.Overhang, CheckKind.Bridge)
    pass(R.string.check_pass_stability, CheckKind.Stability)
    pass(R.string.check_pass_warping, CheckKind.Warping)
    pass(R.string.check_pass_mesh, CheckKind.Mesh)
}

/** "Bambu Lab A1, 0.4 mm nozzle, PLA, 0.20 mm layers". */
internal fun inputsSentence(inputs: CheckInputs, res: Resources): String = listOfNotNull(
    inputs.printer?.let { if (it.name == Printers.CUSTOM) res.getString(R.string.check_printer_custom, "${it.x.toInt()}×${it.y.toInt()}×${it.z.toInt()}") else it.name },
    res.getString(R.string.check_nozzle_chip, mm(inputs.nozzle, 1)),
    inputs.material.label,
    res.getString(R.string.check_layers_chip, mm(inputs.layerHeight, 2)),
).joinToString(", ")

/** "Bambu Lab A1 · 0.4 mm nozzle · PLA · 0.20 mm layers · Supports off", for the folded inputs line. */
internal fun inputsLine(p: Printer?, setting: String, nozzle: Float, material: DensityPreset, layer: Float, supports: Boolean, res: Resources): String =
    listOf(
        when {
            p == null -> res.getString(R.string.check_no_printer)
            setting == Printers.CUSTOM -> res.getString(R.string.check_printer_custom, "${p.x.toInt()}×${p.y.toInt()}×${p.z.toInt()}")
            else -> p.name
        },
        res.getString(R.string.check_nozzle_chip, mm(nozzle, 1)),
        material.label,
        res.getString(R.string.check_layers_chip, mm(layer, 2)),
        res.getString(if (supports) R.string.check_supports_on else R.string.check_supports_off),
    ).joinToString(" · ")

internal fun actionLabel(a: CheckAction, res: Resources): String = when (a) {
    CheckAction.ScaleToFit -> res.getString(R.string.check_action_scale)
    CheckAction.Turn90 -> res.getString(R.string.check_action_turn)
    CheckAction.SupportsOn -> res.getString(R.string.check_action_supports)
    CheckAction.BetterOrientation -> res.getString(R.string.check_action_orient)
    CheckAction.RepairMesh -> res.getString(R.string.check_action_repair)
    CheckAction.ChoosePrinter -> res.getString(R.string.check_action_printer)
    is CheckAction.Nozzle -> res.getString(R.string.check_action_nozzle, mm(a.mm, 1))
    is CheckAction.Layers -> res.getString(R.string.check_action_layers, mm(a.mm, 2))
}

/** Nozzle sizes and layer heights are always given in mm, as printers and slicers do. */
private fun mm(v: Float, digits: Int) = "%.${digits}f mm".format(Locale.US, v)

/** A small length (wall, hole) in the user's units. */
private fun len(mm: Float, u: Units) = Fmt.length(mm.toDouble(), u, if (u == Units.MM) 2 else 3)

/** A bigger length (height, span) in the user's units. */
private fun big(mm: Float, u: Units) = Fmt.length(mm.toDouble(), u, if (u == Units.MM) 1 else 2)

private fun area(mm2: Float, u: Units) = if (u == Units.IN || mm2 >= 100f) Fmt.area(mm2.toDouble(), u) else "%.1f mm²".format(Locale.US, mm2)

private fun degrees(d: Float) = "%.0f°".format(Locale.US, d)

/** The title, value, place, reason and fix of an issue, in plain words. */
internal fun describe(issue: CheckIssue, r: CheckReport, inputs: CheckInputs?, u: Units, model: ModelInfo?, res: Resources): IssueText {
    val nozzle = inputs?.nozzle ?: 0.4f
    val w = inputs?.lineWidth ?: 0.42f
    val h = inputs?.layerHeight ?: 0.2f
    val material = inputs?.material?.label ?: DensityPreset.PLA.label
    val supports = inputs?.supports == true
    val group = issue.count > 1
    val s = issue.severity
    fun str(id: Int, vararg args: Any) = res.getString(id, *args)
    fun plural(id: Int, n: Int) = res.getQuantityString(id, n, n)

    // Where it is: the height above the bed (and the part when there are several).
    val partName = model?.parts?.takeIf { it.size > 1 }?.getOrNull(issue.part)?.name?.takeIf { it.isNotBlank() }
    // Issues about the whole model have no height of their own; a floating part's is in its value.
    val whole = issue.kind == CheckKind.BuildVolume || issue.kind == CheckKind.Stability || issue.kind == CheckKind.Warping ||
        issue.kind == CheckKind.Island
    val where = when {
        group -> plural(R.plurals.check_where_places, issue.count)
        issue.located && !whole -> {
            val z = big((issue.position.z - r.bedZ).coerceAtLeast(0f), u)
            if (partName != null) str(R.string.check_where_height_part, z, partName) else str(R.string.check_where_height, z)
        }
        partName != null -> str(R.string.check_where_part, partName)
        else -> null
    }

    return when (issue.kind) {
        CheckKind.BuildVolume -> when (issue.variant) {
            0 -> IssueText(
                str(R.string.check_bv_big_title), str(R.string.check_bv_big_value, floor(issue.value * 100f).toInt().coerceIn(1, 99).toString()),
                where, str(R.string.check_bv_big_why), str(R.string.check_bv_big_fix),
            )
            1 -> IssueText(str(R.string.check_bv_turn_title), str(R.string.check_bv_turn_value, big(issue.value, u)), where,
                str(R.string.check_bv_turn_why), str(R.string.check_bv_turn_fix))
            else -> IssueText(
                str(R.string.check_bv_tight_title), str(R.string.check_bv_tight_value, big(issue.value, u), big(issue.limit, u)), where,
                str(R.string.check_bv_tight_why), str(if (issue.variant == 3) R.string.check_bv_tight_turn_fix else R.string.check_bv_tight_fix),
            )
        }
        CheckKind.LayerSettings -> IssueText(
            str(when (issue.variant) { 0 -> R.string.check_ls_thick_title; 1 -> R.string.check_ls_high_title; else -> R.string.check_ls_thin_title }),
            str(R.string.check_ls_value, mm(issue.value, 2), mm(nozzle, 1)), null,
            str(when (issue.variant) { 0 -> R.string.check_ls_thick_why; 1 -> R.string.check_ls_high_why; else -> R.string.check_ls_thin_why }),
            str(R.string.check_ls_fix, mm(0.25f * nozzle, 2), mm(0.75f * nozzle, 2)),
        )
        CheckKind.ThinWall -> IssueText(
            str(if (s == Severity.Critical) R.string.check_tw_critical_title else R.string.check_tw_title),
            str(R.string.check_tw_value, len(issue.value, u), len(w, u), mm(nozzle, 1)), where,
            str(if (s == Severity.Critical) R.string.check_tw_critical_why else R.string.check_tw_why),
            str(R.string.check_tw_fix, len(2 * w, u)),
        )
        CheckKind.SmallDetail -> if (issue.variant == 0) {
            IssueText(
                str(if (s == Severity.Critical) R.string.check_sd_critical_title else R.string.check_sd_title),
                str(R.string.check_sd_value, len(issue.value, u), len(w, u)), where, str(R.string.check_sd_why), str(R.string.check_sd_fix, len(w, u)),
            )
        } else {
            IssueText(
                if (group) plural(R.plurals.check_sd_pin_group, issue.count) else str(R.string.check_sd_pin_title),
                if (group && abs(issue.extra - issue.value) > 0.005f) str(R.string.check_sd_pin_range, len(issue.value, u), len(issue.extra, u))
                else str(R.string.check_sd_pin_value, len(issue.value, u)),
                where, str(R.string.check_sd_pin_why), str(R.string.check_sd_pin_fix),
            )
        }
        CheckKind.SmallHole -> IssueText(
            when {
                group -> plural(R.plurals.check_sh_group, issue.count)
                s == Severity.Critical -> str(R.string.check_sh_critical_title)
                s == Severity.Warning -> str(R.string.check_sh_warning_title)
                else -> str(R.string.check_sh_tip_title)
            },
            if (group && abs(issue.extra - issue.value) > 0.005f) str(R.string.check_sh_range, len(issue.value, u), len(issue.extra, u))
            else str(R.string.check_sh_value, len(issue.value, u)),
            where,
            str(when (s) { Severity.Critical -> R.string.check_sh_critical_why; Severity.Warning -> R.string.check_sh_warning_why; else -> R.string.check_sh_tip_why }),
            if (s == Severity.Tip) str(R.string.check_sh_tip_fix) else str(R.string.check_sh_fix, len(2 * w, u)),
        )
        CheckKind.ThinPlate -> if (issue.variant == 0) {
            IssueText(str(R.string.check_tp_vanish_title), str(R.string.check_tp_vanish_value, len(issue.value, u), mm(h, 2)), where,
                str(R.string.check_tp_vanish_why), str(R.string.check_tp_vanish_fix, len(2 * h, u)))
        } else {
            IssueText(str(R.string.check_tp_one_title), str(R.string.check_tp_one_value, len(issue.value, u)), where,
                str(R.string.check_tp_one_why), str(R.string.check_tp_one_fix, len(2 * issue.value, u)))
        }
        CheckKind.Island -> if (s == Severity.Critical) {
            IssueText(str(R.string.check_island_title), str(R.string.check_island_value, area(issue.value, u), big(issue.extra, u)), where,
                str(R.string.check_island_why), str(R.string.check_island_fix))
        } else {
            IssueText(
                if (group) plural(R.plurals.check_island_group, issue.count) else str(R.string.check_island_supported_title),
                str(R.string.check_island_value, area(issue.value, u), big(issue.extra, u)), where,
                str(R.string.check_island_supported_why), str(R.string.check_island_supported_fix),
            )
        }
        CheckKind.Overhang -> IssueText(
            when {
                group -> plural(R.plurals.check_oh_group, issue.count)
                supports && s == Severity.Tip -> str(R.string.check_oh_supported_title)
                else -> str(R.string.check_oh_title)
            },
            str(R.string.check_oh_value, area(issue.value, u), degrees(issue.limit)), where,
            if (supports) str(R.string.check_oh_supported_why) else str(R.string.check_oh_why, material, degrees(issue.limit)),
            str(if (supports) R.string.check_oh_supported_fix else R.string.check_oh_fix),
        )
        CheckKind.Bridge -> IssueText(
            if (group) plural(R.plurals.check_br_group, issue.count) else str(R.string.check_br_title),
            str(R.string.check_br_value, big(issue.value, u)), where, str(R.string.check_br_why, material, big(issue.limit, u)),
            str(if (supports) R.string.check_br_supported_fix else R.string.check_br_fix),
        )
        CheckKind.Stability -> {
            val lowGrip = inputs?.traits?.adhesion == BedAdhesion.Low
            fun grip(why: String) = if (lowGrip) why + " " + str(R.string.check_st_low_adhesion, material) else why
            when (issue.variant) {
                0 -> IssueText(str(R.string.check_st_fall_title), str(R.string.check_st_fall_value, big(issue.value, u)), where,
                    str(R.string.check_st_fall_why), str(R.string.check_st_fall_fix))
                1 -> IssueText(str(R.string.check_st_tall_title), str(R.string.check_st_tall_value, big(issue.value, u), big(issue.limit, u)), where,
                    grip(str(R.string.check_st_tall_why)), str(R.string.check_st_tall_fix))
                2 -> IssueText(str(R.string.check_st_contact_title), str(R.string.check_st_contact_value, area(issue.value, u)), where,
                    grip(str(R.string.check_st_contact_why)), str(R.string.check_st_contact_fix))
                else -> IssueText(str(R.string.check_st_brim_title), str(R.string.check_st_tall_value, big(issue.value, u), big(issue.limit, u)), where,
                    grip(str(R.string.check_st_brim_why)), str(R.string.check_st_brim_fix))
            }
        }
        CheckKind.Warping -> IssueText(
            str(R.string.check_wp_title), str(R.string.check_wp_value, big(issue.value, u)), where,
            str(R.string.check_wp_why, material, big(issue.limit, u)),
            str(if (inputs?.traits?.enclosure == true) R.string.check_wp_enclosure_fix else R.string.check_wp_fix),
        )
        CheckKind.Mesh -> {
            val n = issue.value.toInt().coerceAtLeast(1)
            IssueText(
                str(if (issue.variant == 0) R.string.check_mesh_open_title else R.string.check_mesh_nm_title),
                plural(if (issue.variant == 0) R.plurals.check_mesh_open_value else R.plurals.check_mesh_nm_value, n), null,
                str(R.string.check_mesh_why), str(R.string.check_mesh_fix),
            )
        }
        CheckKind.NoPrinter -> IssueText(str(R.string.check_np_title), str(R.string.check_np_value), null, null, str(R.string.check_np_fix))
    }
}
