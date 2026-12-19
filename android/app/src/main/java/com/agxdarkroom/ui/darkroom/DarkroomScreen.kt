package com.agxdarkroom.ui.darkroom

import android.content.Intent
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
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
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Compare
import androidx.compose.material.icons.filled.FolderOpen
import androidx.compose.material.icons.filled.Layers
import androidx.compose.material.icons.filled.SaveAlt
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.automirrored.filled.ShowChart
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.FilterChipDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.agxdarkroom.export.HeicBitDepthMode
import com.agxdarkroom.nativebridge.EmulsionMode
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.nativebridge.WbMode
import com.agxdarkroom.nativebridge.XRayStage
import com.agxdarkroom.ui.theme.AgxColors
import kotlin.math.min
import kotlin.math.roundToInt

@Composable
fun DarkroomScreen(viewModel: DarkroomViewModel) {
    val state by viewModel.uiState.collectAsState()
    val context = LocalContext.current

    var showTelemetryPanel by remember { mutableStateOf(false) }
    var showXRayBar by remember { mutableStateOf(false) }

    val dngPicker = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.OpenDocument()
    ) { uri ->
        if (uri != null) {
            viewModel.loadDngFromUri(uri)
        }
    }

    LaunchedEffect(state.pendingShareIntent) {
        val intent = state.pendingShareIntent
        if (intent != null) {
            context.startActivity(Intent.createChooser(intent, "Share 8-bit sRGB JPEG"))
            viewModel.clearPendingShareIntent()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(AgxColors.PureBlack)
    ) {
        // Top Action Bar
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 8.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.weight(1f)) {
                IconButton(onClick = { dngPicker.launch(arrayOf("*/*")) }) {
                    Icon(Icons.Default.FolderOpen, contentDescription = "Open DNG", tint = AgxColors.AmberSafelight)
                }
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = state.loadedFileName,
                        style = MaterialTheme.typography.titleMedium,
                        color = AgxColors.WarmWhite,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                    Text(
                        text = state.statusBanner ?: "Pick a DNG negative or load calibration chart",
                        style = MaterialTheme.typography.labelSmall,
                        color = AgxColors.MutedText,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                IconButton(onClick = { showXRayBar = !showXRayBar }) {
                    Icon(
                        Icons.Default.Layers,
                        contentDescription = "Pipeline X-Ray",
                        tint = if (state.controls.xrayStage != XRayStage.FINAL || showXRayBar) AgxColors.AmberSafelight else AgxColors.MutedText
                    )
                }
                IconButton(onClick = { viewModel.toggleSplitScreen(!state.controls.splitScreenEnabled) }) {
                    Icon(
                        Icons.Default.Compare,
                        contentDescription = "Split Wipe Hybrid vs MC",
                        tint = if (state.controls.splitScreenEnabled) AgxColors.AmberSafelight else AgxColors.MutedText
                    )
                }
                IconButton(onClick = { showTelemetryPanel = !showTelemetryPanel }) {
                    Icon(
                        Icons.AutoMirrored.Filled.ShowChart,
                        contentDescription = "GPU Tile Telemetry",
                        tint = if (showTelemetryPanel) AgxColors.AmberSafelight else AgxColors.MutedText
                    )
                }
            }
        }

        // Optional Pipeline X-Ray Strip
        AnimatedVisibility(visible = showXRayBar) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState())
                    .padding(horizontal = 12.dp, vertical = 2.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                XRayStage.entries.forEach { stage ->
                    val selected = state.controls.xrayStage == stage
                    FilterChip(
                        selected = selected,
                        onClick = { viewModel.selectXRayStage(stage) },
                        label = { Text(stage.label, fontSize = 11.sp) },
                        colors = FilterChipDefaults.filterChipColors(
                            selectedContainerColor = AgxColors.AmberSafelight,
                            selectedLabelColor = AgxColors.PureBlack,
                            containerColor = AgxColors.SurfaceCard,
                            labelColor = AgxColors.WarmWhite
                        )
                    )
                }
            }
        }

        // Viewport Canvas (Display P3 + Split-Screen Wipe + Live 128x128 MC Tile Overlay + Pinch-to-1:1 ROI)
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f)
                .background(AgxColors.PureBlack)
                .pointerInput(state.controls.splitScreenEnabled) {
                    if (state.controls.splitScreenEnabled) {
                        detectHorizontalDragGestures { change, _ ->
                            change.consume()
                            val norm = (change.position.x / size.width.toFloat()).coerceIn(0.05f, 0.95f)
                            viewModel.updateSplitPosition(norm)
                        }
                    } else {
                        detectTransformGestures { _, pan, zoom, _ ->
                            val newZoom = (state.controls.zoomScale * zoom).coerceIn(1.0f, 4.0f)
                            val dx = if (size.width > 0) -pan.x / (size.width * newZoom) else 0f
                            val dy = if (size.height > 0) -pan.y / (size.height * newZoom) else 0f
                            viewModel.updateZoomAndPan(
                                zoomScale = newZoom,
                                panNormX = state.controls.panNormX + dx,
                                panNormY = state.controls.panNormY + dy
                            )
                        }
                    }
                },
            contentAlignment = Alignment.Center
        ) {
            val leftBmp = state.primaryBitmap
            val rightBmp = state.splitRightMcBitmap
            if (leftBmp != null) {
                Canvas(modifier = Modifier.fillMaxSize()) {
                    val imgW = leftBmp.width.toFloat()
                    val imgH = leftBmp.height.toFloat()
                    val scale = min(size.width / imgW, size.height / imgH)
                    val dstW = (imgW * scale).roundToInt()
                    val dstH = (imgH * scale).roundToInt()
                    val offX = ((size.width - dstW) * 0.5f).roundToInt()
                    val offY = ((size.height - dstH) * 0.5f).roundToInt()

                    if (state.controls.splitScreenEnabled) {
                        val splitX = size.width * state.controls.splitPosition
                        clipRect(left = 0f, top = 0f, right = splitX, bottom = size.height) {
                            drawImage(
                                image = leftBmp.asImageBitmap(),
                                dstOffset = IntOffset(offX, offY),
                                dstSize = IntSize(dstW, dstH)
                            )
                        }
                        val rightImage = rightBmp ?: leftBmp
                        clipRect(left = splitX, top = 0f, right = size.width, bottom = size.height) {
                            drawImage(
                                image = rightImage.asImageBitmap(),
                                dstOffset = IntOffset(offX, offY),
                                dstSize = IntSize(dstW, dstH)
                            )
                        }
                        // Split-Screen amber wipe divider line
                        drawLine(
                            color = AgxColors.AmberSafelight,
                            start = Offset(splitX, 0f),
                            end = Offset(splitX, size.height),
                            strokeWidth = 3f
                        )
                    } else {
                        drawImage(
                            image = leftBmp.asImageBitmap(),
                            dstOffset = IntOffset(offX, offY),
                            dstSize = IntSize(dstW, dstH)
                        )
                    }

                    // Live Progressive 128x128 Monte Carlo Tile Overlay
                    val tile = state.activeTileOverlay
                    if (tile != null && tile.frameWidth > 0 && tile.frameHeight > 0) {
                        val tx = offX + (tile.tileX.toFloat() / tile.frameWidth) * dstW
                        val ty = offY + (tile.tileY.toFloat() / tile.frameHeight) * dstH
                        val tw = (tile.tileW.toFloat() / tile.frameWidth) * dstW
                        val th = (tile.tileH.toFloat() / tile.frameHeight) * dstH
                        drawRect(
                            color = AgxColors.AmberSafelight,
                            topLeft = Offset(tx, ty),
                            size = Size(tw, th),
                            style = Stroke(width = 3f)
                        )
                    }
                }
            } else {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Text(
                        "AgX DARKROOM",
                        color = AgxColors.AmberSafelight,
                        style = MaterialTheme.typography.labelMedium
                    )
                    Spacer(Modifier.height(8.dp))
                    Text(
                        "Open a Bayer CFA or Samsung DNG 1.7 JPEG-XL negative",
                        color = AgxColors.MutedText,
                        style = MaterialTheme.typography.bodySmall
                    )
                    Spacer(Modifier.height(12.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                        TextButton(onClick = { dngPicker.launch(arrayOf("*/*")) }) {
                            Text("OPEN DNG", color = AgxColors.AmberSafelight)
                        }
                        TextButton(onClick = { viewModel.loadSyntheticCalibrationChart() }) {
                            Text("LOAD CALIBRATION CHART", color = AgxColors.WarmWhite)
                        }
                    }
                }
            }

            // Status Badges Overlay
            if (state.controls.splitScreenEnabled) {
                Row(
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .fillMaxWidth()
                        .padding(8.dp),
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    OverlayBadge("HYBRID 3A")
                    OverlayBadge("MONTE CARLO 3B")
                }
            } else if (state.isRoi1To1Active) {
                Box(modifier = Modifier.align(Alignment.TopStart).padding(8.dp)) {
                    OverlayBadge("1:1 FULL-RES ROI (${"%.1f".format(state.controls.zoomScale)}x)")
                }
            }

            state.activeTileOverlay?.let { tile ->
                Box(modifier = Modifier.align(Alignment.BottomCenter).padding(8.dp)) {
                    OverlayBadge(
                        "MC 128x128 Tile ${tile.completedTiles}/${tile.totalTiles} • ${"%.1f".format(tile.lastTileMs)} ms"
                    )
                }
            }

            if (state.isLoadingDng || state.isExporting) {
                CircularProgressIndicator(
                    color = AgxColors.AmberSafelight,
                    modifier = Modifier.size(36.dp)
                )
            }
        }

        // Collapsible Per-Tile GPU ms & PowerManager Thermal Headroom Chart
        AnimatedVisibility(visible = showTelemetryPanel) {
            TelemetryChartCard(
                telemetry = state.telemetry,
                tileTimings = state.tileTimings
            )
        }

        // Bottom Ergonomic Darkroom Control Deck
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .background(AgxColors.ElevatedDark)
                .border(1.dp, AgxColors.BorderSubtle)
                .padding(horizontal = 12.dp, vertical = 8.dp)
                .verticalScroll(rememberScrollState())
        ) {
            // Row 1: Emulsion Engine + WB Mode + Export Buttons
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    CompactToggleChip(
                        label = "Hybrid",
                        selected = state.controls.emulsionMode == EmulsionMode.HYBRID,
                        onClick = { viewModel.selectEmulsionMode(EmulsionMode.HYBRID) }
                    )
                    CompactToggleChip(
                        label = "Monte Carlo",
                        selected = state.controls.emulsionMode == EmulsionMode.MONTE_CARLO,
                        onClick = { viewModel.selectEmulsionMode(EmulsionMode.MONTE_CARLO) }
                    )
                }
                Row(horizontalArrangement = Arrangement.spacedBy(5.dp), verticalAlignment = Alignment.CenterVertically) {
                    val cropLabel = com.agxdarkroom.camera.FocalLengthPreset.formatEquivMm(state.controls.cropFactor)
                    CompactToggleChip(
                        label = cropLabel,
                        selected = state.controls.cropFactor > 1.02f,
                        accent = AgxColors.AmberSafelight,
                        onClick = { viewModel.cycleCropPreset() }
                    )
                    val is10b = state.controls.heicBitDepthMode == HeicBitDepthMode.ARCHIVAL_10BIT_P3
                    CompactToggleChip(
                        label = if (is10b) "10b" else "8b",
                        selected = true,
                        accent = if (is10b) AgxColors.CyanAccent else AgxColors.AmberDim,
                        onClick = { viewModel.toggleHeicBitDepthMode() }
                    )
                    CompactToggleChip(
                        label = "P3 HEIC",
                        selected = false,
                        accent = AgxColors.AmberSafelight,
                        onClick = { viewModel.exportHeicP3() }
                    )
                    IconButton(
                        onClick = { viewModel.exportJpegSrgb(shareAfter = false) },
                        modifier = Modifier.size(32.dp)
                    ) {
                        Icon(Icons.Default.SaveAlt, contentDescription = "Save sRGB JPEG", tint = AgxColors.WarmWhite)
                    }
                    IconButton(
                        onClick = { viewModel.exportJpegSrgb(shareAfter = true) },
                        modifier = Modifier.size(32.dp)
                    ) {
                        Icon(Icons.Default.Share, contentDescription = "Share sRGB JPEG", tint = AgxColors.AmberSafelight)
                    }
                }
            }

            Spacer(Modifier.height(6.dp))

            // Row 2: 5 Film Stocks Strip
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                FilmStock.entries.forEach { stock ->
                    val selected = state.controls.stock == stock
                    Column(
                        modifier = Modifier
                            .clip(RoundedCornerShape(6.dp))
                            .background(if (selected) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                            .border(
                                1.dp,
                                if (selected) AgxColors.AmberSafelight else AgxColors.BorderSubtle,
                                RoundedCornerShape(6.dp)
                            )
                            .clickable { viewModel.selectStock(stock) }
                            .padding(horizontal = 10.dp, vertical = 6.dp)
                    ) {
                        Text(
                            text = stock.shortName,
                            color = if (selected) AgxColors.PureBlack else AgxColors.WarmWhite,
                            fontWeight = FontWeight.SemiBold,
                            fontSize = 12.sp
                        )
                        Text(
                            text = "${stock.nativeKelvin}K • ISO ${stock.iso}",
                            color = if (selected) AgxColors.PureBlack.copy(alpha = 0.75f) else AgxColors.MutedText,
                            fontSize = 9.sp
                        )
                    }
                }
            }

            Spacer(Modifier.height(6.dp))

            // Row 3: WB Mode Toggle (Assisted Stock-Native vs Pure Analog + CMY Enlarger)
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                CompactToggleChip(
                    label = "Assisted WB (${state.controls.stock.nativeKelvin}K)",
                    selected = state.controls.wbMode == WbMode.ASSISTED_STOCK_NATIVE,
                    onClick = { viewModel.selectWbMode(WbMode.ASSISTED_STOCK_NATIVE) },
                    modifier = Modifier.weight(1f)
                )
                CompactToggleChip(
                    label = "Pure Analog + CMY Enlarger",
                    selected = state.controls.wbMode == WbMode.PURE_ANALOG_ENLARGER,
                    onClick = { viewModel.selectWbMode(WbMode.PURE_ANALOG_ENLARGER) },
                    modifier = Modifier.weight(1f)
                )
            }

            Spacer(Modifier.height(4.dp))

            // Core Darkroom Sliders
            DarkroomSlider(
                label = "Push/Pull EV",
                valueText = "%+.2f EV".format(state.controls.exposureEv),
                value = state.controls.exposureEv,
                range = -3.0f..3.0f,
                onValueChange = { v -> viewModel.updateControls { it.copy(exposureEv = v) } }
            )
            DarkroomSlider(
                label = "Halation",
                valueText = "${(state.controls.halationStrength * 100).roundToInt()}%",
                value = state.controls.halationStrength,
                range = 0.0f..2.0f,
                onValueChange = { v -> viewModel.updateControls { it.copy(halationStrength = v) } }
            )
            DarkroomSlider(
                label = "Grain",
                valueText = "${(state.controls.grainStrength * 100).roundToInt()}%",
                value = state.controls.grainStrength,
                range = 0.0f..2.0f,
                onValueChange = { v -> viewModel.updateControls { it.copy(grainStrength = v) } }
            )

            // Conditional WB / Enlarger Sliders
            if (state.controls.wbMode == WbMode.ASSISTED_STOCK_NATIVE) {
                DarkroomSlider(
                    label = "Temp Shift",
                    valueText = "%+.0f K".format(state.controls.tempShiftK),
                    value = state.controls.tempShiftK,
                    range = -2500f..2500f,
                    onValueChange = { v -> viewModel.updateControls { it.copy(tempShiftK = v) } }
                )
                DarkroomSlider(
                    label = "Tint Shift",
                    valueText = "%+.2f".format(state.controls.tintShift),
                    value = state.controls.tintShift,
                    range = -1.0f..1.0f,
                    onValueChange = { v -> viewModel.updateControls { it.copy(tintShift = v) } }
                )
            } else {
                DarkroomSlider(
                    label = "Enlarger Cyan (C)",
                    valueText = "%+.2f".format(state.controls.enlargerC),
                    value = state.controls.enlargerC,
                    range = -1.0f..1.0f,
                    activeColor = AgxColors.CyanAccent,
                    onValueChange = { v -> viewModel.updateControls { it.copy(enlargerC = v) } }
                )
                DarkroomSlider(
                    label = "Enlarger Magenta (M)",
                    valueText = "%+.2f".format(state.controls.enlargerM),
                    value = state.controls.enlargerM,
                    range = -1.0f..1.0f,
                    activeColor = AgxColors.MagentaAccent,
                    onValueChange = { v -> viewModel.updateControls { it.copy(enlargerM = v) } }
                )
                DarkroomSlider(
                    label = "Enlarger Yellow (Y)",
                    valueText = "%+.2f".format(state.controls.enlargerY),
                    value = state.controls.enlargerY,
                    range = -1.0f..1.0f,
                    activeColor = AgxColors.YellowAccent,
                    onValueChange = { v -> viewModel.updateControls { it.copy(enlargerY = v) } }
                )
            }
        }
    }
}

@Composable
private fun OverlayBadge(text: String) {
    Text(
        text = text,
        color = AgxColors.WarmWhite,
        style = MaterialTheme.typography.labelSmall,
        modifier = Modifier
            .clip(RoundedCornerShape(4.dp))
            .background(AgxColors.PureBlack.copy(alpha = 0.78f))
            .border(1.dp, AgxColors.AmberDim, RoundedCornerShape(4.dp))
            .padding(horizontal = 8.dp, vertical = 3.dp)
    )
}

@Composable
private fun CompactToggleChip(
    label: String,
    selected: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    accent: Color = AgxColors.AmberSafelight
) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(6.dp))
            .background(if (selected) accent else AgxColors.SurfaceCard)
            .border(1.dp, if (selected) accent else AgxColors.BorderSubtle, RoundedCornerShape(6.dp))
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
        contentAlignment = Alignment.Center
    ) {
        Text(
            text = label,
            color = if (selected) AgxColors.PureBlack else AgxColors.WarmWhite,
            fontSize = 11.sp,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis
        )
    }
}

@Composable
private fun DarkroomSlider(
    label: String,
    valueText: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    onValueChange: (Float) -> Unit,
    activeColor: Color = AgxColors.AmberSafelight
) {
    Column(modifier = Modifier.fillMaxWidth()) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Text(label, color = AgxColors.MutedText, fontSize = 11.sp)
            Text(valueText, color = AgxColors.WarmWhite, style = MaterialTheme.typography.labelSmall)
        }
        Slider(
            value = value,
            onValueChange = onValueChange,
            valueRange = range,
            modifier = Modifier.height(28.dp),
            colors = SliderDefaults.colors(
                thumbColor = activeColor,
                activeTrackColor = activeColor,
                inactiveTrackColor = AgxColors.BorderSubtle
            )
        )
    }
}

@Composable
private fun TelemetryChartCard(
    telemetry: TelemetrySummary,
    tileTimings: List<TileTimingSample>
) {
    val thermalColor = when {
        telemetry.thermalHeadroom >= 0.85f -> AgxColors.ThermalHot
        telemetry.thermalHeadroom >= 0.65f -> AgxColors.ThermalWarn
        else -> AgxColors.ThermalOk
    }
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(AgxColors.SurfaceCard)
            .border(1.dp, AgxColors.BorderSubtle)
            .padding(horizontal = 12.dp, vertical = 8.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Text(
                text = "GPU: ${telemetry.gpuName.ifBlank { "Vulkan 1.3" }} • Total ${"%.1f".format(telemetry.totalMs)} ms",
                style = MaterialTheme.typography.labelSmall,
                color = AgxColors.WarmWhite
            )
            Text(
                text = "Thermal Headroom: ${"%.2f".format(telemetry.thermalHeadroom)}",
                style = MaterialTheme.typography.labelSmall,
                color = thermalColor
            )
        }
        Text(
            text = "P1 ${"%.1f".format(telemetry.pass1Ms)}ms | P2 ${"%.1f".format(telemetry.pass2Ms)}ms | P3 ${"%.1f".format(telemetry.pass3Ms)}ms | P4 ${"%.1f".format(telemetry.pass4Ms)}ms | MC Tiles: ${telemetry.tilesCompleted} (avg ${"%.1f".format(telemetry.avgTileMs)}ms)",
            style = MaterialTheme.typography.labelSmall,
            color = AgxColors.MutedText
        )
        if (tileTimings.isNotEmpty()) {
            Spacer(Modifier.height(6.dp))
            Canvas(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(42.dp)
                    .background(AgxColors.PureBlack)
            ) {
                val maxMs = (tileTimings.maxOfOrNull { it.gpuDurationMs } ?: 1f).coerceAtLeast(1f)
                val count = tileTimings.size.coerceAtMost(96)
                val slice = tileTimings.takeLast(count)
                val barW = (size.width / count.toFloat()).coerceAtLeast(2f)
                slice.forEachIndexed { idx, sample ->
                    val frac = (sample.gpuDurationMs / maxMs).coerceIn(0.05f, 1f)
                    val h = frac * size.height
                    drawRect(
                        color = if (sample.gpuDurationMs > 30f) AgxColors.ThermalWarn else AgxColors.AmberSafelight,
                        topLeft = Offset(idx * barW, size.height - h),
                        size = Size((barW - 1f).coerceAtLeast(1f), h)
                    )
                }
            }
        }
    }
}
