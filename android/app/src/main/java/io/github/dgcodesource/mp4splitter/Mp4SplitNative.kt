package io.github.dgcodesource.mp4splitter

object Mp4SplitNative {
    const val SNAP_FLOOR = 0
    const val SNAP_NEAREST = 1
    const val SNAP_CEIL = 2
    const val SNAP_EXACT = 3

    init {
        System.loadLibrary("mp4split_jni")
    }

    data class SplitResult(
        val actualStartMs: Double,
        val actualEndMs: Double,
        val outputSizeBytes: Long
    )

    @Synchronized
    fun open(path: String): Int = nativeOpen(path)

    @Synchronized
    fun close() = nativeClose()

    @Synchronized
    fun getLastError(): String = nativeGetLastError()

    @Synchronized
    fun getDurationMs(): Double = nativeGetDurationMs()

    @Synchronized
    fun hasVideo(): Boolean = nativeHasVideo()

    @Synchronized
    fun getSummary(): String = nativeGetSummary()

    @Synchronized
    fun getKeyframesMs(): DoubleArray = nativeGetKeyframesMs() ?: DoubleArray(0)

    @Synchronized
    fun findKeyframeMs(targetMs: Double, snapMode: Int): Double =
        nativeFindKeyframeMs(targetMs, snapMode)

    @Synchronized
    fun resolveRange(
        reqStartMs: Double,
        reqEndMs: Double,
        startSnapMode: Int,
        snapEndKf: Boolean
    ): Pair<Double, Double>? {
        val res = nativeResolveRange(reqStartMs, reqEndMs, startSnapMode, snapEndKf) ?: return null
        return Pair(res[0], res[1])
    }

    @Synchronized
    fun splitToFile(
        inPath: String,
        outPath: String,
        reqStartMs: Double,
        reqEndMs: Double,
        startSnapMode: Int,
        snapEndKf: Boolean
    ): SplitResult? {
        val res = nativeSplitToFile(inPath, outPath, reqStartMs, reqEndMs, startSnapMode, snapEndKf)
            ?: return null
        return SplitResult(res[0], res[1], res[2].toLong())
    }

    private external fun nativeOpen(path: String): Int
    private external fun nativeClose()
    private external fun nativeGetLastError(): String
    private external fun nativeGetDurationMs(): Double
    private external fun nativeHasVideo(): Boolean
    private external fun nativeGetSummary(): String
    private external fun nativeGetKeyframesMs(): DoubleArray?
    private external fun nativeFindKeyframeMs(targetMs: Double, snapMode: Int): Double
    private external fun nativeResolveRange(
        reqStartMs: Double,
        reqEndMs: Double,
        startSnapMode: Int,
        snapEndKf: Boolean
    ): DoubleArray?

    private external fun nativeSplitToFile(
        inPath: String,
        outPath: String,
        reqStartMs: Double,
        reqEndMs: Double,
        startSnapMode: Int,
        snapEndKf: Boolean
    ): DoubleArray?
}
