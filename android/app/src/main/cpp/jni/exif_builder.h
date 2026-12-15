#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace agx::android_export {

struct ExifExportMeta {
    std::string make = "samsung";
    std::string model = "SM-S916B";
    std::string software = "AgX Darkroom";
    std::string stockName = "Portra 400";
    std::string emulsionMode = "Hybrid";
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t orientation = 1; // EXIF 1..8
    float exposureTimeSec = 0.0f;
    float fNumber = 0.0f;
    uint32_t iso = 0;
    float focalLengthMm = 0.0f;
    bool isSrgbColorSpace = false; // true -> ColorSpace=1 (sRGB), false -> 65535 (Uncalibrated/P3)
};

// Builds a Big-Endian TIFF EXIF block (starts with "MM\x00\x2A").
std::vector<uint8_t> buildExifTiffPayload(const ExifExportMeta& meta);

// Builds JPEG APP1 EXIF payload ("Exif\0\0" + TIFF EXIF block).
std::vector<uint8_t> buildJpegExifApp1Payload(const ExifExportMeta& meta);

} // namespace agx::android_export
