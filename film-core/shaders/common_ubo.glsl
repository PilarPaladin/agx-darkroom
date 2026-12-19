#ifndef AGX_COMMON_UBO_GLSL
#define AGX_COMMON_UBO_GLSL

// Must match agx::FilmStockUBO byte-for-byte (std140, 25 * 16 = 400 bytes)
struct FilmStockData {
    vec4 stockMeta;          // [0] nativeKelvin, [1] isMonochrome, [2] isSlidePositive, [3] baseIso
    vec4 halationParams;     // [0] threshold, [1] strength, [2] radiusFracInner, [3] radiusFracOuter
    vec4 halationTint;       // [0..2] tint RGB, [3] outerWeight
    vec4 hdDMin;             // [0..2] C/M/Y dMin
    vec4 hdDMax;             // [0..2] C/M/Y dMax
    vec4 hdGamma;            // [0..2] C/M/Y gamma, [3] midGrayLogE
    vec4 hdLogEOffset;       // [0..2] C/M/Y log10(E) midpoint
    vec4 hdToe;              // [0..2] C/M/Y toe slope factor
    vec4 hdShoulder;         // [0..2] C/M/Y shoulder slope factor
    vec4 dirMatrixRow0;      // 3x3 DIR coupler inhibition matrix
    vec4 dirMatrixRow1;
    vec4 dirMatrixRow2;
    vec4 grainParams;        // [0] pitchFrac, [1] amplitude, [2] shadowBias, [3] chromaCoupling
    vec4 mcCrystalParams;    // [0] crystalsPerCell, [1] logRadiusMean, [2] logRadiusSigma, [3] latentThreshold
    vec4 mcSensitivity;      // [0..2] layer photon sensitivity, [3] dyeCloudScale
    vec4 mcLayerDMax;        // [0..2] MC max developed density, [3] single-crystal weight
    vec4 printCurveParams;   // [0] printGamma, [1] printExposure, [2] printBlackPoint, [3] printToeSoftness
    vec4 dyeMatrixRow0;      // 3x3 spectral dye absorption / print color matrix
    vec4 dyeMatrixRow1;
    vec4 dyeMatrixRow2;
    vec4 bwSpectralWeights;  // [0..2] panchromatic R,G,B weights, [3] silver warm tint
    vec4 mcStrataWeights;    // [0] wFast, [1] wMed, [2] wSlow, [3] fogProb
    vec4 mcStrataLogSpeed;   // [0] log10ShiftFast, [1] log10ShiftMed, [2] log10ShiftSlow, [3] crystalVolumeExp
    vec4 mcStrataRadius;     // [0] logRFast, [1] logRMed, [2] logRSlow, [3] couplerExhaustion
    vec4 dirSpatialParams;   // [0] radiusFrac, [1] intraAcutance, [2] interStrength, [3] depthAtten
};

// -----------------------------------------------------------------------------
// Stateless PCG32 PRNG + Box-Muller + Safe Poisson Sampler (FP32 / uint32)
// -----------------------------------------------------------------------------
uint pcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

uint pcgNext(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float pcgFloat01(inout uint state) {
    // 24-bit mantissa uniform in [0, 1)
    return float(pcgNext(state) >> 8u) * (1.0 / 16777216.0);
}

uint pcgSeed5(uint a, uint b, uint c, uint d, uint e) {
    uint s = pcgHash(a ^ 0x9E3779B9u);
    s = pcgHash(s ^ b + 0x85EBCA6Bu);
    s = pcgHash(s ^ c + 0xC2B2AE35u);
    s = pcgHash(s ^ d + 0x27D4EB2Fu);
    s = pcgHash(s ^ e + 0x165667B1u);
    return s;
}

vec2 sampleNormal2(inout uint state) {
    float u1 = max(pcgFloat01(state), 1e-6);
    float u2 = pcgFloat01(state);
    float r = sqrt(-2.0 * log(u1));
    float theta = 6.28318530718 * u2;
    return vec2(r * cos(theta), r * sin(theta));
}

// -----------------------------------------------------------------------------
// Shared Emulsion Physics: H&D Curve & 3x3 DIR Coupler Inhibition
// -----------------------------------------------------------------------------
float evalHdFraction(float logE, float gamma, float logEOffset, float toe, float shoulder) {
    float dx = logE - logEOffset;
    float blend = 1.0 / (1.0 + exp(-2.0 * dx));
    float slopeShape = mix(toe, shoulder, blend);
    float arg = clamp(4.0 * gamma * slopeShape * dx, -30.0, 30.0);
    return 1.0 / (1.0 + exp(-arg));
}

vec3 applyDirCoupling(vec3 densityRaw, FilmStockData stock) {
    vec3 dMin = stock.hdDMin.rgb;
    vec3 delta = max(densityRaw - dMin, vec3(0.0));
    vec3 coupled = vec3(
        dot(stock.dirMatrixRow0.rgb, delta),
        dot(stock.dirMatrixRow1.rgb, delta),
        dot(stock.dirMatrixRow2.rgb, delta)
    );
    return max(dMin, dMin + coupled);
}

// Analytical 3-stratum Nutting/Beer-Lambert H&D response matching Pass 3B Monte Carlo physics
float evalMultiStrataHdChannel(
    float logE,
    float gamma,
    float logEOffset,
    float toe,
    float shoulder,
    bool isSlide,
    vec3 wStrata,
    vec3 logShifts,
    float fogProb,
    float couplerSat,
    float depthAtten,
    float packDepthLog10
) {
    const float kLog10E = 0.4342944819;
    float nutting = 0.0;
    for (int s = 0; s < 3; ++s) {
        float sLogE = logE + logShifts[s] - (depthAtten * float(s) * kLog10E) - packDepthLog10;
        float f = evalHdFraction(sLogE, gamma, logEOffset, toe, shoulder);
        float resp = isSlide ? ((1.0 - fogProb) * (1.0 - f)) : (fogProb + (1.0 - fogProb) * f);
        nutting += wStrata[s] * resp;
    }
    float satNorm = 1.0 / max(1.0 - exp(-kLog10E * couplerSat), 1e-4);
    return (1.0 - exp(-kLog10E * couplerSat * nutting)) * satNorm;
}

// Returns pre-DIR analytical dye-forming fraction in [0, 1] for both negative and slide stocks
vec3 evalHybridRawFraction(vec3 exposureAcescg, FilmStockData stock) {
    bool isMono = stock.stockMeta.y > 0.5;
    bool isSlide = stock.stockMeta.z > 0.5;
    const float invLn10 = 0.4342944819;

    vec3 wStrata = max(stock.mcStrataWeights.xyz, vec3(0.05));
    wStrata /= (wStrata.x + wStrata.y + wStrata.z);
    float fogProb = clamp(stock.mcStrataWeights.w, 0.0, 0.15);
    vec3 logShifts = stock.mcStrataLogSpeed.xyz;
    float couplerSat = max(stock.mcStrataRadius.w, 0.5);
    float depthAtten = max(stock.dirSpatialParams.w, 0.0);

    if (isMono) {
        float eMono = max(dot(max(exposureAcescg, vec3(0.0)), stock.bwSpectralWeights.rgb), 1e-6);
        float logE = log(eMono) * invLn10;
        float dFrac = evalMultiStrataHdChannel(
            logE, stock.hdGamma.x, stock.hdLogEOffset.x, stock.hdToe.x, stock.hdShoulder.x,
            isSlide, wStrata, logShifts, fogProb, couplerSat, depthAtten, 0.0);
        return vec3(dFrac);
    }

    vec3 eSafe = max(exposureAcescg, vec3(1e-6));
    vec3 logE = log(eSafe) * invLn10;
    float packStep = depthAtten * 0.35 * invLn10;
    return vec3(
        evalMultiStrataHdChannel(logE.r, stock.hdGamma.r, stock.hdLogEOffset.r, stock.hdToe.r, stock.hdShoulder.r,
                                 isSlide, wStrata, logShifts, fogProb, couplerSat, depthAtten, 2.0 * packStep),
        evalMultiStrataHdChannel(logE.g, stock.hdGamma.g, stock.hdLogEOffset.g, stock.hdToe.g, stock.hdShoulder.g,
                                 isSlide, wStrata, logShifts, fogProb, couplerSat, depthAtten, 1.0 * packStep),
        evalMultiStrataHdChannel(logE.b, stock.hdGamma.b, stock.hdLogEOffset.b, stock.hdToe.b, stock.hdShoulder.b,
                                 isSlide, wStrata, logShifts, fogProb, couplerSat, depthAtten, 0.0)
    );
}

vec3 evalHybridDensityDeterministic(vec3 exposureAcescg, FilmStockData stock) {
    vec3 resp = evalHybridRawFraction(exposureAcescg, stock);
    vec3 dRaw = stock.hdDMin.rgb + (stock.hdDMax.rgb - stock.hdDMin.rgb) * resp;
    return applyDirCoupling(dRaw, stock);
}

// -----------------------------------------------------------------------------
// Shared Print / Scanner Transform & Color Space Conversions
// -----------------------------------------------------------------------------
vec3 acescgToDisplayP3(vec3 c) {
    return vec3(
         1.379215 * c.r - 0.308864 * c.g - 0.070350 * c.b,
        -0.069336 * c.r + 1.082297 * c.g - 0.012962 * c.b,
        -0.002158 * c.r - 0.045460 * c.g + 1.047618 * c.b
    );
}

vec3 acescgToSrgb(vec3 c) {
    return vec3(
         1.705051 * c.r - 0.621792 * c.g - 0.083259 * c.b,
        -0.130256 * c.r + 1.140805 * c.g - 0.010548 * c.b,
        -0.024003 * c.r - 0.128969 * c.g + 1.152972 * c.b
    );
}

vec3 srgbToAcescg(vec3 c) {
    return vec3(
        0.613097 * c.r + 0.339523 * c.g + 0.047379 * c.b,
        0.070194 * c.r + 0.916354 * c.g + 0.013452 * c.b,
        0.020616 * c.r + 0.109570 * c.g + 0.869815 * c.b
    );
}

// Smooth ACES-style soft gamut compression for out-of-gamut negative channels
vec3 softGamutMap(vec3 rgb) {
    float luma = max(dot(rgb, vec3(0.2126, 0.7152, 0.0722)), 0.0);
    float minC = min(rgb.r, min(rgb.g, rgb.b));
    if (minC < 0.0 && luma > 1e-5) {
        float t = luma / (luma - minC);
        // Compress slightly softer than hard boundary to preserve chroma gradients
        float k = mix(t, t * 0.96, clamp(-minC / (luma + 0.1), 0.0, 1.0));
        rgb = mix(vec3(luma), rgb, clamp(k, 0.0, 1.0));
    }
    // Soft highlight shoulder compression above 1.0
    vec3 pos = max(rgb, vec3(0.0));
    vec3 excess = max(pos - vec3(0.95), vec3(0.0));
    vec3 rolled = vec3(0.95) + 0.05 * (excess / (excess + vec3(0.05)));
    return clamp(mix(pos, rolled, step(vec3(0.95), pos)), 0.0, 1.0);
}

float srgbOetfChannel(float x) {
    x = clamp(x, 0.0, 1.0);
    return (x <= 0.0031308) ? (12.92 * x) : (1.055 * pow(x, 1.0 / 2.4) - 0.055);
}

vec3 srgbOetf(vec3 c) {
    return vec3(srgbOetfChannel(c.r), srgbOetfChannel(c.g), srgbOetfChannel(c.b));
}

float srgbEotfChannel(float x) {
    x = clamp(x, 0.0, 1.0);
    return (x <= 0.04045) ? (x / 12.92) : pow((x + 0.055) / 1.055, 2.4);
}

vec3 srgbEotf(vec3 c) {
    return vec3(srgbEotfChannel(c.r), srgbEotfChannel(c.g), srgbEotfChannel(c.b));
}

// Evaluates developed emulsion density through paper print / slide projection curve -> Linear ACEScg
vec3 evalPrintLinearAcescg(vec3 density, FilmStockData stock, bool pureAnalogEnlarger, vec3 enlargerCmy) {
    bool isMono = stock.stockMeta.y > 0.5;
    bool isSlide = stock.stockMeta.z > 0.5;

    vec3 dMid = 0.5 * (stock.hdDMin.rgb + stock.hdDMax.rgb);
    float printGamma = stock.printCurveParams.x;
    float printExp = stock.printCurveParams.y;
    float blackPt = stock.printCurveParams.z;
    float toeSoft = stock.printCurveParams.w;

    vec3 signedDelta = isSlide ? -(density - dMid) : (density - dMid);
    vec3 v = signedDelta * printGamma + vec3(printExp);

    if (pureAnalogEnlarger && !isMono) {
        // True subtractive dichroic CMY enlarger filtration in print-light space:
        // +C cuts Red (cooler/cyan print), +M cuts Green (magenta print), +Y cuts Blue (warmer/yellow print).
        // Range +-0.65 log units gives full authority to neutralize warm indoor tungsten casts on 5500K film.
        v -= enlargerCmy * 0.65;
    }

    // AgX-style spectral inset before highlight shoulder: smoothly attenuates high-exposure
    // chromaticity along a natural filmic path-to-white (prevents harsh digital highlight saturation).
    if (!isMono) {
        float vMean = dot(v, vec3(0.28, 0.56, 0.16));
        float hiWeight = smoothstep(0.05, 1.35, vMean) * (isSlide ? 0.24 : 0.34);
        vec3 insetV = vec3(
            0.84 * v.r + 0.11 * v.g + 0.05 * v.b,
            0.06 * v.r + 0.86 * v.g + 0.08 * v.b,
            0.04 * v.r + 0.09 * v.g + 0.87 * v.b
        );
        v = mix(v, insetV, hiWeight);
    }

    // Filmic paper reflectance S-curve (anchored around luminous mid-gray ~0.18..0.22 when v = 0,
    // with creamy highlight shoulder up to ~0.97 and rich RA-4 / silver-gelatin shadow toe).
    vec3 p10 = pow(vec3(10.0), clamp(v, vec3(-4.0), vec3(4.0)));
    vec3 lin = blackPt + (1.0 - blackPt) * (p10 / (p10 + vec3(3.65)));

    // Smooth photographic paper toe lift/roll-off (preserves shadow texture without crushing flat)
    float toeFloor = blackPt * (1.0 - 0.65 * toeSoft);
    lin = max(lin - vec3(blackPt * toeSoft * 0.45), vec3(toeFloor)) / max(1.0 - blackPt * toeSoft * 0.45, 0.6);

    if (isMono) {
        float lum = lin.g;
        float warm = stock.bwSpectralWeights.w;
        return max(vec3(lum * (1.0 + warm), lum, lum * (1.0 - warm * 1.2)), vec3(0.0));
    }

    // Stock-specific subtractive dye color separation (RA-4 / Kodak 2383 / E-6 spectral response)
    vec3 graded = vec3(
        dot(stock.dyeMatrixRow0.rgb, lin),
        dot(stock.dyeMatrixRow1.rgb, lin),
        dot(stock.dyeMatrixRow2.rgb, lin)
    );
    graded = max(graded, vec3(0.0));

    // Gentle highlight path-to-white purity recovery (keeps crisp creamy highlights without muddiness)
    float lum = dot(graded, vec3(0.2722287, 0.6740818, 0.0536895));
    float hlDesat = smoothstep(0.62, 1.05, lum) * (isSlide ? 0.16 : 0.28);
    // Warm ivory paper-white highlight roll for C-41 negatives vs cool crisp white for E-6 slide
    vec3 paperWhite = isSlide ? vec3(0.99, 1.00, 1.01) : vec3(1.015, 1.002, 0.975);
    graded = mix(graded, vec3(lum) * paperWhite, hlDesat);

    return max(graded, vec3(0.0));
}

uint packRgba8(vec3 rgb01) {
    uvec3 c = uvec3(clamp(round(rgb01 * 255.0), 0.0, 255.0));
    return c.r | (c.g << 8u) | (c.b << 16u) | (0xFFu << 24u);
}

#endif // AGX_COMMON_UBO_GLSL
