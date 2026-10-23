package io.github.doesthings.meshwise.engine

/** The repairs, in the order the native pipeline runs them (fsv::RepairKind). */
enum class RepairKind {
    Degenerate, Duplicates, NonManifold, Normals, Holes, LargeHoles, Shells;

    val bit: Int get() = 1 shl ordinal

    companion object {
        const val ALL = (1 shl 7) - 1
        /** Everything except filling large holes, which changes the shape and is asked for first. */
        val DEFAULT = ALL and LargeHoles.bit.inv()
        fun of(id: Int): RepairKind = entries.getOrElse(id) { Degenerate }
    }
}

/** A place worth pointing at (a hole, a group of turned faces, a loose piece), in model coordinates as loaded. */
data class RepairSpot(
    val kind: RepairKind,
    val center: Vec3,
    val radius: Float,
    val count: Int,   // faces involved; for holes, the edges around it
    val part: Int,
    val fixed: Boolean,
)

/** What a repair would find in the model as loaded. */
data class RepairScan(
    val found: List<Int>,   // per RepairKind
    val triangles: Long,
    val openEdges: Long,
    val nonManifoldEdges: Long,
    val flippedEdges: Long,
    val shells: Int,
    val watertight: Boolean,
    val problemTriangles: Int,
    val spots: List<RepairSpot>,
) {
    fun found(k: RepairKind) = found.getOrElse(k.ordinal) { 0 }
    val healthy: Boolean get() = found.all { it == 0 }
    /** Kinds with something to fix, in pipeline order. */
    val kinds: List<RepairKind> get() = RepairKind.entries.filter { found(it) > 0 }

    companion object {
        fun parse(v: DoubleArray): RepairScan = RepairScan(
            found = (0 until 7).map { v[it].toInt() },
            triangles = v[7].toLong(),
            openEdges = v[8].toLong(),
            nonManifoldEdges = v[9].toLong(),
            flippedEdges = v[10].toLong(),
            shells = v[11].toInt(),
            watertight = v[12] > 0.5,
            problemTriangles = v[13].toInt(),
            spots = parseSpots(v, 14),
        )
    }
}

/** A finished repair of the model as loaded with the repairs in [mask]. */
data class RepairResult(
    val mask: Int,
    val found: List<Int>,   // per RepairKind (also for repairs that are off)
    val fixed: List<Int>,
    val trianglesBefore: Long,
    val trianglesAfter: Long,
    val volumeBefore: Double,   // signed, mm³
    val volumeAfter: Double,
    val watertight: Boolean,
    val changedTriangles: Int,
    val problemTriangles: Int,
    val rebuilt: Boolean,   // a repaired model was built (false: nothing had to change)
    val ticket: Long,       // identifies this result for RepairNative.apply / discard
    val spots: List<RepairSpot>,
) {
    fun found(k: RepairKind) = found.getOrElse(k.ordinal) { 0 }
    fun fixed(k: RepairKind) = fixed.getOrElse(k.ordinal) { 0 }
    fun applied(k: RepairKind) = (mask and k.bit) != 0
    /** Kinds this repair found something of, in pipeline order. */
    val kinds: List<RepairKind> get() = RepairKind.entries.filter { found(it) > 0 }
    /** Problems found that this repair left as they were. */
    val left: Int get() = RepairKind.entries.sumOf { found(it) - fixed(it) }

    companion object {
        fun parse(v: DoubleArray): RepairResult = RepairResult(
            mask = v[0].toInt(),
            found = (0 until 7).map { v[1 + it].toInt() },
            fixed = (0 until 7).map { v[8 + it].toInt() },
            trianglesBefore = v[15].toLong(),
            trianglesAfter = v[16].toLong(),
            volumeBefore = v[17],
            volumeAfter = v[18],
            watertight = v[19] > 0.5,
            changedTriangles = v[20].toInt(),
            problemTriangles = v[21].toInt(),
            rebuilt = v[22] > 0.5,
            ticket = v[23].toLong(),
            spots = parseSpots(v, 24),
        )
    }
}

private fun parseSpots(v: DoubleArray, at: Int): List<RepairSpot> {
    val n = v.getOrElse(at) { 0.0 }.toInt().coerceIn(0, (v.size - at - 1) / 8)
    return List(n) { i ->
        val o = at + 1 + i * 8
        RepairSpot(
            kind = RepairKind.of(v[o].toInt()),
            center = Vec3(v[o + 1].toFloat(), v[o + 2].toFloat(), v[o + 3].toFloat()),
            radius = v[o + 4].toFloat(),
            count = v[o + 5].toInt(),
            part = v[o + 6].toInt(),
            fixed = v[o + 7] > 0.5,
        )
    }
}

/** Where a repair is, from its progress fraction (the native pipeline's stage layout, mesh_repair.h). */
enum class RepairStage(val start: Float) {
    Reading(0f), Faces(0.08f), Edges(0.16f), Orientation(0.26f), Holes(0.34f), Pieces(0.46f), Rebuilding(0.55f);

    companion object {
        fun of(fraction: Float): RepairStage = entries.last { fraction >= it.start || it == Reading }
    }
}

/** JNI surface for automatic mesh repair (native/jni/jni_repair.cpp). [h] is the engine handle. */
object RepairNative {
    init {
        NativeLib.ensureLoaded()
    }

    fun scan(h: Long, progress: NativeProgress?): RepairScan? = nativeScan(h, progress)?.let(RepairScan::parse)

    fun repair(h: Long, mask: Int, crease: Float, smooth: Boolean, progress: NativeProgress?): RepairResult? =
        nativeRepair(h, mask, crease, smooth, progress)?.let(RepairResult::parse)

    /** Makes [r] the base model that print transforms start from (main thread). */
    fun apply(h: Long, r: RepairResult): Applied = when (nativeApply(h, r.ticket)) {
        2 -> Applied.Rebuild
        1 -> Applied.Same
        else -> Applied.Stale
    }

    enum class Applied { Stale, Same, Rebuild }

    @JvmStatic external fun nativeScan(h: Long, progress: NativeProgress?): DoubleArray?
    @JvmStatic external fun nativeRepair(h: Long, mask: Int, crease: Float, smooth: Boolean, progress: NativeProgress?): DoubleArray?
    @JvmStatic external fun nativeApply(h: Long, ticket: Long): Int
    @JvmStatic external fun nativeDiscard(h: Long, ticket: Long)
    @JvmStatic external fun nativeRestore(h: Long): Boolean
    @JvmStatic external fun nativeReset(h: Long)
    @JvmStatic external fun nativeShowBefore(h: Long, affine: FloatArray?, modelArgb: Int, problemArgb: Int): Boolean
    @JvmStatic external fun nativeShowAfter(h: Long, argb: Int): Boolean
    @JvmStatic external fun nativeShowProblems(h: Long, argb: Int): Boolean
}
