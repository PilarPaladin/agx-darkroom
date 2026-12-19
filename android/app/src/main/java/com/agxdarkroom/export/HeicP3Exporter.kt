package com.agxdarkroom.export

import android.content.ContentValues
import android.content.Context
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import android.util.Log
import com.agxdarkroom.nativebridge.AgxNativeBridge
import com.agxdarkroom.nativebridge.AgxPipelineManager
import com.agxdarkroom.nativebridge.DarkroomRenderRequest
import com.agxdarkroom.nativebridge.GpuPriority
import com.agxdarkroom.nativebridge.NativeDngMetadata
import com.agxdarkroom.nativebridge.OutputTarget
import com.agxdarkroom.nativebridge.RenderScale
import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

data class ExportOutcome(
    val ok: Boolean,
    val uri: Uri? = null,
    val displayName: String = "",
    val byteSize: Int = 0,
    val error: String = ""
)

/**
 * Dual-profile Display P3 HEIC export mode:
 * - GALLERY_ZOOM_8BIT_P3 (Default): 512x512 tiled HEVC Main (8-bit, Bayer-dithered from 10-bit P010)
 *   with canonical Display P3 ICC + nclx — 100% compatible with Samsung Gallery's Maruchi/libhevcd
 *   pinch-to-zoom tile decoder while preserving wide Display P3 gamut!
 * - ARCHIVAL_10BIT_P3: 512x512 tiled HEVC Main10 (true 10-bit P010) with canonical Display P3 ICC + nclx.
 */
enum class HeicBitDepthMode(val bits: Int, val shortLabel: String) {
    GALLERY_ZOOM_8BIT_P3(8, "8b P3"),
    ARCHIVAL_10BIT_P3(10, "10b P3")
}

data class HeicGridGeometry(
    val outputWidth: Int,
    val outputHeight: Int,
    val tileWidth: Int,
    val tileHeight: Int,
    val gridCols: Int,
    val gridRows: Int
) {
    val totalTiles: Int
        get() = gridCols * gridRows

    companion object {
        const val DEFAULT_TILE_SIZE = 512

        fun compute(
            rawWidth: Int,
            rawHeight: Int,
            tileSize: Int = DEFAULT_TILE_SIZE
        ): HeicGridGeometry {
            val encWidth = rawWidth and 1.inv()
            val encHeight = rawHeight and 1.inv()
            val tSize = (tileSize and 1.inv()).coerceAtLeast(64)
            val cols = if (encWidth > 0) (encWidth + tSize - 1) / tSize else 0
            val rows = if (encHeight > 0) (encHeight + tSize - 1) / tSize else 0
            return HeicGridGeometry(
                outputWidth = encWidth,
                outputHeight = encHeight,
                tileWidth = tSize,
                tileHeight = tSize,
                gridCols = cols,
                gridRows = rows
            )
        }
    }
}

/**
 * Display P3 Tiled HEIF ('grid') Export Pipeline:
 * 1. Vulkan Pass 4 outputs full-range 10-bit P010 (Y + interleaved UV, left-aligned << 6).
 * 2. Splits into 512x512 edge-clamped tiles (e.g., 8x6 = 48 tiles for 4080x3060) and encodes
 *    each tile sequentially through ONE Android HW MediaCodec:
 *    - GALLERY_ZOOM_8BIT_P3: HEVCProfileMain + NV12 (4x4 Bayer-dithered from 10-bit P010) -> full Samsung Gallery pinch-to-zoom.
 *    - ARCHIVAL_10BIT_P3: HEVCProfileMain10 + COLOR_FormatYUVP010 -> true 10-bit archival HEIC.
 * 3. Native C++20 ISOBMFF muxer wraps all tiles into ISO/IEC 23008-12 HEIF 'grid' with non-essential
 *    'ispe', hidden 'hvc1' tiles, 'dimg' references, canonical Display P3 ICC ('colr' 'prof') +
 *    'colr' 'nclx' (primaries=12, transfer=13, matrix=6, full_range=1) + EXIF TIFF item.
 * NEVER relies on MediaMuxer for Display P3 tagging.
 */
object HeicP3Exporter {
    private const val TAG = "HeicP3Exporter"
    private const val CODEC_TIMEOUT_US = 100_000L

    // 4x4 Bayer ordered dithering thresholds scaled to [-511..+511] for 10-bit -> 8-bit quantization
    private val BAYER_4X4 = intArrayOf(
         0,  8,  2, 10,
        12,  4, 14,  6,
         3, 11,  1,  9,
        15,  7, 13,  5
    )

    fun exportFullResHeicP3(
        context: Context,
        pipeline: AgxPipelineManager,
        request: DarkroomRenderRequest,
        priority: GpuPriority = GpuPriority.FOREGROUND_DARKROOM,
        bitDepthMode: HeicBitDepthMode = HeicBitDepthMode.GALLERY_ZOOM_8BIT_P3,
        cropFactor: Float = 1.0f
    ): ExportOutcome {
        val activeMeta = pipeline.activeMetadata
        val useCrop = cropFactor > 1.02f && activeMeta != null && activeMeta.width > 0 && activeMeta.height > 0
        val exportReq = if (useCrop) {
            request.copy(
                outputTarget = OutputTarget.EXPORT_P010_P3,
                renderScale = RenderScale.ROI_TILE_1TO1,
                roi = com.agxdarkroom.camera.CameraCoordinateMapper.computeCenteredCropRoi(
                    activeMeta!!.width, activeMeta.height, cropFactor
                )
            )
        } else {
            request.copy(
                outputTarget = OutputTarget.EXPORT_P010_P3,
                renderScale = RenderScale.FULL_RES
            )
        }
        val renderResult = pipeline.render(exportReq, priority)
        if (!renderResult.ok) {
            return ExportOutcome(ok = false, error = renderResult.error.ifBlank { "Vulkan P010 render failed" })
        }
        val p010Y = renderResult.p010Y
        val p010UV = renderResult.p010UV
        if (p010Y == null || p010UV == null || renderResult.width <= 0 || renderResult.height <= 0) {
            return ExportOutcome(ok = false, error = "Missing P010 Y/UV output buffers from Vulkan Pass 4")
        }

        val grid = HeicGridGeometry.compute(renderResult.width, renderResult.height)
        if (grid.outputWidth <= 0 || grid.outputHeight <= 0 || grid.totalTiles <= 0) {
            return ExportOutcome(ok = false, error = "Invalid even HEVC dimensions")
        }

        val encoded = encodeHevcTiled(
            p010Y = p010Y,
            p010UV = p010UV,
            srcWidth = renderResult.width,
            grid = grid,
            bitDepthMode = bitDepthMode
        ) ?: return ExportOutcome(
            ok = false,
            error = "Hardware HEVC ${bitDepthMode.shortLabel} 512x512 tiled MediaCodec encoding failed"
        )

        val meta: NativeDngMetadata? = pipeline.activeMetadata
        val orientation = meta?.orientation ?: 1
        val heicBytes = AgxNativeBridge.nativeMuxTiledHeicP3(
            csdAnnexB = encoded.csdAnnexB,
            tileIdrsAnnexB = encoded.tileIdrsAnnexB,
            tileWidth = grid.tileWidth,
            tileHeight = grid.tileHeight,
            gridCols = grid.gridCols,
            gridRows = grid.gridRows,
            outputWidth = grid.outputWidth,
            outputHeight = grid.outputHeight,
            bitDepth = bitDepthMode.bits,
            orientation = orientation,
            make = meta?.make?.ifBlank { "samsung" } ?: "samsung",
            model = meta?.model?.ifBlank { "SM-S916B" } ?: "SM-S916B",
            stockName = request.stock.displayName,
            emulsionMode = if (request.emulsionMode.id == 1) "Monte Carlo" else "Hybrid",
            exposureTimeSec = meta?.exposureTimeSec ?: 0f,
            fNumber = meta?.fNumber ?: 0f,
            iso = meta?.iso ?: request.stock.iso,
            focalLengthMm = meta?.focalLengthMm ?: 0f
        ) ?: return ExportOutcome(ok = false, error = "Native ISOBMFF Display P3 tiled HEIC muxing failed")

        return saveHeicToMediaStore(
            context = context,
            heicBytes = heicBytes,
            stockShortName = request.stock.shortName,
            bitDepthMode = bitDepthMode,
            outputWidth = grid.outputWidth,
            outputHeight = grid.outputHeight,
            exifOrientation = orientation
        )
    }

    private data class HevcTiledEncodedStill(
        val csdAnnexB: ByteArray?,
        val tileIdrsAnnexB: Array<ByteArray>
    )

    private fun encodeHevcTiled(
        p010Y: ByteArray,
        p010UV: ByteArray,
        srcWidth: Int,
        grid: HeicGridGeometry,
        bitDepthMode: HeicBitDepthMode
    ): HevcTiledEncodedStill? {
        val is10Bit = (bitDepthMode == HeicBitDepthMode.ARCHIVAL_10BIT_P3)
        var codec: MediaCodec? = null
        try {
            val format = MediaFormat.createVideoFormat(
                MediaFormat.MIMETYPE_VIDEO_HEVC,
                grid.tileWidth,
                grid.tileHeight
            ).apply {
                if (is10Bit) {
                    setInteger(
                        MediaFormat.KEY_COLOR_FORMAT,
                        MediaCodecInfo.CodecCapabilities.COLOR_FormatYUVP010
                    )
                    setInteger(
                        MediaFormat.KEY_PROFILE,
                        MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10
                    )
                } else {
                    setInteger(
                        MediaFormat.KEY_COLOR_FORMAT,
                        MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar
                    )
                    setInteger(
                        MediaFormat.KEY_PROFILE,
                        MediaCodecInfo.CodecProfileLevel.HEVCProfileMain
                    )
                }
                setInteger(MediaFormat.KEY_BIT_RATE, 18_000_000)
                setInteger(MediaFormat.KEY_FRAME_RATE, 30)
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 0) // Every tile is an independent IDR frame
                setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_FULL)
                // Match Vulkan Pass 4 BT.601 full-range matrix (matrix_coefficients = 6) so HEVC SPS VUI
                // agrees with container 'colr' 'nclx' (primaries=12, transfer=13, matrix=6, full_range=1)
                // across both Samsung Maruchi/libhevcd (8b) and Qualcomm HW decoder (10b).
                setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT601_NTSC)
                setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO)
                // Container-level Display P3 ICC ('colr' 'prof') + 'colr' 'nclx' are written
                // authoritatively by isobmff_heic_muxer.cpp.
            }

            codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_HEVC)
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            codec.start()

            val inputFormat = codec.inputFormat
            val minRowBytes = if (is10Bit) grid.tileWidth * 2 else grid.tileWidth
            val strideBytes = if (inputFormat.containsKey(MediaFormat.KEY_STRIDE)) {
                val s = inputFormat.getInteger(MediaFormat.KEY_STRIDE)
                if (is10Bit && s < minRowBytes) s * 2 else s.coerceAtLeast(minRowBytes)
            } else {
                minRowBytes
            }
            val sliceHeight = if (inputFormat.containsKey(MediaFormat.KEY_SLICE_HEIGHT)) {
                inputFormat.getInteger(MediaFormat.KEY_SLICE_HEIGHT).coerceAtLeast(grid.tileHeight)
            } else {
                grid.tileHeight
            }

            val totalTiles = grid.totalTiles
            var nextTileToSubmit = 0
            var sentEos = false
            var receivedEos = false

            val csdOut = ByteArrayOutputStream()
            val tileFrames = ArrayList<ByteArray>(totalTiles)
            val bufferInfo = MediaCodec.BufferInfo()

            val deadlineMs = System.currentTimeMillis() + 20_000L
            while (!receivedEos && System.currentTimeMillis() < deadlineMs) {
                if (!sentEos) {
                    val inIdx = codec.dequeueInputBuffer(10_000L)
                    if (inIdx >= 0) {
                        if (nextTileToSubmit < totalTiles) {
                            val inBuf = codec.getInputBuffer(inIdx)
                            if (inBuf != null) {
                                inBuf.clear()
                                val tileRow = nextTileToSubmit / grid.gridCols
                                val tileCol = nextTileToSubmit % grid.gridCols
                                val writtenBytes = if (is10Bit) {
                                    copyP010TileWithStride(
                                        srcY = p010Y,
                                        srcUV = p010UV,
                                        srcWidth = srcWidth,
                                        encWidth = grid.outputWidth,
                                        encHeight = grid.outputHeight,
                                        tileOriginX = tileCol * grid.tileWidth,
                                        tileOriginY = tileRow * grid.tileHeight,
                                        tileWidth = grid.tileWidth,
                                        tileHeight = grid.tileHeight,
                                        dstStrideBytes = strideBytes,
                                        dstSliceHeight = sliceHeight,
                                        dstBuffer = inBuf
                                    )
                                } else {
                                    copyP010TileToNv12WithStride(
                                        srcY = p010Y,
                                        srcUV = p010UV,
                                        srcWidth = srcWidth,
                                        encWidth = grid.outputWidth,
                                        encHeight = grid.outputHeight,
                                        tileOriginX = tileCol * grid.tileWidth,
                                        tileOriginY = tileRow * grid.tileHeight,
                                        tileWidth = grid.tileWidth,
                                        tileHeight = grid.tileHeight,
                                        dstStrideBytes = strideBytes,
                                        dstSliceHeight = sliceHeight,
                                        dstBuffer = inBuf
                                    )
                                }
                                val ptsUs = nextTileToSubmit * 33_333L
                                codec.queueInputBuffer(inIdx, 0, writtenBytes, ptsUs, 0)
                                nextTileToSubmit++
                            }
                        } else {
                            codec.queueInputBuffer(
                                inIdx, 0, 0, nextTileToSubmit * 33_333L,
                                MediaCodec.BUFFER_FLAG_END_OF_STREAM
                            )
                            sentEos = true
                        }
                    }
                }

                var draining = true
                while (draining) {
                    val outIdx = codec.dequeueOutputBuffer(bufferInfo, if (sentEos) CODEC_TIMEOUT_US else 5_000L)
                    when {
                        outIdx >= 0 -> {
                            val outBuf = codec.getOutputBuffer(outIdx)
                            if (outBuf != null && bufferInfo.size > 0) {
                                outBuf.position(bufferInfo.offset)
                                outBuf.limit(bufferInfo.offset + bufferInfo.size)
                                val chunk = ByteArray(bufferInfo.size)
                                outBuf.get(chunk)
                                if ((bufferInfo.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                                    csdOut.write(chunk)
                                } else {
                                    tileFrames.add(chunk)
                                }
                            }
                            if ((bufferInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) {
                                receivedEos = true
                                draining = false
                            }
                            codec.releaseOutputBuffer(outIdx, false)
                        }
                        outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                            val outFmt = codec.outputFormat
                            outFmt.getByteBuffer("csd-0")?.let { csd ->
                                val dup = csd.duplicate()
                                val arr = ByteArray(dup.remaining())
                                dup.get(arr)
                                if (csdOut.size() == 0) csdOut.write(arr)
                            }
                        }
                        else -> {
                            draining = false
                        }
                    }
                }
            }

            if (tileFrames.size != totalTiles) {
                Log.e(TAG, "HEVC ${bitDepthMode.shortLabel} tiled encode count mismatch: got ${tileFrames.size}, expected $totalTiles")
                return null
            }

            return HevcTiledEncodedStill(
                csdAnnexB = if (csdOut.size() > 0) csdOut.toByteArray() else null,
                tileIdrsAnnexB = tileFrames.toTypedArray()
            )
        } catch (t: Throwable) {
            Log.e(TAG, "HEVC ${bitDepthMode.shortLabel} tiled encode error", t)
            return null
        } finally {
            try {
                codec?.stop()
            } catch (_: Throwable) {
            }
            try {
                codec?.release()
            } catch (_: Throwable) {
            }
        }
    }

    /**
     * Converts a single (tileWidth x tileHeight) 10-bit P010 tile into 8-bit NV12 (YUV420SemiPlanar)
     * with 4x4 Bayer ordered dithering so Display P3 gradients stay banding-free while remaining
     * 100% decodable by Samsung Gallery's Maruchi/libhevcd pinch-to-zoom engine.
     */
    internal fun copyP010TileToNv12WithStride(
        srcY: ByteArray,
        srcUV: ByteArray,
        srcWidth: Int,
        encWidth: Int,
        encHeight: Int,
        tileOriginX: Int,
        tileOriginY: Int,
        tileWidth: Int,
        tileHeight: Int,
        dstStrideBytes: Int,
        dstSliceHeight: Int,
        dstBuffer: ByteBuffer
    ): Int {
        val alignedSrcWidth = (srcWidth + 1) and 1.inv()
        val srcYRowStride = alignedSrcWidth * 2
        val srcUvRowStride = alignedSrcWidth * 2

        val validW = minOf(tileWidth, (encWidth - tileOriginX).coerceAtLeast(0))
        val validH = minOf(tileHeight, (encHeight - tileOriginY).coerceAtLeast(0))
        val uvHeight = tileHeight / 2
        val validUvW = validW / 2
        val validUvH = validH / 2
        val padRow = ByteArray((dstStrideBytes - tileWidth).coerceAtLeast(0))
        val yRowOut = ByteArray(tileWidth)
        val uvRowOut = ByteArray(tileWidth)

        val totalRequired = dstStrideBytes * dstSliceHeight + dstStrideBytes * uvHeight
        val writeSize = minOf(totalRequired, dstBuffer.capacity())

        // 1. Y plane (1 byte per luma sample, Bayer-dithered from 10-bit [0..1023] -> 8-bit [0..255])
        for (r in 0 until tileHeight) {
            val clampedRow = if (validH > 0) tileOriginY + minOf(r, validH - 1) else 0
            val srcRowBase = clampedRow * srcYRowStride + tileOriginX * 2
            val bayerRowOff = (r and 3) shl 2
            var lastY8 = 0
            for (c in 0 until tileWidth) {
                val sc = if (validW > 0) minOf(c, validW - 1) else 0
                val off = srcRowBase + sc * 2
                if (validW > 0 && off + 1 < srcY.size) {
                    val u16 = (srcY[off].toInt() and 0xFF) or ((srcY[off + 1].toInt() and 0xFF) shl 8)
                    val v10 = (u16 ushr 6) and 0x3FF
                    // 4x4 Bayer dither in [0..1022] centered around 511
                    val dither = (BAYER_4X4[bayerRowOff + (c and 3)] * 64) + 31
                    lastY8 = ((v10 * 255 + dither) / 1023).coerceIn(0, 255)
                }
                yRowOut[c] = lastY8.toByte()
            }
            if (dstBuffer.remaining() >= tileWidth) {
                dstBuffer.put(yRowOut)
            }
            if (padRow.isNotEmpty() && dstBuffer.remaining() >= padRow.size) {
                dstBuffer.put(padRow)
            }
        }

        // Advance to HW sliceHeight boundary before NV12 interleaved UV plane
        val yPlaneEnd = (dstStrideBytes * dstSliceHeight).coerceAtMost(dstBuffer.capacity())
        if (dstBuffer.position() < yPlaneEnd) {
            dstBuffer.position(yPlaneEnd)
        }

        // 2. Interleaved UV plane (2 bytes per 2x2 block: 1 byte U + 1 byte V)
        val uvOriginXBytes = (tileOriginX / 2) * 4
        val uvOriginY = tileOriginY / 2
        val tileUvCols = tileWidth / 2
        for (r in 0 until uvHeight) {
            val clampedUvRow = if (validUvH > 0) uvOriginY + minOf(r, validUvH - 1) else 0
            val srcRowBase = clampedUvRow * srcUvRowStride + uvOriginXBytes
            val bayerRowOff = (r and 3) shl 2
            var lastU8 = 128
            var lastV8 = 128
            for (c in 0 until tileUvCols) {
                val sc = if (validUvW > 0) minOf(c, validUvW - 1) else 0
                val off = srcRowBase + sc * 4
                if (validUvW > 0 && off + 3 < srcUV.size) {
                    val u16 = (srcUV[off].toInt() and 0xFF) or ((srcUV[off + 1].toInt() and 0xFF) shl 8)
                    val v16 = (srcUV[off + 2].toInt() and 0xFF) or ((srcUV[off + 3].toInt() and 0xFF) shl 8)
                    val u10 = (u16 ushr 6) and 0x3FF
                    val v10 = (v16 ushr 6) and 0x3FF
                    val dither = (BAYER_4X4[bayerRowOff + (c and 3)] * 64) + 31
                    lastU8 = ((u10 * 255 + dither) / 1023).coerceIn(0, 255)
                    lastV8 = ((v10 * 255 + dither) / 1023).coerceIn(0, 255)
                }
                uvRowOut[c * 2] = lastU8.toByte()
                uvRowOut[c * 2 + 1] = lastV8.toByte()
            }
            if (dstBuffer.remaining() >= tileWidth) {
                dstBuffer.put(uvRowOut)
            }
            if (padRow.isNotEmpty() && dstBuffer.remaining() >= padRow.size) {
                dstBuffer.put(padRow)
            }
        }

        return writeSize
    }

    /**
     * Copies a single (tileWidth x tileHeight) 10-bit P010 tile from the full-frame Vulkan P010 buffers
     * into MediaCodec's stride/slice-height aligned input buffer, edge-clamping right and bottom
     * border tiles to prevent sharp black padding artifacts in HEVC DCT blocks.
     */
    internal fun copyP010TileWithStride(
        srcY: ByteArray,
        srcUV: ByteArray,
        srcWidth: Int,
        encWidth: Int,
        encHeight: Int,
        tileOriginX: Int,
        tileOriginY: Int,
        tileWidth: Int,
        tileHeight: Int,
        dstStrideBytes: Int,
        dstSliceHeight: Int,
        dstBuffer: ByteBuffer
    ): Int {
        val alignedSrcWidth = (srcWidth + 1) and 1.inv()
        val srcYRowStride = alignedSrcWidth * 2
        val srcUvRowStride = alignedSrcWidth * 2

        val validW = minOf(tileWidth, (encWidth - tileOriginX).coerceAtLeast(0))
        val validH = minOf(tileHeight, (encHeight - tileOriginY).coerceAtLeast(0))
        val rowBytes = tileWidth * 2
        val uvHeight = tileHeight / 2
        val validUvW = validW / 2
        val validUvH = validH / 2
        val padRow = ByteArray((dstStrideBytes - rowBytes).coerceAtLeast(0))

        val totalRequired = dstStrideBytes * dstSliceHeight + dstStrideBytes * uvHeight
        val writeSize = minOf(totalRequired, dstBuffer.capacity())

        for (r in 0 until tileHeight) {
            val clampedRow = if (validH > 0) tileOriginY + minOf(r, validH - 1) else 0
            val srcRowBase = clampedRow * srcYRowStride + tileOriginX * 2
            val validRowBytes = validW * 2
            if (validRowBytes > 0 && srcRowBase + validRowBytes <= srcY.size && dstBuffer.remaining() >= validRowBytes) {
                dstBuffer.put(srcY, srcRowBase, validRowBytes)
            }
            if (validW < tileWidth) {
                val lastPixOff = if (validW > 0) srcRowBase + (validW - 1) * 2 else 0
                val b0 = if (lastPixOff + 1 < srcY.size) srcY[lastPixOff] else 0
                val b1 = if (lastPixOff + 1 < srcY.size) srcY[lastPixOff + 1] else 0
                val padPixels = tileWidth - validW
                for (p in 0 until padPixels) {
                    if (dstBuffer.remaining() >= 2) {
                        dstBuffer.put(b0)
                        dstBuffer.put(b1)
                    }
                }
            }
            if (padRow.isNotEmpty() && dstBuffer.remaining() >= padRow.size) {
                dstBuffer.put(padRow)
            }
        }

        val yPlaneEnd = (dstStrideBytes * dstSliceHeight).coerceAtMost(dstBuffer.capacity())
        if (dstBuffer.position() < yPlaneEnd) {
            dstBuffer.position(yPlaneEnd)
        }

        val uvOriginXBytes = (tileOriginX / 2) * 4
        val uvOriginY = tileOriginY / 2
        for (r in 0 until uvHeight) {
            val clampedUvRow = if (validUvH > 0) uvOriginY + minOf(r, validUvH - 1) else 0
            val srcRowBase = clampedUvRow * srcUvRowStride + uvOriginXBytes
            val validUvBytes = validUvW * 4
            if (validUvBytes > 0 && srcRowBase + validUvBytes <= srcUV.size && dstBuffer.remaining() >= validUvBytes) {
                dstBuffer.put(srcUV, srcRowBase, validUvBytes)
            }
            if (validUvW < tileWidth / 2) {
                val lastUvOff = if (validUvW > 0) srcRowBase + (validUvW - 1) * 4 else 0
                val u0 = if (lastUvOff + 3 < srcUV.size) srcUV[lastUvOff] else 0
                val u1 = if (lastUvOff + 3 < srcUV.size) srcUV[lastUvOff + 1] else 0x80.toByte()
                val v0 = if (lastUvOff + 3 < srcUV.size) srcUV[lastUvOff + 2] else 0
                val v1 = if (lastUvOff + 3 < srcUV.size) srcUV[lastUvOff + 3] else 0x80.toByte()
                val padPairs = (tileWidth / 2) - validUvW
                for (p in 0 until padPairs) {
                    if (dstBuffer.remaining() >= 4) {
                        dstBuffer.put(u0)
                        dstBuffer.put(u1)
                        dstBuffer.put(v0)
                        dstBuffer.put(v1)
                    }
                }
            }
            if (padRow.isNotEmpty() && dstBuffer.remaining() >= padRow.size) {
                dstBuffer.put(padRow)
            }
        }

        return writeSize
    }

    private fun saveHeicToMediaStore(
        context: Context,
        heicBytes: ByteArray,
        stockShortName: String,
        bitDepthMode: HeicBitDepthMode,
        outputWidth: Int,
        outputHeight: Int,
        exifOrientation: Int
    ): ExportOutcome {
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val slug = stockShortName.replace(Regex("[^A-Za-z0-9]"), "")
        val suffix = if (bitDepthMode == HeicBitDepthMode.ARCHIVAL_10BIT_P3) "P3_10b" else "P3"
        val displayName = "AgX_${slug}_${stamp}_${suffix}.heic"

        val isQuarterTurn = exifOrientation == 6 || exifOrientation == 8
        val dispW = if (isQuarterTurn) outputHeight else outputWidth
        val dispH = if (isQuarterTurn) outputWidth else outputHeight

        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, displayName)
            put(MediaStore.Images.Media.MIME_TYPE, "image/heic")
            put(MediaStore.Images.Media.WIDTH, dispW)
            put(MediaStore.Images.Media.HEIGHT, dispH)
            put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/AgXDarkroom")
            put(MediaStore.Images.Media.IS_PENDING, 1)
        }

        val resolver = context.contentResolver
        val uri = resolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)
            ?: return ExportOutcome(ok = false, error = "Failed to insert MediaStore entry for HEIC")

        return try {
            resolver.openOutputStream(uri)?.use { os ->
                os.write(heicBytes)
                os.flush()
            } ?: throw IllegalStateException("Unable to open MediaStore OutputStream")

            val publish = ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }
            resolver.update(uri, publish, null, null)
            ExportOutcome(ok = true, uri = uri, displayName = displayName, byteSize = heicBytes.size)
        } catch (t: Throwable) {
            resolver.delete(uri, null, null)
            ExportOutcome(ok = false, error = t.message ?: "Failed writing HEIC to MediaStore")
        }
    }
}
