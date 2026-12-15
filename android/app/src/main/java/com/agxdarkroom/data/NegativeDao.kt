package com.agxdarkroom.data

import androidx.room.Dao
import androidx.room.Insert
import androidx.room.OnConflictStrategy
import androidx.room.Query
import kotlinx.coroutines.flow.Flow

@Dao
interface NegativeDao {
    @Query("SELECT * FROM negatives ORDER BY capturedAtMs DESC")
    fun observeAll(): Flow<List<NegativeEntity>>

    @Query("SELECT * FROM negatives ORDER BY capturedAtMs DESC")
    suspend fun getAllSync(): List<NegativeEntity>

    @Query("SELECT * FROM negatives WHERE id = :id LIMIT 1")
    suspend fun getById(id: Long): NegativeEntity?

    @Insert(onConflict = OnConflictStrategy.REPLACE)
    suspend fun insert(entity: NegativeEntity): Long

    @Query("UPDATE negatives SET isPinned = :pinned WHERE id = :id")
    suspend fun setPinned(id: Long, pinned: Boolean)

    @Query("UPDATE negatives SET autoDevelopStatus = :status, exportedHeicUri = :heicUri, thumbnailPath = COALESCE(:thumbPath, thumbnailPath) WHERE id = :id")
    suspend fun updateDevelopResult(id: Long, status: String, heicUri: String?, thumbPath: String?)

    @Query("UPDATE negatives SET thumbnailPath = :thumbPath WHERE id = :id")
    suspend fun updateThumbnail(id: Long, thumbPath: String)

    @Query("DELETE FROM negatives WHERE id = :id")
    suspend fun deleteById(id: Long)
}
