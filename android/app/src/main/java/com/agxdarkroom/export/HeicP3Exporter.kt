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
 * 10-bit Display P3 Tiled HEIF ('grid') Export Pipeline:
 * 1. Vulkan Pass 4 outputs full-range 10-bit P010 (Y + interleaved UV, left-aligned << 6).
 * 2. Splits P010 into 512x512 edge-clamped tiles (e.g., 8x6 = 48 tiles for 4080x3060) and encodes
 *    each tile sequentially through ONE Android HW MediaCodec (HEVCProfileMain10, COLOR_FormatYUVP010,
 *    intra-only) for crisp Level 3.1/4.0 tiles compatible with Samsung Gallery / SkHeifCodec zoom.
 * 3. Native C++20 ISOBMFF muxer wraps all tiles into ISO/IEC 23008-12 HEIF 'grid' with non-essential
 *    'ispe', hidden 'hvc1' tiles, 'dimg' references, canonical Display P3 ICC ('colr' 'prof') +
 *    'colr' 'nclx' (primaries=12, transfer=13, matrix=6, full_range=1) + EXIF TIFF item.
 * NEVER relies on MediaMuxer for Display P3 tagging.
 */
object HeicP3Exporter {
    private const val TAG = "HeicP3Exporter"
    private const val CODEC_TIMEOUT_US = 100_000L

    fun exportFullResHeicP3(
        context: Context,
        pipeline: AgxPipelineManager,
        request: DarkroomRenderRequest,
        priority: GpuPriority = GpuPriority.FOREGROUND_DARKROOM
    ): ExportOutcome {
        val exportReq = request.copy(
            outputTarget = OutputTarget.EXPORT_P010_P3,
            renderScale = RenderScale.FULL_RES
        )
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

        val encoded = encodeHevcMain10TiledP010(
            p010Y = p010Y,
            p010UV = p010UV,
            srcWidth = renderResult.width,
            grid = grid
        ) ?: return ExportOutcome(ok = false, error = "Hardware HEVC Main10 512x512 tiled MediaCodec encoding failed")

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
            outputWidth = grid.outputWidth,
            outputHeight = grid.outputHeight,
            exifOrientation = orientation
        )
    }

    private data class HevcTiledEncodedStill(
        val csdAnnexB: ByteArray?,
        val tileIdrsAnnexB: Array<ByteArray>
    )

    private fun encodeHevcMain10TiledP010(
        p010Y: ByteArray,
        p010UV: ByteArray,
        srcWidth: Int,
        grid: HeicGridGeometry
    ): HevcTiledEncodedStill? {
        var codec: MediaCodec? = null
        try {
            val format = MediaFormat.createVideoFormat(
                MediaFormat.MIMETYPE_VIDEO_HEVC,
                grid.tileWidth,
                grid.tileHeight
            ).apply {
                setInteger(
                    MediaFormat.KEY_COLOR_FORMAT,
                    MediaCodecInfo.CodecCapabilities.COLOR_FormatYUVP010
                )
                setInteger(
                    MediaFormat.KEY_PROFILE,
                    MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10
                )
                // ~18 Mbps at 30 fps => ~75 KB per 512x512 10-bit intra tile (~3.5 MB for 12 MP)
                setInteger(MediaFormat.KEY_BIT_RATE, 18_000_000)
                setInteger(MediaFormat.KEY_FRAME_RATE, 30)
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 0) // Every tile is an independent IDR frame
                setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_FULL)
                // Container-level Display P3 ICC ('colr' 'prof') + 'colr' 'nclx' are written
                // authoritatively by isobmff_heic_muxer.cpp.
            }

            codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_HEVC)
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            codec.start()

            val inputFormat = codec.inputFormat
            val strideBytes = if (inputFormat.containsKey(MediaFormat.KEY_STRIDE)) {
                val s = inputFormat.getInteger(MediaFormat.KEY_STRIDE)
                // Some HALs report pixel stride instead of byte stride for P010; ensure >= tileWidth * 2
                if (s < grid.tileWidth * 2) s * 2 else s
            } else {
                grid.tileWidth * 2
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
                // Feed input tiles while HW encoder has free input slots
                if (!sentEos) {
                    val inIdx = codec.dequeueInputBuffer(10_000L)
                    if (inIdx >= 0) {
                        if (nextTileToSubmit < totalTiles) {
                            val inBuf = codec.getInputBuffer(inIdx)
                            if (inBuf != null) {
                                inBuf.clear()
                                val tileRow = nextTileToSubmit / grid.gridCols
                                val tileCol = nextTileToSubmit % grid.gridCols
                                val writtenBytes = copyP010TileWithStride(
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

                // Drain encoded tile outputs concurrently to prevent HW pipeline stalls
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
                Log.e(TAG, "HEVC Main10 tiled encode count mismatch: got ${tileFrames.size}, expected $totalTiles")
                return null
            }

            return HevcTiledEncodedStill(
                csdAnnexB = if (csdOut.size() > 0) csdOut.toByteArray() else null,
                tileIdrsAnnexB = tileFrames.toTypedArray()
            )
        } catch (t: Throwable) {
            Log.e(TAG, "HEVC Main10 tiled encode error", t)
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
     * Copies a single (tileWidth x tileHeight) P010 tile from the full-frame Vulkan P010 buffers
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
        // Matches film_pipeline.cpp: p010StrideY = (reqW + 1u) & ~1u (in uint16 samples)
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

        // 1. Copy Y plane with right & bottom edge clamping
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

        // Advance to HW sliceHeight boundary before UV plane
        val yPlaneEnd = (dstStrideBytes * dstSliceHeight).coerceAtMost(dstBuffer.capacity())
        if (dstBuffer.position() < yPlaneEnd) {
            dstBuffer.position(yPlaneEnd)
        }

        // 2. Copy interleaved UV plane (each UV pair is 4 bytes = uint16 U + uint16 V) with edge clamping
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
        outputWidth: Int,
        outputHeight: Int,
        exifOrientation: Int
    ): ExportOutcome {
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val slug = stockShortName.replace(Regex("[^A-Za-z0-9]"), "")
        val displayName = "AgX_${slug}_${stamp}_P3.heic"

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
