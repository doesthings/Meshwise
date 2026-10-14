package io.github.doesthings.meshwise.viewer

import io.github.doesthings.meshwise.engine.RenderOptions

/** Compares the shown model with another version of it (Analyze > Compare). */
internal class CompareManager(private val vm: ViewerViewModel) : ModelFeature {
    /** Shading for the Compare tab: the deviation heat map once a comparison is shown. */
    fun shading(o: RenderOptions): RenderOptions = o
}
