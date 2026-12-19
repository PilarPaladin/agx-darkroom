package com.agxdarkroom.ui.darkroom

import com.agxdarkroom.export.HeicBitDepthMode
import com.agxdarkroom.nativebridge.DarkroomRenderRequest
import com.agxdarkroom.nativebridge.EmulsionMode
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.nativebridge.OutputTarget
import com.agxdarkroom.nativebridge.RenderScale
import com.agxdarkroom.nativebridge.RoiRect
import com.agxdarkroom.nativebridge.WbMode
import com.agxdarkroom.nativebridge.XRayStage

data class TileTimingSample(
    val tileIndex: Int,
    val tileX: Int,
    val tileY: Int,
    val tileW: Int,
    val tileH: Int,
    val gpuDurationMs: Float
)

data class ActiveTileOverlay(
    val tileX: Int,
    val tileY: Int,
    val tileW: Int,
    val tileH: Int,
    val frameWidth: Int,
    val frameHeight: Int,
    val completedTiles: Int,
    val totalTiles: Int,
    val lastTileMs: Float
)

data class TelemetrySummary(
    val pass1Ms: Float = 0f,
    val pass2Ms: Float = 0f,
    val pass3Ms: Float = 0f,
    val pass4Ms: Float = 0f,
    val totalMs: Float = 0f,
    val tilesCompleted: Int = 0,
    val avgTileMs: Float = 0f,
    val maxTileMs: Float = 0f,
    val gpuName: String = "",
    val thermalHeadroom: Float = 0f
)

data class DarkroomControlsState(
    val stock: FilmStock = FilmStock.PORTRA_400,
    val wbMode: WbMode = WbMode.ASSISTED_STOCK_NATIVE,
    val emulsionMode: EmulsionMode = EmulsionMode.HYBRID,
    val xrayStage: XRayStage = XRayStage.FINAL,
    val exposureEv: Float = 0.0f,
    val halationStrength: Float = 1.0f,
    val grainStrength: Float = 1.0f,
    val tempShiftK: Float = 0.0f,
    val tintShift: Float = 0.0f,
    val enlargerC: Float = 0.0f,
    val enlargerM: Float = 0.0f,
    val enlargerY: Float = 0.0f,
    val splitScreenEnabled: Boolean = false,
    val splitPosition: Float = 0.5f,
    val zoomScale: Float = 1.0f,
    val panNormX: Float = 0.5f,
    val panNormY: Float = 0.5f,
    val cropFactor: Float = 1.0f,
    val mcSeed: Int = 1337,
    val heicBitDepthMode: HeicBitDepthMode = HeicBitDepthMode.GALLERY_ZOOM_8BIT_P3
) {
    fun withClampedValues(): DarkroomControlsState = copy(
        exposureEv = exposureEv.coerceIn(-3.0f, 3.0f),
        halationStrength = halationStrength.coerceIn(0.0f, 2.0f),
        grainStrength = grainStrength.coerceIn(0.0f, 2.0f),
        tempShiftK = tempShiftK.coerceIn(-2500.0f, 2500.0f),
        tintShift = tintShift.coerceIn(-1.0f, 1.0f),
        enlargerC = enlargerC.coerceIn(-1.0f, 1.0f),
        enlargerM = enlargerM.coerceIn(-1.0f, 1.0f),
        enlargerY = enlargerY.coerceIn(-1.0f, 1.0f),
        splitPosition = splitPosition.coerceIn(0.05f, 0.95f),
        zoomScale = zoomScale.coerceIn(1.0f, 4.0f),
        panNormX = panNormX.coerceIn(0.0f, 1.0f),
        panNormY = panNormY.coerceIn(0.0f, 1.0f),
        cropFactor = cropFactor.coerceIn(1.0f, 3.0f)
    )

    fun toRenderRequest(
        emulsionOverride: EmulsionMode? = null,
        outputTarget: OutputTarget = OutputTarget.DISPLAY_RGBA8,
        renderScale: RenderScale = RenderScale.PROXY_2MP,
        roi: RoiRect = RoiRect()
    ): DarkroomRenderRequest {
        val c = withClampedValues()
        return DarkroomRenderRequest(
            stock = c.stock,
            wbMode = c.wbMode,
            emulsionMode = emulsionOverride ?: c.emulsionMode,
            xrayStage = c.xrayStage,
            outputTarget = outputTarget,
            renderScale = renderScale,
            roi = roi,
            exposureEv = c.exposureEv,
            halationStrength = c.halationStrength,
            grainStrength = c.grainStrength,
            tempShiftK = if (c.wbMode == WbMode.ASSISTED_STOCK_NATIVE) c.tempShiftK else 0.0f,
            tintShift = if (c.wbMode == WbMode.ASSISTED_STOCK_NATIVE) c.tintShift else 0.0f,
            enlargerC = if (c.wbMode == WbMode.PURE_ANALOG_ENLARGER) c.enlargerC else 0.0f,
            enlargerM = if (c.wbMode == WbMode.PURE_ANALOG_ENLARGER) c.enlargerM else 0.0f,
            enlargerY = if (c.wbMode == WbMode.PURE_ANALOG_ENLARGER) c.enlargerY else 0.0f,
            mcSeed = c.mcSeed
        )
    }
}

object DarkroomMath {
    fun computeWorkingDimensions(
        fullWidth: Int,
        fullHeight: Int,
        renderScale: RenderScale,
        roi: RoiRect
    ): Pair<Int, Int> {
        if (fullWidth <= 0 || fullHeight <= 0) return 0 to 0
        return when (renderScale) {
            RenderScale.PROXY_2MP -> {
                val targetPixels = 2_000_000.0
                val curPixels = fullWidth.toDouble() * fullHeight.toDouble()
                if (curPixels > targetPixels) {
                    val scale = kotlin.math.sqrt(targetPixels / curPixels)
                    val w = maxOf(2, kotlin.math.round(fullWidth * scale).toInt() and 1.inv())
                    val h = maxOf(2, kotlin.math.round(fullHeight * scale).toInt() and 1.inv())
                    w to h
                } else {
                    fullWidth to fullHeight
                }
            }
            RenderScale.ROI_TILE_1TO1 -> {
                val rw = (if (roi.width > 0) roi.width else minOf(1024, fullWidth)).coerceIn(16, fullWidth)
                val rh = (if (roi.height > 0) roi.height else minOf(1024, fullHeight)).coerceIn(16, fullHeight)
                rw to rh
            }
            RenderScale.FULL_RES -> fullWidth to fullHeight
        }
    }

    fun transformTileOverlayForOrientation(
        tileX: Int,
        tileY: Int,
        tileW: Int,
        tileH: Int,
        workW: Int,
        workH: Int,
        orientation: Int,
        completedTiles: Int,
        totalTiles: Int,
        lastTileMs: Float
    ): ActiveTileOverlay {
        val ox: Int
        val oy: Int
        val ow: Int
        val oh: Int
        val fw: Int
        val fh: Int
        when (orientation) {
            6 -> {
                ox = workH - (tileY + tileH)
                oy = tileX
                ow = tileH
                oh = tileW
                fw = workH
                fh = workW
            }
            8 -> {
                ox = tileY
                oy = workW - (tileX + tileW)
                ow = tileH
                oh = tileW
                fw = workH
                fh = workW
            }
            3 -> {
                ox = workW - (tileX + tileW)
                oy = workH - (tileY + tileH)
                ow = tileW
                oh = tileH
                fw = workW
                fh = workH
            }
            2 -> {
                ox = workW - (tileX + tileW)
                oy = tileY
                ow = tileW
                oh = tileH
                fw = workW
                fh = workH
            }
            4 -> {
                ox = tileX
                oy = workH - (tileY + tileH)
                ow = tileW
                oh = tileH
                fw = workW
                fh = workH
            }
            else -> {
                ox = tileX
                oy = tileY
                ow = tileW
                oh = tileH
                fw = workW
                fh = workH
            }
        }
        return ActiveTileOverlay(
            tileX = ox.coerceAtLeast(0),
            tileY = oy.coerceAtLeast(0),
            tileW = ow.coerceAtLeast(1),
            tileH = oh.coerceAtLeast(1),
            frameWidth = fw.coerceAtLeast(1),
            frameHeight = fh.coerceAtLeast(1),
            completedTiles = completedTiles,
            totalTiles = totalTiles,
            lastTileMs = lastTileMs
        )
    }

    fun computeRoiRect(
        fullWidth: Int,
        fullHeight: Int,
        zoomScale: Float,
        panNormX: Float,
        panNormY: Float,
        maxTileEdge: Int = 1024
    ): RoiRect {
        if (fullWidth <= 0 || fullHeight <= 0) return RoiRect()
        val z = zoomScale.coerceAtLeast(1.0f)
        val roiW = (fullWidth / z).toInt().coerceIn(256, minOf(fullWidth, maxTileEdge))
        val roiH = (fullHeight / z).toInt().coerceIn(256, minOf(fullHeight, maxTileEdge))
        val cx = (panNormX.coerceIn(0f, 1f) * fullWidth).toInt()
        val cy = (panNormY.coerceIn(0f, 1f) * fullHeight).toInt()
        val x = (cx - roiW / 2).coerceIn(0, (fullWidth - roiW).coerceAtLeast(0))
        val y = (cy - roiH / 2).coerceIn(0, (fullHeight - roiH).coerceAtLeast(0))
        return RoiRect(x = x, y = y, width = roiW, height = roiH)
    }

    fun summarizeTileTimings(samples: List<TileTimingSample>): Pair<Float, Float> {
        if (samples.isEmpty()) return 0f to 0f
        var sum = 0f
        var maxV = 0f
        for (s in samples) {
            sum += s.gpuDurationMs
            if (s.gpuDurationMs > maxV) maxV = s.gpuDurationMs
        }
        return (sum / samples.size) to maxV
    }
}
