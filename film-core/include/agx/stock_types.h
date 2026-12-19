#pragma once

#include <cstddef>
#include <cstdint>

namespace agx {

enum class StockId : uint32_t {
    PORTRA_400 = 0,
    CINESTILL_800T = 1,
    TRIX_400 = 2,
    VELVIA_50 = 3,
    GOLD_200 = 4,
    COUNT = 5
};

enum class WbMode : uint32_t {
    ASSISTED_STOCK_NATIVE = 0,
    PURE_ANALOG_ENLARGER = 1
};

enum class EmulsionMode : uint32_t {
    HYBRID = 0,
    MONTE_CARLO = 1
};

enum class XRayStage : uint32_t {
    FINAL = 0,
    PASS1_LINEAR_RAW = 1,
    PASS2_HALATION_MAP = 2,
    PASS3_EMULSION_DENSITY = 3
};

enum class OutputTarget : uint32_t {
    DISPLAY_RGBA8 = 0,
    EXPORT_P010_P3 = 1,
    EXPORT_SRGB_RGB8 = 2
};

enum class RenderScale : uint32_t {
    PROXY_2MP = 0,
    FULL_RES = 1,
    ROI_TILE_1TO1 = 2
};

enum class GpuPriority : uint32_t {
    FOREGROUND_DARKROOM = 0,
    BACKGROUND_AUTODEVELOP = 1
};

struct RoiRect {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct DarkroomParams {
    StockId stock = StockId::PORTRA_400;
    WbMode wbMode = WbMode::ASSISTED_STOCK_NATIVE;
    EmulsionMode emulsionMode = EmulsionMode::HYBRID;
    XRayStage xrayStage = XRayStage::FINAL;
    OutputTarget outputTarget = OutputTarget::DISPLAY_RGBA8;
    RenderScale renderScale = RenderScale::PROXY_2MP;
    RoiRect roi{};

    float exposureEv = 0.0f;
    float halationStrength = 1.0f;
    float grainStrength = 1.0f;
    float tempShiftK = 0.0f;
    float tintShift = 0.0f;
    float enlargerC = 0.0f;
    float enlargerM = 0.0f;
    float enlargerY = 0.0f;
    uint32_t mcSeed = 1337u;
};

// Strictly std140-aligned uniform block matching film-core/shaders/common_ubo.glsl.
// Every member is a 16-byte aligned vec4 (float[4]) to guarantee identical layout across
// C++20 compilers and SPIR-V std140 rules.
struct alignas(16) FilmStockUBO {
    // [0] nativeKelvin (5500 or 3200), [1] isMonochrome (0/1), [2] isSlidePositive (0/1), [3] baseIso
    alignas(16) float stockMeta[4];

    // [0] threshold (ACEScg linear), [1] strength, [2] radiusFracInner, [3] radiusFracOuter
    alignas(16) float halationParams[4];

    // [0..2] RGB back-reflection tint, [3] outerWeight (0..1)
    alignas(16) float halationTint[4];

    // Analytical H&D characteristic curve parameters (calibrated against Pass 3B MC)
    // [0..2] = (C/R, M/G, Y/B) layer parameters, [3] = auxiliary/padding
    alignas(16) float hdDMin[4];
    alignas(16) float hdDMax[4];
    alignas(16) float hdGamma[4];        // [3] = midGrayLogE anchor
    alignas(16) float hdLogEOffset[4];   // [3] = asymmetry factor
    alignas(16) float hdToe[4];
    alignas(16) float hdShoulder[4];

    // Shared 3x3 DIR coupler inhibition matrix (row-major, 4th lane padded)
    alignas(16) float dirMatrixRow0[4];
    alignas(16) float dirMatrixRow1[4];
    alignas(16) float dirMatrixRow2[4];

    // Resolution-independent grain parameters (Pass 3A Hybrid & shared pitch)
    // [0] grainPitchFrac (fraction of short edge), [1] grainAmplitude, [2] grainShadowBias, [3] grainChromaCoupling
    alignas(16) float grainParams[4];

    // Pass 3B Monte Carlo silver halide crystal distribution
    // [0] crystalsPerCell, [1] logRadiusMean, [2] logRadiusSigma, [3] latentThreshold (default 4.0)
    alignas(16) float mcCrystalParams[4];

    // [0..2] per-layer photon sensitivity (R, G, B), [3] dyeCloudScale
    alignas(16) float mcSensitivity[4];

    // [0..2] per-layer MC max dye density ceiling, [3] single-crystal density weight
    alignas(16) float mcLayerDMax[4];

    // Pass 4 print / scanner tone curve parameters
    // [0] printGamma, [1] printExposure, [2] printBlackPoint, [3] printToeSoftness
    alignas(16) float printCurveParams[4];

    // Spectral dye absorption / print color matrix (row-major, 4th lane padded)
    alignas(16) float dyeMatrixRow0[4];
    alignas(16) float dyeMatrixRow1[4];
    alignas(16) float dyeMatrixRow2[4];

    // [0..2] panchromatic R, G, B spectral weights (for B&W stocks), [3] silver paper warm tint
    alignas(16) float bwSpectralWeights[4];

    // Multi-speed 3-stratum Monte Carlo emulsion parameters (Fast / Medium / Slow)
    // [0] wFast, [1] wMed, [2] wSlow (sum = 1.0), [3] fogProb (spontaneous chemical/thermal fog p_fog)
    alignas(16) float mcStrataWeights[4];

    // [0] log10ShiftFast, [1] log10ShiftMed, [2] log10ShiftSlow, [3] crystalVolumeExp (2.0 T-grain, 3.0 cubic)
    alignas(16) float mcStrataLogSpeed[4];

    // [0] logRFast, [1] logRMed, [2] logRSlow, [3] couplerExhaustion (Nutting/Beer-Lambert saturation gain)
    alignas(16) float mcStrataRadius[4];

    // Pass 3C spatial DIR coupler diffusion & vertical Beer-Lambert depth attenuation
    // [0] radiusFrac (15-25um chemical spread), [1] intraAcutance (Mackie lines), [2] interStrength, [3] depthAtten
    alignas(16) float dirSpatialParams[4];
};

static_assert(sizeof(FilmStockUBO) == 25 * 16, "FilmStockUBO size must match std140 GLSL block");
static_assert(sizeof(FilmStockUBO) % 16 == 0, "FilmStockUBO must be 16-byte aligned for std140");
static_assert(offsetof(FilmStockUBO, dirSpatialParams) == 24 * 16, "FilmStockUBO field offset mismatch");

struct FilmStockInfo {
    StockId id;
    const char* idName;
    const char* displayName;
    const char* subtitle;
    float nativeKelvin;
    bool isMonochrome;
    bool isSlidePositive;
    uint32_t baseIso;
    FilmStockUBO ubo;
};

const FilmStockInfo& getFilmStockInfo(StockId id);
const FilmStockUBO& getFilmStockUbo(StockId id);
const char* stockIdToString(StockId id);
bool stockIdFromString(const char* name, StockId& outId);

} // namespace agx
