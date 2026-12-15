package com.agxdarkroom

import android.app.Application
import com.agxdarkroom.data.DarkroomDatabase
import com.agxdarkroom.data.NegativeVaultRepository
import com.agxdarkroom.data.VaultPreferences
import com.agxdarkroom.nativebridge.AgxPipelineManager

class AgxDarkroomApp : Application() {
    lateinit var database: DarkroomDatabase
        private set
    lateinit var preferences: VaultPreferences
        private set
    lateinit var vaultRepository: NegativeVaultRepository
        private set
    lateinit var pipelineManager: AgxPipelineManager
        private set
    lateinit var backgroundPipelineManager: AgxPipelineManager
        private set

    override fun onCreate() {
        super.onCreate()
        database = DarkroomDatabase.getInstance(this)
        preferences = VaultPreferences(this)
        vaultRepository = NegativeVaultRepository(this, database.negativeDao(), preferences)
        pipelineManager = AgxPipelineManager()
        backgroundPipelineManager = AgxPipelineManager()
        vaultRepository.schedulePeriodicAutoPurge()
    }

    fun setForegroundDarkroomActive(active: Boolean) {
        pipelineManager.setForegroundActive(active)
        backgroundPipelineManager.setForegroundActive(active)
        if (active) {
            backgroundPipelineManager.cancelCurrentRender()
        }
    }
}
