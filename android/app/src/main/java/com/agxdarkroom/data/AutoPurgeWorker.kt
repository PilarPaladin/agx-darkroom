package com.agxdarkroom.data

import android.content.Context
import androidx.work.CoroutineWorker
import androidx.work.WorkerParameters
import com.agxdarkroom.AgxDarkroomApp

/**
 * Periodic WorkManager job that enforces configurable 7/14/30-day or storage-cap auto-purge
 * on unpinned private Vault DNGs while leaving exported Gallery HEIC/JPEG files untouched.
 */
class AutoPurgeWorker(
    appContext: Context,
    params: WorkerParameters
) : CoroutineWorker(appContext, params) {

    override suspend fun doWork(): Result {
        val app = applicationContext as? AgxDarkroomApp ?: return Result.failure()
        app.vaultRepository.runAutoPurgeNow()
        return Result.success()
    }
}
