package com.agxdarkroom.ui.vault

import android.content.Intent
import android.graphics.BitmapFactory
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.DeleteOutline
import androidx.compose.material.icons.filled.PushPin
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.outlined.PushPin
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.agxdarkroom.AgxDarkroomApp
import com.agxdarkroom.data.NegativeEntity
import com.agxdarkroom.data.PurgePolicySettings
import com.agxdarkroom.export.JpegSrgbExporter
import com.agxdarkroom.nativebridge.DarkroomRenderRequest
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.ui.theme.AgxColors
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

@Composable
fun VaultScreen(
    onOpenInDarkroom: (NegativeEntity) -> Unit
) {
    val context = LocalContext.current
    val app = context.applicationContext as AgxDarkroomApp
    val scope = rememberCoroutineScope()
    val negatives by app.vaultRepository.observeNegatives().collectAsState(initial = emptyList())

    var showPurgeDialog by remember { mutableStateOf(false) }
    var statusMessage by remember { mutableStateOf<String?>(null) }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(AgxColors.PureBlack)
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 10.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column {
                Text(
                    "NEGATIVE VAULT",
                    color = AgxColors.WarmWhite,
                    style = MaterialTheme.typography.titleMedium
                )
                val totalMb = negatives.sumOf { it.fileSizeBytes } / (1024f * 1024f)
                Text(
                    text = statusMessage ?: "${negatives.size} DNGs • ${"%.1f".format(totalMb)} MB private storage",
                    color = AgxColors.MutedText,
                    style = MaterialTheme.typography.labelSmall
                )
            }
            IconButton(onClick = { showPurgeDialog = true }) {
                Icon(Icons.Default.Settings, contentDescription = "Auto-Purge Policy", tint = AgxColors.AmberSafelight)
            }
        }

        if (negatives.isEmpty()) {
            Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Text(
                    "No RAW negatives in Vault yet.\nCapture with the Camera tab to start a roll.",
                    color = AgxColors.MutedText,
                    style = MaterialTheme.typography.bodySmall
                )
            }
        } else {
            LazyVerticalGrid(
                columns = GridCells.Fixed(2),
                contentPadding = PaddingValues(8.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp),
                modifier = Modifier.fillMaxSize()
            ) {
                items(negatives, key = { it.id }) { neg ->
                    VaultNegativeCard(
                        entity = neg,
                        onOpen = { onOpenInDarkroom(neg) },
                        onTogglePin = {
                            scope.launch(Dispatchers.IO) {
                                app.vaultRepository.togglePin(neg.id, neg.isPinned)
                            }
                        },
                        onShareJpeg = {
                            scope.launch {
                                statusMessage = "Encoding 8-bit sRGB JPEG for share..."
                                val outcome = withContext(Dispatchers.IO) {
                                    val load = app.backgroundPipelineManager.loadDng(neg.dngPath)
                                    if (!load.ok) {
                                        return@withContext null
                                    }
                                    val req = DarkroomRenderRequest(stock = FilmStock.fromId(neg.stockId))
                                    JpegSrgbExporter.exportForShare(context, app.backgroundPipelineManager, req)
                                }
                                if (outcome != null && outcome.ok && outcome.uri != null) {
                                    val intent = JpegSrgbExporter.buildShareIntent(
                                        outcome.uri,
                                        FilmStock.fromId(neg.stockId).displayName
                                    )
                                    context.startActivity(Intent.createChooser(intent, "Share sRGB JPEG"))
                                    statusMessage = "Shared ${outcome.displayName}"
                                } else {
                                    statusMessage = "JPEG Share failed: ${outcome?.error ?: "Could not load DNG"}"
                                }
                            }
                        },
                        onDelete = {
                            scope.launch(Dispatchers.IO) {
                                app.vaultRepository.deleteNegative(neg)
                            }
                        }
                    )
                }
            }
        }
    }

    if (showPurgeDialog) {
        AutoPurgePolicyDialog(
            initial = app.preferences.purgePolicy,
            onDismiss = { showPurgeDialog = false },
            onSave = { policy ->
                app.preferences.purgePolicy = policy
                showPurgeDialog = false
                statusMessage = "Auto-Purge: ${if (policy.autoPurgeDays == 0) "Off" else "${policy.autoPurgeDays}d"} • Cap ${policy.maxStorageCapMb} MB"
            },
            onRunNow = { policy ->
                app.preferences.purgePolicy = policy
                showPurgeDialog = false
                scope.launch {
                    val removed = withContext(Dispatchers.IO) { app.vaultRepository.runAutoPurgeNow() }
                    statusMessage = "Purged $removed unpinned DNG(s); Gallery exports retained"
                }
            }
        )
    }
}

@Composable
private fun VaultNegativeCard(
    entity: NegativeEntity,
    onOpen: () -> Unit,
    onTogglePin: () -> Unit,
    onShareJpeg: () -> Unit,
    onDelete: () -> Unit
) {
    val stock = FilmStock.fromId(entity.stockId)
    val thumbBmp = remember(entity.thumbnailPath) {
        entity.thumbnailPath?.let { path ->
            val f = File(path)
            if (f.exists()) BitmapFactory.decodeFile(path) else null
        }
    }

    Column(
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(AgxColors.SurfaceCard)
            .border(
                1.dp,
                if (entity.isPinned) AgxColors.AmberSafelight else AgxColors.BorderSubtle,
                RoundedCornerShape(8.dp)
            )
            .clickable(onClick = onOpen)
    ) {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .aspectRatio(4f / 3f)
                .background(AgxColors.PureBlack),
            contentAlignment = Alignment.Center
        ) {
            if (thumbBmp != null) {
                Image(
                    bitmap = thumbBmp.asImageBitmap(),
                    contentDescription = stock.displayName,
                    contentScale = ContentScale.Crop,
                    modifier = Modifier.fillMaxSize()
                )
            } else {
                Text("DNG RAW", color = AgxColors.MutedText, style = MaterialTheme.typography.labelMedium)
            }

            // Status pill
            val badgeText = when (entity.autoDevelopStatus) {
                NegativeEntity.STATUS_DEVELOPED -> "P3 HEIC"
                NegativeEntity.STATUS_PENDING -> "DEV..."
                NegativeEntity.STATUS_FAILED -> "RETRY"
                else -> "ROLL"
            }
            Text(
                text = badgeText,
                color = AgxColors.PureBlack,
                fontSize = 9.sp,
                fontWeight = FontWeight.Bold,
                modifier = Modifier
                    .align(Alignment.TopStart)
                    .padding(6.dp)
                    .clip(RoundedCornerShape(4.dp))
                    .background(AgxColors.AmberSafelight)
                    .padding(horizontal = 5.dp, vertical = 2.dp)
            )
        }

        Column(modifier = Modifier.padding(8.dp)) {
            Text(stock.shortName, color = AgxColors.WarmWhite, fontSize = 12.sp, fontWeight = FontWeight.SemiBold)
            Text(
                "${entity.width}x${entity.height} • ${entity.fileSizeBytes / (1024 * 1024)} MB",
                color = AgxColors.MutedText,
                fontSize = 10.sp
            )
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                IconButton(onClick = onTogglePin, modifier = Modifier.size(32.dp)) {
                    Icon(
                        imageVector = if (entity.isPinned) Icons.Filled.PushPin else Icons.Outlined.PushPin,
                        contentDescription = "Pin negative",
                        tint = if (entity.isPinned) AgxColors.AmberSafelight else AgxColors.MutedText,
                        modifier = Modifier.size(18.dp)
                    )
                }
                IconButton(onClick = onShareJpeg, modifier = Modifier.size(32.dp)) {
                    Icon(
                        Icons.Default.Share,
                        contentDescription = "Share sRGB JPEG",
                        tint = AgxColors.WarmWhite,
                        modifier = Modifier.size(18.dp)
                    )
                }
                IconButton(onClick = onDelete, modifier = Modifier.size(32.dp)) {
                    Icon(
                        Icons.Default.DeleteOutline,
                        contentDescription = "Delete DNG",
                        tint = AgxColors.MutedText,
                        modifier = Modifier.size(18.dp)
                    )
                }
            }
        }
    }
}

@Composable
private fun AutoPurgePolicyDialog(
    initial: PurgePolicySettings,
    onDismiss: () -> Unit,
    onSave: (PurgePolicySettings) -> Unit,
    onRunNow: (PurgePolicySettings) -> Unit
) {
    var days by remember { mutableStateOf(initial.autoPurgeDays) }
    var capMb by remember { mutableStateOf(initial.maxStorageCapMb) }

    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = AgxColors.ElevatedDark,
        title = { Text("Vault Auto-Purge Policy", color = AgxColors.WarmWhite) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(
                    "Automatically purges unpinned private DNGs while retaining all Gallery HEIC/JPEG exports.",
                    color = AgxColors.MutedText,
                    fontSize = 12.sp
                )
                Text("Max Age (Days)", color = AgxColors.WarmWhite, fontSize = 12.sp)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf(0 to "Off", 7 to "7d", 14 to "14d", 30 to "30d").forEach { (d, label) ->
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(6.dp))
                                .background(if (days == d) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                                .clickable { days = d }
                                .padding(horizontal = 10.dp, vertical = 6.dp)
                        ) {
                            Text(
                                label,
                                color = if (days == d) AgxColors.PureBlack else AgxColors.WarmWhite,
                                fontSize = 11.sp,
                                fontWeight = FontWeight.Bold
                            )
                        }
                    }
                }
                Spacer(Modifier.height(4.dp))
                Text("Storage Cap", color = AgxColors.WarmWhite, fontSize = 12.sp)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf(1024 to "1 GB", 2048 to "2 GB", 4096 to "4 GB", 0 to "No Cap").forEach { (mb, label) ->
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(6.dp))
                                .background(if (capMb == mb) AgxColors.AmberSafelight else AgxColors.SurfaceCard)
                                .clickable { capMb = mb }
                                .padding(horizontal = 10.dp, vertical = 6.dp)
                        ) {
                            Text(
                                label,
                                color = if (capMb == mb) AgxColors.PureBlack else AgxColors.WarmWhite,
                                fontSize = 11.sp,
                                fontWeight = FontWeight.Bold
                            )
                        }
                    }
                }
            }
        },
        confirmButton = {
            Row {
                TextButton(onClick = { onRunNow(PurgePolicySettings(days, capMb)) }) {
                    Text("PURGE NOW", color = AgxColors.MutedText)
                }
                TextButton(onClick = { onSave(PurgePolicySettings(days, capMb)) }) {
                    Text("SAVE", color = AgxColors.AmberSafelight)
                }
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text("CANCEL", color = AgxColors.MutedText)
            }
        }
    )
}
