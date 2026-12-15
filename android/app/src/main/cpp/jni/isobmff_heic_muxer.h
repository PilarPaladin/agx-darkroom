#pragma once

#include "exif_builder.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace agx::android_export {

struct HeicMuxInput {
    const uint8_t* hevcAnnexBData = nullptr;
    size_t hevcAnnexBSize = 0;
    // Optional separate CSD buffer (VPS/SPS/PPS in Annex-B); if null, parsed from hevcAnnexBData.
    const uint8_t* csdAnnexBData = nullptr;
    size_t csdAnnexBSize = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t exifOrientation = 1; // EXIF 1, 3, 6, 8
    uint8_t bitDepth = 10;        // 10-bit HEVC Main10
    ExifExportMeta exifMeta{};
};

struct HeicMuxResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> heicBytes;
};

// Pure C++20 ISO/IEC 23008-12 ISOBMFF (.heic) muxer for 10-bit Display P3 HEVC Main10 stills.
// Explicitly embeds canonical Display P3 ICC ('colr' 'prof') + 'colr' 'nclx'
// (primaries=12, transfer=13, matrix=6, full_range=1) + Exif TIFF item + parsed hvcC.
HeicMuxResult muxHevcMain10ToDisplayP3Heic(const HeicMuxInput& input);

} // namespace agx::android_export
