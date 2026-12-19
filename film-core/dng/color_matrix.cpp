#include "agx/dng_loader.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace agx {
namespace {

using Vec3 = std::array<double, 3>;
using Mat3 = std::array<double, 9>;

constexpr Mat3 kIdentityMat3 = {
    1.0, 0.0, 0.0,
    0.0, 1.0, 0.0,
    0.0, 0.0, 1.0
};

// CIE D50 white point (ICC / DNG PCS standard, Y = 1.0)
constexpr Vec3 kD50Xyz = {0.96422, 1.0, 0.82521};
// ACES D60 white point (Academy S-2014-004, xy = 0.32168, 0.33767, Y = 1.0)
constexpr Vec3 kD60Xyz = {0.9526460745698463, 1.0, 1.0088251843515859};

// Bradford chromatic adaptation cone-response matrix
constexpr Mat3 kBradford = {
     0.8951000,  0.2664000, -0.1614000,
    -0.7502000,  1.7135000,  0.0367000,
     0.0389000, -0.0685000,  1.0296000
};

constexpr Mat3 kBradfordInv = {
     0.9869929055, -0.1470542564,  0.1599626517,
     0.4323052697,  0.5183602715,  0.0492912282,
    -0.0085286646,  0.0400428217,  0.9684866958
};

// Academy S-2014-004 CIE XYZ (D60) -> Linear ACEScg (AP1, D60)
constexpr Mat3 kXyzD60ToAcescg = {
     1.6410233797, -0.3248032942, -0.2364246952,
    -0.6636628587,  1.6153315917,  0.0167563477,
     0.0117218943, -0.0082844420,  0.9883948585
};

// sRGB D65 -> XYZ D65 fallback matrix if a DNG lacks any ColorMatrix/ForwardMatrix
constexpr Mat3 kSrgbToXyzD65 = {
    0.4124564, 0.3575761, 0.1804375,
    0.2126729, 0.7151522, 0.0721750,
    0.0193339, 0.1191920, 0.9503041
};

Mat3 toDoubleMat3(const std::array<float, 9>& m) {
    Mat3 out{};
    for (size_t i = 0; i < 9; ++i) {
        out[i] = static_cast<double>(m[i]);
    }
    return out;
}

std::array<float, 9> toFloatMat3(const Mat3& m) {
    std::array<float, 9> out{};
    for (size_t i = 0; i < 9; ++i) {
        out[i] = static_cast<float>(m[i]);
    }
    return out;
}

Mat3 mulMat3(const Mat3& a, const Mat3& b) {
    Mat3 c{};
    for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col) {
            c[r * 3 + col] =
                a[r * 3 + 0] * b[0 * 3 + col] +
                a[r * 3 + 1] * b[1 * 3 + col] +
                a[r * 3 + 2] * b[2 * 3 + col];
        }
    }
    return c;
}

Vec3 mulMat3Vec3(const Mat3& m, const Vec3& v) {
    return {
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2]
    };
}

Mat3 diagMat3(double a, double b, double c) {
    return {
        a, 0.0, 0.0,
        0.0, b, 0.0,
        0.0, 0.0, c
    };
}

bool invertMat3(const Mat3& m, Mat3& invOut) {
    const double c00 = m[4] * m[8] - m[5] * m[7];
    const double c01 = -(m[3] * m[8] - m[5] * m[6]);
    const double c02 = m[3] * m[7] - m[4] * m[6];

    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    if (std::fabs(det) < 1e-12) {
        return false;
    }

    const double invDet = 1.0 / det;
    invOut[0] = c00 * invDet;
    invOut[1] = -(m[1] * m[8] - m[2] * m[7]) * invDet;
    invOut[2] = (m[1] * m[5] - m[2] * m[4]) * invDet;

    invOut[3] = c01 * invDet;
    invOut[4] = (m[0] * m[8] - m[2] * m[6]) * invDet;
    invOut[5] = -(m[0] * m[5] - m[2] * m[3]) * invDet;

    invOut[6] = c02 * invDet;
    invOut[7] = -(m[0] * m[7] - m[1] * m[6]) * invDet;
    invOut[8] = (m[0] * m[4] - m[1] * m[3]) * invDet;
    return true;
}

Mat3 bradfordAdaptation(const Vec3& srcWhiteXyz, const Vec3& dstWhiteXyz) {
    const Vec3 srcCone = mulMat3Vec3(kBradford, srcWhiteXyz);
    const Vec3 dstCone = mulMat3Vec3(kBradford, dstWhiteXyz);

    const double s0 = (std::fabs(srcCone[0]) > 1e-9) ? (dstCone[0] / srcCone[0]) : 1.0;
    const double s1 = (std::fabs(srcCone[1]) > 1e-9) ? (dstCone[1] / srcCone[1]) : 1.0;
    const double s2 = (std::fabs(srcCone[2]) > 1e-9) ? (dstCone[2] / srcCone[2]) : 1.0;

    return mulMat3(kBradfordInv, mulMat3(diagMat3(s0, s1, s2), kBradford));
}

double illuminantTagToKelvin(uint32_t lightSourceTag) {
    switch (lightSourceTag) {
        case 1:  return 5500.0; // Daylight
        case 2:  return 4200.0; // Fluorescent
        case 3:  return 2856.0; // Tungsten (incandescent)
        case 4:  return 5500.0; // Flash
        case 9:  return 5500.0; // Fine weather
        case 10: return 6500.0; // Cloudy weather
        case 11: return 7500.0; // Shade
        case 12: return 6400.0; // Daylight fluorescent (D 5700 - 7100K)
        case 13: return 5000.0; // Day white fluorescent (N 4600 - 5400K)
        case 14: return 4200.0; // Cool white fluorescent (W 3900 - 4500K)
        case 15: return 3450.0; // White fluorescent (WW 3200 - 3700K)
        case 17: return 2856.0; // Standard light A
        case 18: return 4874.0; // Standard light B
        case 19: return 6774.0; // Standard light C
        case 20: return 5503.0; // D55
        case 21: return 6504.0; // D65
        case 22: return 7504.0; // D75
        case 23: return 5003.0; // D50
        case 24: return 3200.0; // ISO studio tungsten
        default: return 5500.0;
    }
}

// Converts correlated color temperature (Kelvin) to CIE 1931 xy on the Planckian/Daylight locus
// (Kang et al. 2002 cubic approximation for Planckian locus, continuous across 1667K..25000K).
std::pair<double, double> cctToXy(double kelvin) {
    const double T = std::clamp(kelvin, 1667.0, 25000.0);
    const double invT = 1000.0 / T;
    const double invT2 = invT * invT;
    const double invT3 = invT2 * invT;

    double x = 0.0;
    if (T <= 4000.0) {
        x = -0.2661239 * invT3 - 0.2343589 * invT2 + 0.8776956 * invT + 0.179910;
    } else {
        x = -3.0258469 * invT3 + 2.1070379 * invT2 + 0.2226347 * invT + 0.240390;
    }

    const double x2 = x * x;
    const double x3 = x2 * x;
    double y = 0.0;
    if (T <= 2222.0) {
        y = -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683;
    } else if (T <= 4000.0) {
        y = -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867;
    } else {
        y = 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
    }

    return {x, y};
}

// CIE 1931 Daylight D-series illuminant locus (accurate for daylight film stocks like 5500K D55,
// sitting at Duv ~ +0.0032 instead of Planckian Duv = 0; smoothly blends to Planckian below 4500K
// for 3200K tungsten emulsions like CineStill 800T).
std::pair<double, double> stockIlluminantToXy(double kelvin) {
    const double T = std::clamp(kelvin, 1667.0, 25000.0);
    if (T <= 3500.0) {
        return cctToXy(T);
    }
    const double invT = 1000.0 / T;
    const double invT2 = invT * invT;
    const double invT3 = invT2 * invT;
    const double xD = (T <= 7000.0)
        ? (-4.6070 * invT3 + 2.9678 * invT2 + 0.09911 * invT + 0.244063)
        : (-2.0064 * invT3 + 1.9018 * invT2 + 0.24748 * invT + 0.237040);
    const double yD = -3.000 * xD * xD + 2.870 * xD - 0.275;
    if (T >= 4500.0) {
        return {xD, yD};
    }
    const auto [xP, yP] = cctToXy(T);
    const double t = (T - 3500.0) / 1000.0;
    return {xP + (xD - xP) * t, yP + (yD - yP) * t};
}

// Convert xy <-> CIE 1960 UCS (u, v) for accurate perpendicular tint (Duv) shifting.
std::pair<double, double> xyToUv60(double x, double y) {
    const double denom = -2.0 * x + 12.0 * y + 3.0;
    if (std::fabs(denom) < 1e-12) {
        return {0.2, 0.3};
    }
    return {(4.0 * x) / denom, (6.0 * y) / denom};
}

std::pair<double, double> uv60ToXy(double u, double v) {
    const double denom = 2.0 * u - 8.0 * v + 4.0;
    if (std::fabs(denom) < 1e-12) {
        return {0.3127, 0.3290};
    }
    return {(3.0 * u) / denom, (2.0 * v) / denom};
}

// Apply tint shift (in normalized Duv units, positive = magenta, negative = green)
// perpendicular to the Planckian locus in CIE 1960 UCS space.
std::pair<double, double> cctTintToXy(double kelvin, double duv) {
    const auto [x0, y0] = cctToXy(kelvin);
    if (std::fabs(duv) < 1e-9) {
        return {x0, y0};
    }

    const double eps = std::max(10.0, kelvin * 0.005);
    const auto [xm, ym] = cctToXy(std::max(1667.0, kelvin - eps));
    const auto [xp, yp] = cctToXy(std::min(25000.0, kelvin + eps));

    const auto [u0, v0] = xyToUv60(x0, y0);
    const auto [um, vm] = xyToUv60(xm, ym);
    const auto [up, vp] = xyToUv60(xp, yp);

    double du = up - um;
    double dv = vp - vm;
    const double len = std::hypot(du, dv);
    if (len < 1e-12) {
        return {x0, y0};
    }
    du /= len;
    dv /= len;

    // Normal pointing towards green (+v in UCS when moving toward higher K / lower u).
    // Moving toward higher K moves -u, -v, so (-dv, +du) points toward +u (green/yellow? check):
    // Let's make sign unambiguous: lower v is magenta, higher v is green.
    double nu = -dv;
    double nv = du;
    if (nv < 0.0) {
        nu = -nu;
        nv = -nv;
    }

    // Standard Lightroom/Darkroom convention:
    // +tintShift shifts the assumed illuminant greener (+nv), so balancing it out makes the image MORE MAGENTA.
    const double uNew = u0 + nu * duv;
    const double vNew = v0 + nv * duv;
    const auto [xn, yn] = uv60ToXy(uNew, vNew);
    return {std::clamp(xn, 0.05, 0.75), std::clamp(yn, 0.05, 0.85)};
}

// Invert CIE xy to (CCT in Kelvin, Duv in CIE 1960 UCS) via McCamy seed + golden-section search.
std::pair<double, double> xyToCctDuv(double x, double y) {
    const auto [ut, vt] = xyToUv60(x, y);

    auto distSqForT = [&](double T) -> double {
        const auto [lx, ly] = cctToXy(T);
        const auto [lu, lv] = xyToUv60(lx, ly);
        const double du = ut - lu;
        const double dv = vt - lv;
        return du * du + dv * dv;
    };

    // Search in mired space (1e6 / T) where locus spacing is nearly uniform.
    double lo = 1e6 / 25000.0; // 40 mireds
    double hi = 1e6 / 1667.0;  // 600 mireds
    constexpr double kPhi = 0.6180339887498949;

    double x1 = hi - kPhi * (hi - lo);
    double x2 = lo + kPhi * (hi - lo);
    double f1 = distSqForT(1e6 / x1);
    double f2 = distSqForT(1e6 / x2);

    for (int iter = 0; iter < 40; ++iter) {
        if (f1 < f2) {
            hi = x2;
            x2 = x1;
            f2 = f1;
            x1 = hi - kPhi * (hi - lo);
            f1 = distSqForT(1e6 / x1);
        } else {
            lo = x1;
            x1 = x2;
            f1 = f2;
            x2 = lo + kPhi * (hi - lo);
            f2 = distSqForT(1e6 / x2);
        }
    }

    const double bestMired = 0.5 * (lo + hi);
    const double bestT = std::clamp(1e6 / bestMired, 1667.0, 25000.0);

    const auto [lx, ly] = cctToXy(bestT);
    const auto [lu, lv] = xyToUv60(lx, ly);
    const double duvMag = std::hypot(ut - lu, vt - lv);
    const double duvSign = (vt >= lv) ? 1.0 : -1.0;
    return {bestT, duvSign * duvMag};
}

Vec3 xyToXyz(double x, double y) {
    const double safeY = std::max(y, 1e-6);
    return {x / safeY, 1.0, (1.0 - x - y) / safeY};
}

Mat3 interpolateMired(const Mat3& m1,
                      const Mat3& m2,
                      double t1Kelvin,
                      double t2Kelvin,
                      double targetKelvin) {
    const double mired1 = 1e6 / std::max(t1Kelvin, 1000.0);
    const double mired2 = 1e6 / std::max(t2Kelvin, 1000.0);
    const double miredT = 1e6 / std::clamp(targetKelvin, 1667.0, 25000.0);

    double w1 = 0.5;
    if (std::fabs(mired1 - mired2) > 1e-6) {
        w1 = std::clamp((miredT - mired2) / (mired1 - mired2), 0.0, 1.0);
    }
    const double w2 = 1.0 - w1;

    Mat3 out{};
    for (size_t i = 0; i < 9; ++i) {
        out[i] = w1 * m1[i] + w2 * m2[i];
    }
    return out;
}

} // namespace

ColorTransformResult computeCameraToAcescg(const DngMetadata& meta,
                                           bool assistedMode,
                                           float stockNativeKelvin,
                                           float tempShiftKelvin,
                                           float tintShift) {
    ColorTransformResult result;

    const double t1 = illuminantTagToKelvin(meta.calibrationIlluminant1);
    const double t2 = illuminantTagToKelvin(meta.calibrationIlluminant2);

    const bool hasDualCm = meta.hasColorMatrix1 && meta.hasColorMatrix2;
    const bool hasAnyCm = meta.hasColorMatrix1 || meta.hasColorMatrix2;
    const bool hasDualFm = meta.hasForwardMatrix1 && meta.hasForwardMatrix2;
    const bool hasAnyFm = meta.hasForwardMatrix1 || meta.hasForwardMatrix2;

    const Mat3 cm1 = meta.hasColorMatrix1 ? toDoubleMat3(meta.colorMatrix1) : kIdentityMat3;
    const Mat3 cm2 = meta.hasColorMatrix2 ? toDoubleMat3(meta.colorMatrix2) : cm1;

    const Mat3 cc1 = meta.hasCameraCalibration1 ? toDoubleMat3(meta.cameraCalibration1) : kIdentityMat3;
    const Mat3 cc2 = meta.hasCameraCalibration2 ? toDoubleMat3(meta.cameraCalibration2) : cc1;

    const Mat3 fm1 = meta.hasForwardMatrix1 ? toDoubleMat3(meta.forwardMatrix1) : kIdentityMat3;
    const Mat3 fm2 = meta.hasForwardMatrix2 ? toDoubleMat3(meta.forwardMatrix2) : fm1;

    auto getInterpolatedCM = [&](double kelvin) -> Mat3 {
        if (hasDualCm) {
            return interpolateMired(cm1, cm2, t1, t2, kelvin);
        }
        return meta.hasColorMatrix1 ? cm1 : cm2;
    };

    auto getInterpolatedCC = [&](double kelvin) -> Mat3 {
        if (meta.hasCameraCalibration1 && meta.hasCameraCalibration2) {
            return interpolateMired(cc1, cc2, t1, t2, kelvin);
        }
        return meta.hasCameraCalibration1 ? cc1 : cc2;
    };

    auto getInterpolatedFM = [&](double kelvin) -> Mat3 {
        if (hasDualFm) {
            return interpolateMired(fm1, fm2, t1, t2, kelvin);
        }
        return meta.hasForwardMatrix1 ? fm1 : fm2;
    };

    // Validate AnalogBalance (tag 50727; default identity 1,1,1)
    const Mat3 abMat = diagMat3(
        meta.analogBalance[0] > 1e-5f ? static_cast<double>(meta.analogBalance[0]) : 1.0,
        meta.analogBalance[1] > 1e-5f ? static_cast<double>(meta.analogBalance[1]) : 1.0,
        meta.analogBalance[2] > 1e-5f ? static_cast<double>(meta.analogBalance[2]) : 1.0
    );

    // Validate AsShotNeutral (fallback to 1,1,1) and normalize consistently to green = 1.0
    // so DNGs with AsShotNeutral.g != 1.0 never suffer an exposure jump when Temp/Tint != 0.
    Vec3 rawAsShot = {
        meta.asShotNeutral[0] > 1e-5f ? static_cast<double>(meta.asShotNeutral[0]) : 1.0,
        meta.asShotNeutral[1] > 1e-5f ? static_cast<double>(meta.asShotNeutral[1]) : 1.0,
        meta.asShotNeutral[2] > 1e-5f ? static_cast<double>(meta.asShotNeutral[2]) : 1.0
    };
    const double gScale = rawAsShot[1];
    const Vec3 asShotNeutral = {
        rawAsShot[0] / gScale,
        1.0,
        rawAsShot[2] / gScale
    };

    // Temporary WB gains for pre/post Bayer demosaic always follow AsShotNeutral
    // (normalized so green = 1.0) to minimize edge zipper artifacts during demosaicing.
    result.wbGains = {
        static_cast<float>(1.0 / asShotNeutral[0]),
        1.0f,
        static_cast<float>(1.0 / asShotNeutral[2])
    };

    // Fixed XYZ D50 -> Linear ACEScg (AP1, D60) matrix
    const Mat3 xyzD50ToAcescg = mulMat3(kXyzD60ToAcescg, bradfordAdaptation(kD50Xyz, kD60Xyz));

    // DNG Specification §4: BaselineExposure (tag 50730) specifies EV shift to align
    // sensor zero-point with normal photographic exposure (e.g., +3.0 EV = 8x on S23+ Expert RAW).
    const double baselineGain = std::isfinite(meta.baselineExposure)
        ? std::pow(2.0, std::clamp(static_cast<double>(meta.baselineExposure), -6.0, 6.0))
        : 1.0;

    // Handle fallback when DNG provides neither ColorMatrix nor ForwardMatrix (e.g. raw synthetic fallback)
    if (!hasAnyCm && !hasAnyFm) {
        const Vec3 d65Xyz = {0.95047, 1.0, 1.08883};
        const Mat3 srgbToD50 = mulMat3(bradfordAdaptation(d65Xyz, kD50Xyz), kSrgbToXyzD65);
        const Mat3 wbDiag = diagMat3((1.0 / asShotNeutral[0]) * baselineGain,
                                     baselineGain,
                                     (1.0 / asShotNeutral[2]) * baselineGain);
        result.cameraToAcescg = toFloatMat3(mulMat3(xyzD50ToAcescg, mulMat3(srgbToD50, wbDiag)));
        result.estimatedCctKelvin = 5500.f;
        return result;
    }

    // Step 1: Solve scene CCT and Duv from AsShotNeutral per DNG Specification Chapter 6
    // XYZ_to_Camera = AB * CC * CM
    double sceneKelvin = 5500.0;
    double sceneDuv = 0.0;
    if (hasAnyCm) {
        for (int iter = 0; iter < 8; ++iter) {
            const Mat3 abCc = mulMat3(abMat, getInterpolatedCC(sceneKelvin));
            const Mat3 xyzToCam = mulMat3(abCc, getInterpolatedCM(sceneKelvin));
            Mat3 camToXyz{};
            if (!invertMat3(xyzToCam, camToXyz)) {
                break;
            }
            const Vec3 neutralXyz = mulMat3Vec3(camToXyz, asShotNeutral);
            const double sum = neutralXyz[0] + neutralXyz[1] + neutralXyz[2];
            if (sum <= 1e-9) {
                break;
            }
            const double nx = neutralXyz[0] / sum;
            const double ny = neutralXyz[1] / sum;
            const auto [nextT, nextDuv] = xyToCctDuv(nx, ny);
            const bool converged = std::fabs(nextT - sceneKelvin) < 0.5 &&
                                   std::fabs(nextDuv - sceneDuv) < 1e-5;
            sceneKelvin = nextT;
            sceneDuv = nextDuv;
            if (converged) {
                break;
            }
        }
    }
    result.estimatedCctKelvin = static_cast<float>(sceneKelvin);

    // Step 2: Determine effective camera neutral & target illuminant temperature
    // - Assisted / Stock-Native Mode: balances using AsShotNeutral (with user Temp/Tint shift).
    // - Pure Analog + CMY Enlarger Mode: bypasses AsShotNeutral completely, referencing the
    //   emulsion's native illuminant (5500K daylight vs 3200K tungsten) so mismatched scene
    //   lighting produces authentic analog color casts for Pass 4 CMY enlarger filtration.
    double evalKelvin = sceneKelvin;
    Vec3 activeNeutral = asShotNeutral;

    if (assistedMode) {
        // Assisted / Stock-Native Mode:
        // - For tungsten-balanced stocks (e.g. 3200K CineStill 800T), gently preserve 32% of the
        //   mired difference relative to stockNativeKelvin so daylight retains 800T's cool cinema
        //   signature while tungsten stays balanced.
        // - Darkroom UI sends tintShift in [-1.0, +1.0] (mapped to [-0.035, +0.035] Duv);
        //   also support [-100, +100] CLI values smoothly by scaling values > 1.5 by 0.00035.
        double baseKelvin = sceneKelvin;
        bool applyStockShift = false;
        if (stockNativeKelvin > 1800.0f && stockNativeKelvin < 4500.0f) {
            const double miredScene = 1e6 / std::clamp(sceneKelvin, 1800.0, 25000.0);
            const double miredStock = 1e6 / std::clamp(static_cast<double>(stockNativeKelvin), 1800.0, 25000.0);
            const double miredBlended = miredScene + (miredStock - miredScene) * 0.32;
            baseKelvin = std::clamp(1e6 / miredBlended, 1800.0, 25000.0);
            applyStockShift = std::fabs(baseKelvin - sceneKelvin) > 25.0;
        }

        const bool hasUserShift = (std::fabs(tempShiftKelvin) > 1e-3f) || (std::fabs(tintShift) > 1e-4f);
        if ((hasUserShift || applyStockShift) && hasAnyCm) {
            evalKelvin = std::clamp(baseKelvin + static_cast<double>(tempShiftKelvin), 1800.0, 25000.0);
            const double duvDelta = (std::fabs(tintShift) <= 1.5f)
                ? (static_cast<double>(tintShift) * 0.035)
                : (static_cast<double>(tintShift) * 0.00035);
            const double targetDuv = std::clamp(sceneDuv + duvDelta, -0.05, 0.05);
            const auto [tx, ty] = cctTintToXy(evalKelvin, targetDuv);
            const Vec3 targetXyz = xyToXyz(tx, ty);
            const Mat3 abCc = mulMat3(abMat, getInterpolatedCC(evalKelvin));
            const Mat3 xyzToCam = mulMat3(abCc, getInterpolatedCM(evalKelvin));
            const Vec3 camNeutral = mulMat3Vec3(xyzToCam, targetXyz);
            if (camNeutral[0] > 1e-6 && camNeutral[1] > 1e-6 && camNeutral[2] > 1e-6) {
                const double normG = camNeutral[1];
                activeNeutral = {camNeutral[0] / normG, 1.0, camNeutral[2] / normG};
            }
        }
    } else {
        // Pure Analog Mode: bypass AsShotNeutral, use stock native illuminant on true CIE Daylight
        // D-series locus (e.g. D55 at 5500K, Duv~+0.0032) or Planckian locus for 3200K tungsten.
        evalKelvin = std::clamp(static_cast<double>(stockNativeKelvin), 1800.0, 25000.0);
        if (hasAnyCm) {
            const auto [sx, sy] = stockIlluminantToXy(evalKelvin);
            const Vec3 stockXyz = xyToXyz(sx, sy);
            const Mat3 abCc = mulMat3(abMat, getInterpolatedCC(evalKelvin));
            const Mat3 xyzToCam = mulMat3(abCc, getInterpolatedCM(evalKelvin));
            const Vec3 stockCamNeutral = mulMat3Vec3(xyzToCam, stockXyz);
            if (stockCamNeutral[0] > 1e-6 && stockCamNeutral[1] > 1e-6 && stockCamNeutral[2] > 1e-6) {
                const double normG = stockCamNeutral[1];
                activeNeutral = {stockCamNeutral[0] / normG, 1.0, stockCamNeutral[2] / normG};
            }
        }
    }

    // Step 3: Build Camera Native -> CIE XYZ (D50) matrix
    // Prefer ForwardMatrix1/2 per DNG Spec Chapter 6: XYZ_D50 = FM * D * inv(AB * CC) * CameraRGB
    // Fall back to inv(AB * CC * CM) + Bradford adaptation.
    Mat3 cameraToXyzD50 = kIdentityMat3;
    const Mat3 abCc = mulMat3(abMat, getInterpolatedCC(evalKelvin));
    Mat3 abCcInv = kIdentityMat3;
    if (!invertMat3(abCc, abCcInv)) {
        abCcInv = kIdentityMat3;
    }

    if (hasAnyFm) {
        const Mat3 fm = getInterpolatedFM(evalKelvin);
        const Vec3 refNeutral = mulMat3Vec3(abCcInv, activeNeutral);
        const double d0 = (std::fabs(refNeutral[0]) > 1e-6) ? (1.0 / refNeutral[0]) : 1.0;
        const double d1 = (std::fabs(refNeutral[1]) > 1e-6) ? (1.0 / refNeutral[1]) : 1.0;
        const double d2 = (std::fabs(refNeutral[2]) > 1e-6) ? (1.0 / refNeutral[2]) : 1.0;
        cameraToXyzD50 = mulMat3(fm, mulMat3(diagMat3(d0, d1, d2), abCcInv));
    } else {
        const Mat3 cm = getInterpolatedCM(evalKelvin);
        const Mat3 xyzToCam = mulMat3(abCc, cm);
        Mat3 camToXyz = kIdentityMat3;
        if (invertMat3(xyzToCam, camToXyz)) {
            const Vec3 srcWhite = mulMat3Vec3(camToXyz, activeNeutral);
            const double yScale = (std::fabs(srcWhite[1]) > 1e-6) ? (1.0 / srcWhite[1]) : 1.0;
            const Vec3 srcWhiteNorm = {srcWhite[0] * yScale, 1.0, srcWhite[2] * yScale};
            const Mat3 adapt = bradfordAdaptation(srcWhiteNorm, kD50Xyz);
            cameraToXyzD50 = mulMat3(adapt, mulMat3(diagMat3(yScale, yScale, yScale), camToXyz));
        }
    }

    // Step 4: CIE XYZ (D50) -> Linear ACEScg (AP1, D60) scaled by DNG BaselineExposure
    Mat3 cameraToAcescg = mulMat3(xyzD50ToAcescg, cameraToXyzD50);
    if (baselineGain != 1.0) {
        for (double& elem : cameraToAcescg) {
            elem *= baselineGain;
        }
    }
    result.cameraToAcescg = toFloatMat3(cameraToAcescg);
    return result;
}

} // namespace agx
