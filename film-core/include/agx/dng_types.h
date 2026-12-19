#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace agx {

enum class RawPixelFormat : uint32_t {
    BAYER_CFA_U16 = 0,
    LINEAR_RAW_RGB16 = 1
};

enum class CfaPattern : uint32_t {
    RGGB = 0,
    GRBG = 1,
    GBRG = 2,
    BGGR = 3,
    NONE = 4
};

struct GainMap {
    uint32_t top = 0;
    uint32_t left = 0;
    uint32_t bottom = 0;
    uint32_t right = 0;
    uint32_t plane = 0;
    uint32_t planes = 1;
    uint32_t rowPitch = 1;
    uint32_t colPitch = 1;
    uint32_t mapPointsV = 1;
    uint32_t mapPointsH = 1;
    uint32_t mapPlanes = 1;
    double mapSpacingV = 1.0;
    double mapSpacingH = 1.0;
    double mapOriginV = 0.0;
    double mapOriginH = 0.0;
    std::vector<float> gains;

    bool isIdentity() const;
};

struct DngMetadata {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t activeTop = 0;
    uint32_t activeLeft = 0;
    uint32_t activeBottom = 0;
    uint32_t activeRight = 0;
    uint32_t orientation = 1;
    uint32_t compression = 1;
    uint32_t photometric = 32803;
    uint32_t samplesPerPixel = 1;
    uint32_t bitsPerSample = 16;

    RawPixelFormat format = RawPixelFormat::BAYER_CFA_U16;
    CfaPattern cfaPattern = CfaPattern::RGGB;

    std::array<float, 4> blackLevel{0.f, 0.f, 0.f, 0.f};
    std::array<float, 4> whiteLevel{65535.f, 65535.f, 65535.f, 65535.f};
    std::array<float, 3> asShotNeutral{1.f, 1.f, 1.f};

    uint32_t calibrationIlluminant1 = 21; // D65
    uint32_t calibrationIlluminant2 = 17; // Standard Light A

    bool hasColorMatrix1 = false;
    bool hasColorMatrix2 = false;
    bool hasCameraCalibration1 = false;
    bool hasCameraCalibration2 = false;
    bool hasForwardMatrix1 = false;
    bool hasForwardMatrix2 = false;

    std::array<float, 9> colorMatrix1{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 9> colorMatrix2{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 9> cameraCalibration1{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 9> cameraCalibration2{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 9> forwardMatrix1{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 9> forwardMatrix2{1, 0, 0, 0, 1, 0, 0, 0, 1};

    std::vector<GainMap> opcodeList2GainMaps;

    std::string make;
    std::string model;
    std::string software;
    std::string profileName;

    float exposureTimeSec = 0.f;
    uint32_t iso = 0;
    float fNumber = 0.f;
    float focalLengthMm = 0.f;
    float baselineExposure = 0.f; // DNG tag 50730 (0xC62A) BaselineExposure in EV
    std::array<float, 3> analogBalance{1.f, 1.f, 1.f}; // DNG tag 50727 (0xC627)
};

struct RawImage {
    DngMetadata meta;
    // CFA: width * height; LinearRaw: width * height * 3 interleaved (RGB)
    std::vector<uint16_t> pixels;
};

struct DngLoadResult {
    bool ok = false;
    std::string error;
    RawImage image;
};

struct ColorTransformResult {
    std::array<float, 9> cameraToAcescg{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 3> wbGains{1.f, 1.f, 1.f};
    float estimatedCctKelvin = 5500.f;
};

} // namespace agx
