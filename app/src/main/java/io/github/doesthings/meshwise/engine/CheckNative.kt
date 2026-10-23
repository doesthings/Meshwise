package io.github.doesthings.meshwise.engine

/** JNI surface for the printability check (native/jni/jni_check.cpp, native/core/print_check.h). */
object CheckNative {
    init {
        NativeLib.ensureLoaded()
    }

    /**
     * Checks the engine's shown model. [f], [n]: the slicer settings ([EstimateSettings.floats] and
     * [EstimateSettings.ints]); [parts]: which parts print (null: all); [params]: nozzle, bed x/y/z
     * (0: no printer), overhang angle, bridge factor, warp length; [options]: supports (0/1), open
     * edges, non-manifold edges (-1: not known), max issues, max triangles per issue; [token]: names
     * the run (not 0) for [nativeShowIssue] and [nativeKeep]. Returns the packed report
     * ([CheckReport.parse]), or null without a model. Throws CancellationException when [progress]
     * says stop.
     */
    @JvmStatic external fun nativeRunCheck(
        h: Long, f: FloatArray, n: IntArray, parts: BooleanArray?, params: FloatArray, options: IntArray, token: Int, progress: NativeProgress?,
    ): FloatArray?

    /** The app shows the report of run [token]: the native side drops the others. */
    @JvmStatic external fun nativeKeep(h: Long, token: Int)

    /**
     * Highlights issue [index] of run [token]'s report in [argb]; false when that report is gone or
     * for another model, or the issue has no triangles.
     */
    @JvmStatic external fun nativeShowIssue(h: Long, token: Int, index: Int, argb: Int): Boolean

    /** Forgets every report (their triangle lists). */
    @JvmStatic external fun nativeClear(h: Long)

    /** Runs the check on [engine]'s shown model as run [token]; see [nativeRunCheck]. */
    fun run(engine: Engine, settings: EstimateSettings, parts: BooleanArray?, request: CheckRequest, token: Int, progress: NativeProgress?): CheckReport? {
        val h = engine.handle
        if (h == 0L) return null
        val params = floatArrayOf(request.nozzle, request.bedX, request.bedY, request.bedZ, request.traits.overhangAngle,
            request.traits.bridgeFactor, request.traits.thermalLength)
        val options = intArrayOf(if (request.supports) 1 else 0, -1, -1, request.maxIssues, request.maxTriangles)
        return nativeRunCheck(h, settings.floats(), settings.ints(), parts, params, options, token, progress)?.let { CheckReport.parse(it) }
    }

    fun keep(engine: Engine, token: Int) = engine.handle.let { h -> if (h != 0L) nativeKeep(h, token) }

    fun showIssue(engine: Engine, token: Int, index: Int, argb: Int): Boolean =
        engine.handle.let { h -> h != 0L && nativeShowIssue(h, token, index, argb) }

    fun clear(engine: Engine) = engine.handle.let { h -> if (h != 0L) nativeClear(h) }
}

/** What to check against besides the slicer settings. A bed of 0 means no printer is chosen. */
data class CheckRequest(
    val nozzle: Float,
    val bedX: Float,
    val bedY: Float,
    val bedZ: Float,
    val traits: FilamentTraits,
    val supports: Boolean,
    val maxIssues: Int = 100,
    val maxTriangles: Int = 50_000,
)

/** The kinds of printability issue, in native order (fsv::CheckKind). */
enum class CheckKind {
    BuildVolume, LayerSettings, ThinWall, SmallDetail, SmallHole, ThinPlate, Island, Overhang, Bridge, Stability, Warping, Mesh, NoPrinter,
}

enum class Severity { Critical, Warning, Tip }

/**
 * One problem. [value], [limit] and [extra] depend on the kind (see native/core/print_check.h);
 * [count] > 1 when similar places were merged into one entry. [position] and [normal] are in model
 * space and meaningful when [located] / [oriented]. [native] is the index in the native report
 * (for the highlight), -1 for issues added in Kotlin.
 */
data class CheckIssue(
    val kind: CheckKind,
    val severity: Severity,
    val variant: Int = 0,
    val value: Float = 0f,
    val limit: Float = 0f,
    val extra: Float = 0f,
    val count: Int = 1,
    val located: Boolean = false,
    val oriented: Boolean = false,
    val position: Vec3 = Vec3.ZERO,
    val normal: Vec3 = Vec3(0f, 0f, 1f),
    val part: Int = -1,
    val box: Bounds = Bounds.EMPTY,
    val triangles: Int = 0,
    val size: Float = 0f,
    val native: Int = -1,
)

/** The check's result: issues most severe first, plus what it measured on the way. */
data class CheckReport(
    val issues: List<CheckIssue>,
    val dropped: Int,
    /** Bit (1 shl kind.ordinal) for each check that ran. */
    val checked: Int,
    val layers: Int,
    val bedZ: Float,
    /** Raster cell (mm): narrower details can be missed. */
    val cell: Float,
    val contactArea: Float,
    val footprintSize: Float,
    val footprintWidth: Float,
    val height: Float,
    val centerOfMass: Vec3,
    val overhangArea: Float,
    val surfaceArea: Float,
) {
    fun ran(kind: CheckKind) = checked and (1 shl kind.ordinal) != 0
    fun has(vararg kinds: CheckKind) = issues.any { it.kind in kinds }
    fun count(s: Severity) = issues.filter { it.severity == s }.sumOf { it.count }

    companion object {
        private const val VERSION = 1
        private const val HEADER = 16
        private const val STRIDE = 23

        /** Reads the packed layout of nativeRunCheck (documented in jni_check.cpp); null if it doesn't match. */
        fun parse(v: FloatArray): CheckReport? {
            if (v.size < HEADER || v[0].toInt() != VERSION) return null
            val n = v[1].toInt()
            if (n < 0 || v.size < HEADER + n * STRIDE) return null
            val issues = (0 until n).mapNotNull { i ->
                val o = HEADER + i * STRIDE
                val kind = CheckKind.entries.getOrNull(v[o].toInt()) ?: return@mapNotNull null
                val flags = v[o + 7].toInt()
                CheckIssue(
                    kind = kind,
                    severity = Severity.entries.getOrElse(v[o + 1].toInt()) { Severity.Tip },
                    variant = v[o + 2].toInt(),
                    value = v[o + 3],
                    limit = v[o + 4],
                    extra = v[o + 5],
                    count = v[o + 6].toInt().coerceAtLeast(1),
                    located = flags and 1 != 0,
                    oriented = flags and 2 != 0,
                    position = Vec3(v[o + 8], v[o + 9], v[o + 10]),
                    normal = Vec3(v[o + 11], v[o + 12], v[o + 13]),
                    part = v[o + 14].toInt(),
                    box = Bounds(Vec3(v[o + 15], v[o + 16], v[o + 17]), Vec3(v[o + 18], v[o + 19], v[o + 20])),
                    triangles = v[o + 21].toInt(),
                    size = v[o + 22],
                    native = i,
                )
            }
            return CheckReport(
                issues = issues, dropped = v[2].toInt(), checked = v[3].toInt(), layers = v[4].toInt(), bedZ = v[5], cell = v[6],
                contactArea = v[7], footprintSize = v[8], footprintWidth = v[9], height = v[10],
                centerOfMass = Vec3(v[11], v[12], v[13]), overhangArea = v[14], surfaceArea = v[15],
            )
        }
    }
}
