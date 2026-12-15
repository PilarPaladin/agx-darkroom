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

struct HeicTileSlice {
    const uint8_t* annexBData = nullptr;
    size_t annexBSize = 0;
};

struct HeicTiledMuxInput {
    // Shared CSD buffer (VPS/SPS/PPS in Annex-B); if null/empty, parsed from tile 0.
    const uint8_t* csdAnnexBData = nullptr;
    size_t csdAnnexBSize = 0;

    // Row-major grid of gridRows * gridCols Annex-B IDR tiles (each tileWidth x tileHeight).
    std::vector<HeicTileSlice> tiles;

    uint32_t tileWidth = 512;
    uint32_t tileHeight = 512;
    uint32_t gridCols = 0;
    uint32_t gridRows = 0;
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    uint16_t exifOrientation = 1; // EXIF 1, 3, 6, 8
    uint8_t bitDepth = 10;        // 10-bit HEVC Main10
    ExifExportMeta exifMeta{};
};

struct HeicMuxResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> heicBytes;
};

// Pure C++20 ISO/IEC 23008-12 ISOBMFF (.heic) muxer for single-frame 10-bit Display P3 HEVC Main10 stills.
HeicMuxResult muxHevcMain10ToDisplayP3Heic(const HeicMuxInput& input);

// Pure C++20 ISO/IEC 23008-12 ISOBMFF (.heic) muxer for 512x512 tiled HEIF 'grid' 10-bit Display P3 stills.
// Required for Samsung Gallery / Android SkHeifCodec BitmapRegionDecoder full-resolution pinch-to-zoom.
// Explicitly embeds canonical Display P3 ICC ('colr' 'prof') + 'colr' 'nclx'
// (primaries=12, transfer=13, matrix=6, full_range=1) + Exif TIFF item + parsed hvcC + non-essential ispe.
HeicMuxResult muxTiledHevcMain10ToDisplayP3Heic(const HeicTiledMuxInput& input);

} // namespace agx::android_export
