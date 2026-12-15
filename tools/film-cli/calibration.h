#pragma once

#include <agx/stock_types.h>

#include <array>
#include <vector>

namespace agx::cli {

struct WedgeStopSample {
    float ev = 0.0f;
    float linearExposure = 0.18f;
    float log10E = -0.7447f;
    std::array<float, 3> mcMeanDensity{0.f, 0.f, 0.f};
    std::array<float, 3> hybridBeforeDensity{0.f, 0.f, 0.f};
    std::array<float, 3> hybridFittedDensity{0.f, 0.f, 0.f};
};

struct StockCalibrationReport {
    StockId stock = StockId::PORTRA_400;
    FilmStockUBO fittedUbo{};
    float rmseBefore = 0.0f;
    float rmseAfter = 0.0f;
    std::vector<WedgeStopSample> stops;
};

// Runs a 16-stop linear exposure wedge (-8 EV to +8 EV around mid-gray 0.18) through the exact
// Pass 3B Monte Carlo physics model and fits Pass 3A Hybrid H&D curve parameters (gamma, logEOffset,
// toe, shoulder) to minimize MSE between Hybrid and Monte Carlo mean tone/color density.
StockCalibrationReport calibrateStockHybridToMc(StockId stock, uint32_t patchSize = 48u, uint32_t seed = 1337u);

void printCalibrationReport(const StockCalibrationReport& report);

} // namespace agx::cli
