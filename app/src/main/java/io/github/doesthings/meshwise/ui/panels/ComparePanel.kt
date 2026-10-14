package io.github.doesthings.meshwise.ui.panels

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import io.github.doesthings.meshwise.R
import io.github.doesthings.meshwise.viewer.ViewerViewModel

/** Analyze > Compare: pick another version of the model, align it and show what changed. */
@Composable
internal fun CompareContent(vm: ViewerViewModel) {
    Text(stringResource(R.string.compare_help), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
}
