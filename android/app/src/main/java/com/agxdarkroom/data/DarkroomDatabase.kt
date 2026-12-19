package com.agxdarkroom.data

import android.content.Context
import androidx.room.Database
import androidx.room.Room
import androidx.room.RoomDatabase

@Database(entities = [NegativeEntity::class], version = 2, exportSchema = false)
abstract class DarkroomDatabase : RoomDatabase() {
    abstract fun negativeDao(): NegativeDao

    companion object {
        @Volatile
        private var instance: DarkroomDatabase? = null

        fun getInstance(context: Context): DarkroomDatabase =
            instance ?: synchronized(this) {
                instance ?: Room.databaseBuilder(
                    context.applicationContext,
                    DarkroomDatabase::class.java,
                    "agx_darkroom_vault.db"
                ).fallbackToDestructiveMigration(true).build().also { instance = it }
            }
    }
}
