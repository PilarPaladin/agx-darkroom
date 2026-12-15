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
 * 10-bit Display P3 HEIC Export Pipeline:
 * 1. Vulkan Pass 4 outputs full-range 10-bit P010 (Y + interleaved UV, left-aligned << 6).
 * 2. Android Hardware MediaCodec encodes HEVC Main10 intra-only still frame (COLOR_FormatYUVP010).
 * 3. Native C++20 ISOBMFF muxer wraps Annex-B CSD + IDR with explicit Display P3 ICC ('colr' 'prof')
 *    and 'colr' 'nclx' (primaries=12, transfer=13, matrix=6, full_range=1) + EXIF TIFF item.
 * NEVER relies on MediaMuxer for Display P3 tagging.
 */
object HeicP3Exporter {
    private const val TAG = "HeicP3Exporter"
    private const val CODEC_TIMEOUT_US = 250_000L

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

        val encWidth = renderResult.width and 1.inv()
        val encHeight = renderResult.height and 1.inv()
        if (encWidth <= 0 || encHeight <= 0) {
            return ExportOutcome(ok = false, error = "Invalid even HEVC dimensions")
        }

        val encoded = encodeHevcMain10P010Still(
            p010Y = p010Y,
            p010UV = p010UV,
            srcWidth = renderResult.width,
            encWidth = encWidth,
            encHeight = encHeight
        ) ?: return ExportOutcome(ok = false, error = "Hardware HEVC Main10 MediaCodec encoding failed")

        val meta: NativeDngMetadata? = pipeline.activeMetadata
        val heicBytes = AgxNativeBridge.nativeMuxHeicP3(
            csdAnnexB = encoded.csdAnnexB,
            idrAnnexB = encoded.idrAnnexB,
            width = encWidth,
            height = encHeight,
            orientation = meta?.orientation ?: 1,
            make = meta?.make?.ifBlank { "samsung" } ?: "samsung",
            model = meta?.model?.ifBlank { "SM-S916B" } ?: "SM-S916B",
            stockName = request.stock.displayName,
            emulsionMode = if (request.emulsionMode.id == 1) "Monte Carlo" else "Hybrid",
            exposureTimeSec = meta?.exposureTimeSec ?: 0f,
            fNumber = meta?.fNumber ?: 0f,
            iso = meta?.iso ?: request.stock.iso,
            focalLengthMm = meta?.focalLengthMm ?: 0f
        ) ?: return ExportOutcome(ok = false, error = "Native ISOBMFF Display P3 HEIC muxing failed")

        return saveHeicToMediaStore(context, heicBytes, request.stock.shortName)
    }

    private data class HevcEncodedStill(
        val csdAnnexB: ByteArray?,
        val idrAnnexB: ByteArray
    )

    private fun encodeHevcMain10P010Still(
        p010Y: ByteArray,
        p010UV: ByteArray,
        srcWidth: Int,
        encWidth: Int,
        encHeight: Int
    ): HevcEncodedStill? {
        if (encWidth <= 0 || encHeight <= 0) return null

        var codec: MediaCodec? = null
        try {
            val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_HEVC, encWidth, encHeight).apply {
                setInteger(
                    MediaFormat.KEY_COLOR_FORMAT,
                    MediaCodecInfo.CodecCapabilities.COLOR_FormatYUVP010
                )
                setInteger(
                    MediaFormat.KEY_PROFILE,
                    MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10
                )
                setInteger(MediaFormat.KEY_BIT_RATE, (encWidth.toLong() * encHeight * 2L).coerceIn(8_000_000L, 48_000_000L).toInt())
                setInteger(MediaFormat.KEY_FRAME_RATE, 1)
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 0) // Intra-only still frame
                setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_FULL)
                // Note: Android MediaFormat has no Display P3 constant; container-level Display P3
                // ICC ('colr' 'prof') and 'colr' 'nclx' are authoritatively written by isobmff_heic_muxer.cpp.
            }

            codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_HEVC)
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            codec.start()

            val inputFormat = codec.inputFormat
            val strideBytes = if (inputFormat.containsKey(MediaFormat.KEY_STRIDE)) {
                val s = inputFormat.getInteger(MediaFormat.KEY_STRIDE)
                // Some HALs report pixel stride instead of byte stride for P010; ensure >= encWidth * 2
                if (s < encWidth * 2) s * 2 else s
            } else {
                encWidth * 2
            }
            val sliceHeight = if (inputFormat.containsKey(MediaFormat.KEY_SLICE_HEIGHT)) {
                inputFormat.getInteger(MediaFormat.KEY_SLICE_HEIGHT).coerceAtLeast(encHeight)
            } else {
                encHeight
            }

            var submittedFrame = false
            var sentEos = false
            val csdOut = ByteArrayOutputStream()
            val idrOut = ByteArrayOutputStream()
            val bufferInfo = MediaCodec.BufferInfo()

            val deadlineMs = System.currentTimeMillis() + 8_000L
            while (System.currentTimeMillis() < deadlineMs) {
                if (!submittedFrame) {
                    val inIdx = codec.dequeueInputBuffer(CODEC_TIMEOUT_US)
                    if (inIdx >= 0) {
                        val inBuf = codec.getInputBuffer(inIdx)
                        if (inBuf != null) {
                            inBuf.clear()
                            val writtenBytes = copyP010WithStride(
                                srcY = p010Y,
                                srcUV = p010UV,
                                srcWidth = srcWidth,
                                encWidth = encWidth,
                                encHeight = encHeight,
                                dstStrideBytes = strideBytes,
                                dstSliceHeight = sliceHeight,
                                dstBuffer = inBuf
                            )
                            codec.queueInputBuffer(inIdx, 0, writtenBytes, 0L, 0)
                            submittedFrame = true
                        }
                    }
                } else if (!sentEos) {
                    val inIdx = codec.dequeueInputBuffer(CODEC_TIMEOUT_US)
                    if (inIdx >= 0) {
                        codec.queueInputBuffer(
                            inIdx, 0, 0, 0L, MediaCodec.BUFFER_FLAG_END_OF_STREAM
                        )
                        sentEos = true
                    }
                }

                val outIdx = codec.dequeueOutputBuffer(bufferInfo, CODEC_TIMEOUT_US)
                if (outIdx >= 0) {
                    val outBuf = codec.getOutputBuffer(outIdx)
                    if (outBuf != null && bufferInfo.size > 0) {
                        outBuf.position(bufferInfo.offset)
                        outBuf.limit(bufferInfo.offset + bufferInfo.size)
                        val chunk = ByteArray(bufferInfo.size)
                        outBuf.get(chunk)
                        if ((bufferInfo.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                            csdOut.write(chunk)
                        } else {
                            idrOut.write(chunk)
                        }
                    }
                    val isEos = (bufferInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0
                    codec.releaseOutputBuffer(outIdx, false)
                    if (isEos || (idrOut.size() > 0 && sentEos)) {
                        break
                    }
                } else if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    val outFmt = codec.outputFormat
                    outFmt.getByteBuffer("csd-0")?.let { csd ->
                        val dup = csd.duplicate()
                        val arr = ByteArray(dup.remaining())
                        dup.get(arr)
                        if (csdOut.size() == 0) csdOut.write(arr)
                    }
                }
            }

            if (idrOut.size() == 0) {
                Log.e(TAG, "HEVC Main10 MediaCodec produced no IDR frame")
                return null
            }
            return HevcEncodedStill(
                csdAnnexB = if (csdOut.size() > 0) csdOut.toByteArray() else null,
                idrAnnexB = idrOut.toByteArray()
            )
        } catch (t: Throwable) {
            Log.e(TAG, "HEVC Main10 encode error", t)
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

    private fun copyP010WithStride(
        srcY: ByteArray,
        srcUV: ByteArray,
        srcWidth: Int,
        encWidth: Int,
        encHeight: Int,
        dstStrideBytes: Int,
        dstSliceHeight: Int,
        dstBuffer: java.nio.ByteBuffer
    ): Int {
        val rowBytes = encWidth * 2
        // Matches film_pipeline.cpp: p010StrideY = (reqW + 1u) & ~1u (in uint16 samples)
        val alignedSrcWidth = (srcWidth + 1) and 1.inv()
        val srcYRowStride = alignedSrcWidth * 2
        val uvHeight = encHeight / 2
        val srcUvRowStride = alignedSrcWidth * 2

        val totalRequired = dstStrideBytes * dstSliceHeight + dstStrideBytes * uvHeight
        val writeSize = minOf(totalRequired, dstBuffer.capacity())
        val padRow = ByteArray((dstStrideBytes - rowBytes).coerceAtLeast(0))

        // Copy Y plane row by row respecting hardware stride
        for (row in 0 until encHeight) {
            val srcOff = row * srcYRowStride
            val copyLen = minOf(rowBytes, srcY.size - srcOff).coerceAtLeast(0)
            if (copyLen > 0 && dstBuffer.remaining() >= copyLen) {
                dstBuffer.put(srcY, srcOff, copyLen)
            }
            if (padRow.isNotEmpty() && dstBuffer.remaining() >= padRow.size) {
                dstBuffer.put(padRow)
            }
        }

        // Pad between encHeight and hardware sliceHeight if required
        val yPlaneEnd = (dstStrideBytes * dstSliceHeight).coerceAtMost(dstBuffer.capacity())
        if (dstBuffer.position() < yPlaneEnd) {
            dstBuffer.position(yPlaneEnd)
        }

        // Copy interleaved UV plane row by row
        for (row in 0 until uvHeight) {
            val srcOff = row * srcUvRowStride
            val copyLen = minOf(rowBytes, srcUV.size - srcOff).coerceAtLeast(0)
            if (copyLen > 0 && dstBuffer.remaining() >= copyLen) {
                dstBuffer.put(srcUV, srcOff, copyLen)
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
        stockShortName: String
    ): ExportOutcome {
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val slug = stockShortName.replace(Regex("[^A-Za-z0-9]"), "")
        val displayName = "AgX_${slug}_${stamp}_P3.heic"

        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, displayName)
            put(MediaStore.Images.Media.MIME_TYPE, "image/heic")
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
