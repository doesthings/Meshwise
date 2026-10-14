package io.github.doesthings.meshwise.ui.panels

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.viewer.ViewerViewModel

/** Print > Check, pinned above the scrolling body: the verdict and issue counts. */
@Composable
internal fun CheckSummary(vm: ViewerViewModel) = Unit

/** Print > Check: the printability report for the chosen printer, nozzle, material and layer height. */
@Composable
internal fun CheckContent(vm: ViewerViewModel) {
    Text(stringResource(R.string.check_help), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
}
