package com.agxdarkroom.ui.camera

import android.content.Context
import android.hardware.camera2.CameraManager
import android.opengl.GLSurfaceView
import android.view.Surface
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import com.agxdarkroom.AgxDarkroomApp
import com.agxdarkroom.camera.Camera2RawController
import com.agxdarkroom.camera.FocalLengthPreset
import com.agxdarkroom.camera.Manual3AConfig
import com.agxdarkroom.camera.RawLensDiscovery
import com.agxdarkroom.camera.VerifiedRawLens
import com.agxdarkroom.camera.ViewfinderGlRenderer
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.ui.theme.AgxColors
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.pow
import kotlin.math.roundToInt

@Composable
fun CameraViewfinderScreen(
    hasCameraPermission: Boolean,
    onRequestCameraPermission: () -> Unit
) {
    val context = LocalContext.current
    val app = context.applicationContext as AgxDarkroomApp
    val scope = rememberCoroutineScope()

    var lenses by remember { mutableStateOf<List<VerifiedRawLens>>(emptyList()) }
    var selectedLens by remember { mutableStateOf<VerifiedRawLens?>(null) }
    var cropFactor by remember { mutableFloatStateOf(FocalLengthPreset.DEFAULT_35MM_CROP) }
    var activeStock by remember { mutableStateOf(app.preferences.activeStock) }
    var autoDevelopOn by remember { mutableStateOf(app.preferences.autoDevelopEnabled) }
    var manualDrawerOpen by remember { mutableStateOf(false) }
    var manual3A by remember { mutableStateOf(Manual3AConfig()) }
    var focusPeakingOn by remember { mutableStateOf(false) }
    var statusText by remember { mutableStateOf("Ready • Strict RAW-Only Capture") }
    var focusReticle by remember { mutableStateOf<Offset?>(null) }
    var shutterFlash by remember { mutableStateOf(false) }
    var lutBakeMs by remember { mutableFloatStateOf(0f) }

    var glViewRef by remember { mutableStateOf<GLSurfaceView?>(null) }
    var previewSurface by remember { mutableStateOf<Surface?>(null) }

    val renderer = remember {
        ViewfinderGlRenderer(
            onSurfaceReady = { surface -> previewSurface = surface },
            onFrameAvailableCallback = { glViewRef?.requestRender() }
        )
    }

    val controller = remember {
        Camera2RawController(
            context = context,
            onRawCaptured = { capture ->
                val activeCrop = cropFactor
                scope.launch(Dispatchers.IO) {
                    app.vaultRepository.recordCapturedNegative(capture, activeStock, cropFactor = activeCrop)
                    withContext(Dispatchers.Main) {
                        val focalTag = if (selectedLens?.label == "1x") {
                            FocalLengthPreset.formatEquivMm(activeCrop)
                        } else {
                            "${"%.1f".format(activeCrop)}x"
                        }
                        statusText = if (autoDevelopOn) {
                            "RAW saved ($focalTag) • Auto-Developing ${activeStock.shortName} P3 HEIC..."
                        } else {
                            "RAW saved to Virtual Roll ($focalTag • ${capture.width}x${capture.height})"
                        }
                    }
                }
            },
            onError = { err -> statusText = err },
            onPreviewGeometryChanged = { w, h, orient ->
                renderer.setPreviewGeometry(w, h, orient)
                glViewRef?.requestRender()
            }
        )
    }

    // Discover strict RAW-only lenses (excludes 3x telephoto)
    LaunchedEffect(hasCameraPermission) {
        if (hasCameraPermission) {
            val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
            val found = RawLensDiscovery.discoverVerifiedRawLenses(cm)
            lenses = found
            if (selectedLens == null) {
                selectedLens = found.firstOrNull { it.label == "1x" } ?: found.firstOrNull()
            }
        }
    }

    // Open Camera2 when both permission + lens + GL SurfaceTexture are ready
    LaunchedEffect(hasCameraPermission, selectedLens, previewSurface) {
        val lens = selectedLens
        val surf = previewSurface
        if (hasCameraPermission && lens != null && surf != null) {
            // Default rear 1x to classic 35mm framing (1.52x non-destructive RAW crop); 1.0x on 0.6x/Front
            cropFactor = if (lens.label == "1x") FocalLengthPreset.DEFAULT_35MM_CROP else 1.0f
            controller.openLens(lens, surf)
            statusText = "${lens.label} (${FocalLengthPreset.formatEquivMm(cropFactor)}) RAW • ${lens.rawMaxWidth}x${lens.rawMaxHeight}"
        }
    }

    LaunchedEffect(cropFactor) {
        renderer.digitalZoomFactor = cropFactor
        glViewRef?.requestRender()
    }

    // Auto-bake 33x33x33 3D LUT directly from Vulkan Pass 3A+4 on stock change
    LaunchedEffect(activeStock) {
        app.preferences.activeStock = activeStock
        val lut = withContext(Dispatchers.IO) {
            app.pipelineManager.bakeViewfinderLut3D(activeStock, 0f)
        }
        lutBakeMs = lut.gpuDurationMs
        renderer.updateBakedLut3D(lut)
        glViewRef?.requestRender()
    }

    LaunchedEffect(manual3A) {
        controller.updateManual3A(manual3A)
    }

    LaunchedEffect(focusPeakingOn, manual3A.manualFocusEnabled) {
        renderer.focusPeakingEnabled = focusPeakingOn && manual3A.manualFocusEnabled
        glViewRef?.requestRender()
    }

    DisposableEffect(Unit) {
        onDispose {
            controller.release()
            renderer.release()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(AgxColors.PureBlack)
    ) {
        // Top Viewfinder Bar
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 8.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column {
                Text(
                    text = statusText,
                    style = MaterialTheme.typography.labelMedium,
                    color = AgxColors.WarmWhite
                )
                Text(
                    text = "33³ LUT ${"%.1f".format(lutBakeMs)}ms • ${if (autoDevelopOn) "Auto-Develop HEIC" else "Virtual Film Roll"}",
                    style = MaterialTheme.typography.labelSmall,
                    color = AgxColors.MutedText
                )
            }
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(6.dp))
                        .background(if (autoDevelopOn) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                        .border(1.dp, AgxColors.BorderSubtle, RoundedCornerShape(6.dp))
                        .clickable {
                            autoDevelopOn = !autoDevelopOn
                            app.preferences.autoDevelopEnabled = autoDevelopOn
                        }
                        .padding(horizontal = 8.dp, vertical = 5.dp)
                ) {
                    Text(
                        text = if (autoDevelopOn) "AUTO-DEV ON" else "VIRTUAL ROLL",
                        color = if (autoDevelopOn) AgxColors.PureBlack else AgxColors.WarmWhite,
                        fontSize = 10.sp,
                        fontWeight = FontWeight.Bold
                    )
                }
                IconButton(onClick = { manualDrawerOpen = !manualDrawerOpen }) {
                    Icon(
                        Icons.Default.Tune,
                        contentDescription = "Manual 3A Drawer",
                        tint = if (manualDrawerOpen) AgxColors.AmberSafelight else AgxColors.WarmWhite
                    )
                }
            }
        }

        // Live 30fps OpenGL ES 3.0 Viewfinder Canvas
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f)
                .background(AgxColors.PureBlack)
                .pointerInput(hasCameraPermission) {
                    detectTransformGestures { _, _, zoom, _ ->
                        if (!hasCameraPermission) return@detectTransformGestures
                        if (kotlin.math.abs(zoom - 1f) > 0.002f) {
                            cropFactor = (cropFactor * zoom).coerceIn(1.0f, 3.0f)
                        }
                    }
                }
                .pointerInput(hasCameraPermission) {
                    detectTapGestures { offset ->
                        if (!hasCameraPermission) {
                            onRequestCameraPermission()
                            return@detectTapGestures
                        }
                        val previewPt = renderer.mapTapToPreviewNorm(
                            tapX = offset.x,
                            tapY = offset.y,
                            viewW = size.width,
                            viewH = size.height
                        ) ?: return@detectTapGestures
                        focusReticle = offset
                        controller.triggerTapToFocusAndMeter(previewPt.x, previewPt.y)
                        scope.launch {
                            delay(1200)
                            focusReticle = null
                        }
                    }
                },
            contentAlignment = Alignment.Center
        ) {
            if (hasCameraPermission) {
                AndroidView(
                    modifier = Modifier.fillMaxSize(),
                    factory = { ctx ->
                        GLSurfaceView(ctx).apply {
                            setEGLContextClientVersion(3)
                            setRenderer(renderer)
                            renderMode = GLSurfaceView.RENDERMODE_WHEN_DIRTY
                            glViewRef = this
                        }
                    }
                )
            } else {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Text("Camera permission required for RAW viewfinder", color = AgxColors.MutedText)
                    Spacer(Modifier.height(8.dp))
                    Text(
                        "GRANT CAMERA PERMISSION",
                        color = AgxColors.AmberSafelight,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier
                            .clickable { onRequestCameraPermission() }
                            .padding(12.dp)
                    )
                }
            }

            // Tap-to-focus / meter reticle
            val reticle = focusReticle
            if (reticle != null) {
                val halfPx = with(LocalDensity.current) { 30.dp.toPx() }
                Box(
                    modifier = Modifier
                        .align(Alignment.TopStart)
                        .offset {
                            IntOffset(
                                (reticle.x - halfPx).roundToInt(),
                                (reticle.y - halfPx).roundToInt()
                            )
                        }
                        .size(60.dp)
                        .border(2.dp, AgxColors.AmberSafelight, RoundedCornerShape(4.dp))
                )
            }

            if (shutterFlash) {
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .background(AgxColors.PureBlack.copy(alpha = 0.65f))
                )
            }

            // Focal-Length Crop Pills (23mm / 28mm / 35mm default / 50mm) + Verified RAW Lens Pills
            Column(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .padding(bottom = 10.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                if (selectedLens?.label == "1x" || lenses.isEmpty()) {
                    Row(
                        modifier = Modifier
                            .clip(RoundedCornerShape(18.dp))
                            .background(AgxColors.PureBlack.copy(alpha = 0.72f))
                            .border(1.dp, AgxColors.BorderSubtle, RoundedCornerShape(18.dp))
                            .padding(horizontal = 6.dp, vertical = 4.dp),
                        horizontalArrangement = Arrangement.spacedBy(5.dp)
                    ) {
                        FocalLengthPreset.entries.forEach { preset ->
                            val isSel = kotlin.math.abs(cropFactor - preset.cropFactor) < 0.08f
                            Box(
                                modifier = Modifier
                                    .clip(CircleShape)
                                    .background(if (isSel) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                                    .clickable { cropFactor = preset.cropFactor }
                                    .padding(horizontal = 10.dp, vertical = 5.dp)
                            ) {
                                Text(
                                    text = preset.label,
                                    color = if (isSel) AgxColors.PureBlack else AgxColors.WarmWhite,
                                    fontSize = 10.sp,
                                    fontWeight = FontWeight.Bold
                                )
                            }
                        }
                    }
                }

                if (lenses.size > 1) {
                    Row(
                        modifier = Modifier
                            .clip(RoundedCornerShape(20.dp))
                            .background(AgxColors.PureBlack.copy(alpha = 0.72f))
                            .border(1.dp, AgxColors.BorderSubtle, RoundedCornerShape(20.dp))
                            .padding(horizontal = 6.dp, vertical = 4.dp),
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        lenses.forEach { lens ->
                            val isSel = selectedLens?.stableKey == lens.stableKey
                            Box(
                                modifier = Modifier
                                    .clip(CircleShape)
                                    .background(if (isSel) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                                    .clickable { selectedLens = lens }
                                    .padding(horizontal = 12.dp, vertical = 6.dp)
                            ) {
                                Text(
                                    text = lens.label,
                                    color = if (isSel) AgxColors.PureBlack else AgxColors.WarmWhite,
                                    fontSize = 11.sp,
                                    fontWeight = FontWeight.Bold
                                )
                            }
                        }
                    }
                }
            }
        }

        // Collapsible Manual 3A Drawer (Shutter, Analog ISO, Manual Focus + Sobel Peaking, AE/AWB Lock)
        AnimatedVisibility(visible = manualDrawerOpen) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .background(AgxColors.SurfaceCard)
                    .border(1.dp, AgxColors.BorderSubtle)
                    .padding(horizontal = 12.dp, vertical = 8.dp)
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Manual Exposure (Shutter/ISO)", color = AgxColors.WarmWhite, fontSize = 12.sp)
                    Switch(
                        checked = manual3A.manualExposureEnabled,
                        onCheckedChange = { manual3A = manual3A.copy(manualExposureEnabled = it) },
                        colors = SwitchDefaults.colors(checkedTrackColor = AgxColors.AmberSafelight)
                    )
                }
                if (manual3A.manualExposureEnabled) {
                    // Shutter speed in log2 space: 1/4000s (-12) .. 1/2s (-1)
                    var shutterExp by remember { mutableFloatStateOf(-6f) }
                    val shutterSec = 2.0.pow(shutterExp.toDouble())
                    Text(
                        "Shutter: 1/${(1.0 / shutterSec).roundToInt()} s",
                        color = AgxColors.MutedText,
                        fontSize = 11.sp
                    )
                    Slider(
                        value = shutterExp,
                        onValueChange = {
                            shutterExp = it
                            manual3A = manual3A.copy(
                                shutterTimeNs = (2.0.pow(it.toDouble()) * 1_000_000_000.0).toLong()
                            )
                        },
                        valueRange = -12f..-1f,
                        colors = SliderDefaults.colors(thumbColor = AgxColors.AmberSafelight, activeTrackColor = AgxColors.AmberSafelight)
                    )

                    val isoMin = (selectedLens?.isoMin ?: 50).toFloat()
                    val isoMax = (selectedLens?.isoMax ?: 3200).toFloat()
                    Text("Analog ISO: ${manual3A.analogIso}", color = AgxColors.MutedText, fontSize = 11.sp)
                    Slider(
                        value = manual3A.analogIso.toFloat().coerceIn(isoMin, isoMax),
                        onValueChange = { manual3A = manual3A.copy(analogIso = it.roundToInt()) },
                        valueRange = isoMin..isoMax,
                        colors = SliderDefaults.colors(thumbColor = AgxColors.AmberSafelight, activeTrackColor = AgxColors.AmberSafelight)
                    )
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Manual Focus + Sobel Peaking", color = AgxColors.WarmWhite, fontSize = 12.sp)
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(4.dp))
                                .background(if (focusPeakingOn) AgxColors.AmberSafelight else AgxColors.ElevatedDark)
                                .clickable { focusPeakingOn = !focusPeakingOn }
                                .padding(horizontal = 8.dp, vertical = 4.dp)
                        ) {
                            Text(
                                "PEAK",
                                color = if (focusPeakingOn) AgxColors.PureBlack else AgxColors.MutedText,
                                fontSize = 10.sp,
                                fontWeight = FontWeight.Bold
                            )
                        }
                        Switch(
                            checked = manual3A.manualFocusEnabled,
                            onCheckedChange = { enabled ->
                                manual3A = manual3A.copy(manualFocusEnabled = enabled)
                                if (enabled) focusPeakingOn = true
                            },
                            colors = SwitchDefaults.colors(checkedTrackColor = AgxColors.AmberSafelight)
                        )
                    }
                }
                if (manual3A.manualFocusEnabled) {
                    val maxDiopters = (selectedLens?.minFocusDistance ?: 10f).coerceAtLeast(1f)
                    Text(
                        "Focus Distance: ${"%.2f".format(manual3A.focusDistanceDiopters)} D (0 = ∞)",
                        color = AgxColors.MutedText,
                        fontSize = 11.sp
                    )
                    Slider(
                        value = manual3A.focusDistanceDiopters.coerceIn(0f, maxDiopters),
                        onValueChange = { manual3A = manual3A.copy(focusDistanceDiopters = it) },
                        valueRange = 0f..maxDiopters,
                        colors = SliderDefaults.colors(thumbColor = AgxColors.AmberSafelight, activeTrackColor = AgxColors.AmberSafelight)
                    )
                }

                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(4.dp))
                            .background(if (manual3A.aeLocked) AgxColors.AmberSafelight else AgxColors.ElevatedDark)
                            .clickable { manual3A = manual3A.copy(aeLocked = !manual3A.aeLocked) }
                            .padding(horizontal = 10.dp, vertical = 5.dp)
                    ) {
                        Text(
                            "AE LOCK",
                            color = if (manual3A.aeLocked) AgxColors.PureBlack else AgxColors.WarmWhite,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold
                        )
                    }
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(4.dp))
                            .background(if (manual3A.awbLocked) AgxColors.AmberSafelight else AgxColors.ElevatedDark)
                            .clickable { manual3A = manual3A.copy(awbLocked = !manual3A.awbLocked) }
                            .padding(horizontal = 10.dp, vertical = 5.dp)
                    ) {
                        Text(
                            "AWB LOCK",
                            color = if (manual3A.awbLocked) AgxColors.PureBlack else AgxColors.WarmWhite,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold
                        )
                    }
                }
            }
        }

        // Bottom Point-and-Shoot Deck: EV Comp [-20, 20], Film Roll Selector, Tactile Shutter
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .background(AgxColors.ElevatedDark)
                .padding(horizontal = 12.dp, vertical = 8.dp),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            if (!manual3A.manualExposureEnabled) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(
                        text = "EV %+.1f".format(manual3A.evCompSteps / 10.0f),
                        style = MaterialTheme.typography.labelSmall,
                        color = AgxColors.AmberSafelight,
                        modifier = Modifier.padding(end = 8.dp)
                    )
                    Slider(
                        value = manual3A.evCompSteps.toFloat(),
                        onValueChange = { manual3A = manual3A.copy(evCompSteps = it.roundToInt()) },
                        valueRange = -20f..20f,
                        modifier = Modifier.weight(1f).height(26.dp),
                        colors = SliderDefaults.colors(
                            thumbColor = AgxColors.AmberSafelight,
                            activeTrackColor = AgxColors.AmberSafelight,
                            inactiveTrackColor = AgxColors.BorderSubtle
                        )
                    )
                }
            }

            // Active Film Stock Roll Selector
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState())
                    .padding(vertical = 4.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                FilmStock.entries.forEach { stock ->
                    val selected = stock == activeStock
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(6.dp))
                            .background(if (selected) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                            .clickable { activeStock = stock }
                            .padding(horizontal = 10.dp, vertical = 5.dp)
                    ) {
                        Text(
                            text = stock.shortName,
                            color = if (selected) AgxColors.PureBlack else AgxColors.WarmWhite,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.SemiBold
                        )
                    }
                }
            }

            Spacer(Modifier.height(6.dp))

            // Tactile Shutter Button
            Box(
                modifier = Modifier
                    .size(68.dp)
                    .clip(CircleShape)
                    .border(3.dp, AgxColors.WarmWhite, CircleShape)
                    .padding(5.dp)
                    .clip(CircleShape)
                    .background(AgxColors.AmberSafelight)
                    .clickable {
                        if (!hasCameraPermission) {
                            onRequestCameraPermission()
                        } else {
                            shutterFlash = true
                            controller.captureRawStill()
                            scope.launch {
                                delay(120)
                                shutterFlash = false
                            }
                        }
                    },
                contentAlignment = Alignment.Center
            ) {
                Text("RAW", color = AgxColors.PureBlack, fontWeight = FontWeight.Bold, fontSize = 12.sp)
            }
        }
    }
}
