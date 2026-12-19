package com.agxdarkroom.ui.darkroom

import android.app.Application
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.ColorSpace
import android.net.Uri
import android.os.PowerManager
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.agxdarkroom.AgxDarkroomApp
import com.agxdarkroom.export.HeicBitDepthMode
import com.agxdarkroom.export.HeicP3Exporter
import com.agxdarkroom.export.JpegSrgbExporter
import com.agxdarkroom.nativebridge.AgxPipelineManager
import com.agxdarkroom.nativebridge.EmulsionMode
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.nativebridge.GpuPriority
import com.agxdarkroom.nativebridge.NativeDngMetadata
import com.agxdarkroom.nativebridge.NativeTileCallback
import com.agxdarkroom.nativebridge.OutputTarget
import com.agxdarkroom.nativebridge.RenderScale
import com.agxdarkroom.nativebridge.WbMode
import com.agxdarkroom.nativebridge.XRayStage
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.nio.ByteBuffer

data class DarkroomUiState(
    val controls: DarkroomControlsState = DarkroomControlsState(),
    val metadata: NativeDngMetadata? = null,
    val loadedFileName: String = "No DNG loaded",
    val primaryBitmap: Bitmap? = null,
    val splitRightMcBitmap: Bitmap? = null,
    val isRoi1To1Active: Boolean = false,
    val isLoadingDng: Boolean = false,
    val isRendering: Boolean = false,
    val isExporting: Boolean = false,
    val statusBanner: String? = null,
    val activeTileOverlay: ActiveTileOverlay? = null,
    val tileTimings: List<TileTimingSample> = emptyList(),
    val telemetry: TelemetrySummary = TelemetrySummary(),
    val pendingShareIntent: Intent? = null
)

class DarkroomViewModel(application: Application) : AndroidViewModel(application) {
    private val app = application as AgxDarkroomApp
    private val pipeline: AgxPipelineManager = app.pipelineManager
    private val powerManager = application.getSystemService(PowerManager::class.java)

    private val _uiState = MutableStateFlow(DarkroomUiState())
    val uiState: StateFlow<DarkroomUiState> = _uiState.asStateFlow()

    private var renderJob: Job? = null

    fun onDarkroomVisibilityChanged(visible: Boolean) {
        app.setForegroundDarkroomActive(visible)
        if (!visible) {
            pipeline.cancelCurrentRender()
            renderJob?.cancel()
        }
    }

    fun loadDngFromUri(uri: Uri) {
        viewModelScope.launch {
            _uiState.update { it.copy(isLoadingDng = true, statusBanner = "Importing DNG negative...") }
            val localFile = withContext(Dispatchers.IO) { copyUriToLocalDng(uri) }
            if (localFile == null) {
                _uiState.update {
                    it.copy(isLoadingDng = false, statusBanner = "Failed to read DNG from picker")
                }
                return@launch
            }
            loadDngFromPath(localFile.absolutePath, localFile.name)
        }
    }

    fun loadDngFromPath(path: String, displayName: String = File(path).name) {
        renderJob?.cancel()
        pipeline.cancelCurrentRender()
        viewModelScope.launch {
            _uiState.update {
                it.copy(
                    isLoadingDng = true,
                    statusBanner = "Running Pass 1 Calibration (GainMap + ACEScg)..."
                )
            }
            val meta = withContext(Dispatchers.IO) { pipeline.loadDng(path) }
            if (!meta.ok) {
                _uiState.update {
                    it.copy(isLoadingDng = false, statusBanner = "DNG Error: ${meta.error}")
                }
                return@launch
            }
            _uiState.update {
                it.copy(
                    isLoadingDng = false,
                    metadata = meta,
                    loadedFileName = displayName,
                    statusBanner = "${meta.width}x${meta.height} • ${meta.formatLabel} • GainMaps: ${meta.gainMapCount}"
                )
            }
            scheduleRender(debounceMs = 0L)
        }
    }

    fun loadSyntheticCalibrationChart() {
        renderJob?.cancel()
        pipeline.cancelCurrentRender()
        viewModelScope.launch {
            _uiState.update { it.copy(isLoadingDng = true, statusBanner = "Generating synthetic Bayer + GainMap chart...") }
            val meta = withContext(Dispatchers.IO) { pipeline.loadSyntheticNegative(1280, 960) }
            if (!meta.ok) {
                _uiState.update { it.copy(isLoadingDng = false, statusBanner = "Init error: ${meta.error}") }
                return@launch
            }
            _uiState.update {
                it.copy(
                    isLoadingDng = false,
                    metadata = meta,
                    loadedFileName = "Synthetic Bayer Chart",
                    statusBanner = "Loaded ${meta.width}x${meta.height} Synthetic Bayer CFA + GainMap"
                )
            }
            scheduleRender(debounceMs = 0L)
        }
    }

    fun updateControls(immediate: Boolean = false, transform: (DarkroomControlsState) -> DarkroomControlsState) {
        _uiState.update { s ->
            s.copy(controls = transform(s.controls).withClampedValues())
        }
        if (_uiState.value.metadata != null) {
            scheduleRender(debounceMs = if (immediate) 0L else 45L)
        }
    }

    fun selectStock(stock: FilmStock) = updateControls(immediate = true) { it.copy(stock = stock) }
    fun selectWbMode(mode: WbMode) = updateControls(immediate = true) { it.copy(wbMode = mode) }
    fun selectEmulsionMode(mode: EmulsionMode) = updateControls(immediate = true) { it.copy(emulsionMode = mode) }
    fun selectXRayStage(stage: XRayStage) = updateControls(immediate = true) { it.copy(xrayStage = stage) }
    fun selectCropFactor(cropFactor: Float) = updateControls(immediate = true) { it.copy(cropFactor = cropFactor) }
    fun cycleCropPreset() {
        val cur = _uiState.value.controls.cropFactor
        val next = when {
            cur < 1.15f -> com.agxdarkroom.camera.FocalLengthPreset.MM_28.cropFactor
            cur < 1.40f -> com.agxdarkroom.camera.FocalLengthPreset.MM_35.cropFactor
            cur < 1.90f -> com.agxdarkroom.camera.FocalLengthPreset.MM_50.cropFactor
            else -> com.agxdarkroom.camera.FocalLengthPreset.MM_23.cropFactor
        }
        selectCropFactor(next)
    }
    fun toggleSplitScreen(enabled: Boolean) = updateControls(immediate = true) { it.copy(splitScreenEnabled = enabled) }
    fun toggleHeicBitDepthMode() {
        _uiState.update { st ->
            val next = if (st.controls.heicBitDepthMode == HeicBitDepthMode.GALLERY_ZOOM_8BIT_P3) {
                HeicBitDepthMode.ARCHIVAL_10BIT_P3
            } else {
                HeicBitDepthMode.GALLERY_ZOOM_8BIT_P3
            }
            val hint = if (next == HeicBitDepthMode.GALLERY_ZOOM_8BIT_P3) {
                "HEIC Export: 8-bit Display P3 (Samsung Gallery full 1:1 pinch-to-zoom)"
            } else {
                "HEIC Export: 10-bit Display P3 Archival (Lightroom/Google Photos; Samsung Gallery limits 10b zoom)"
            }
            st.copy(controls = st.controls.copy(heicBitDepthMode = next), statusBanner = hint)
        }
    }
    fun updateSplitPosition(pos: Float) {
        _uiState.update { it.copy(controls = it.controls.copy(splitPosition = pos.coerceIn(0.05f, 0.95f))) }
    }

    fun updateZoomAndPan(zoomScale: Float, panNormX: Float, panNormY: Float) {
        val clampedZoom = zoomScale.coerceIn(1.0f, 4.0f)
        val wasRoi = _uiState.value.isRoi1To1Active
        val shouldUseRoi = clampedZoom >= 2.0f
        _uiState.update {
            it.copy(
                controls = it.controls.copy(
                    zoomScale = clampedZoom,
                    panNormX = panNormX.coerceIn(0f, 1f),
                    panNormY = panNormY.coerceIn(0f, 1f)
                ),
                isRoi1To1Active = shouldUseRoi
            )
        }
        if (_uiState.value.metadata != null && (shouldUseRoi || wasRoi)) {
            scheduleRender(debounceMs = 120L)
        }
    }

    private fun scheduleRender(debounceMs: Long) {
        renderJob?.cancel()
        pipeline.cancelCurrentRender()

        renderJob = viewModelScope.launch {
            if (debounceMs > 0L) delay(debounceMs)
            if (!isActive) return@launch

            val state = _uiState.value
            val meta = state.metadata ?: return@launch
            val controls = state.controls

            val useZoomRoi = controls.zoomScale >= 2.0f && !controls.splitScreenEnabled
            val useFocalCrop = !useZoomRoi && controls.cropFactor > 1.02f && !controls.splitScreenEnabled
            val scale = if (useZoomRoi || useFocalCrop) RenderScale.ROI_TILE_1TO1 else RenderScale.PROXY_2MP
            val roi = when {
                useZoomRoi -> DarkroomMath.computeRoiRect(
                    fullWidth = meta.width,
                    fullHeight = meta.height,
                    zoomScale = controls.zoomScale,
                    panNormX = controls.panNormX,
                    panNormY = controls.panNormY
                )
                useFocalCrop -> com.agxdarkroom.camera.CameraCoordinateMapper.computeCenteredCropRoi(
                    fullWidth = meta.width,
                    fullHeight = meta.height,
                    cropFactor = controls.cropFactor
                )
                else -> com.agxdarkroom.nativebridge.RoiRect()
            }

            _uiState.update {
                it.copy(
                    isRendering = true,
                    activeTileOverlay = null,
                    tileTimings = if (controls.emulsionMode == EmulsionMode.MONTE_CARLO || controls.splitScreenEnabled) {
                        emptyList()
                    } else {
                        it.tileTimings
                    }
                )
            }

            withContext(Dispatchers.IO) {
                if (controls.splitScreenEnabled) {
                    // Left side: fast Hybrid proxy
                    val hybridReq = controls.toRenderRequest(
                        emulsionOverride = EmulsionMode.HYBRID,
                        outputTarget = OutputTarget.DISPLAY_RGBA8,
                        renderScale = RenderScale.PROXY_2MP
                    )
                    val hybridRes = pipeline.render(hybridReq, GpuPriority.FOREGROUND_DARKROOM)
                    if (!isActive || hybridRes.cancelled) return@withContext
                    if (hybridRes.ok && hybridRes.rgba8 != null) {
                        val leftBmp = AgxPipelineManager.rgba8ToDisplayP3Bitmap(
                            hybridRes.rgba8, hybridRes.width, hybridRes.height, meta.orientation
                        )
                        _uiState.update { it.copy(primaryBitmap = leftBmp) }
                    }

                    // Right side: progressive 128x128 Monte Carlo
                    val mcReq = controls.toRenderRequest(
                        emulsionOverride = EmulsionMode.MONTE_CARLO,
                        outputTarget = OutputTarget.DISPLAY_RGBA8,
                        renderScale = RenderScale.PROXY_2MP
                    )
                    runRenderWithProgressiveTiles(mcReq, meta, targetSplitRight = true)
                } else {
                    val req = controls.toRenderRequest(
                        outputTarget = OutputTarget.DISPLAY_RGBA8,
                        renderScale = scale,
                        roi = roi
                    )
                    runRenderWithProgressiveTiles(req, meta, targetSplitRight = false)
                }
            }
        }
    }

    private fun runRenderWithProgressiveTiles(
        request: com.agxdarkroom.nativebridge.DarkroomRenderRequest,
        meta: NativeDngMetadata,
        targetSplitRight: Boolean
    ) {
        val orientation = meta.orientation
        val (workW, workH) = DarkroomMath.computeWorkingDimensions(
            fullWidth = meta.width,
            fullHeight = meta.height,
            renderScale = request.renderScale,
            roi = request.roi
        )
        val timings = mutableListOf<TileTimingSample>()
        val displayP3 = ColorSpace.get(ColorSpace.Named.DISPLAY_P3)
        // Allocate unrotated working canvas ONCE upfront so progressive tiles never wipe/reallocate
        val progressiveCanvas: Bitmap? = if (request.emulsionMode == EmulsionMode.MONTE_CARLO && workW > 0 && workH > 0) {
            Bitmap.createBitmap(workW, workH, Bitmap.Config.ARGB_8888, true, displayP3)
        } else {
            null
        }

        val tileCb = if (request.emulsionMode == EmulsionMode.MONTE_CARLO) {
            NativeTileCallback { tileX, tileY, tileW, tileH, completed, total, gpuMs, tileRgba8 ->
                timings.add(TileTimingSample(completed, tileX, tileY, tileW, tileH, gpuMs))
                val (avgMs, maxMs) = DarkroomMath.summarizeTileTimings(timings)
                val thermal = readThermalHeadroom()

                val safeWorkW = workW.coerceAtLeast(tileX + tileW)
                val safeWorkH = workH.coerceAtLeast(tileY + tileH)
                val overlay = DarkroomMath.transformTileOverlayForOrientation(
                    tileX = tileX,
                    tileY = tileY,
                    tileW = tileW,
                    tileH = tileH,
                    workW = safeWorkW,
                    workH = safeWorkH,
                    orientation = orientation,
                    completedTiles = completed,
                    totalTiles = total,
                    lastTileMs = gpuMs
                )

                val canvas = progressiveCanvas
                if (canvas != null && tileRgba8 != null && tileW > 0 && tileH > 0 &&
                    tileX + tileW <= canvas.width && tileY + tileH <= canvas.height &&
                    tileRgba8.size >= tileW * tileH * 4
                ) {
                    val tileBmp = Bitmap.createBitmap(tileW, tileH, Bitmap.Config.ARGB_8888, true, displayP3)
                    tileBmp.copyPixelsFromBuffer(ByteBuffer.wrap(tileRgba8))
                    val c = android.graphics.Canvas(canvas)
                    c.drawBitmap(tileBmp, tileX.toFloat(), tileY.toFloat(), null)
                    tileBmp.recycle()

                    val snapshot = canvas.copy(Bitmap.Config.ARGB_8888, false)
                    val oriented = AgxPipelineManager.applyExifOrientation(snapshot, orientation)
                    _uiState.update { st ->
                        st.copy(
                            primaryBitmap = if (targetSplitRight) st.primaryBitmap else oriented,
                            splitRightMcBitmap = if (targetSplitRight) oriented else st.splitRightMcBitmap,
                            activeTileOverlay = overlay,
                            tileTimings = timings.toList(),
                            telemetry = st.telemetry.copy(
                                tilesCompleted = completed,
                                avgTileMs = avgMs,
                                maxTileMs = maxMs,
                                thermalHeadroom = thermal
                            )
                        )
                    }
                } else {
                    _uiState.update { st ->
                        st.copy(
                            activeTileOverlay = overlay,
                            tileTimings = timings.toList(),
                            telemetry = st.telemetry.copy(
                                tilesCompleted = completed,
                                avgTileMs = avgMs,
                                maxTileMs = maxMs,
                                thermalHeadroom = thermal
                            )
                        )
                    }
                }
            }
        } else {
            null
        }

        val res = pipeline.render(request, GpuPriority.FOREGROUND_DARKROOM, tileCb)
        progressiveCanvas?.recycle()
        if (res.cancelled) {
            _uiState.update { it.copy(isRendering = false, activeTileOverlay = null) }
            return
        }

        if (res.ok && res.rgba8 != null && res.width > 0 && res.height > 0) {
            val bmp = AgxPipelineManager.rgba8ToDisplayP3Bitmap(res.rgba8, res.width, res.height, orientation)
            val (avgMs, maxMs) = DarkroomMath.summarizeTileTimings(timings)
            val thermal = readThermalHeadroom()
            _uiState.update { st ->
                st.copy(
                    primaryBitmap = if (targetSplitRight) st.primaryBitmap else bmp,
                    splitRightMcBitmap = if (targetSplitRight) bmp else st.splitRightMcBitmap,
                    isRendering = false,
                    activeTileOverlay = null,
                    telemetry = TelemetrySummary(
                        pass1Ms = res.pass1Ms,
                        pass2Ms = res.pass2Ms,
                        pass3Ms = res.pass3Ms,
                        pass4Ms = res.pass4Ms,
                        totalMs = res.totalMs,
                        tilesCompleted = res.tilesCompleted,
                        avgTileMs = avgMs,
                        maxTileMs = maxMs,
                        gpuName = res.gpuName,
                        thermalHeadroom = thermal
                    )
                )
            }
        } else {
            _uiState.update {
                it.copy(
                    isRendering = false,
                    activeTileOverlay = null,
                    statusBanner = "Render error: ${res.error}"
                )
            }
        }
    }

    fun exportHeicP3() {
        if (_uiState.value.metadata == null || _uiState.value.isExporting) return
        viewModelScope.launch {
            val mode = _uiState.value.controls.heicBitDepthMode
            val label = if (mode == HeicBitDepthMode.ARCHIVAL_10BIT_P3) {
                "10-bit Display P3 HEIC (Archival Main10)"
            } else {
                "8-bit Display P3 HEIC (Gallery Zoom)"
            }
            _uiState.update { it.copy(isExporting = true, statusBanner = "Exporting $label...") }
            val req = _uiState.value.controls.toRenderRequest()
            val crop = _uiState.value.controls.cropFactor
            val outcome = withContext(Dispatchers.IO) {
                HeicP3Exporter.exportFullResHeicP3(
                    context = app,
                    pipeline = pipeline,
                    request = req,
                    priority = GpuPriority.FOREGROUND_DARKROOM,
                    bitDepthMode = mode,
                    cropFactor = crop
                )
            }
            _uiState.update {
                it.copy(
                    isExporting = false,
                    statusBanner = if (outcome.ok) {
                        if (mode == HeicBitDepthMode.ARCHIVAL_10BIT_P3) {
                            "Saved 10b P3 Archival: ${outcome.displayName} (${outcome.byteSize / 1024} KB) • Use 8b for Samsung Gallery zoom"
                        } else {
                            "Saved 8b P3 HEIC (Gallery Zoom): ${outcome.displayName} (${outcome.byteSize / 1024} KB)"
                        }
                    } else {
                        "HEIC Export failed: ${outcome.error}"
                    }
                )
            }
        }
    }

    fun exportJpegSrgb(shareAfter: Boolean) {
        if (_uiState.value.metadata == null || _uiState.value.isExporting) return
        viewModelScope.launch {
            _uiState.update {
                it.copy(
                    isExporting = true,
                    statusBanner = if (shareAfter) "Preparing 8-bit sRGB JPEG to share..." else "Saving 8-bit sRGB JPEG..."
                )
            }
            val req = _uiState.value.controls.toRenderRequest()
            val crop = _uiState.value.controls.cropFactor
            val outcome = withContext(Dispatchers.IO) {
                if (shareAfter) {
                    JpegSrgbExporter.exportForShare(app, pipeline, req, cropFactor = crop)
                } else {
                    JpegSrgbExporter.exportToGallery(app, pipeline, req, cropFactor = crop)
                }
            }
            val shareIntent = if (shareAfter && outcome.ok && outcome.uri != null) {
                JpegSrgbExporter.buildShareIntent(outcome.uri, req.stock.displayName)
            } else {
                null
            }
            _uiState.update {
                it.copy(
                    isExporting = false,
                    pendingShareIntent = shareIntent,
                    statusBanner = if (outcome.ok) {
                        "sRGB JPEG ready: ${outcome.displayName} (${outcome.byteSize / 1024} KB)"
                    } else {
                        "JPEG Export failed: ${outcome.error}"
                    }
                )
            }
        }
    }

    fun clearPendingShareIntent() {
        _uiState.update { it.copy(pendingShareIntent = null) }
    }

    private fun readThermalHeadroom(): Float = try {
        powerManager?.getThermalHeadroom(5) ?: 0f
    } catch (_: Throwable) {
        0f
    }

    private fun copyUriToLocalDng(uri: Uri): File? {
        return try {
            val dir = File(app.cacheDir, "picked_dngs").apply { mkdirs() }
            val target = File(dir, "picked_${System.currentTimeMillis()}.dng")
            app.contentResolver.openInputStream(uri)?.use { input ->
                target.outputStream().use { output -> input.copyTo(output) }
            } ?: return null
            target
        } catch (_: Throwable) {
            null
        }
    }

    override fun onCleared() {
        app.setForegroundDarkroomActive(false)
        super.onCleared()
    }
}
