package io.github.doesthings.meshwise.viewer

import kotlinx.coroutines.Job

/**
 * A viewer feature with its own per-model state and background work: mesh repair
 * ([RepairManager]), version comparison ([CompareManager]) and the printability check
 * ([CheckManager]). [ViewerViewModel] calls these hooks, so each feature stays in its own file.
 *
 * The overlay model, the triangle highlight and hiding the shown model belong to one feature at
 * a time: claim them with [ViewerViewModel.claimView] while the feature's tab is open and check
 * [ViewerViewModel.ownsView] before changing them later.
 */
internal interface ModelFeature {
    /** A new file is shown. Drop everything about the previous one. */
    fun onModelInstalled() {}

    /** The model was closed. */
    fun onModelClosed() {}

    /** The shown geometry was replaced (turned, scaled, mirrored or repaired). Results computed for it are stale. */
    fun onModelChanged() {}

    /** The open tool or one of its tabs changed. Claim or release the view here. */
    fun onViewChanged() {}

    /** Back was pressed in the viewer. Return true to consume it (for example to leave a sub-view). */
    fun onBack(): Boolean = false

    /** A tap on the model that the open tool did not use. Return true to consume it. */
    fun onTap(x: Float, y: Float): Boolean = false

    /** Jobs that call into the engine. The view model cancels and joins them before releasing it. */
    fun jobs(): List<Job> = emptyList()
}
