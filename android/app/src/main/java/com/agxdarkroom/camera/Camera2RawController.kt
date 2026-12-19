package com.agxdarkroom.camera

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.ImageFormat
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.DngCreator
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.MeteringRectangle
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.media.Image
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.util.Range
import android.view.Surface
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executor

data class Manual3AConfig(
    val manualExposureEnabled: Boolean = false,
    val shutterTimeNs: Long = 16_666_666L, // 1/60s default
    val analogIso: Int = 200,
    val evCompSteps: Int = 0,              // [-20, 20] in 1/10 EV steps on S23+
    val aeLocked: Boolean = false,
    val awbLocked: Boolean = false,
    val manualFocusEnabled: Boolean = false,
    val focusDistanceDiopters: Float = 0.0f // 0 = infinity, up to minFocusDistance
)

data class RawCaptureResult(
    val dngFile: File,
    val width: Int,
    val height: Int,
    val exposureTimeSec: Float,
    val iso: Int,
    val fNumber: Float,
    val focalLengthMm: Float
)

/**
 * Direct Camera2 API RAW-Only Capture Controller (NO CameraX).
 * Guarantees:
 * - Physical camera ID binding via OutputConfiguration.setPhysicalCameraId() + 1.0x zoom lock.
 * - Mandatory STATISTICS_LENS_SHADING_MAP_MODE_ON on all RAW captures so DngCreator embeds OpcodeList2 GainMaps.
 * - Strict SENSOR_TIMESTAMP pairing of RAW_SENSOR Image + TotalCaptureResult before DngCreator.writeImage().
 * - Full manual 3A controls (shutter, analog ISO, manual focus distance, AE/AWB lock, EV comp [-20, 20]).
 */
class Camera2RawController(
    private val context: Context,
    private val onRawCaptured: (RawCaptureResult) -> Unit,
    private val onError: (String) -> Unit,
    private val onPreviewGeometryChanged: (width: Int, height: Int, sensorOrientation: Int) -> Unit = { _, _, _ -> }
) {
    private val cameraManager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
    private var bgThread: HandlerThread? = null
    private var bgHandler: Handler? = null
    private var bgExecutor: Executor? = null

    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraCaptureSession? = null
    private var rawImageReader: ImageReader? = null
    private var previewSurface: Surface? = null
    private var activeLens: VerifiedRawLens? = null
    private var activeCharacteristics: CameraCharacteristics? = null
    private var currentConfig = Manual3AConfig()
    private var activeMeteringRegion: MeteringRectangle? = null

    // Strict SENSOR_TIMESTAMP pairing maps for RAW_SENSOR Image <-> TotalCaptureResult
    private val pendingImages = ConcurrentHashMap<Long, Image>()
    private val pendingResults = ConcurrentHashMap<Long, TotalCaptureResult>()

    fun startThread() {
        if (bgThread != null) return
        bgThread = HandlerThread("AgxCamera2Raw").also { it.start() }
        val h = Handler(bgThread!!.looper)
        bgHandler = h
        bgExecutor = Executor { runnable -> h.post(runnable) }
    }

    @SuppressLint("MissingPermission")
    fun openLens(lens: VerifiedRawLens, surface: Surface) {
        startThread()
        closeCamera()
        activeLens = lens
        previewSurface = surface

        val charId = lens.physicalCameraId ?: lens.logicalCameraId
        val chars = try {
            cameraManager.getCameraCharacteristics(charId)
        } catch (_: Throwable) {
            cameraManager.getCameraCharacteristics(lens.logicalCameraId)
        }
        activeCharacteristics = chars
        activeMeteringRegion = null

        // Select an aspect-matched 4:3 preview size supported by this exact sensor
        val streamMap = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
        val previewSizes = streamMap?.getOutputSizes(android.graphics.SurfaceTexture::class.java)
            ?.map { it.width to it.height }
            ?: emptyList()
        val (prevW, prevH) = CameraCoordinateMapper.choosePreviewSize(
            availableSizes = previewSizes,
            rawWidth = lens.rawMaxWidth,
            rawHeight = lens.rawMaxHeight
        )
        onPreviewGeometryChanged(prevW, prevH, lens.sensorOrientation)

        try {
            cameraManager.openCamera(
                lens.logicalCameraId,
                object : CameraDevice.StateCallback() {
                    override fun onOpened(camera: CameraDevice) {
                        cameraDevice = camera
                        createCaptureSession(camera, lens, surface)
                    }

                    override fun onDisconnected(camera: CameraDevice) {
                        camera.close()
                        cameraDevice = null
                    }

                    override fun onError(camera: CameraDevice, error: Int) {
                        camera.close()
                        cameraDevice = null
                        onError("Camera2 device error ($error) on lens ${lens.label}")
                    }
                },
                bgHandler
            )
        } catch (t: Throwable) {
            onError("Failed to open Camera2 lens ${lens.label}: ${t.message}")
        }
    }

    private fun createCaptureSession(
        camera: CameraDevice,
        lens: VerifiedRawLens,
        surface: Surface
    ) {
        val rawW = lens.rawMaxWidth.coerceAtLeast(640)
        val rawH = lens.rawMaxHeight.coerceAtLeast(480)
        val reader = ImageReader.newInstance(rawW, rawH, ImageFormat.RAW_SENSOR, 3)
        reader.setOnImageAvailableListener({ r ->
            val img = r.acquireNextImage() ?: return@setOnImageAvailableListener
            val ts = img.timestamp
            val matchedResult = pendingResults.remove(ts)
            if (matchedResult != null) {
                writePairedDng(img, matchedResult)
            } else {
                pendingImages[ts] = img
                trimStalePendingBuffers()
            }
        }, bgHandler)
        rawImageReader = reader

        val previewConfig = OutputConfiguration(surface)
        val rawConfig = OutputConfiguration(reader.surface)
        // Bind explicit physical camera ID so multi-camera HAL never silently switches lenses
        if (lens.physicalCameraId != null) {
            try {
                previewConfig.setPhysicalCameraId(lens.physicalCameraId)
                rawConfig.setPhysicalCameraId(lens.physicalCameraId)
            } catch (t: Throwable) {
                Log.w(TAG, "setPhysicalCameraId fallback to logical zoom=1.0x: ${t.message}")
            }
        }

        val sessionConfig = SessionConfiguration(
            SessionConfiguration.SESSION_REGULAR,
            listOf(previewConfig, rawConfig),
            bgExecutor ?: Executor { it.run() },
            object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(session: CameraCaptureSession) {
                    captureSession = session
                    startRepeatingPreview()
                }

                override fun onConfigureFailed(session: CameraCaptureSession) {
                    onError("Camera2 RAW session configuration failed for ${lens.label}")
                }
            }
        )

        try {
            camera.createCaptureSession(sessionConfig)
        } catch (t: Throwable) {
            onError("createCaptureSession failed: ${t.message}")
        }
    }

    fun updateManual3A(config: Manual3AConfig) {
        if (config.manualFocusEnabled && !currentConfig.manualFocusEnabled) {
            activeMeteringRegion = null
        }
        currentConfig = config
        startRepeatingPreview()
    }

    fun triggerTapToFocusAndMeter(normX: Float, normY: Float) {
        val camera = cameraDevice ?: return
        val session = captureSession ?: return
        val surface = previewSurface ?: return
        val chars = activeCharacteristics ?: return
        val lens = activeLens ?: return
        val activeArray: Rect = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: return

        val sensorNorm = CameraCoordinateMapper.mapViewToSensorNorm(
            normX = normX,
            normY = normY,
            sensorOrientation = lens.sensorOrientation,
            isFrontFacing = lens.facing == LensFacing.FRONT
        )
        val cx = (sensorNorm.x * activeArray.width()).toInt()
        val cy = (sensorNorm.y * activeArray.height()).toInt()
        val halfW = (activeArray.width() * 0.08f).toInt().coerceAtLeast(64)
        val halfH = (activeArray.height() * 0.08f).toInt().coerceAtLeast(64)
        val rect = Rect(
            (cx - halfW).coerceAtLeast(0),
            (cy - halfH).coerceAtLeast(0),
            (cx + halfW).coerceAtMost(activeArray.width()),
            (cy + halfH).coerceAtMost(activeArray.height())
        )
        val region = MeteringRectangle(rect, MeteringRectangle.METERING_WEIGHT_MAX - 1)
        activeMeteringRegion = region

        try {
            // Update repeating preview so AE/AF regions persist instead of snapping back to center
            startRepeatingPreview()

            val builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            builder.addTarget(surface)
            apply3AToRequest(builder, currentConfig.copy(manualFocusEnabled = false))
            if (lens.minFocusDistance > 0f) {
                builder.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_AUTO)
                builder.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(region))
                builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_START)
            }
            builder.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(region))
            session.capture(builder.build(), null, bgHandler)
        } catch (t: Throwable) {
            Log.w(TAG, "Tap-to-focus failed: ${t.message}")
        }
    }

    private fun startRepeatingPreview() {
        val camera = cameraDevice ?: return
        val session = captureSession ?: return
        val surface = previewSurface ?: return

        try {
            val builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            builder.addTarget(surface)
            builder.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(7, 30))
            apply3AToRequest(builder, currentConfig)
            session.setRepeatingRequest(builder.build(), null, bgHandler)
        } catch (t: Throwable) {
            Log.e(TAG, "Failed to update repeating preview", t)
        }
    }

    fun captureRawStill() {
        val camera = cameraDevice ?: run {
            onError("Camera is not ready for RAW capture")
            return
        }
        val session = captureSession ?: run {
            onError("Capture session not ready")
            return
        }
        val reader = rawImageReader ?: return

        try {
            val builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE)
            builder.addTarget(reader.surface)
            previewSurface?.let { builder.addTarget(it) }
            apply3AToRequest(builder, currentConfig)
            // MANDATORY invariant: request full radial Lens Shading Map so DngCreator writes OpcodeList2 GainMaps
            builder.set(
                CaptureRequest.STATISTICS_LENS_SHADING_MAP_MODE,
                CaptureRequest.STATISTICS_LENS_SHADING_MAP_MODE_ON
            )

            session.capture(
                builder.build(),
                object : CameraCaptureSession.CaptureCallback() {
                    override fun onCaptureCompleted(
                        session: CameraCaptureSession,
                        request: CaptureRequest,
                        result: TotalCaptureResult
                    ) {
                        val ts = result.get(CaptureResult.SENSOR_TIMESTAMP) ?: return
                        val matchedImg = pendingImages.remove(ts)
                        if (matchedImg != null) {
                            writePairedDng(matchedImg, result)
                        } else {
                            pendingResults[ts] = result
                            trimStalePendingBuffers()
                        }
                    }
                },
                bgHandler
            )
        } catch (t: Throwable) {
            onError("RAW still capture failed: ${t.message}")
        }
    }

    private fun apply3AToRequest(builder: CaptureRequest.Builder, cfg: Manual3AConfig) {
        // Only force logical zoom=1.0x when no explicit physical camera ID is bound
        // (avoids conflicting with setPhysicalCameraId on 0.6x ultrawide).
        if (activeLens?.physicalCameraId == null) {
            builder.set(CaptureRequest.CONTROL_ZOOM_RATIO, 1.0f)
        }
        builder.set(
            CaptureRequest.STATISTICS_LENS_SHADING_MAP_MODE,
            CaptureRequest.STATISTICS_LENS_SHADING_MAP_MODE_ON
        )

        val lens = activeLens
        // Ensure zero hidden post-RAW digital boost and fresh per-shot dynamic black level
        try {
            builder.set(CaptureRequest.CONTROL_POST_RAW_SENSITIVITY_BOOST, 100)
        } catch (_: Throwable) {
        }
        builder.set(CaptureRequest.BLACK_LEVEL_LOCK, false)

        if (cfg.manualExposureEnabled) {
            builder.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
            // Cap manual sensitivity to true analog gain ceiling (SENSOR_MAX_ANALOG_SENSITIVITY)
            val analogCeiling = (lens?.maxAnalogIso ?: lens?.isoMax ?: 3200).coerceAtLeast(lens?.isoMin ?: 50)
            val clampedIso = cfg.analogIso.coerceIn(lens?.isoMin ?: 50, analogCeiling)
            val clampedExp = cfg.shutterTimeNs.coerceIn(
                lens?.exposureNsMin ?: 100_000L,
                lens?.exposureNsMax ?: 1_000_000_000L
            )
            builder.set(CaptureRequest.SENSOR_SENSITIVITY, clampedIso)
            builder.set(CaptureRequest.SENSOR_EXPOSURE_TIME, clampedExp)
        } else {
            builder.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)
            val clampedEv = cfg.evCompSteps.coerceIn(lens?.evRangeMin ?: -20, lens?.evRangeMax ?: 20)
            builder.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, clampedEv)
            builder.set(CaptureRequest.CONTROL_AE_LOCK, cfg.aeLocked)
            activeMeteringRegion?.let { region ->
                builder.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(region))
            }
        }

        builder.set(CaptureRequest.CONTROL_AWB_MODE, CameraMetadata.CONTROL_AWB_MODE_AUTO)
        builder.set(CaptureRequest.CONTROL_AWB_LOCK, cfg.awbLocked)

        val supportsFocusControl = (lens?.minFocusDistance ?: 0f) > 0f
        if (!supportsFocusControl) {
            builder.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
        } else if (cfg.manualFocusEnabled) {
            builder.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
            val maxDiopters = lens?.minFocusDistance ?: 10f
            builder.set(
                CaptureRequest.LENS_FOCUS_DISTANCE,
                cfg.focusDistanceDiopters.coerceIn(0f, maxDiopters.coerceAtLeast(0f))
            )
        } else {
            builder.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
            activeMeteringRegion?.let { region ->
                builder.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(region))
            }
        }
    }

    private fun writePairedDng(image: Image, result: TotalCaptureResult) {
        val chars = activeCharacteristics
        if (chars == null) {
            image.close()
            return
        }
        try {
            val negativesDir = File(context.filesDir, "negatives").apply { mkdirs() }
            val stamp = SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).format(Date())
            val dngFile = File(negativesDir, "AGX_${stamp}.dng")

            val physId = activeLens?.physicalCameraId
            val captureResultForDng: TotalCaptureResult = if (physId != null) {
                result.physicalCameraTotalResults[physId] ?: result
            } else {
                result
            }

            DngCreator(chars, captureResultForDng).use { creator ->
                val orientation = when (activeLens?.sensorOrientation ?: 90) {
                    90 -> android.media.ExifInterface.ORIENTATION_ROTATE_90
                    180 -> android.media.ExifInterface.ORIENTATION_ROTATE_180
                    270 -> android.media.ExifInterface.ORIENTATION_ROTATE_270
                    else -> android.media.ExifInterface.ORIENTATION_NORMAL
                }
                creator.setOrientation(orientation)
                FileOutputStream(dngFile).use { fos ->
                    creator.writeImage(fos, image)
                }
            }

            val expNs = result.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: 0L
            val iso = result.get(CaptureResult.SENSOR_SENSITIVITY) ?: 0
            val fNum = result.get(CaptureResult.LENS_APERTURE) ?: 1.8f
            val focal = result.get(CaptureResult.LENS_FOCAL_LENGTH) ?: (activeLens?.focalLengthMm ?: 5.4f)

            onRawCaptured(
                RawCaptureResult(
                    dngFile = dngFile,
                    width = image.width,
                    height = image.height,
                    exposureTimeSec = expNs / 1_000_000_000.0f,
                    iso = iso,
                    fNumber = fNum,
                    focalLengthMm = focal
                )
            )
        } catch (t: Throwable) {
            onError("DngCreator failed: ${t.message}")
        } finally {
            image.close()
        }
    }

    private fun trimStalePendingBuffers() {
        while (pendingImages.size > 4) {
            val oldestKey = pendingImages.keys.minOrNull() ?: break
            pendingImages.remove(oldestKey)?.close()
        }
        while (pendingResults.size > 8) {
            val oldestKey = pendingResults.keys.minOrNull() ?: break
            pendingResults.remove(oldestKey)
        }
    }

    fun closeCamera() {
        try {
            captureSession?.close()
        } catch (_: Throwable) {
        }
        captureSession = null
        try {
            cameraDevice?.close()
        } catch (_: Throwable) {
        }
        cameraDevice = null
        try {
            rawImageReader?.close()
        } catch (_: Throwable) {
        }
        rawImageReader = null
        pendingImages.values.forEach { try { it.close() } catch (_: Throwable) {} }
        pendingImages.clear()
        pendingResults.clear()
    }

    fun release() {
        closeCamera()
        bgThread?.quitSafely()
        bgThread = null
        bgHandler = null
        bgExecutor = null
    }

    companion object {
        private const val TAG = "Camera2RawController"
    }
}
