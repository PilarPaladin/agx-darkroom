#include <agx/stock_types.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace agx {

namespace {

std::string toLowerCopy(const char* s) {
    if (!s) return {};
    std::string out;
    for (const char* p = s; *p != '\0'; ++p) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
    }
    return out;
}

// Physical emulsion presets for all 5 film stocks.
// Analytical H&D parameters are pre-aligned with the Monte Carlo log-normal crystal
// distribution (latent threshold k >= 4 photons, E[r^2] = exp(2*mu + 2*sigma^2))
// and can be further refined via `tools/film-cli --calibrate-stock <name>`.
const std::array<FilmStockInfo, static_cast<size_t>(StockId::COUNT)> kFilmStocks = {{
    // -------------------------------------------------------------------------
    // 0: Kodak Portra 400 — Daylight 5500K, wide-latitude portrait color negative
    // -------------------------------------------------------------------------
    FilmStockInfo{
        StockId::PORTRA_400,
        "portra400",
        "Portra 400",
        "Daylight 5500K · Fine T-Grain Portrait Negative",
        5500.0f,
        false,
        false,
        400u,
        FilmStockUBO{
            /* stockMeta         */ {5500.0f, 0.0f, 0.0f, 400.0f},
            /* halationParams    */ {0.95f, 0.14f, 0.0035f, 0.018f},
            /* halationTint      */ {0.96f, 0.34f, 0.08f, 0.40f},
            /* hdDMin            */ {0.14f, 0.15f, 0.16f, 0.0f},
            /* hdDMax            */ {2.08f, 2.10f, 2.04f, 0.0f},
            /* hdGamma           */ {0.62f, 0.63f, 0.60f, -0.7447f},
            /* hdLogEOffset      */ {-0.75f, -0.74f, -0.72f, 0.0f},
            /* hdToe             */ {1.10f, 1.08f, 1.05f, 0.0f},
            /* hdShoulder        */ {0.72f, 0.74f, 0.70f, 0.0f},
            /* dirMatrixRow0     */ {1.08f, -0.05f, -0.02f, 0.0f},
            /* dirMatrixRow1     */ {-0.04f, 1.07f, -0.03f, 0.0f},
            /* dirMatrixRow2     */ {-0.02f, -0.04f, 1.06f, 0.0f},
            /* grainParams       */ {0.00050f, 0.042f, 0.45f, 0.55f},
            /* mcCrystalParams   */ {9.0f, -1.10f, 0.68f, 4.0f},
            /* mcSensitivity     */ {74.0f, 72.5f, 69.5f, 1.45f},
            /* mcLayerDMax       */ {1.94f, 1.95f, 1.88f, 1.0f},
            /* printCurveParams  */ {1.12f, 0.02f, 0.004f, 0.15f},
            /* dyeMatrixRow0     */ {1.03f, -0.01f, -0.02f, 0.0f},
            /* dyeMatrixRow1     */ {0.01f, 1.00f, -0.01f, 0.0f},
            /* dyeMatrixRow2     */ {-0.01f, 0.02f, 0.96f, 0.0f},
            /* bwSpectralWeights */ {0.26f, 0.56f, 0.18f, 0.0f},
        }
    },

    // -------------------------------------------------------------------------
    // 1: CineStill 800T — Tungsten 3200K, remjet-free high-halation cinema negative
    // -------------------------------------------------------------------------
    FilmStockInfo{
        StockId::CINESTILL_800T,
        "cinestill800t",
        "CineStill 800T",
        "Tungsten 3200K · Remjet-Free Halation Negative",
        3200.0f,
        false,
        false,
        800u,
        FilmStockUBO{
            /* stockMeta         */ {3200.0f, 0.0f, 0.0f, 800.0f},
            /* halationParams    */ {0.68f, 0.95f, 0.0048f, 0.028f},
            /* halationTint      */ {1.00f, 0.22f, 0.04f, 0.58f},
            /* hdDMin            */ {0.16f, 0.17f, 0.18f, 0.0f},
            /* hdDMax            */ {2.20f, 2.22f, 2.26f, 0.0f},
            /* hdGamma           */ {0.72f, 0.74f, 0.76f, -0.7447f},
            /* hdLogEOffset      */ {-0.76f, -0.74f, -0.72f, 0.0f},
            /* hdToe             */ {1.15f, 1.12f, 1.08f, 0.0f},
            /* hdShoulder        */ {0.82f, 0.84f, 0.80f, 0.0f},
            /* dirMatrixRow0     */ {1.12f, -0.07f, -0.03f, 0.0f},
            /* dirMatrixRow1     */ {-0.05f, 1.10f, -0.05f, 0.0f},
            /* dirMatrixRow2     */ {-0.03f, -0.06f, 1.11f, 0.0f},
            /* grainParams       */ {0.00070f, 0.068f, 0.55f, 0.65f},
            /* mcCrystalParams   */ {7.0f, -0.95f, 0.56f, 4.0f},
            /* mcSensitivity     */ {74.0f, 70.5f, 67.5f, 1.55f},
            /* mcLayerDMax       */ {2.04f, 2.05f, 2.08f, 1.0f},
            /* printCurveParams  */ {1.18f, 0.00f, 0.002f, 0.12f},
            /* dyeMatrixRow0     */ {1.04f, -0.03f, -0.01f, 0.0f},
            /* dyeMatrixRow1     */ {-0.02f, 1.02f, 0.01f, 0.0f},
            /* dyeMatrixRow2     */ {-0.03f, 0.02f, 1.05f, 0.0f},
            /* bwSpectralWeights */ {0.26f, 0.56f, 0.18f, 0.0f},
        }
    },

    // -------------------------------------------------------------------------
    // 2: Kodak Tri-X 400 — Classic panchromatic B&W cubic silver halide negative
    // -------------------------------------------------------------------------
    FilmStockInfo{
        StockId::TRIX_400,
        "trix400",
        "Tri-X 400",
        "Daylight 5500K · Panchromatic Silver B&W",
        5500.0f,
        true,
        false,
        400u,
        FilmStockUBO{
            /* stockMeta         */ {5500.0f, 1.0f, 0.0f, 400.0f},
            /* halationParams    */ {0.88f, 0.18f, 0.0040f, 0.020f},
            /* halationTint      */ {0.85f, 0.85f, 0.85f, 0.42f},
            /* hdDMin            */ {0.14f, 0.14f, 0.14f, 0.0f},
            /* hdDMax            */ {2.28f, 2.28f, 2.28f, 0.0f},
            /* hdGamma           */ {0.82f, 0.82f, 0.82f, -0.7447f},
            /* hdLogEOffset      */ {-0.75f, -0.75f, -0.75f, 0.0f},
            /* hdToe             */ {1.18f, 1.18f, 1.18f, 0.0f},
            /* hdShoulder        */ {0.86f, 0.86f, 0.86f, 0.0f},
            /* dirMatrixRow0     */ {1.00f, 0.00f, 0.00f, 0.0f},
            /* dirMatrixRow1     */ {0.00f, 1.00f, 0.00f, 0.0f},
            /* dirMatrixRow2     */ {0.00f, 0.00f, 1.00f, 0.0f},
            /* grainParams       */ {0.00064f, 0.072f, 0.60f, 0.00f},
            /* mcCrystalParams   */ {8.0f, -0.98f, 0.48f, 4.0f},
            /* mcSensitivity     */ {91.0f, 91.0f, 91.0f, 1.38f},
            /* mcLayerDMax       */ {2.14f, 2.14f, 2.14f, 1.0f},
            /* printCurveParams  */ {1.28f, 0.00f, 0.001f, 0.10f},
            /* dyeMatrixRow0     */ {1.00f, 0.00f, 0.00f, 0.0f},
            /* dyeMatrixRow1     */ {0.00f, 1.00f, 0.00f, 0.0f},
            /* dyeMatrixRow2     */ {0.00f, 0.00f, 1.00f, 0.0f},
            /* bwSpectralWeights */ {0.26f, 0.56f, 0.18f, 0.015f},
        }
    },

    // -------------------------------------------------------------------------
    // 3: Fujichrome Velvia 50 — Vivid E-6 color reversal slide positive
    // -------------------------------------------------------------------------
    FilmStockInfo{
        StockId::VELVIA_50,
        "velvia50",
        "Velvia 50",
        "Daylight 5500K · E-6 Color Reversal Slide",
        5500.0f,
        false,
        true,
        50u,
        FilmStockUBO{
            /* stockMeta         */ {5500.0f, 0.0f, 1.0f, 50.0f},
            /* halationParams    */ {1.15f, 0.08f, 0.0028f, 0.012f},
            /* halationTint      */ {0.92f, 0.28f, 0.12f, 0.30f},
            /* hdDMin            */ {0.10f, 0.10f, 0.10f, 0.0f},
            /* hdDMax            */ {3.15f, 3.20f, 3.12f, 0.0f},
            /* hdGamma           */ {1.18f, 1.22f, 1.16f, -0.7447f},
            /* hdLogEOffset      */ {-0.75f, -0.75f, -0.74f, 0.0f},
            /* hdToe             */ {1.25f, 1.28f, 1.22f, 0.0f},
            /* hdShoulder        */ {1.10f, 1.12f, 1.08f, 0.0f},
            /* dirMatrixRow0     */ {1.22f, -0.11f, -0.06f, 0.0f},
            /* dirMatrixRow1     */ {-0.08f, 1.24f, -0.10f, 0.0f},
            /* dirMatrixRow2     */ {-0.06f, -0.10f, 1.20f, 0.0f},
            /* grainParams       */ {0.00028f, 0.022f, 0.35f, 0.40f},
            /* mcCrystalParams   */ {12.0f, -1.25f, 0.28f, 4.0f},
            /* mcSensitivity     */ {212.0f, 212.0f, 208.0f, 1.30f},
            /* mcLayerDMax       */ {3.05f, 3.10f, 3.02f, 1.0f},
            /* printCurveParams  */ {0.96f, 0.02f, 0.0005f, 0.08f},
            /* dyeMatrixRow0     */ {1.08f, -0.05f, -0.03f, 0.0f},
            /* dyeMatrixRow1     */ {-0.04f, 1.09f, -0.05f, 0.0f},
            /* dyeMatrixRow2     */ {-0.02f, -0.04f, 1.06f, 0.0f},
            /* bwSpectralWeights */ {0.26f, 0.56f, 0.18f, 0.0f},
        }
    },

    // -------------------------------------------------------------------------
    // 4: Kodak Gold 200 — Daylight 5500K, warm golden consumer color negative
    // -------------------------------------------------------------------------
    FilmStockInfo{
        StockId::GOLD_200,
        "gold200",
        "Gold 200",
        "Daylight 5500K · Warm Golden Consumer Negative",
        5500.0f,
        false,
        false,
        200u,
        FilmStockUBO{
            /* stockMeta         */ {5500.0f, 0.0f, 0.0f, 200.0f},
            /* halationParams    */ {0.85f, 0.22f, 0.0038f, 0.020f},
            /* halationTint      */ {1.00f, 0.42f, 0.06f, 0.44f},
            /* hdDMin            */ {0.15f, 0.15f, 0.14f, 0.0f},
            /* hdDMax            */ {2.18f, 2.16f, 2.08f, 0.0f},
            /* hdGamma           */ {0.72f, 0.71f, 0.68f, -0.7447f},
            /* hdLogEOffset      */ {-0.78f, -0.75f, -0.70f, 0.0f},
            /* hdToe             */ {1.14f, 1.12f, 1.08f, 0.0f},
            /* hdShoulder        */ {0.80f, 0.78f, 0.74f, 0.0f},
            /* dirMatrixRow0     */ {1.14f, -0.07f, -0.03f, 0.0f},
            /* dirMatrixRow1     */ {-0.05f, 1.12f, -0.04f, 0.0f},
            /* dirMatrixRow2     */ {-0.03f, -0.05f, 1.10f, 0.0f},
            /* grainParams       */ {0.00056f, 0.050f, 0.48f, 0.58f},
            /* mcCrystalParams   */ {9.0f, -1.06f, 0.56f, 4.0f},
            /* mcSensitivity     */ {96.0f, 90.0f, 82.0f, 1.48f},
            /* mcLayerDMax       */ {2.03f, 2.01f, 1.94f, 1.0f},
            /* printCurveParams  */ {1.18f, 0.03f, 0.003f, 0.14f},
            /* dyeMatrixRow0     */ {1.06f, -0.02f, -0.04f, 0.0f},
            /* dyeMatrixRow1     */ {0.02f, 1.01f, -0.03f, 0.0f},
            /* dyeMatrixRow2     */ {-0.02f, 0.01f, 0.92f, 0.0f},
            /* bwSpectralWeights */ {0.26f, 0.56f, 0.18f, 0.0f},
        }
    },
}};

} // namespace

const FilmStockInfo& getFilmStockInfo(StockId id) {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx < static_cast<uint32_t>(StockId::COUNT)) {
        return kFilmStocks[idx];
    }
    return kFilmStocks[0];
}

const FilmStockUBO& getFilmStockUbo(StockId id) {
    return getFilmStockInfo(id).ubo;
}

const char* stockIdToString(StockId id) {
    return getFilmStockInfo(id).idName;
}

bool stockIdFromString(const char* name, StockId& outId) {
    const std::string key = toLowerCopy(name);
    if (key == "portra400" || key == "portra_400" || key == "portra" || key == "0") {
        outId = StockId::PORTRA_400;
        return true;
    }
    if (key == "cinestill800t" || key == "cinestill_800t" || key == "800t" || key == "cinestill" || key == "1") {
        outId = StockId::CINESTILL_800T;
        return true;
    }
    if (key == "trix400" || key == "trix_400" || key == "trix" || key == "tri-x" || key == "2") {
        outId = StockId::TRIX_400;
        return true;
    }
    if (key == "velvia50" || key == "velvia_50" || key == "velvia" || key == "3") {
        outId = StockId::VELVIA_50;
        return true;
    }
    if (key == "gold200" || key == "gold_200" || key == "gold" || key == "4") {
        outId = StockId::GOLD_200;
        return true;
    }
    return false;
}

} // namespace agx
