package com.agxdarkroom.nativebridge

enum class FilmStock(
    val id: Int,
    val displayName: String,
    val shortName: String,
    val nativeKelvin: Int,
    val iso: Int,
    val isMonochrome: Boolean = false,
    val isSlide: Boolean = false
) {
    PORTRA_400(0, "Kodak Portra 400", "Portra 400", 5500, 400),
    CINESTILL_800T(1, "CineStill 800T", "800T", 3200, 800),
    TRIX_400(2, "Kodak Tri-X 400", "Tri-X 400", 5500, 400, isMonochrome = true),
    VELVIA_50(3, "Fujichrome Velvia 50", "Velvia 50", 5500, 50, isSlide = true),
    GOLD_200(4, "Kodak Gold 200", "Gold 200", 5500, 200);

    companion object {
        fun fromId(id: Int): FilmStock = entries.firstOrNull { it.id == id } ?: PORTRA_400
    }
}

enum class WbMode(val id: Int) {
    ASSISTED_STOCK_NATIVE(0),
    PURE_ANALOG_ENLARGER(1)
}

enum class EmulsionMode(val id: Int) {
    HYBRID(0),
    MONTE_CARLO(1)
}

enum class XRayStage(val id: Int, val label: String) {
    FINAL(0, "Final Print"),
    PASS1_LINEAR_RAW(1, "Pass 1: Linear RAW"),
    PASS2_HALATION_MAP(2, "Pass 2: Halation"),
    PASS3_EMULSION_DENSITY(3, "Pass 3: Density")
}

enum class OutputTarget(val id: Int) {
    DISPLAY_RGBA8(0),
    EXPORT_P010_P3(1),
    EXPORT_SRGB_RGB8(2)
}

enum class RenderScale(val id: Int) {
    PROXY_2MP(0),
    FULL_RES(1),
    ROI_TILE_1TO1(2)
}

enum class GpuPriority(val id: Int) {
    FOREGROUND_DARKROOM(0),
    BACKGROUND_AUTODEVELOP(1)
}

data class RoiRect(
    val x: Int = 0,
    val y: Int = 0,
    val width: Int = 0,
    val height: Int = 0
)

data class DarkroomRenderRequest(
    val stock: FilmStock = FilmStock.PORTRA_400,
    val wbMode: WbMode = WbMode.ASSISTED_STOCK_NATIVE,
    val emulsionMode: EmulsionMode = EmulsionMode.HYBRID,
    val xrayStage: XRayStage = XRayStage.FINAL,
    val outputTarget: OutputTarget = OutputTarget.DISPLAY_RGBA8,
    val renderScale: RenderScale = RenderScale.PROXY_2MP,
    val roi: RoiRect = RoiRect(),
    val exposureEv: Float = 0.0f,
    val halationStrength: Float = 1.0f,
    val grainStrength: Float = 1.0f,
    val tempShiftK: Float = 0.0f,
    val tintShift: Float = 0.0f,
    val enlargerC: Float = 0.0f,
    val enlargerM: Float = 0.0f,
    val enlargerY: Float = 0.0f,
    val mcSeed: Int = 1337
)

data class NativeDngMetadata(
    val ok: Boolean,
    val error: String,
    val width: Int,
    val height: Int,
    val orientation: Int,
    val photometric: Int,
    val compression: Int,
    val samplesPerPixel: Int,
    val gainMapCount: Int,
    val make: String,
    val model: String,
    val exposureTimeSec: Float,
    val iso: Int,
    val fNumber: Float,
    val focalLengthMm: Float
) {
    val isLinearRawJxl: Boolean
        get() = photometric == 34892 && compression == 52546

    val formatLabel: String
        get() = when {
            isLinearRawJxl -> "DNG 1.7 LinearRaw (JXL 16-bit)"
            photometric == 32803 -> "Bayer CFA RAW (16-bit)"
            else -> "DNG (Photometric $photometric)"
        }
}

data class NativeRenderResult(
    val ok: Boolean,
    val error: String,
    val width: Int,
    val height: Int,
    val target: Int,
    val rgba8: ByteArray?,
    val rgb8: ByteArray?,
    val p010Y: ByteArray?,
    val p010UV: ByteArray?,
    val pass1Ms: Float,
    val pass2Ms: Float,
    val pass3Ms: Float,
    val pass4Ms: Float,
    val totalMs: Float,
    val tilesCompleted: Int,
    val cancelled: Boolean,
    val gpuName: String
)

data class NativeLut3D(
    val size: Int,
    val rgba8: ByteArray?,
    val gpuDurationMs: Float
)

fun interface NativeTileCallback {
    fun onTileCompleted(
        tileX: Int,
        tileY: Int,
        tileW: Int,
        tileH: Int,
        completedTiles: Int,
        totalTiles: Int,
        gpuDurationMs: Float,
        tileRgba8: ByteArray?
    )
}

object AgxNativeBridge {
    @Volatile
    var isLibraryLoaded: Boolean = false
        private set

    init {
        try {
            System.loadLibrary("agx_darkroom_jni")
            isLibraryLoaded = true
        } catch (t: UnsatisfiedLinkError) {
            isLibraryLoaded = false
        }
    }

    external fun nativeCreatePipeline(): Long
    external fun nativeDestroyPipeline(handle: Long)
    external fun nativeGetGpuName(handle: Long): String

    external fun nativeLoadDngFile(handle: Long, filePath: String): NativeDngMetadata
    external fun nativeLoadSyntheticNegative(handle: Long, width: Int, height: Int): NativeDngMetadata

    external fun nativeRender(
        handle: Long,
        stockId: Int,
        wbMode: Int,
        emulsionMode: Int,
        xrayStage: Int,
        outputTarget: Int,
        renderScale: Int,
        roiX: Int,
        roiY: Int,
        roiW: Int,
        roiH: Int,
        exposureEv: Float,
        halationStrength: Float,
        grainStrength: Float,
        tempShiftK: Float,
        tintShift: Float,
        enlargerC: Float,
        enlargerM: Float,
        enlargerY: Float,
        mcSeed: Int,
        gpuPriority: Int,
        tileCallback: NativeTileCallback?
    ): NativeRenderResult

    external fun nativeCancelCurrentRender(handle: Long)
    external fun nativeSetForegroundActive(handle: Long, active: Boolean)
    external fun nativeBakeViewfinderLut3D(handle: Long, stockId: Int, exposureEv: Float): NativeLut3D

    external fun nativeMuxHeicP3(
        csdAnnexB: ByteArray?,
        idrAnnexB: ByteArray,
        width: Int,
        height: Int,
        orientation: Int,
        make: String,
        model: String,
        stockName: String,
        emulsionMode: String,
        exposureTimeSec: Float,
        fNumber: Float,
        iso: Int,
        focalLengthMm: Float
    ): ByteArray?

    external fun nativeMuxTiledHeicP3(
        csdAnnexB: ByteArray?,
        tileIdrsAnnexB: Array<ByteArray>,
        tileWidth: Int,
        tileHeight: Int,
        gridCols: Int,
        gridRows: Int,
        outputWidth: Int,
        outputHeight: Int,
        bitDepth: Int,
        orientation: Int,
        make: String,
        model: String,
        stockName: String,
        emulsionMode: String,
        exposureTimeSec: Float,
        fNumber: Float,
        iso: Int,
        focalLengthMm: Float
    ): ByteArray?

    external fun nativeEncodeJpegSrgb(
        rgb8Data: ByteArray,
        width: Int,
        height: Int,
        quality: Int,
        orientation: Int,
        make: String,
        model: String,
        stockName: String,
        emulsionMode: String,
        exposureTimeSec: Float,
        fNumber: Float,
        iso: Int,
        focalLengthMm: Float
    ): ByteArray?
}
