package com.agxdarkroom.nativebridge

import android.graphics.Bitmap
import android.graphics.ColorSpace
import android.graphics.Matrix
import java.nio.ByteBuffer
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

class AgxPipelineManager {
    private val lock = ReentrantLock()
    private val foregroundActive = AtomicBoolean(false)

    @Volatile
    private var pipelineHandle: Long = 0L

    @Volatile
    var loadedDngPath: String? = null
        private set

    @Volatile
    var activeMetadata: NativeDngMetadata? = null
        private set

    fun ensureInitialized(): Boolean = lock.withLock {
        if (pipelineHandle != 0L) return true
        if (!AgxNativeBridge.isLibraryLoaded) return false
        pipelineHandle = AgxNativeBridge.nativeCreatePipeline()
        if (pipelineHandle != 0L) {
            AgxNativeBridge.nativeSetForegroundActive(pipelineHandle, foregroundActive.get())
        }
        pipelineHandle != 0L
    }

    fun getGpuName(): String = lock.withLock {
        if (!ensureInitialized()) return "Vulkan Unavailable"
        AgxNativeBridge.nativeGetGpuName(pipelineHandle)
    }

    fun setForegroundActive(active: Boolean) {
        foregroundActive.set(active)
        val handle = pipelineHandle
        if (handle != 0L) {
            AgxNativeBridge.nativeSetForegroundActive(handle, active)
        }
    }

    fun isForegroundActive(): Boolean = foregroundActive.get()

    fun cancelCurrentRender() {
        val handle = pipelineHandle
        if (handle != 0L) {
            AgxNativeBridge.nativeCancelCurrentRender(handle)
        }
    }

    fun loadDng(filePath: String): NativeDngMetadata = lock.withLock {
        if (!ensureInitialized()) {
            return NativeDngMetadata(
                ok = false, error = "Vulkan pipeline failed to initialize",
                width = 0, height = 0, orientation = 1, photometric = 0,
                compression = 0, samplesPerPixel = 0, gainMapCount = 0,
                make = "", model = "", exposureTimeSec = 0f, iso = 0, fNumber = 0f, focalLengthMm = 0f
            )
        }
        val meta = AgxNativeBridge.nativeLoadDngFile(pipelineHandle, filePath)
        if (meta.ok) {
            loadedDngPath = filePath
            activeMetadata = meta
        }
        meta
    }

    fun loadSyntheticNegative(width: Int = 1280, height: Int = 960): NativeDngMetadata = lock.withLock {
        if (!ensureInitialized()) {
            return NativeDngMetadata(
                ok = false, error = "Vulkan pipeline failed to initialize",
                width = 0, height = 0, orientation = 1, photometric = 0,
                compression = 0, samplesPerPixel = 0, gainMapCount = 0,
                make = "", model = "", exposureTimeSec = 0f, iso = 0, fNumber = 0f, focalLengthMm = 0f
            )
        }
        val meta = AgxNativeBridge.nativeLoadSyntheticNegative(pipelineHandle, width, height)
        if (meta.ok) {
            loadedDngPath = "synthetic://${width}x${height}"
            activeMetadata = meta
        }
        meta
    }

    fun render(
        request: DarkroomRenderRequest,
        priority: GpuPriority = GpuPriority.FOREGROUND_DARKROOM,
        tileCallback: NativeTileCallback? = null
    ): NativeRenderResult = lock.withLock {
        if (!ensureInitialized()) {
            return NativeRenderResult(
                ok = false, error = "Vulkan pipeline not initialized",
                width = 0, height = 0, target = request.outputTarget.id,
                rgba8 = null, rgb8 = null, p010Y = null, p010UV = null,
                pass1Ms = 0f, pass2Ms = 0f, pass3Ms = 0f, pass4Ms = 0f,
                totalMs = 0f, tilesCompleted = 0, cancelled = false, gpuName = ""
            )
        }
        AgxNativeBridge.nativeRender(
            handle = pipelineHandle,
            stockId = request.stock.id,
            wbMode = request.wbMode.id,
            emulsionMode = request.emulsionMode.id,
            xrayStage = request.xrayStage.id,
            outputTarget = request.outputTarget.id,
            renderScale = request.renderScale.id,
            roiX = request.roi.x,
            roiY = request.roi.y,
            roiW = request.roi.width,
            roiH = request.roi.height,
            exposureEv = request.exposureEv,
            halationStrength = request.halationStrength,
            grainStrength = request.grainStrength,
            tempShiftK = request.tempShiftK,
            tintShift = request.tintShift,
            enlargerC = request.enlargerC,
            enlargerM = request.enlargerM,
            enlargerY = request.enlargerY,
            mcSeed = request.mcSeed,
            gpuPriority = priority.id,
            tileCallback = tileCallback
        )
    }

    fun bakeViewfinderLut3D(stock: FilmStock, exposureEv: Float = 0f): NativeLut3D = lock.withLock {
        if (!ensureInitialized()) {
            return NativeLut3D(size = 33, rgba8 = null, gpuDurationMs = 0f)
        }
        AgxNativeBridge.nativeBakeViewfinderLut3D(pipelineHandle, stock.id, exposureEv)
    }

    fun shutdown() = lock.withLock {
        if (pipelineHandle != 0L) {
            AgxNativeBridge.nativeDestroyPipeline(pipelineHandle)
            pipelineHandle = 0L
        }
        loadedDngPath = null
        activeMetadata = null
    }

    companion object {
        fun rgba8ToDisplayP3Bitmap(
            rgba8: ByteArray,
            width: Int,
            height: Int,
            exifOrientation: Int = 1
        ): Bitmap {
            val displayP3 = ColorSpace.get(ColorSpace.Named.DISPLAY_P3)
            val rawBmp = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888, true, displayP3)
            rawBmp.copyPixelsFromBuffer(ByteBuffer.wrap(rgba8))
            return applyExifOrientation(rawBmp, exifOrientation)
        }

        fun applyExifOrientation(bitmap: Bitmap, orientation: Int): Bitmap {
            val matrix = Matrix()
            when (orientation) {
                3 -> matrix.postRotate(180f)
                6 -> matrix.postRotate(90f)
                8 -> matrix.postRotate(270f)
                2 -> matrix.postScale(-1f, 1f)
                4 -> matrix.postScale(1f, -1f)
                else -> return bitmap
            }
            val rotated = Bitmap.createBitmap(bitmap, 0, 0, bitmap.width, bitmap.height, matrix, true)
            if (rotated != bitmap) {
                bitmap.recycle()
            }
            return rotated
        }
    }
}
