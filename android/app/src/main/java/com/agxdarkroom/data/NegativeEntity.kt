package com.agxdarkroom.data

import androidx.room.Entity
import androidx.room.PrimaryKey

@Entity(tableName = "negatives")
data class NegativeEntity(
    @PrimaryKey(autoGenerate = true) val id: Long = 0,
    val dngPath: String,
    val thumbnailPath: String? = null,
    val capturedAtMs: Long = System.currentTimeMillis(),
    val stockId: Int = 0,
    val width: Int = 0,
    val height: Int = 0,
    val exposureTimeSec: Float = 0f,
    val iso: Int = 0,
    val fNumber: Float = 0f,
    val focalLengthMm: Float = 0f,
    val cropFactor: Float = 1.0f,
    val fileSizeBytes: Long = 0L,
    val isPinned: Boolean = false,
    val exportedHeicUri: String? = null,
    val autoDevelopStatus: String = STATUS_VIRTUAL_ROLL
) {
    companion object {
        const val STATUS_PENDING = "PENDING"
        const val STATUS_DEVELOPED = "DEVELOPED"
        const val STATUS_VIRTUAL_ROLL = "VIRTUAL_ROLL"
        const val STATUS_FAILED = "FAILED"
    }
}
