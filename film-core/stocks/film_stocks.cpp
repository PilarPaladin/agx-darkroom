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
            /* hdDMax            */ {2.0560f, 2.0720f, 2.0160f, 0.0f},
            /* hdGamma           */ {0.7080f, 0.7380f, 0.7960f, -0.7447f},
            /* hdLogEOffset      */ {-0.7740f, -0.7760f, -0.7440f, 0.0f},
            /* hdToe             */ {0.9560f, 0.9180f, 0.8580f, 0.0f},
            /* hdShoulder        */ {0.9360f, 0.9020f, 0.8380f, 0.0f},
            /* dirMatrixRow0     */ {1.08f, -0.05f, -0.02f, 0.0f},
            /* dirMatrixRow1     */ {-0.04f, 1.07f, -0.03f, 0.0f},
            /* dirMatrixRow2     */ {-0.02f, -0.04f, 1.06f, 0.0f},
            /* grainParams       */ {0.00050f, 0.042f, 0.45f, 0.55f},
            /* mcCrystalParams   */ {9.0f, -1.10f, 0.68f, 4.0f},
            /* mcSensitivity     */ {186.0f, 182.0f, 174.0f, 1.45f},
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
            /* hdDMax            */ {2.1840f, 2.2000f, 2.2400f, 0.0f},
            /* hdGamma           */ {0.7240f, 0.7040f, 0.9320f, -0.7447f},
            /* hdLogEOffset      */ {-0.7640f, -0.7680f, -0.7360f, 0.0f},
            /* hdToe             */ {1.0240f, 1.0960f, 0.8460f, 0.0f},
            /* hdShoulder        */ {1.1020f, 1.1220f, 0.8540f, 0.0f},
            /* dirMatrixRow0     */ {1.12f, -0.07f, -0.03f, 0.0f},
            /* dirMatrixRow1     */ {-0.05f, 1.10f, -0.05f, 0.0f},
            /* dirMatrixRow2     */ {-0.03f, -0.06f, 1.11f, 0.0f},
            /* grainParams       */ {0.00070f, 0.068f, 0.55f, 0.65f},
            /* mcCrystalParams   */ {7.0f, -0.95f, 0.56f, 4.0f},
            /* mcSensitivity     */ {140.0f, 134.0f, 128.0f, 1.55f},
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
            /* hdDMax            */ {2.2640f, 2.2640f, 2.2640f, 0.0f},
            /* hdGamma           */ {0.8840f, 0.8840f, 0.8840f, -0.7447f},
            /* hdLogEOffset      */ {-0.7580f, -0.7580f, -0.7580f, 0.0f},
            /* hdToe             */ {0.9700f, 0.9700f, 0.9700f, 0.0f},
            /* hdShoulder        */ {1.0160f, 1.0160f, 1.0160f, 0.0f},
            /* dirMatrixRow0     */ {1.00f, 0.00f, 0.00f, 0.0f},
            /* dirMatrixRow1     */ {0.00f, 1.00f, 0.00f, 0.0f},
            /* dirMatrixRow2     */ {0.00f, 0.00f, 1.00f, 0.0f},
            /* grainParams       */ {0.00064f, 0.072f, 0.60f, 0.00f},
            /* mcCrystalParams   */ {8.0f, -0.98f, 0.48f, 4.0f},
            /* mcSensitivity     */ {145.0f, 145.0f, 145.0f, 1.38f},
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
            /* hdDMax            */ {3.1380f, 3.1920f, 3.1080f, 0.0f},
            /* hdGamma           */ {0.9520f, 1.1360f, 1.0240f, -0.7447f},
            /* hdLogEOffset      */ {-0.7540f, -0.7580f, -0.7560f, 0.0f},
            /* hdToe             */ {1.1360f, 0.9740f, 1.1660f, 0.0f},
            /* hdShoulder        */ {1.5080f, 1.2460f, 1.2960f, 0.0f},
            /* dirMatrixRow0     */ {1.22f, -0.11f, -0.06f, 0.0f},
            /* dirMatrixRow1     */ {-0.08f, 1.24f, -0.10f, 0.0f},
            /* dirMatrixRow2     */ {-0.06f, -0.10f, 1.20f, 0.0f},
            /* grainParams       */ {0.00028f, 0.022f, 0.35f, 0.40f},
            /* mcCrystalParams   */ {12.0f, -1.25f, 0.28f, 4.0f},
            /* mcSensitivity     */ {250.0f, 250.0f, 246.0f, 1.30f},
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
            /* hdDMax            */ {2.1640f, 2.1440f, 2.0640f, 0.0f},
            /* hdGamma           */ {0.8800f, 0.8500f, 0.8160f, -0.7447f},
            /* hdLogEOffset      */ {-0.7880f, -0.7700f, -0.7240f, 0.0f},
            /* hdToe             */ {0.8820f, 0.9220f, 0.9660f, 0.0f},
            /* hdShoulder        */ {0.8900f, 0.9180f, 0.9800f, 0.0f},
            /* dirMatrixRow0     */ {1.14f, -0.07f, -0.03f, 0.0f},
            /* dirMatrixRow1     */ {-0.05f, 1.12f, -0.04f, 0.0f},
            /* dirMatrixRow2     */ {-0.03f, -0.05f, 1.10f, 0.0f},
            /* grainParams       */ {0.00056f, 0.050f, 0.48f, 0.58f},
            /* mcCrystalParams   */ {9.0f, -1.06f, 0.56f, 4.0f},
            /* mcSensitivity     */ {180.0f, 170.0f, 156.0f, 1.48f},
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
