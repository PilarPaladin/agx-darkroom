#pragma once

#include "exif_builder.h"

#include <cstdint>
#include <string>
#include <vector>

namespace agx::android_export {

struct JpegEncodeResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> jpegBytes;
};

// Encodes interleaved 8-bit sRGB RGB8 image via libjpeg-turbo with embedded
// canonical sRGB ICC profile (APP2 ICC_PROFILE) and EXIF metadata (APP1).
JpegEncodeResult encodeSrgbJpeg(
    const uint8_t* rgb8Data,
    uint32_t width,
    uint32_t height,
    int quality,
    const ExifExportMeta& exifMeta);

} // namespace agx::android_export
