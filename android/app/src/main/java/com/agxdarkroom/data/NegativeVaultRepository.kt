package com.agxdarkroom.data

import android.content.Context
import androidx.work.BackoffPolicy
import androidx.work.ExistingPeriodicWorkPolicy
import androidx.work.OneTimeWorkRequestBuilder
import androidx.work.PeriodicWorkRequestBuilder
import androidx.work.WorkManager
import androidx.work.workDataOf
import com.agxdarkroom.camera.RawCaptureResult
import com.agxdarkroom.nativebridge.FilmStock
import kotlinx.coroutines.flow.Flow
import java.io.File
import java.util.concurrent.TimeUnit

class NegativeVaultRepository(
    private val context: Context,
    private val dao: NegativeDao,
    val preferences: VaultPreferences
) {
    fun observeNegatives(): Flow<List<NegativeEntity>> = dao.observeAll()

    suspend fun getNegativeById(id: Long): NegativeEntity? = dao.getById(id)

    suspend fun recordCapturedNegative(
        capture: RawCaptureResult,
        stock: FilmStock,
        cropFactor: Float = 1.0f
    ): Long {
        val autoDevelop = preferences.autoDevelopEnabled
        val entity = NegativeEntity(
            dngPath = capture.dngFile.absolutePath,
            capturedAtMs = System.currentTimeMillis(),
            stockId = stock.id,
            width = capture.width,
            height = capture.height,
            exposureTimeSec = capture.exposureTimeSec,
            iso = capture.iso,
            fNumber = capture.fNumber,
            focalLengthMm = capture.focalLengthMm,
            cropFactor = cropFactor.coerceIn(1.0f, 4.0f),
            fileSizeBytes = capture.dngFile.length(),
            isPinned = false,
            autoDevelopStatus = if (autoDevelop) {
                NegativeEntity.STATUS_PENDING
            } else {
                NegativeEntity.STATUS_VIRTUAL_ROLL
            }
        )
        val id = dao.insert(entity)
        enqueueAutoDevelop(id, autoDevelopOnlyThumbnail = !autoDevelop)
        return id
    }

    suspend fun importExternalDng(
        dngFile: File,
        stock: FilmStock,
        width: Int = 0,
        height: Int = 0
    ): Long {
        val entity = NegativeEntity(
            dngPath = dngFile.absolutePath,
            capturedAtMs = System.currentTimeMillis(),
            stockId = stock.id,
            width = width,
            height = height,
            fileSizeBytes = dngFile.length(),
            isPinned = true,
            autoDevelopStatus = NegativeEntity.STATUS_VIRTUAL_ROLL
        )
        return dao.insert(entity)
    }

    fun enqueueAutoDevelop(negativeId: Long, autoDevelopOnlyThumbnail: Boolean = false) {
        val request = OneTimeWorkRequestBuilder<AutoDevelopWorker>()
            .setInputData(
                workDataOf(
                    AutoDevelopWorker.KEY_NEGATIVE_ID to negativeId,
                    AutoDevelopWorker.KEY_THUMBNAIL_ONLY to autoDevelopOnlyThumbnail
                )
            )
            .setBackoffCriteria(BackoffPolicy.EXPONENTIAL, 5, TimeUnit.SECONDS)
            .build()
        WorkManager.getInstance(context).enqueue(request)
    }

    fun schedulePeriodicAutoPurge() {
        val request = PeriodicWorkRequestBuilder<AutoPurgeWorker>(12, TimeUnit.HOURS).build()
        WorkManager.getInstance(context).enqueueUniquePeriodicWork(
            AUTO_PURGE_WORK_NAME,
            ExistingPeriodicWorkPolicy.KEEP,
            request
        )
    }

    suspend fun togglePin(id: Long, currentlyPinned: Boolean) {
        dao.setPinned(id, !currentlyPinned)
    }

    suspend fun deleteNegative(entity: NegativeEntity) {
        runCatching { File(entity.dngPath).delete() }
        entity.thumbnailPath?.let { runCatching { File(it).delete() } }
        dao.deleteById(entity.id)
    }

    suspend fun runAutoPurgeNow(): Int {
        val all = dao.getAllSync()
        val candidates = AutoPurgePolicy.selectPurgeCandidates(
            negatives = all,
            nowMs = System.currentTimeMillis(),
            settings = preferences.purgePolicy
        )
        for (neg in candidates) {
            deleteNegative(neg)
        }
        return candidates.size
    }

    companion object {
        private const val AUTO_PURGE_WORK_NAME = "agx_vault_auto_purge"
    }
}
