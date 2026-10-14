package io.github.doesthings.meshwise.ui.panels

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.ui.components.SwitchRow
import io.github.doesthings.meshwise.ui.components.ValueRow
import io.github.doesthings.meshwise.viewer.ViewerViewModel

/** Analyze > Repair: what is wrong with the mesh, and the one-tap repair. */
@Composable
internal fun RepairContent(vm: ViewerViewModel) {
    val check by vm.meshCheck.collectAsStateWithLifecycle()
    val scheme = MaterialTheme.colorScheme
    val c = check
    if (c == null) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
            Spacer(Modifier.width(10.dp))
            Text(stringResource(R.string.analyzing))
        }
    } else {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Icon(
                if (c.watertight) Icons.Rounded.CheckCircle else Icons.Rounded.Error, null,
                tint = if (c.watertight) Color(0xFF59CC4D) else scheme.error,
            )
            Spacer(Modifier.width(8.dp))
            Text(stringResource(if (c.watertight) R.string.watertight else R.string.not_watertight), style = MaterialTheme.typography.titleMedium)
        }
        ValueRow(stringResource(R.string.open_edges), c.openEdges.toString(), highlight = c.openEdges > 0)
        ValueRow(stringResource(R.string.non_manifold_edges), c.nonManifoldEdges.toString(), highlight = c.nonManifoldEdges > 0)
        ValueRow(stringResource(R.string.flipped_edges), c.flippedEdges.toString(), highlight = c.flippedEdges > 0)
        ValueRow(stringResource(R.string.degenerate_faces), (c.degenerateFaces + c.droppedFaces).toString())
        ValueRow(stringResource(R.string.shells), c.shells.toString())
        SwitchRow(stringResource(R.string.highlight_problems), vm.showProblems, vm::setShowProblems)
    }
}
