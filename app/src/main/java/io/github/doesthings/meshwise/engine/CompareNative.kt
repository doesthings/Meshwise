package io.github.doesthings.meshwise.engine

import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.ln
import kotlin.math.max

/**
 * JNI surface for model version comparison (native/jni/jni_compare.cpp). "This" model is the
 * engine's shown one, "the other" the version handed over with [nativeSetOther]. Every call is
 * safe with a released engine (handle 0) and returns null/false then, or when the shown model
 * changed since the last [nativeRun].
 */
object CompareNative {
    init {
        NativeLib.ensureLoaded()
    }

    /** Hands the other version to the engine (the model handle is consumed; 0 forgets it). */
    @JvmStatic external fun nativeSetOther(h: Long, m: Long)

    /** Forgets the other version and the last result. */
    @JvmStatic external fun nativeClear(h: Long)
    @JvmStatic external fun nativeHasOther(h: Long): Boolean

    /**
     * Compares the shown model with the other version ([mode] 0 lines them up, 1 keeps the
     * file positions; [placement]: where the other file's coordinates go, i.e. the print
     * transform). Progress runs through [LINING_UP] and [MEASURING]. Layout: [CompareSummary.parse].
     */
    @JvmStatic external fun nativeRun(h: Long, mode: Int, tol: Float, scaleB: Float, placement: FloatArray?, progress: NativeProgress?): DoubleArray?

    /** Change regions for a tolerance, regrouped from the last result. Layout: [ChangeRegion.parse]. */
    @JvmStatic external fun nativeRegions(h: Long, tol: Float): FloatArray?

    /** Holes of both versions and their pairing. Layout: [HolePair.parse]. */
    @JvmStatic external fun nativeHoles(h: Long): FloatArray?

    /** Area fractions of |difference|. Layout: [DeviationHistogram.parse]. */
    @JvmStatic external fun nativeHistogram(h: Long): FloatArray?

    /** Puts this model's signed differences into the engine's per-vertex values. */
    @JvmStatic external fun nativeShowScalars(h: Long): Boolean

    /**
     * Draws the other version lined up with this one: [style] 0 see-through, 1 solid. With
     * [withScalars] the Deviation shading colours it by its differences, read from this model's
     * side like the heat map.
     */
    @JvmStatic external fun nativeShowOverlay(h: Long, style: Int, argb: Int, withScalars: Boolean): Boolean

    /**
     * Tints the triangles of change region [index] of [nativeRegions] for [tol]: on this model, or
     * on the other version when the region was found there (it must be shown as the overlay).
     * Linear in the triangle count: call it off the main thread.
     */
    @JvmStatic external fun nativeHighlightRegion(h: Long, tol: Float, index: Int, argb: Int): Boolean

    /** For tests: [overlay shown, shown model hidden, highlight shown]; null with a released engine. */
    @JvmStatic external fun nativeViewState(h: Long): BooleanArray?

    /** Progress below this is preparing the models, from here lining them up... */
    const val LINING_UP = 0.2f

    /** ...and from here measuring. */
    const val MEASURING = 0.56f

    const val OVERLAY_GHOST = 0
    const val OVERLAY_SOLID = 1
}

/** What a comparison found. Distances in mm; "added" = material this model has and the other lacks. */
data class CompareSummary(
    val filePositions: Boolean,
    val mirrored: Boolean,
    val unitHint: Float,
    val alignRms: Float,
    val alignWithin: Float,
    val maxAdded: Float,
    val maxMissing: Float,
    val meanAbs: Float,
    val rms: Float,
    val p95: Float,
    val p99: Float,
    val hausdorff: Float,
    val boundsThis: Bounds,
    val boundsOther: Bounds,
    val volumeThis: Double,
    val volumeOther: Double,
    val areaThis: Double,
    val areaOther: Double,
    val trianglesThis: Long,
    val trianglesOther: Long,
    val shellsThis: Int,
    val shellsOther: Int,
    val closedThis: Boolean,
    val closedOther: Boolean,
    /** Places the other version on this one (row-major 3x4). */
    val affine: Affine,
    val scaleOther: Float,
    val millis: Double,
) {
    /** The colour range of the heat map for a tolerance: max(3 x tol, p99 of |d|). */
    fun range(tol: Float): Float = max(3f * tol, p99)

    companion object {
        fun parse(v: DoubleArray): CompareSummary? {
            if (v.size < 51) return null
            fun f(i: Int) = v[i].toFloat()
            fun bounds(o: Int) = Bounds(Vec3(f(o), f(o + 1), f(o + 2)), Vec3(f(o + 3), f(o + 4), f(o + 5)))
            return CompareSummary(
                filePositions = v[0] > 0.5, mirrored = v[1] > 0.5, unitHint = f(2), alignRms = f(3), alignWithin = f(4),
                maxAdded = f(5), maxMissing = f(6), meanAbs = f(7), rms = f(8), p95 = f(9), p99 = f(10), hausdorff = f(11),
                boundsThis = bounds(13), boundsOther = bounds(19),
                volumeThis = v[25], volumeOther = v[26], areaThis = v[27], areaOther = v[28],
                trianglesThis = v[29].toLong(), trianglesOther = v[30].toLong(), shellsThis = v[31].toInt(), shellsOther = v[32].toInt(),
                closedThis = v[33] > 0.5, closedOther = v[34] > 0.5,
                affine = Affine(FloatArray(12) { f(35 + it) }), scaleOther = f(47), millis = v[50],
            )
        }
    }
}

/** A connected patch where the versions differ by more than the tolerance (this model's frame). */
data class ChangeRegion(
    /** +1 material added in this model, -1 missing here. */
    val sign: Int,
    /** Found on the other version's surface: a feature this model doesn't have at all. */
    val onOther: Boolean,
    val maxAbs: Float,
    /** mm², the footprint of the change. */
    val area: Double,
    /** mm³, approximate. */
    val volume: Double,
    val centroid: Vec3,
    val normal: Vec3,
    val bounds: Bounds,
) {
    val added: Boolean get() = sign > 0

    companion object {
        private const val STRIDE = 17

        /** Returns (regions, total before the cap). */
        fun parse(v: FloatArray?): Pair<List<ChangeRegion>, Int> {
            if (v == null || v.size < 2) return emptyList<ChangeRegion>() to 0
            val n = v[1].toInt().coerceIn(0, (v.size - 2) / STRIDE)
            val list = (0 until n).map { i ->
                val o = 2 + i * STRIDE
                ChangeRegion(
                    sign = if (v[o] > 0f) 1 else -1, onOther = v[o + 1] > 0.5f, maxAbs = v[o + 2], area = v[o + 3].toDouble(),
                    volume = v[o + 4].toDouble(), centroid = Vec3(v[o + 5], v[o + 6], v[o + 7]), normal = Vec3(v[o + 8], v[o + 9], v[o + 10]),
                    bounds = Bounds.of(v, o + 11),
                )
            }
            return list to v[0].toInt()
        }
    }
}

/** A round hole (this model's frame for both versions). */
data class HoleInfo(val part: Int, val center: Vec3, val axis: Vec3, val radius: Float, val depth: Float, val through: Int) {
    val diameter: Float get() = 2f * radius
}

enum class HoleKind { Same, Changed, New, Removed }

/** A hole of this model paired with one of the other version (either may be missing). */
data class HolePair(val here: HoleInfo?, val other: HoleInfo?, val dDiameter: Float, val moved: Float, val dDepth: Float) {
    /** Same rules as native classifyHole: diameter > max(0.05, tol/2), axis moved > tol, depth > max(0.1, tol). */
    fun kind(tol: Float): HoleKind = when {
        here == null -> HoleKind.Removed
        other == null -> HoleKind.New
        diameterChanged(tol) || movedFar(tol) || depthChanged(tol) -> HoleKind.Changed
        else -> HoleKind.Same
    }

    fun diameterChanged(tol: Float) = abs(dDiameter) > max(0.05f, tol / 2f)
    fun movedFar(tol: Float) = moved > tol
    fun depthChanged(tol: Float) = abs(dDepth) > max(0.1f, tol)

    /** Where to show it: this model's hole, else the other's. */
    val at: HoleInfo get() = here ?: other!!

    companion object {
        private const val HOLE = 10
        private const val PAIR = 6

        fun parse(v: FloatArray?): List<HolePair> {
            if (v == null || v.size < 3) return emptyList()
            val na = v[0].toInt()
            val nb = v[1].toInt()
            val np = v[2].toInt()
            if (na < 0 || nb < 0 || np < 0 || v.size < 3 + (na + nb) * HOLE + np * PAIR) return emptyList()
            fun hole(i: Int): HoleInfo {
                val o = 3 + i * HOLE
                return HoleInfo(v[o].toInt(), Vec3(v[o + 1], v[o + 2], v[o + 3]), Vec3(v[o + 4], v[o + 5], v[o + 6]), v[o + 7], v[o + 8], v[o + 9].toInt())
            }
            val base = 3 + (na + nb) * HOLE
            return (0 until np).mapNotNull { k ->
                val o = base + k * PAIR
                val a = v[o + 1].toInt()
                val b = v[o + 2].toInt()
                val here = if (a in 0 until na) hole(a) else null
                val other = if (b in 0 until nb) hole(na + b) else null
                if (here == null && other == null) null else HolePair(here, other, v[o + 3], v[o + 4], v[o + 5])
            }
        }
    }
}

/** Area fractions of |difference| in log-spaced bins, so any tolerance can be read off instantly. */
class DeviationHistogram(val lo: Float, val hi: Float, val under: Float, val bins: FloatArray) {
    /** Fraction of the compared surface within ±[tol]. */
    fun within(tol: Float): Float {
        if (bins.isEmpty() || hi <= lo || lo <= 0f) return 1f
        if (tol < lo) return under
        val l0 = ln(lo.toDouble())
        val pos = (ln(tol.toDouble()) - l0) / (ln(hi.toDouble()) - l0) * bins.size
        val full = pos.coerceIn(0.0, bins.size.toDouble()).toInt()
        var f = under.toDouble()
        for (i in 0 until full) f += bins[i]
        if (full < bins.size) f += bins[full] * (pos - full).coerceIn(0.0, 1.0)
        return f.coerceIn(0.0, 1.0).toFloat()
    }

    /** The |difference| that a fraction [q] of the surface stays under. */
    fun quantile(q: Float): Float {
        var acc = under.toDouble()
        if (acc >= q) return lo
        val l0 = ln(lo.toDouble())
        val step = (ln(hi.toDouble()) - l0) / bins.size
        for (k in bins.indices) {
            val h = bins[k].toDouble()
            if (h > 0 && acc + h >= q) return exp(l0 + (k + (q - acc) / h) * step).toFloat()
            acc += h
        }
        return hi
    }

    companion object {
        fun parse(v: FloatArray?): DeviationHistogram? =
            if (v == null || v.size < 4) null else DeviationHistogram(v[0], v[1], v[2], v.copyOfRange(3, v.size))
    }
}
