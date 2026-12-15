package com.agxdarkroom.data

import android.content.Context
import com.agxdarkroom.nativebridge.FilmStock

data class PurgePolicySettings(
    val autoPurgeDays: Int = 14,       // 0 = disabled, 7, 14, or 30
    val maxStorageCapMb: Int = 2048    // 0 = unlimited, otherwise MB cap for unpinned DNGs
)

/**
 * Pure testable selection logic for Auto-Purge of unpinned DNG negatives.
 * Gallery HEIC/JPEG exports are NEVER touched; only private Vault DNGs are eligible.
 */
object AutoPurgePolicy {
    fun selectPurgeCandidates(
        negatives: List<NegativeEntity>,
        nowMs: Long,
        settings: PurgePolicySettings
    ): List<NegativeEntity> {
        val toPurge = linkedSetOf<Long>()
        val unpinnedOldestFirst = negatives
            .filter { !it.isPinned }
            .sortedBy { it.capturedAtMs }

        if (settings.autoPurgeDays > 0) {
            val cutoffMs = nowMs - settings.autoPurgeDays.toLong() * 24L * 60L * 60L * 1000L
            for (neg in unpinnedOldestFirst) {
                if (neg.capturedAtMs < cutoffMs) {
                    toPurge.add(neg.id)
                }
            }
        }

        if (settings.maxStorageCapMb > 0) {
            val capBytes = settings.maxStorageCapMb.toLong() * 1024L * 1024L
            var remainingBytes = negatives
                .filter { it.id !in toPurge }
                .sumOf { it.fileSizeBytes.coerceAtLeast(0L) }

            for (neg in unpinnedOldestFirst) {
                if (remainingBytes <= capBytes) break
                if (neg.id !in toPurge) {
                    toPurge.add(neg.id)
                    remainingBytes -= neg.fileSizeBytes.coerceAtLeast(0L)
                }
            }
        }

        return negatives.filter { it.id in toPurge }
    }
}

class VaultPreferences(context: Context) {
    private val prefs = context.getSharedPreferences("agx_darkroom_prefs", Context.MODE_PRIVATE)

    var autoDevelopEnabled: Boolean
        get() = prefs.getBoolean(KEY_AUTO_DEVELOP, true) // Default ON per spec
        set(value) = prefs.edit().putBoolean(KEY_AUTO_DEVELOP, value).apply()

    var activeStock: FilmStock
        get() = FilmStock.fromId(prefs.getInt(KEY_ACTIVE_STOCK, FilmStock.PORTRA_400.id))
        set(value) = prefs.edit().putInt(KEY_ACTIVE_STOCK, value.id).apply()

    var purgePolicy: PurgePolicySettings
        get() = PurgePolicySettings(
            autoPurgeDays = prefs.getInt(KEY_PURGE_DAYS, 14),
            maxStorageCapMb = prefs.getInt(KEY_PURGE_CAP_MB, 2048)
        )
        set(value) = prefs.edit()
            .putInt(KEY_PURGE_DAYS, value.autoPurgeDays)
            .putInt(KEY_PURGE_CAP_MB, value.maxStorageCapMb)
            .apply()

    companion object {
        private const val KEY_AUTO_DEVELOP = "auto_develop_enabled"
        private const val KEY_ACTIVE_STOCK = "active_stock_id"
        private const val KEY_PURGE_DAYS = "auto_purge_days"
        private const val KEY_PURGE_CAP_MB = "auto_purge_cap_mb"
    }
}
