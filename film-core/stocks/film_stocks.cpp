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
            /* halationParams    */ {0.76f, 0.22f, 0.0038f, 0.020f},
            /* halationTint      */ {0.98f, 0.36f, 0.08f, 0.42f},
            /* hdDMin            */ {0.14f, 0.15f, 0.16f, 0.0f},
            /* hdDMax            */ {2.0840f, 2.1040f, 2.0440f, 0.0f},
            /* hdGamma           */ {0.9200f, 0.9580f, 0.9960f, -0.7447f},
            /* hdLogEOffset      */ {-0.8140f, -0.8000f, -0.7880f, 0.0f},
            /* hdToe             */ {1.1360f, 1.0860f, 1.0680f, 0.0f},
            /* hdShoulder        */ {1.3320f, 1.3100f, 1.2220f, 0.0f},
            /* dirMatrixRow0     */ {1.08f, -0.05f, -0.02f, 0.0f},
            /* dirMatrixRow1     */ {-0.04f, 1.07f, -0.03f, 0.0f},
            /* dirMatrixRow2     */ {-0.02f, -0.04f, 1.06f, 0.0f},
            /* grainParams       */ {0.00050f, 0.036f, 0.45f, 0.48f},
            /* mcCrystalParams   */ {64.0f, -0.92f, 0.38f, 4.0f},
            /* mcSensitivity     */ {74.0f, 72.0f, 69.0f, 1.08f},
            /* mcLayerDMax       */ {1.94f, 1.95f, 1.88f, 1.0f},
            /* printCurveParams  */ {1.46f, 0.14f, 0.008f, 0.24f},
            /* dyeMatrixRow0     */ {1.06f, -0.02f, -0.04f, 0.0f},
            /* dyeMatrixRow1     */ {0.03f, 0.96f,  0.01f, 0.0f},
            /* dyeMatrixRow2     */ {-0.02f, 0.05f, 0.94f, 0.0f},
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
            /* halationParams    */ {0.52f, 1.15f, 0.0052f, 0.032f},
            /* halationTint      */ {1.00f, 0.20f, 0.03f, 0.62f},
            /* hdDMin            */ {0.16f, 0.17f, 0.18f, 0.0f},
            /* hdDMax            */ {2.2040f, 2.2240f, 2.2680f, 0.0f},
            /* hdGamma           */ {0.7840f, 0.8280f, 1.0360f, -0.7447f},
            /* hdLogEOffset      */ {-0.8240f, -0.7960f, -0.7920f, 0.0f},
            /* hdToe             */ {1.1860f, 1.1500f, 0.9480f, 0.0f},
            /* hdShoulder        */ {1.3660f, 1.3440f, 0.9920f, 0.0f},
            /* dirMatrixRow0     */ {1.12f, -0.07f, -0.03f, 0.0f},
            /* dirMatrixRow1     */ {-0.05f, 1.10f, -0.05f, 0.0f},
            /* dirMatrixRow2     */ {-0.03f, -0.06f, 1.11f, 0.0f},
            /* grainParams       */ {0.00070f, 0.056f, 0.55f, 0.55f},
            /* mcCrystalParams   */ {36.0f, -0.82f, 0.46f, 4.0f},
            /* mcSensitivity     */ {46.5f, 44.5f, 42.5f, 0.92f},
            /* mcLayerDMax       */ {2.04f, 2.05f, 2.08f, 1.0f},
            /* printCurveParams  */ {1.58f, 0.12f, 0.006f, 0.18f},
            /* dyeMatrixRow0     */ {1.08f, -0.05f, -0.03f, 0.0f},
            /* dyeMatrixRow1     */ {-0.03f, 1.02f,  0.02f, 0.0f},
            /* dyeMatrixRow2     */ {-0.05f, 0.06f, 1.04f, 0.0f},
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
            /* halationParams    */ {0.72f, 0.24f, 0.0042f, 0.022f},
            /* halationTint      */ {0.88f, 0.88f, 0.88f, 0.44f},
            /* hdDMin            */ {0.14f, 0.14f, 0.14f, 0.0f},
            /* hdDMax            */ {2.2840f, 2.2840f, 2.2840f, 0.0f},
            /* hdGamma           */ {0.9240f, 0.9240f, 0.9240f, -0.7447f},
            /* hdLogEOffset      */ {-0.8300f, -0.8300f, -0.8300f, 0.0f},
            /* hdToe             */ {1.0240f, 1.0240f, 1.0240f, 0.0f},
            /* hdShoulder        */ {1.1780f, 1.1780f, 1.1780f, 0.0f},
            /* dirMatrixRow0     */ {1.00f, 0.00f, 0.00f, 0.0f},
            /* dirMatrixRow1     */ {0.00f, 1.00f, 0.00f, 0.0f},
            /* dirMatrixRow2     */ {0.00f, 0.00f, 1.00f, 0.0f},
            /* grainParams       */ {0.00064f, 0.064f, 0.60f, 0.00f},
            /* mcCrystalParams   */ {36.0f, -0.86f, 0.46f, 4.0f},
            /* mcSensitivity     */ {49.0f, 49.0f, 49.0f, 0.85f},
            /* mcLayerDMax       */ {2.14f, 2.14f, 2.14f, 1.0f},
            /* printCurveParams  */ {1.68f, 0.10f, 0.004f, 0.14f},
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
            /* hdDMax            */ {3.1540f, 3.2080f, 3.1240f, 0.0f},
            /* hdGamma           */ {1.0920f, 1.2440f, 1.0960f, -0.7447f},
            /* hdLogEOffset      */ {-0.7980f, -0.7980f, -0.7920f, 0.0f},
            /* hdToe             */ {1.1480f, 0.9680f, 1.1600f, 0.0f},
            /* hdShoulder        */ {1.4780f, 1.3360f, 1.4520f, 0.0f},
            /* dirMatrixRow0     */ {1.22f, -0.11f, -0.06f, 0.0f},
            /* dirMatrixRow1     */ {-0.08f, 1.24f, -0.10f, 0.0f},
            /* dirMatrixRow2     */ {-0.06f, -0.10f, 1.20f, 0.0f},
            /* grainParams       */ {0.00032f, 0.020f, 0.35f, 0.42f},
            /* mcCrystalParams   */ {80.0f, -1.05f, 0.24f, 4.0f},
            /* mcSensitivity     */ {133.0f, 133.0f, 131.0f, 1.20f},
            /* mcLayerDMax       */ {3.05f, 3.10f, 3.02f, 1.0f},
            /* printCurveParams  */ {1.28f, 0.12f, 0.0015f, 0.10f},
            /* dyeMatrixRow0     */ {1.12f, -0.08f, -0.04f, 0.0f},
            /* dyeMatrixRow1     */ {-0.06f, 1.12f, -0.06f, 0.0f},
            /* dyeMatrixRow2     */ {-0.03f, -0.06f, 1.10f, 0.0f},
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
            /* halationParams    */ {0.68f, 0.30f, 0.0042f, 0.022f},
            /* halationTint      */ {1.00f, 0.44f, 0.06f, 0.46f},
            /* hdDMin            */ {0.15f, 0.15f, 0.14f, 0.0f},
            /* hdDMax            */ {2.1840f, 2.1640f, 2.0840f, 0.0f},
            /* hdGamma           */ {0.9520f, 0.9180f, 0.9000f, -0.7447f},
            /* hdLogEOffset      */ {-0.8360f, -0.8060f, -0.7840f, 0.0f},
            /* hdToe             */ {1.0380f, 1.0960f, 1.1520f, 0.0f},
            /* hdShoulder        */ {1.1960f, 1.2840f, 1.2380f, 0.0f},
            /* dirMatrixRow0     */ {1.14f, -0.07f, -0.03f, 0.0f},
            /* dirMatrixRow1     */ {-0.05f, 1.12f, -0.04f, 0.0f},
            /* dirMatrixRow2     */ {-0.03f, -0.05f, 1.10f, 0.0f},
            /* grainParams       */ {0.00056f, 0.044f, 0.48f, 0.50f},
            /* mcCrystalParams   */ {48.0f, -0.88f, 0.42f, 4.0f},
            /* mcSensitivity     */ {61.5f, 58.5f, 54.0f, 0.98f},
            /* mcLayerDMax       */ {2.03f, 2.01f, 1.94f, 1.0f},
            /* printCurveParams  */ {1.54f, 0.16f, 0.007f, 0.20f},
            /* dyeMatrixRow0     */ {1.10f, -0.03f, -0.06f, 0.0f},
            /* dyeMatrixRow1     */ {0.04f, 0.99f, -0.03f, 0.0f},
            /* dyeMatrixRow2     */ {-0.03f, 0.03f, 0.90f, 0.0f},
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
