#include "calibration.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>

namespace agx::cli {

namespace {

constexpr float kTwoPi = 6.28318530718f;
constexpr float kInvTwoPi = 0.15915494309f;
constexpr float kLog10E = 0.43429448190f;

uint32_t pcgHash(uint32_t v) {
    const uint32_t state = v * 747796405u + 2891336453u;
    const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

uint32_t pcgNext(uint32_t& state) {
    state = state * 747796405u + 2891336453u;
    const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float pcgFloat01(uint32_t& state) {
    return static_cast<float>(pcgNext(state) >> 8u) * (1.0f / 16777216.0f);
}

uint32_t pcgSeed5(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e) {
    uint32_t s = pcgHash(a ^ 0x9E3779B9u);
    s = pcgHash(s ^ (b + 0x85EBCA6Bu));
    s = pcgHash(s ^ (c + 0xC2B2AE35u));
    s = pcgHash(s ^ (d + 0x27D4EB2Fu));
    s = pcgHash(s ^ (e + 0x165667B1u));
    return s;
}

float sampleNormal(uint32_t& state) {
    const float u1 = std::max(pcgFloat01(state), 1e-6f);
    const float u2 = pcgFloat01(state);
    return std::sqrt(-2.0f * std::log(u1)) * std::cos(kTwoPi * u2);
}

bool testPoissonThresholdErlang(float lambda, int k, uint32_t& state) {
    if (lambda <= 0.0f) return false;
    float negLogProd = 0.0f;
    for (int i = 0; i < k; ++i) {
        negLogProd -= std::log(std::max(pcgFloat01(state), 1e-7f));
    }
    return negLogProd <= lambda;
}

float evalHdFraction(float logE, float gamma, float logEOffset, float toe, float shoulder) {
    const float dx = logE - logEOffset;
    const float blend = 1.0f / (1.0f + std::exp(-2.0f * dx));
    const float slopeShape = toe + (shoulder - toe) * blend;
    const float arg = std::clamp(4.0f * gamma * slopeShape * dx, -30.0f, 30.0f);
    return 1.0f / (1.0f + std::exp(-arg));
}

std::array<float, 3> applyDir(const std::array<float, 3>& dRaw, const FilmStockUBO& ubo) {
    std::array<float, 3> delta{
        std::max(dRaw[0] - ubo.hdDMin[0], 0.0f),
        std::max(dRaw[1] - ubo.hdDMin[1], 0.0f),
        std::max(dRaw[2] - ubo.hdDMin[2], 0.0f)
    };
    const auto dot3 = [](const float r[4], const std::array<float, 3>& v) {
        return r[0] * v[0] + r[1] * v[1] + r[2] * v[2];
    };
    return {
        std::max(ubo.hdDMin[0], ubo.hdDMin[0] + dot3(ubo.dirMatrixRow0, delta)),
        std::max(ubo.hdDMin[1], ubo.hdDMin[1] + dot3(ubo.dirMatrixRow1, delta)),
        std::max(ubo.hdDMin[2], ubo.hdDMin[2] + dot3(ubo.dirMatrixRow2, delta))
    };
}

float evalMultiStrataHdChannel(
    float logE,
    float gamma,
    float logEOffset,
    float toe,
    float shoulder,
    bool isSlide,
    const float wStrata[3],
    const float logShifts[3],
    float fogProb,
    float couplerSat,
    float depthAtten,
    float packDepthLog10) {
    float nutting = 0.0f;
    for (int s = 0; s < 3; ++s) {
        const float sLogE = logE + logShifts[s] - (depthAtten * static_cast<float>(s) * kLog10E) - packDepthLog10;
        const float f = evalHdFraction(sLogE, gamma, logEOffset, toe, shoulder);
        const float resp = isSlide ? ((1.0f - fogProb) * (1.0f - f)) : (fogProb + (1.0f - fogProb) * f);
        nutting += wStrata[s] * resp;
    }
    const float satNorm = 1.0f / std::max(1.0f - std::exp(-kLog10E * couplerSat), 1e-4f);
    return (1.0f - std::exp(-kLog10E * couplerSat * nutting)) * satNorm;
}

std::array<float, 3> evalHybridDensity(float exposure, const FilmStockUBO& ubo) {
    const bool isMono = ubo.stockMeta[1] > 0.5f;
    const bool isSlide = ubo.stockMeta[2] > 0.5f;
    const float logE = std::log10(std::max(exposure, 1e-6f));

    float wStrata[3] = {
        std::max(ubo.mcStrataWeights[0], 0.05f),
        std::max(ubo.mcStrataWeights[1], 0.05f),
        std::max(ubo.mcStrataWeights[2], 0.05f)
    };
    const float wSum = wStrata[0] + wStrata[1] + wStrata[2];
    for (int s = 0; s < 3; ++s) wStrata[s] /= wSum;

    const float fogProb = std::clamp(ubo.mcStrataWeights[3], 0.0f, 0.15f);
    const float logShifts[3] = {ubo.mcStrataLogSpeed[0], ubo.mcStrataLogSpeed[1], ubo.mcStrataLogSpeed[2]};
    const float couplerSat = std::max(ubo.mcStrataRadius[3], 0.5f);
    const float depthAtten = std::max(ubo.dirSpatialParams[3], 0.0f);

    std::array<float, 3> dRaw{};
    if (isMono) {
        const float dFrac = evalMultiStrataHdChannel(
            logE, ubo.hdGamma[0], ubo.hdLogEOffset[0], ubo.hdToe[0], ubo.hdShoulder[0],
            isSlide, wStrata, logShifts, fogProb, couplerSat, depthAtten, 0.0f);
        const float d = ubo.hdDMin[0] + (ubo.hdDMax[0] - ubo.hdDMin[0]) * dFrac;
        dRaw = {d, d, d};
    } else {
        const float packStep = depthAtten * 0.35f * kLog10E;
        for (int c = 0; c < 3; ++c) {
            const float packDepthLog10 = static_cast<float>(2 - c) * packStep;
            const float dFrac = evalMultiStrataHdChannel(
                logE, ubo.hdGamma[c], ubo.hdLogEOffset[c], ubo.hdToe[c], ubo.hdShoulder[c],
                isSlide, wStrata, logShifts, fogProb, couplerSat, depthAtten, packDepthLog10);
            dRaw[c] = ubo.hdDMin[c] + (ubo.hdDMax[c] - ubo.hdDMin[c]) * dFrac;
        }
    }
    return applyDir(dRaw, ubo);
}

// Mirrors Pass 3B (emulsion_montecarlo.comp) 3-stratum Nutting/Beer-Lambert + Erlang-4 + fog + r^p simulation
std::array<float, 3> simulateMcPatchMean(float exposure, const FilmStockUBO& ubo, uint32_t patchSize, uint32_t seed) {
    const bool isMono = ubo.stockMeta[1] > 0.5f;
    const bool isSlide = ubo.stockMeta[2] > 0.5f;
    const int totalCrystals = std::clamp(static_cast<int>(std::round(ubo.mcCrystalParams[0])), 12, 192);
    const float sigmaR = ubo.mcCrystalParams[2];
    const int latentK = std::clamp(static_cast<int>(std::round(ubo.mcCrystalParams[3])), 1, 8);
    const float dyeCloudScale = std::max(ubo.mcSensitivity[3], 0.5f);
    const float fogProb = std::clamp(ubo.mcStrataWeights[3], 0.0f, 0.15f);
    const float volExp = std::clamp(ubo.mcStrataLogSpeed[3], 1.5f, 3.5f);
    const float couplerSat = std::max(ubo.mcStrataRadius[3], 0.5f);
    const float depthAtten = std::max(ubo.dirSpatialParams[3], 0.0f);

    float wStrata[3] = {
        std::max(ubo.mcStrataWeights[0], 0.05f),
        std::max(ubo.mcStrataWeights[1], 0.05f),
        std::max(ubo.mcStrataWeights[2], 0.05f)
    };
    const float wSum = wStrata[0] + wStrata[1] + wStrata[2];
    for (int s = 0; s < 3; ++s) wStrata[s] /= wSum;

    const int nFast = std::max(4, static_cast<int>(std::round(totalCrystals * wStrata[0])));
    const int nMed  = std::max(4, static_cast<int>(std::round(totalCrystals * wStrata[1])));
    const int nSlow = std::max(4, totalCrystals - nFast - nMed);
    const int strataCounts[3] = {nFast, nMed, nSlow};

    const float satNorm = 1.0f / std::max(1.0f - std::exp(-kLog10E * couplerSat), 1e-4f);
    const uint32_t layerCount = isMono ? 1u : 3u;
    std::array<double, 3> sumD{0.0, 0.0, 0.0};
    const double invPix = 1.0 / static_cast<double>(patchSize * patchSize);

    for (uint32_t py = 0; py < patchSize; ++py) {
        for (uint32_t px = 0; px < patchSize; ++px) {
            const float vx = static_cast<float>(px) * 0.5f + 0.25f;
            const float vy = static_cast<float>(py) * 0.5f + 0.25f;
            const int baseCx = static_cast<int>(std::floor(vx));
            const int baseCy = static_cast<int>(std::floor(vy));

            std::array<float, 3> dRaw{0.f, 0.f, 0.f};
            for (uint32_t layer = 0; layer < layerCount; ++layer) {
                const float baseSens = ubo.mcSensitivity[layer];
                const float packDepthFactor = isMono
                    ? 1.0f
                    : std::exp(-depthAtten * 0.35f * static_cast<float>(2u - layer));

                float nuttingSum = 0.0f;
                for (int s = 0; s < 3; ++s) {
                    const int nS = strataCounts[s];
                    const float wS = wStrata[s];
                    const float muS = ubo.mcStrataRadius[s];
                    const float logSpeedShift = ubo.mcStrataLogSpeed[s];

                    const float stratumDepthAtten = std::exp(-depthAtten * static_cast<float>(s)) * packDepthFactor;
                    const float etaS = baseSens * std::pow(10.0f, logSpeedShift) * stratumDepthAtten * std::exp(-volExp * muS);
                    const float invMeanG = std::exp(-(volExp * muS + 0.5f * volExp * volExp * sigmaR * sigmaR));

                    float stratumAccum = 0.0f;
                    const uint32_t layerStratumKey = layer * 4u + static_cast<uint32_t>(s);

                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int cx = baseCx + dx;
                            const int cy = baseCy + dy;
                            for (int cIdx = 0; cIdx < nS; ++cIdx) {
                                uint32_t rng = pcgSeed5(
                                    static_cast<uint32_t>(cx),
                                    static_cast<uint32_t>(cy),
                                    layerStratumKey,
                                    static_cast<uint32_t>(cIdx),
                                    seed);

                                const float ux = pcgFloat01(rng);
                                const float uy = pcgFloat01(rng);
                                const float rx = static_cast<float>(cx) + ux;
                                const float ry = static_cast<float>(cy) + uy;

                                const float radius = std::exp(muS + sigmaR * sampleNormal(rng));
                                const float sigma = std::clamp(radius * dyeCloudScale, 0.28f, 0.48f);
                                const float sigma2 = sigma * sigma;

                                const float ddx = vx - rx;
                                const float ddy = vy - ry;
                                const float dist2 = ddx * ddx + ddy * ddy;
                                if (dist2 > 9.0f * sigma2) {
                                    continue;
                                }

                                const float gVal = (volExp > 2.5f)
                                    ? (radius * radius * radius)
                                    : (radius * radius);
                                const float lambda = exposure * etaS * gVal;

                                const bool exposed = testPoissonThresholdErlang(lambda, latentK, rng);
                                const bool fogged = (fogProb > 0.0f) && (pcgFloat01(rng) < fogProb);
                                const bool formsDye = isSlide ? (!exposed && !fogged) : (exposed || fogged);

                                if (formsDye) {
                                    const float relMass = gVal * invMeanG;
                                    const float gauss = (kInvTwoPi / sigma2) * std::exp(-0.5f * dist2 / sigma2);
                                    stratumAccum += relMass * gauss;
                                }
                            }
                        }
                    }

                    nuttingSum += wS * (stratumAccum / static_cast<float>(nS));
                }

                const float dOptRaw = kLog10E * couplerSat * nuttingSum;
                const float dEffFrac = (1.0f - std::exp(-dOptRaw)) * satNorm;
                dRaw[layer] = ubo.hdDMin[layer] + ubo.mcLayerDMax[layer] * dEffFrac;
            }
            if (isMono) {
                dRaw[1] = dRaw[0];
                dRaw[2] = dRaw[0];
            }

            const auto dFinal = applyDir(dRaw, ubo);
            sumD[0] += dFinal[0];
            sumD[1] += dFinal[1];
            sumD[2] += dFinal[2];
        }
    }

    return {
        static_cast<float>(sumD[0] * invPix),
        static_cast<float>(sumD[1] * invPix),
        static_cast<float>(sumD[2] * invPix)
    };
}

float computeRmse(const std::vector<WedgeStopSample>& stops, const FilmStockUBO& ubo) {
    double sqSum = 0.0;
    size_t n = 0;
    for (const auto& s : stops) {
        const auto h = evalHybridDensity(s.linearExposure, ubo);
        for (int c = 0; c < 3; ++c) {
            const double diff = static_cast<double>(h[c]) - static_cast<double>(s.mcMeanDensity[c]);
            sqSum += diff * diff;
            ++n;
        }
    }
    return static_cast<float>(std::sqrt(sqSum / std::max<size_t>(n, 1u)));
}

} // namespace

StockCalibrationReport calibrateStockHybridToMc(StockId stock, uint32_t patchSize, uint32_t seed) {
    StockCalibrationReport report{};
    report.stock = stock;
    const FilmStockUBO baseUbo = getFilmStockUbo(stock);
    report.fittedUbo = baseUbo;

    // 16-stop linear exposure wedge from -8.0 EV to +8.0 EV in 1.0 EV steps (17 patches)
    report.stops.reserve(17);
    for (int ev = -8; ev <= 8; ++ev) {
        WedgeStopSample s{};
        s.ev = static_cast<float>(ev);
        s.linearExposure = 0.18f * std::pow(2.0f, s.ev);
        s.log10E = std::log10(std::max(s.linearExposure, 1e-6f));
        s.mcMeanDensity = simulateMcPatchMean(s.linearExposure, baseUbo, patchSize, seed + static_cast<uint32_t>(ev + 16) * 97u);
        s.hybridBeforeDensity = evalHybridDensity(s.linearExposure, baseUbo);
        report.stops.push_back(s);
    }

    report.rmseBefore = computeRmse(report.stops, baseUbo);

    // Coordinate-descent numerical fit of Pass 3A H&D parameters (gamma, logEOffset, toe, shoulder, dMax)
    FilmStockUBO best = baseUbo;
    float bestRmse = report.rmseBefore;
    const bool isMono = baseUbo.stockMeta[1] > 0.5f;
    const int channels = isMono ? 1 : 3;

    const std::array<float, 4> stepScales{0.12f, 0.04f, 0.012f, 0.004f};
    for (float step : stepScales) {
        for (int iter = 0; iter < 8; ++iter) {
            bool improved = false;
            for (int c = 0; c < channels; ++c) {
                auto tryParam = [&](float& param, float delta, float lo, float hi) {
                    const float orig = param;
                    const float cand = std::clamp(orig + delta, lo, hi);
                    if (std::abs(cand - orig) < 1e-6f) return;
                    param = cand;
                    if (isMono) {
                        best.hdGamma[1] = best.hdGamma[2] = best.hdGamma[0];
                        best.hdLogEOffset[1] = best.hdLogEOffset[2] = best.hdLogEOffset[0];
                        best.hdToe[1] = best.hdToe[2] = best.hdToe[0];
                        best.hdShoulder[1] = best.hdShoulder[2] = best.hdShoulder[0];
                        best.hdDMax[1] = best.hdDMax[2] = best.hdDMax[0];
                    }
                    const float rmse = computeRmse(report.stops, best);
                    if (rmse + 1e-6f < bestRmse) {
                        bestRmse = rmse;
                        improved = true;
                    } else {
                        param = orig;
                        if (isMono) {
                            best.hdGamma[1] = best.hdGamma[2] = best.hdGamma[0];
                            best.hdLogEOffset[1] = best.hdLogEOffset[2] = best.hdLogEOffset[0];
                            best.hdToe[1] = best.hdToe[2] = best.hdToe[0];
                            best.hdShoulder[1] = best.hdShoulder[2] = best.hdShoulder[0];
                            best.hdDMax[1] = best.hdDMax[2] = best.hdDMax[0];
                        }
                    }
                };

                tryParam(best.hdGamma[c], +step, 0.15f, 2.20f);
                tryParam(best.hdGamma[c], -step, 0.15f, 2.20f);
                tryParam(best.hdLogEOffset[c], +step, -2.50f, 1.00f);
                tryParam(best.hdLogEOffset[c], -step, -2.50f, 1.00f);
                tryParam(best.hdToe[c], +step * 1.5f, 0.25f, 2.50f);
                tryParam(best.hdToe[c], -step * 1.5f, 0.25f, 2.50f);
                tryParam(best.hdShoulder[c], +step * 1.5f, 0.25f, 2.50f);
                tryParam(best.hdShoulder[c], -step * 1.5f, 0.25f, 2.50f);
                tryParam(best.hdDMax[c], +step, best.hdDMin[c] + 0.5f, 3.60f);
                tryParam(best.hdDMax[c], -step, best.hdDMin[c] + 0.5f, 3.60f);
            }
            if (!improved) break;
        }
    }

    report.fittedUbo = best;
    report.rmseAfter = bestRmse;
    for (auto& s : report.stops) {
        s.hybridFittedDensity = evalHybridDensity(s.linearExposure, best);
    }
    return report;
}

void printCalibrationReport(const StockCalibrationReport& report) {
    const FilmStockInfo& info = getFilmStockInfo(report.stock);
    std::cout << "\n========================================================================\n"
              << " 16-Stop MC -> Hybrid Parity Calibration: " << info.displayName
              << " (" << info.idName << ")\n"
              << "========================================================================\n"
              << std::fixed << std::setprecision(4)
              << " Density RMSE (before fit): " << report.rmseBefore << "\n"
              << " Density RMSE (after  fit): " << report.rmseAfter << "\n\n"
              << "   EV   log10(E) |  MC_C   MC_M   MC_Y  | Hyb_C  Hyb_M  Hyb_Y  | MaxErr\n"
              << "  ---------------+----------------------+----------------------+-------\n";

    for (const auto& s : report.stops) {
        const float maxErr = std::max({
            std::abs(s.mcMeanDensity[0] - s.hybridFittedDensity[0]),
            std::abs(s.mcMeanDensity[1] - s.hybridFittedDensity[1]),
            std::abs(s.mcMeanDensity[2] - s.hybridFittedDensity[2])
        });
        std::cout << "  " << std::setw(4) << std::setprecision(1) << s.ev
                  << "  " << std::setw(8) << std::setprecision(3) << s.log10E << " | "
                  << std::setw(6) << s.mcMeanDensity[0] << " "
                  << std::setw(6) << s.mcMeanDensity[1] << " "
                  << std::setw(6) << s.mcMeanDensity[2] << " | "
                  << std::setw(6) << s.hybridFittedDensity[0] << " "
                  << std::setw(6) << s.hybridFittedDensity[1] << " "
                  << std::setw(6) << s.hybridFittedDensity[2] << " | "
                  << std::setw(6) << maxErr << "\n";
    }

    const auto& u = report.fittedUbo;
    std::cout << "\n Fitted FilmStockUBO H&D Parameters:\n" << std::setprecision(4)
              << "   hdDMax       = {" << u.hdDMax[0] << "f, " << u.hdDMax[1] << "f, " << u.hdDMax[2] << "f, 0.0f}\n"
              << "   hdGamma      = {" << u.hdGamma[0] << "f, " << u.hdGamma[1] << "f, " << u.hdGamma[2] << "f, -0.7447f}\n"
              << "   hdLogEOffset = {" << u.hdLogEOffset[0] << "f, " << u.hdLogEOffset[1] << "f, " << u.hdLogEOffset[2] << "f, 0.0f}\n"
              << "   hdToe        = {" << u.hdToe[0] << "f, " << u.hdToe[1] << "f, " << u.hdToe[2] << "f, 0.0f}\n"
              << "   hdShoulder   = {" << u.hdShoulder[0] << "f, " << u.hdShoulder[1] << "f, " << u.hdShoulder[2] << "f, 0.0f}\n";
}

} // namespace agx::cli
