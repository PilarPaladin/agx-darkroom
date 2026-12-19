package com.agxdarkroom.data

import android.content.Context
import android.graphics.Bitmap
import androidx.work.CoroutineWorker
import androidx.work.WorkerParameters
import com.agxdarkroom.AgxDarkroomApp
import com.agxdarkroom.export.HeicP3Exporter
import com.agxdarkroom.nativebridge.AgxPipelineManager
import com.agxdarkroom.nativebridge.DarkroomRenderRequest
import com.agxdarkroom.nativebridge.EmulsionMode
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.nativebridge.GpuPriority
import com.agxdarkroom.nativebridge.OutputTarget
import com.agxdarkroom.nativebridge.RenderScale
import java.io.File
import java.io.FileOutputStream

/**
 * Background WorkManager worker for Auto-Develop (Hybrid -> 10-bit Display P3 HEIC to Gallery)
 * and Virtual Film Roll fast thumbnails.
 * Strictly yields the Vulkan GPU whenever foreground Darkroom is active!
 */
class AutoDevelopWorker(
    appContext: Context,
    params: WorkerParameters
) : CoroutineWorker(appContext, params) {

    override suspend fun doWork(): Result {
        val app = applicationContext as? AgxDarkroomApp ?: return Result.failure()
        val bgPipeline = app.backgroundPipelineManager
        val dao = app.database.negativeDao()

        // Yield GPU immediately when user is inside foreground Darkroom
        if (app.pipelineManager.isForegroundActive() || bgPipeline.isForegroundActive()) {
            return Result.retry()
        }

        val negativeId = inputData.getLong(KEY_NEGATIVE_ID, -1L)
        if (negativeId <= 0L) return Result.failure()
        val thumbnailOnly = inputData.getBoolean(KEY_THUMBNAIL_ONLY, false)

        val entity = dao.getById(negativeId) ?: return Result.success()
        val dngFile = File(entity.dngPath)
        if (!dngFile.exists()) return Result.failure()

        val loadMeta = bgPipeline.loadDng(dngFile.absolutePath)
        if (!loadMeta.ok) {
            dao.updateDevelopResult(negativeId, NegativeEntity.STATUS_FAILED, null, null)
            return Result.failure()
        }

        val stock = FilmStock.fromId(entity.stockId)
        val baseRequest = DarkroomRenderRequest(
            stock = stock,
            emulsionMode = EmulsionMode.HYBRID,
            outputTarget = OutputTarget.DISPLAY_RGBA8,
            renderScale = RenderScale.PROXY_2MP
        )

        // Generate fast Vault thumbnail first
        val thumbResult = bgPipeline.render(baseRequest, priority = GpuPriority.BACKGROUND_AUTODEVELOP)
        if (thumbResult.cancelled || app.pipelineManager.isForegroundActive() || bgPipeline.isForegroundActive()) {
            return Result.retry()
        }

        var thumbPath: String? = null
        if (thumbResult.ok && thumbResult.rgba8 != null && thumbResult.width > 0 && thumbResult.height > 0) {
            val bmp = AgxPipelineManager.rgba8ToDisplayP3Bitmap(
                thumbResult.rgba8, thumbResult.width, thumbResult.height, loadMeta.orientation
            )
            val thumbDir = File(applicationContext.filesDir, "thumbnails").apply { mkdirs() }
            val thumbFile = File(thumbDir, "thumb_${negativeId}.jpg")
            FileOutputStream(thumbFile).use { fos ->
                bmp.compress(Bitmap.CompressFormat.JPEG, 82, fos)
            }
            bmp.recycle()
            thumbPath = thumbFile.absolutePath
            dao.updateThumbnail(negativeId, thumbPath)
        }

        if (thumbnailOnly) {
            dao.updateDevelopResult(negativeId, NegativeEntity.STATUS_VIRTUAL_ROLL, null, thumbPath)
            return Result.success()
        }

        // Check foreground yield again before full-res Display P3 HEIC export (8b Gallery-zoom default)
        if (app.pipelineManager.isForegroundActive() || bgPipeline.isForegroundActive()) {
            return Result.retry()
        }

        val exportOutcome = HeicP3Exporter.exportFullResHeicP3(
            context = applicationContext,
            pipeline = bgPipeline,
            request = baseRequest,
            priority = GpuPriority.BACKGROUND_AUTODEVELOP,
            bitDepthMode = com.agxdarkroom.export.HeicBitDepthMode.GALLERY_ZOOM_8BIT_P3,
            cropFactor = entity.cropFactor
        )

        if (app.pipelineManager.isForegroundActive() || bgPipeline.isForegroundActive()) {
            return Result.retry()
        }

        return if (exportOutcome.ok) {
            dao.updateDevelopResult(
                id = negativeId,
                status = NegativeEntity.STATUS_DEVELOPED,
                heicUri = exportOutcome.uri?.toString(),
                thumbPath = thumbPath
            )
            Result.success()
        } else {
            dao.updateDevelopResult(negativeId, NegativeEntity.STATUS_FAILED, null, thumbPath)
            Result.retry()
        }
    }

    companion object {
        const val KEY_NEGATIVE_ID = "negative_id"
        const val KEY_THUMBNAIL_ONLY = "thumbnail_only"
    }
}
