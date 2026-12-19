package com.agxdarkroom.camera

import com.agxdarkroom.nativebridge.RoiRect
import kotlin.math.abs
import kotlin.math.roundToInt

enum class FocalLengthPreset(val label: String, val equivMm: Int, val cropFactor: Float) {
    MM_23("23mm", 23, 1.0f),
    MM_28("28mm", 28, 28f / 23f),
    MM_35("35mm", 35, 35f / 23f),
    MM_50("50mm", 50, 50f / 23f);

    companion object {
        const val BASE_MAIN_EQUIV_MM = 23f
        val DEFAULT_35MM_CROP: Float = MM_35.cropFactor

        fun formatEquivMm(cropFactor: Float, baseEquivMm: Float = BASE_MAIN_EQUIV_MM): String {
            return "${(baseEquivMm * cropFactor.coerceAtLeast(1.0f)).roundToInt()}mm"
        }
    }
}

/**
 * Pure Kotlin geometry helpers for the Direct Camera2 live viewfinder:
 * 1. Computes aspect-preserving fit-center NDC scale so 4:3 RAW previews are never stretched on tall displays.
 * 2. Maps screen tap coordinates into normalized preview-frame coordinates (accounting for digital crop zoom).
 * 3. Rotates portrait UI coordinates into Camera2 SENSOR_INFO_ACTIVE_ARRAY_SIZE coordinates for 0/90/180/270 deg
 *    sensor orientations (including front-camera horizontal mirroring).
 * 4. Computes centered even-aligned linear RAW crop ROIs for 28mm / 35mm / 50mm non-destructive framing.
 */
object CameraCoordinateMapper {

    data class AspectFitScale(val scaleX: Float, val scaleY: Float)

    data class NormPoint(val x: Float, val y: Float)

    fun computeCenteredCropRoi(fullWidth: Int, fullHeight: Int, cropFactor: Float): RoiRect {
        if (fullWidth <= 0 || fullHeight <= 0) return RoiRect()
        val factor = cropFactor.coerceIn(1.0f, 4.0f)
        if (factor <= 1.02f) {
            return RoiRect(0, 0, fullWidth, fullHeight)
        }
        val cropW = ((fullWidth / factor).roundToInt() and 1.inv()).coerceIn(64, fullWidth)
        val cropH = ((fullHeight / factor).roundToInt() and 1.inv()).coerceIn(64, fullHeight)
        val x = (((fullWidth - cropW) / 2) and 1.inv()).coerceIn(0, fullWidth - cropW)
        val y = (((fullHeight - cropH) / 2) and 1.inv()).coerceIn(0, fullHeight - cropH)
        return RoiRect(x = x, y = y, width = cropW, height = cropH)
    }

    fun displayedPreviewAspect(
        bufferWidth: Int,
        bufferHeight: Int,
        sensorOrientation: Int
    ): Float {
        if (bufferWidth <= 0 || bufferHeight <= 0) return 3f / 4f
        val normOrient = ((sensorOrientation % 360) + 360) % 360
        val swapped = normOrient == 90 || normOrient == 270
        val dispW = if (swapped) bufferHeight else bufferWidth
        val dispH = if (swapped) bufferWidth else bufferHeight
        return dispW.toFloat() / dispH.toFloat()
    }

    /**
     * Computes NDC vertex scale (scaleX, scaleY) in (0, 1] so a [-1, 1] quad renders the preview
     * uncropped and unstretched (fit-center letterboxed on pure black).
     */
    fun computeFitCenterScale(
        viewportWidth: Int,
        viewportHeight: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        sensorOrientation: Int
    ): AspectFitScale {
        if (viewportWidth <= 0 || viewportHeight <= 0 || bufferWidth <= 0 || bufferHeight <= 0) {
            return AspectFitScale(1f, 1f)
        }
        val viewAspect = viewportWidth.toFloat() / viewportHeight.toFloat()
        val previewAspect = displayedPreviewAspect(bufferWidth, bufferHeight, sensorOrientation)
        return if (viewAspect > previewAspect) {
            // Viewport is wider than preview -> pillarbox left/right
            AspectFitScale(scaleX = (previewAspect / viewAspect).coerceIn(0.1f, 1f), scaleY = 1f)
        } else {
            // Viewport is taller than preview -> letterbox top/bottom
            AspectFitScale(scaleX = 1f, scaleY = (viewAspect / previewAspect).coerceIn(0.1f, 1f))
        }
    }

    /**
     * Maps a tap (tapX, tapY) inside a (viewportWidth x viewportHeight) view into normalized [0, 1]^2
     * coordinates inside the fitted preview quad, or returns null if the tap is inside black letterbox bars.
     */
    fun mapViewportTapToPreviewNorm(
        tapX: Float,
        tapY: Float,
        viewportWidth: Int,
        viewportHeight: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        sensorOrientation: Int,
        zoomFactor: Float = 1.0f
    ): NormPoint? {
        if (viewportWidth <= 0 || viewportHeight <= 0) return null
        val scale = computeFitCenterScale(
            viewportWidth, viewportHeight, bufferWidth, bufferHeight, sensorOrientation
        )
        val contentW = viewportWidth * scale.scaleX
        val contentH = viewportHeight * scale.scaleY
        val left = (viewportWidth - contentW) * 0.5f
        val top = (viewportHeight - contentH) * 0.5f
        if (tapX < left || tapX > left + contentW || tapY < top || tapY > top + contentH) {
            return null
        }
        val rawX = ((tapX - left) / contentW).coerceIn(0f, 1f)
        val rawY = ((tapY - top) / contentH).coerceIn(0f, 1f)
        val z = zoomFactor.coerceAtLeast(1.0f)
        return NormPoint(
            x = ((rawX - 0.5f) / z + 0.5f).coerceIn(0f, 1f),
            y = ((rawY - 0.5f) / z + 0.5f).coerceIn(0f, 1f)
        )
    }

    /**
     * Maps portrait-upright preview coordinates (normX: left->right, normY: top->bottom) into
     * Camera2 sensor active-array coordinates (sensorX, sensorY) in [0, 1]^2.
     *
     * On Galaxy S23+ rear cameras (sensorOrientation = 90 deg CW):
     *   - Portrait top-left (0, 0)     -> sensor (0, 1)
     *   - Portrait top-right (1, 0)    -> sensor (0, 0)
     *   - Portrait bottom-left (0, 1)  -> sensor (1, 1)
     *   - Portrait bottom-right (1, 1) -> sensor (1, 0)
     */
    fun mapViewToSensorNorm(
        normX: Float,
        normY: Float,
        sensorOrientation: Int,
        isFrontFacing: Boolean
    ): NormPoint {
        val x = if (isFrontFacing) 1f - normX.coerceIn(0f, 1f) else normX.coerceIn(0f, 1f)
        val y = normY.coerceIn(0f, 1f)
        val normOrient = ((sensorOrientation % 360) + 360) % 360
        return when (normOrient) {
            90 -> NormPoint(x = y, y = 1f - x)
            180 -> NormPoint(x = 1f - x, y = 1f - y)
            270 -> NormPoint(x = 1f - y, y = x)
            else -> NormPoint(x = x, y = y)
        }
    }

    /**
     * Picks the best SurfaceTexture preview size matching the RAW sensor aspect ratio
     * near targetMaxLongEdge (default 1920px).
     */
    fun choosePreviewSize(
        availableSizes: List<Pair<Int, Int>>,
        rawWidth: Int,
        rawHeight: Int,
        targetMaxLongEdge: Int = 1920
    ): Pair<Int, Int> {
        if (availableSizes.isEmpty()) return 1920 to 1440
        val targetAspect = if (rawWidth > 0 && rawHeight > 0) {
            rawWidth.toFloat() / rawHeight.toFloat()
        } else {
            4f / 3f
        }
        val aspectMatched = availableSizes.filter { (w, h) ->
            w > 0 && h > 0 && abs((w.toFloat() / h.toFloat()) - targetAspect) < 0.05f
        }
        val pool = aspectMatched.ifEmpty { availableSizes }
        val withinCap = pool.filter { (w, h) -> maxOf(w, h) <= targetMaxLongEdge }
        return if (withinCap.isNotEmpty()) {
            withinCap.maxBy { (w, h) -> w.toLong() * h.toLong() }
        } else {
            pool.minBy { (w, h) -> w.toLong() * h.toLong() }
        }
    }
}
