#include "agx/dng_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define TINY_DNG_LOADER_IMPLEMENTATION
#include "third_party/tiny_dng_loader.h"

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <jxl/decode.h>
#include <jxl/decode_cxx.h>
#if defined(AGX_DNG_HAS_JXL_THREADS)
#include <jxl/thread_parallel_runner.h>
#include <jxl/thread_parallel_runner_cxx.h>
#endif

namespace agx {
namespace {

constexpr uint32_t kCompressionUncompressed = 1u;
constexpr uint32_t kCompressionJpegXl = 52546u; // 0xCD42 (DNG 1.7 JPEG-XL)
constexpr uint32_t kPhotometricCfa = 32803u;
constexpr uint32_t kPhotometricLinearRaw = 34892u;

struct TiffReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    bool littleEndian = true;

    bool inBounds(size_t offset, size_t len) const {
        return offset <= size && len <= (size - offset);
    }

    uint16_t u16(size_t off) const {
        if (!inBounds(off, 2)) return 0;
        if (littleEndian) {
            return static_cast<uint16_t>(data[off] | (static_cast<uint16_t>(data[off + 1]) << 8));
        }
        return static_cast<uint16_t>((static_cast<uint16_t>(data[off]) << 8) | data[off + 1]);
    }

    int16_t i16(size_t off) const {
        return static_cast<int16_t>(u16(off));
    }

    uint32_t u32(size_t off) const {
        if (!inBounds(off, 4)) return 0;
        if (littleEndian) {
            return static_cast<uint32_t>(data[off]) |
                   (static_cast<uint32_t>(data[off + 1]) << 8) |
                   (static_cast<uint32_t>(data[off + 2]) << 16) |
                   (static_cast<uint32_t>(data[off + 3]) << 24);
        }
        return (static_cast<uint32_t>(data[off]) << 24) |
               (static_cast<uint32_t>(data[off + 1]) << 16) |
               (static_cast<uint32_t>(data[off + 2]) << 8) |
               static_cast<uint32_t>(data[off + 3]);
    }

    int32_t i32(size_t off) const {
        return static_cast<int32_t>(u32(off));
    }

    float f32(size_t off) const {
        const uint32_t bits = u32(off);
        float val = 0.f;
        std::memcpy(&val, &bits, sizeof(float));
        return val;
    }

    double f64(size_t off) const {
        if (!inBounds(off, 8)) return 0.0;
        uint64_t bits = 0;
        if (littleEndian) {
            bits = static_cast<uint64_t>(u32(off)) |
                   (static_cast<uint64_t>(u32(off + 4)) << 32);
        } else {
            bits = (static_cast<uint64_t>(u32(off)) << 32) |
                   static_cast<uint64_t>(u32(off + 4));
        }
        double val = 0.0;
        std::memcpy(&val, &bits, sizeof(double));
        return val;
    }
};

size_t tiffTypeSize(uint16_t type) {
    switch (type) {
        case 1:  // BYTE
        case 2:  // ASCII
        case 6:  // SBYTE
        case 7:  // UNDEFINED
            return 1;
        case 3:  // SHORT
        case 8:  // SSHORT
            return 2;
        case 4:  // LONG
        case 9:  // SLONG
        case 11: // FLOAT
        case 13: // IFD
            return 4;
        case 5:  // RATIONAL
        case 10: // SRATIONAL
        case 12: // DOUBLE
            return 8;
        default:
            return 0;
    }
}

struct TagEntry {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    size_t dataOffset = 0;
    size_t byteLength = 0;
};

std::vector<double> readNumericArray(const TiffReader& r, const TagEntry& e, size_t maxCount = 64) {
    std::vector<double> out;
    const size_t elemSize = tiffTypeSize(e.type);
    if (elemSize == 0 || e.count == 0) {
        return out;
    }
    const size_t n = std::min<size_t>(e.count, maxCount);
    if (!r.inBounds(e.dataOffset, n * elemSize)) {
        return out;
    }
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const size_t off = e.dataOffset + i * elemSize;
        switch (e.type) {
            case 1:  out.push_back(static_cast<double>(r.data[off])); break;
            case 6:  out.push_back(static_cast<double>(static_cast<int8_t>(r.data[off]))); break;
            case 3:  out.push_back(static_cast<double>(r.u16(off))); break;
            case 8:  out.push_back(static_cast<double>(r.i16(off))); break;
            case 4:
            case 13: out.push_back(static_cast<double>(r.u32(off))); break;
            case 9:  out.push_back(static_cast<double>(r.i32(off))); break;
            case 5: {
                const uint32_t num = r.u32(off);
                const uint32_t den = r.u32(off + 4);
                out.push_back(den != 0 ? static_cast<double>(num) / static_cast<double>(den) : 0.0);
                break;
            }
            case 10: {
                const int32_t num = r.i32(off);
                const int32_t den = r.i32(off + 4);
                out.push_back(den != 0 ? static_cast<double>(num) / static_cast<double>(den) : 0.0);
                break;
            }
            case 11: out.push_back(static_cast<double>(r.f32(off))); break;
            case 12: out.push_back(r.f64(off)); break;
            default: break;
        }
    }
    return out;
}

std::vector<uint32_t> readU32Array(const TiffReader& r, const TagEntry& e) {
    std::vector<uint32_t> out;
    const size_t elemSize = tiffTypeSize(e.type);
    if (elemSize == 0 || e.count == 0) {
        return out;
    }
    if (!r.inBounds(e.dataOffset, static_cast<size_t>(e.count) * elemSize)) {
        return out;
    }
    out.reserve(e.count);
    for (uint32_t i = 0; i < e.count; ++i) {
        const size_t off = e.dataOffset + static_cast<size_t>(i) * elemSize;
        switch (e.type) {
            case 1:  out.push_back(r.data[off]); break;
            case 3:  out.push_back(r.u16(off)); break;
            case 4:
            case 13: out.push_back(r.u32(off)); break;
            default: break;
        }
    }
    return out;
}

std::string readAsciiString(const TiffReader& r, const TagEntry& e) {
    if (e.count == 0 || !r.inBounds(e.dataOffset, e.count)) {
        return {};
    }
    size_t len = e.count;
    while (len > 0 && r.data[e.dataOffset + len - 1] == '\0') {
        --len;
    }
    return std::string(reinterpret_cast<const char*>(r.data + e.dataOffset), len);
}

struct ParsedIfd {
    uint32_t newSubfileType = 0;
    bool hasNewSubfileType = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bitsPerSample = 0;
    uint32_t compression = 0;
    uint32_t photometric = 0;
    uint32_t samplesPerPixel = 0;
    uint32_t planarConfiguration = 1;
    uint32_t orientation = 0;
    uint32_t rowsPerStrip = 0;
    uint32_t tileWidth = 0;
    uint32_t tileLength = 0;

    std::vector<uint32_t> stripOffsets;
    std::vector<uint32_t> stripByteCounts;
    std::vector<uint32_t> tileOffsets;
    std::vector<uint32_t> tileByteCounts;

    bool hasActiveArea = false;
    std::array<uint32_t, 4> activeArea{0, 0, 0, 0};

    bool hasCfaPattern = false;
    CfaPattern cfaPattern = CfaPattern::RGGB;

    bool hasBlackLevel = false;
    std::vector<double> blackLevelRaw;
    bool hasBlackLevelRepeatDim = false;
    std::array<uint32_t, 2> blackLevelRepeatDim{1u, 1u};

    bool hasLinearizationTable = false;
    std::vector<uint16_t> linearizationTable;

    bool hasWhiteLevel = false;
    std::array<float, 4> whiteLevel{65535.f, 65535.f, 65535.f, 65535.f};

    bool hasAnalogBalance = false;
    std::array<float, 3> analogBalance{1.f, 1.f, 1.f};

    bool hasAsShotNeutral = false;
    std::array<float, 3> asShotNeutral{1.f, 1.f, 1.f};

    bool hasBaselineExposure = false;
    float baselineExposure = 0.f;

    bool hasCalibIllum1 = false;
    uint32_t calibIllum1 = 21;
    bool hasCalibIllum2 = false;
    uint32_t calibIllum2 = 17;

    bool hasColorMatrix1 = false;
    std::array<float, 9> colorMatrix1{1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool hasColorMatrix2 = false;
    std::array<float, 9> colorMatrix2{1, 0, 0, 0, 1, 0, 0, 0, 1};

    bool hasCameraCalib1 = false;
    std::array<float, 9> cameraCalib1{1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool hasCameraCalib2 = false;
    std::array<float, 9> cameraCalib2{1, 0, 0, 0, 1, 0, 0, 0, 1};

    bool hasForwardMatrix1 = false;
    std::array<float, 9> forwardMatrix1{1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool hasForwardMatrix2 = false;
    std::array<float, 9> forwardMatrix2{1, 0, 0, 0, 1, 0, 0, 0, 1};

    bool hasOpcodeList2 = false;
    size_t opcodeList2Offset = 0;
    size_t opcodeList2Size = 0;

    std::string make;
    std::string model;
    std::string software;
    std::string profileName;

    std::vector<uint32_t> subIfdOffsets;
    uint32_t exifIfdOffset = 0;
};

struct ExifMeta {
    float exposureTimeSec = 0.f;
    uint32_t iso = 0;
    float fNumber = 0.f;
    float focalLengthMm = 0.f;
};

CfaPattern decodeCfaPattern4(const uint8_t p[4]) {
    if (p[0] == 0 && p[1] == 1 && p[2] == 1 && p[3] == 2) return CfaPattern::RGGB;
    if (p[0] == 1 && p[1] == 0 && p[2] == 2 && p[3] == 1) return CfaPattern::GRBG;
    if (p[0] == 1 && p[1] == 2 && p[2] == 0 && p[3] == 1) return CfaPattern::GBRG;
    if (p[0] == 2 && p[1] == 1 && p[2] == 1 && p[3] == 0) return CfaPattern::BGGR;
    return CfaPattern::RGGB;
}

bool parseExifIfd(const TiffReader& r, uint32_t offset, ExifMeta& exif) {
    if (offset == 0 || !r.inBounds(offset, 2)) {
        return false;
    }
    const uint16_t count = r.u16(offset);
    if (!r.inBounds(offset + 2, static_cast<size_t>(count) * 12u)) {
        return false;
    }
    for (uint16_t i = 0; i < count; ++i) {
        const size_t entryOff = offset + 2u + static_cast<size_t>(i) * 12u;
        TagEntry e;
        e.tag = r.u16(entryOff);
        e.type = r.u16(entryOff + 2);
        e.count = r.u32(entryOff + 4);
        const size_t elemSize = tiffTypeSize(e.type);
        e.byteLength = static_cast<size_t>(e.count) * elemSize;
        e.dataOffset = (e.byteLength <= 4) ? (entryOff + 8) : static_cast<size_t>(r.u32(entryOff + 8));

        if (e.tag == 33434) { // ExposureTime
            auto v = readNumericArray(r, e, 1);
            if (!v.empty() && v[0] > 0.0) exif.exposureTimeSec = static_cast<float>(v[0]);
        } else if (e.tag == 33437) { // FNumber
            auto v = readNumericArray(r, e, 1);
            if (!v.empty() && v[0] > 0.0) exif.fNumber = static_cast<float>(v[0]);
        } else if (e.tag == 34855) { // ISOSpeedRatings / PhotographicSensitivity
            auto v = readNumericArray(r, e, 1);
            if (!v.empty() && v[0] > 0.0) exif.iso = static_cast<uint32_t>(std::lround(v[0]));
        } else if (e.tag == 37386) { // FocalLength
            auto v = readNumericArray(r, e, 1);
            if (!v.empty() && v[0] > 0.0) exif.focalLengthMm = static_cast<float>(v[0]);
        }
    }
    return true;
}

void parseIfdRecursive(const TiffReader& r,
                       uint32_t offset,
                       std::set<uint32_t>& visited,
                       std::vector<ParsedIfd>& outIfds,
                       ExifMeta& outExif) {
    if (offset == 0 || visited.count(offset) > 0 || !r.inBounds(offset, 2)) {
        return;
    }
    visited.insert(offset);

    const uint16_t count = r.u16(offset);
    const size_t entriesBytes = static_cast<size_t>(count) * 12u;
    if (!r.inBounds(offset + 2u, entriesBytes + 4u)) {
        return;
    }

    ParsedIfd ifd;
    for (uint16_t i = 0; i < count; ++i) {
        const size_t entryOff = offset + 2u + static_cast<size_t>(i) * 12u;
        TagEntry e;
        e.tag = r.u16(entryOff);
        e.type = r.u16(entryOff + 2);
        e.count = r.u32(entryOff + 4);
        const size_t elemSize = tiffTypeSize(e.type);
        e.byteLength = static_cast<size_t>(e.count) * elemSize;
        e.dataOffset = (e.byteLength <= 4) ? (entryOff + 8) : static_cast<size_t>(r.u32(entryOff + 8));

        auto readMat3 = [&](std::array<float, 9>& dst, bool& flag) {
            auto vals = readNumericArray(r, e, 9);
            if (vals.size() == 9) {
                for (size_t k = 0; k < 9; ++k) {
                    dst[k] = static_cast<float>(vals[k]);
                }
                flag = true;
            }
        };

        switch (e.tag) {
            case 254: { // NewSubfileType
                auto v = readU32Array(r, e);
                if (!v.empty()) { ifd.newSubfileType = v[0]; ifd.hasNewSubfileType = true; }
                break;
            }
            case 256: { // ImageWidth
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.width = v[0];
                break;
            }
            case 257: { // ImageLength
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.height = v[0];
                break;
            }
            case 258: { // BitsPerSample
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.bitsPerSample = v[0];
                break;
            }
            case 259: { // Compression
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.compression = v[0];
                break;
            }
            case 262: { // PhotometricInterpretation
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.photometric = v[0];
                break;
            }
            case 271: ifd.make = readAsciiString(r, e); break;
            case 272: ifd.model = readAsciiString(r, e); break;
            case 273: ifd.stripOffsets = readU32Array(r, e); break;
            case 274: { // Orientation
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.orientation = v[0];
                break;
            }
            case 277: { // SamplesPerPixel
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.samplesPerPixel = v[0];
                break;
            }
            case 278: { // RowsPerStrip
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.rowsPerStrip = v[0];
                break;
            }
            case 279: ifd.stripByteCounts = readU32Array(r, e); break;
            case 284: { // PlanarConfiguration
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.planarConfiguration = v[0];
                break;
            }
            case 305: ifd.software = readAsciiString(r, e); break;
            case 322: { // TileWidth
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.tileWidth = v[0];
                break;
            }
            case 323: { // TileLength
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.tileLength = v[0];
                break;
            }
            case 324: ifd.tileOffsets = readU32Array(r, e); break;
            case 325: ifd.tileByteCounts = readU32Array(r, e); break;
            case 330: ifd.subIfdOffsets = readU32Array(r, e); break;
            case 33422: { // CFAPattern
                if (e.count >= 4 && r.inBounds(e.dataOffset, 4)) {
                    ifd.cfaPattern = decodeCfaPattern4(r.data + e.dataOffset);
                    ifd.hasCfaPattern = true;
                }
                break;
            }
            case 34665: { // ExifIFD
                auto v = readU32Array(r, e);
                if (!v.empty()) ifd.exifIfdOffset = v[0];
                break;
            }
            case 50712: { // LinearizationTable (SHORT LUT)
                auto v = readU32Array(r, e);
                if (!v.empty() && v.size() <= 65536u) {
                    ifd.linearizationTable.resize(v.size());
                    for (size_t k = 0; k < v.size(); ++k) {
                        ifd.linearizationTable[k] = static_cast<uint16_t>(std::min(v[k], 65535u));
                    }
                    ifd.hasLinearizationTable = true;
                }
                break;
            }
            case 50713: { // BlackLevelRepeatDim (SHORT[2]: rows, cols)
                auto v = readU32Array(r, e);
                if (v.size() >= 2 && v[0] >= 1u && v[1] >= 1u) {
                    ifd.blackLevelRepeatDim = {v[0], v[1]};
                    ifd.hasBlackLevelRepeatDim = true;
                }
                break;
            }
            case 50714: { // BlackLevel (resolved after IFD parse using SamplesPerPixel & BlackLevelRepeatDim)
                auto vals = readNumericArray(r, e, 64);
                if (!vals.empty()) {
                    ifd.blackLevelRaw = std::move(vals);
                    ifd.hasBlackLevel = true;
                }
                break;
            }
            case 50717: { // WhiteLevel
                auto vals = readNumericArray(r, e, 16);
                if (!vals.empty()) {
                    ifd.hasWhiteLevel = true;
                    if (vals.size() == 1) {
                        ifd.whiteLevel.fill(static_cast<float>(vals[0]));
                    } else if (vals.size() == 3) {
                        ifd.whiteLevel = {
                            static_cast<float>(vals[0]),
                            static_cast<float>(vals[1]),
                            static_cast<float>(vals[2]),
                            static_cast<float>(vals[1])
                        };
                    } else {
                        for (size_t k = 0; k < 4; ++k) {
                            ifd.whiteLevel[k] = static_cast<float>(vals[k % vals.size()]);
                        }
                    }
                }
                break;
            }
            case 50721: readMat3(ifd.colorMatrix1, ifd.hasColorMatrix1); break;
            case 50722: readMat3(ifd.colorMatrix2, ifd.hasColorMatrix2); break;
            case 50723: readMat3(ifd.cameraCalib1, ifd.hasCameraCalib1); break;
            case 50724: readMat3(ifd.cameraCalib2, ifd.hasCameraCalib2); break;
            case 50727: { // AnalogBalance (RATIONAL[3])
                auto vals = readNumericArray(r, e, 3);
                if (vals.size() == 3 && vals[0] > 1e-5 && vals[1] > 1e-5 && vals[2] > 1e-5) {
                    ifd.analogBalance = {
                        static_cast<float>(vals[0]),
                        static_cast<float>(vals[1]),
                        static_cast<float>(vals[2])
                    };
                    ifd.hasAnalogBalance = true;
                }
                break;
            }
            case 50728: { // AsShotNeutral
                auto vals = readNumericArray(r, e, 3);
                if (vals.size() == 3) {
                    ifd.asShotNeutral = {
                        static_cast<float>(vals[0]),
                        static_cast<float>(vals[1]),
                        static_cast<float>(vals[2])
                    };
                    ifd.hasAsShotNeutral = true;
                }
                break;
            }
            case 50730: { // BaselineExposure (SRATIONAL, EV)
                auto vals = readNumericArray(r, e, 1);
                if (!vals.empty() && std::isfinite(vals[0])) {
                    ifd.baselineExposure = static_cast<float>(vals[0]);
                    ifd.hasBaselineExposure = true;
                }
                break;
            }
            case 50778: { // CalibrationIlluminant1
                auto v = readU32Array(r, e);
                if (!v.empty()) { ifd.calibIllum1 = v[0]; ifd.hasCalibIllum1 = true; }
                break;
            }
            case 50779: { // CalibrationIlluminant2
                auto v = readU32Array(r, e);
                if (!v.empty()) { ifd.calibIllum2 = v[0]; ifd.hasCalibIllum2 = true; }
                break;
            }
            case 50829: { // ActiveArea (top, left, bottom, right)
                auto v = readU32Array(r, e);
                if (v.size() >= 4) {
                    ifd.activeArea = {v[0], v[1], v[2], v[3]};
                    ifd.hasActiveArea = true;
                }
                break;
            }
            case 50936: ifd.profileName = readAsciiString(r, e); break;
            case 50964: readMat3(ifd.forwardMatrix1, ifd.hasForwardMatrix1); break;
            case 50965: readMat3(ifd.forwardMatrix2, ifd.hasForwardMatrix2); break;
            case 51009: { // OpcodeList2 (0xC741)
                if (e.byteLength > 0 && r.inBounds(e.dataOffset, e.byteLength)) {
                    ifd.hasOpcodeList2 = true;
                    ifd.opcodeList2Offset = e.dataOffset;
                    ifd.opcodeList2Size = e.byteLength;
                }
                break;
            }
            default:
                break;
        }
    }

    const uint32_t nextIfdOffset = r.u32(offset + 2u + entriesBytes);
    const std::vector<uint32_t> subIfds = ifd.subIfdOffsets;
    const uint32_t exifOff = ifd.exifIfdOffset;

    outIfds.push_back(std::move(ifd));

    if (exifOff != 0) {
        parseExifIfd(r, exifOff, outExif);
    }
    for (uint32_t subOff : subIfds) {
        parseIfdRecursive(r, subOff, visited, outIfds, outExif);
    }
    if (nextIfdOffset != 0) {
        parseIfdRecursive(r, nextIfdOffset, visited, outIfds, outExif);
    }
}

bool decodeJxlCodestreamToU16(const uint8_t* bytes,
                              size_t len,
                              uint32_t expectedChannels,
                              uint32_t& outW,
                              uint32_t& outH,
                              uint32_t& outBitsPerSample,
                              std::vector<uint16_t>& outPixels,
                              std::string& err) {
    outW = 0;
    outH = 0;
    outBitsPerSample = 16;
    outPixels.clear();

    if (!bytes || len == 0) {
        err = "Empty JPEG-XL payload";
        return false;
    }

    auto dec = JxlDecoderMake(nullptr);
    if (!dec) {
        err = "Failed to create JxlDecoder";
        return false;
    }

#if defined(AGX_DNG_HAS_JXL_THREADS)
    auto runner = JxlThreadParallelRunnerMake(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads());
    if (runner) {
        JxlDecoderSetParallelRunner(dec.get(), JxlThreadParallelRunner, runner.get());
    }
#endif

    if (JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS) {
        err = "JxlDecoderSubscribeEvents failed";
        return false;
    }

    // Preserve raw orientation from TIFF tag 274 (do not double-rotate inside libjxl)
    JxlDecoderSetKeepOrientation(dec.get(), JXL_TRUE);

    if (JxlDecoderSetInput(dec.get(), bytes, len) != JXL_DEC_SUCCESS) {
        err = "JxlDecoderSetInput failed";
        return false;
    }
    JxlDecoderCloseInput(dec.get());

    JxlBasicInfo info{};
    JxlPixelFormat format{};
    format.num_channels = expectedChannels;
    format.data_type = JXL_TYPE_UINT16;
    format.endianness = JXL_NATIVE_ENDIAN;
    format.align = 0;

    bool gotImage = false;
    for (;;) {
        const JxlDecoderStatus status = JxlDecoderProcessInput(dec.get());
        if (status == JXL_DEC_ERROR) {
            err = "libjxl decoder error";
            return false;
        }
        if (status == JXL_DEC_NEED_MORE_INPUT) {
            err = "libjxl truncated codestream (NEED_MORE_INPUT)";
            return false;
        }
        if (status == JXL_DEC_BASIC_INFO) {
            if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS) {
                err = "JxlDecoderGetBasicInfo failed";
                return false;
            }
            outW = info.xsize;
            outH = info.ysize;
            outBitsPerSample = info.bits_per_sample;
            if (format.num_channels == 0) {
                format.num_channels = info.num_color_channels;
            }
        } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t bufferSizeBytes = 0;
            if (JxlDecoderImageOutBufferSize(dec.get(), &format, &bufferSizeBytes) != JXL_DEC_SUCCESS) {
                err = "JxlDecoderImageOutBufferSize failed";
                return false;
            }
            const size_t expectedSamples =
                static_cast<size_t>(outW) * static_cast<size_t>(outH) * format.num_channels;
            if (bufferSizeBytes != expectedSamples * sizeof(uint16_t)) {
                err = "libjxl output buffer size mismatch";
                return false;
            }
            outPixels.resize(expectedSamples);
            if (JxlDecoderSetImageOutBuffer(dec.get(), &format, outPixels.data(), bufferSizeBytes) != JXL_DEC_SUCCESS) {
                err = "JxlDecoderSetImageOutBuffer failed";
                return false;
            }
        } else if (status == JXL_DEC_FULL_IMAGE) {
            gotImage = true;
        } else if (status == JXL_DEC_SUCCESS) {
            break;
        } else {
            err = "Unexpected JxlDecoderStatus: " + std::to_string(static_cast<int>(status));
            return false;
        }
    }

    if (!gotImage || outPixels.empty()) {
        err = "libjxl did not produce image frame";
        return false;
    }
    return true;
}

bool decodeJxlRawImage(const TiffReader& r,
                       const ParsedIfd& rawIfd,
                       const DngMetadata& meta,
                       std::vector<uint16_t>& outPixels,
                       std::string& err) {
    const uint32_t width = meta.width;
    const uint32_t height = meta.height;
    const uint32_t channels = meta.samplesPerPixel;
    if (width == 0 || height == 0 || (channels != 1 && channels != 3)) {
        err = "Unsupported JPEG-XL RAW dimensions/channels";
        return false;
    }

    auto maybeShiftBitDepth = [&](std::vector<uint16_t>& buf, uint32_t jxlBps) {
        if (jxlBps > 0 && jxlBps < 16) {
            const uint32_t maxCode = (1u << jxlBps) - 1u;
            if (meta.whiteLevel[0] <= static_cast<float>(maxCode) + 1.f) {
                const uint32_t shift = 16u - jxlBps;
                for (uint16_t& v : buf) {
                    v = static_cast<uint16_t>(v >> shift);
                }
            }
        }
    };

    // Case 1: Tiled JPEG-XL (DNG 1.7 tiled storage)
    if (!rawIfd.tileOffsets.empty() && rawIfd.tileOffsets.size() == rawIfd.tileByteCounts.size() &&
        rawIfd.tileWidth > 0 && rawIfd.tileLength > 0) {
        const uint32_t tilesAcross = (width + rawIfd.tileWidth - 1u) / rawIfd.tileWidth;
        const uint32_t tilesDown = (height + rawIfd.tileLength - 1u) / rawIfd.tileLength;
        const size_t totalTiles = static_cast<size_t>(tilesAcross) * static_cast<size_t>(tilesDown);
        if (rawIfd.tileOffsets.size() < totalTiles) {
            err = "JPEG-XL DNG tile table incomplete";
            return false;
        }

        outPixels.assign(static_cast<size_t>(width) * height * channels, 0u);
        std::vector<uint16_t> tileBuf;

        for (uint32_t ty = 0; ty < tilesDown; ++ty) {
            for (uint32_t tx = 0; tx < tilesAcross; ++tx) {
                const size_t tileIdx = static_cast<size_t>(ty) * tilesAcross + tx;
                const uint32_t off = rawIfd.tileOffsets[tileIdx];
                const uint32_t cnt = rawIfd.tileByteCounts[tileIdx];
                if (!r.inBounds(off, cnt)) {
                    err = "JPEG-XL tile byte range out of bounds";
                    return false;
                }
                uint32_t tw = 0, th = 0, bps = 16;
                if (!decodeJxlCodestreamToU16(r.data + off, cnt, channels, tw, th, bps, tileBuf, err)) {
                    return false;
                }
                maybeShiftBitDepth(tileBuf, bps);

                const uint32_t dstX0 = tx * rawIfd.tileWidth;
                const uint32_t dstY0 = ty * rawIfd.tileLength;
                const uint32_t copyW = std::min(tw, width - dstX0);
                const uint32_t copyH = std::min(th, height - dstY0);
                for (uint32_t row = 0; row < copyH; ++row) {
                    const size_t srcOff = static_cast<size_t>(row) * tw * channels;
                    const size_t dstOff = (static_cast<size_t>(dstY0 + row) * width + dstX0) * channels;
                    std::memcpy(outPixels.data() + dstOff,
                                tileBuf.data() + srcOff,
                                static_cast<size_t>(copyW) * channels * sizeof(uint16_t));
                }
            }
        }
        return true;
    }

    // Case 2: Single-strip JPEG-XL (Samsung Galaxy S23+ Expert RAW / DNG 1.7 layout)
    if (rawIfd.stripOffsets.size() == 1 && rawIfd.stripByteCounts.size() == 1) {
        const uint32_t off = rawIfd.stripOffsets[0];
        const uint32_t cnt = rawIfd.stripByteCounts[0];
        if (!r.inBounds(off, cnt)) {
            err = "JPEG-XL strip byte range out of bounds";
            return false;
        }
        uint32_t dw = 0, dh = 0, bps = 16;
        if (!decodeJxlCodestreamToU16(r.data + off, cnt, channels, dw, dh, bps, outPixels, err)) {
            return false;
        }
        if (dw != width || dh != height) {
            err = "JPEG-XL decoded dimensions (" + std::to_string(dw) + "x" + std::to_string(dh) +
                  ") do not match TIFF IFD (" + std::to_string(width) + "x" + std::to_string(height) + ")";
            return false;
        }
        maybeShiftBitDepth(outPixels, bps);
        return true;
    }

    // Case 3: Multi-strip JPEG-XL
    if (!rawIfd.stripOffsets.empty() && rawIfd.stripOffsets.size() == rawIfd.stripByteCounts.size()) {
        const uint32_t rowsPerStrip = rawIfd.rowsPerStrip > 0 ? rawIfd.rowsPerStrip : height;
        outPixels.assign(static_cast<size_t>(width) * height * channels, 0u);
        std::vector<uint16_t> stripBuf;

        for (size_t s = 0; s < rawIfd.stripOffsets.size(); ++s) {
            const uint32_t off = rawIfd.stripOffsets[s];
            const uint32_t cnt = rawIfd.stripByteCounts[s];
            if (!r.inBounds(off, cnt)) {
                err = "JPEG-XL multi-strip byte range out of bounds";
                return false;
            }
            uint32_t sw = 0, sh = 0, bps = 16;
            if (!decodeJxlCodestreamToU16(r.data + off, cnt, channels, sw, sh, bps, stripBuf, err)) {
                return false;
            }
            maybeShiftBitDepth(stripBuf, bps);

            const uint32_t dstY0 = static_cast<uint32_t>(s) * rowsPerStrip;
            if (dstY0 >= height) break;
            const uint32_t copyW = std::min(sw, width);
            const uint32_t copyH = std::min(sh, height - dstY0);
            for (uint32_t row = 0; row < copyH; ++row) {
                const size_t srcOff = static_cast<size_t>(row) * sw * channels;
                const size_t dstOff = static_cast<size_t>(dstY0 + row) * width * channels;
                std::memcpy(outPixels.data() + dstOff,
                            stripBuf.data() + srcOff,
                            static_cast<size_t>(copyW) * channels * sizeof(uint16_t));
            }
        }
        return true;
    }

    err = "JPEG-XL DNG missing valid StripOffsets/TileOffsets";
    return false;
}

bool decodeUncompressedU16Fallback(const TiffReader& r,
                                   const ParsedIfd& rawIfd,
                                   const DngMetadata& meta,
                                   std::vector<uint16_t>& outPixels) {
    if (rawIfd.compression != kCompressionUncompressed || meta.bitsPerSample != 16) {
        return false;
    }
    const size_t channels = meta.samplesPerPixel;
    const size_t totalSamples = static_cast<size_t>(meta.width) * meta.height * channels;
    if (totalSamples == 0 || rawIfd.stripOffsets.empty() ||
        rawIfd.stripOffsets.size() != rawIfd.stripByteCounts.size()) {
        return false;
    }

    outPixels.resize(totalSamples);
    size_t dstIdx = 0;
    for (size_t s = 0; s < rawIfd.stripOffsets.size() && dstIdx < totalSamples; ++s) {
        const size_t off = rawIfd.stripOffsets[s];
        const size_t cnt = rawIfd.stripByteCounts[s];
        if (!r.inBounds(off, cnt)) {
            return false;
        }
        const size_t stripSamples = std::min(cnt / 2u, totalSamples - dstIdx);
        for (size_t k = 0; k < stripSamples; ++k) {
            outPixels[dstIdx++] = r.u16(off + k * 2u);
        }
    }
    return dstIdx == totalSamples;
}

bool decodeWithTinyDng(const uint8_t* data,
                       size_t size,
                       const DngMetadata& meta,
                       std::vector<uint16_t>& outPixels,
                       std::string& err) {
    if (size > static_cast<size_t>(0x7FFFFFFFu)) {
        err = "DNG file exceeds TinyDNG 2GB memory limit";
        return false;
    }

    std::vector<tinydng::FieldInfo> customFields;
    std::vector<tinydng::DNGImage> images;
    std::string warn;
    std::string tdErr;

    bool ok = false;
    try {
        ok = tinydng::LoadDNGFromMemory(
            reinterpret_cast<const char*>(data),
            static_cast<unsigned int>(size),
            customFields,
            &images,
            &warn,
            &tdErr);
    } catch (const std::exception& ex) {
        err = std::string("TinyDNG exception: ") + ex.what();
        return false;
    }

    if (!ok || images.empty()) {
        err = tdErr.empty() ? "TinyDNG failed to decode DNG" : ("TinyDNG: " + tdErr);
        return false;
    }

    // Select the DNGImage matching the primary RAW IFD (width, height, spp)
    const tinydng::DNGImage* best = nullptr;
    for (const auto& img : images) {
        if (static_cast<uint32_t>(img.width) == meta.width &&
            static_cast<uint32_t>(img.height) == meta.height &&
            static_cast<uint32_t>(img.samples_per_pixel) == meta.samplesPerPixel &&
            !img.data.empty()) {
            best = &img;
            break;
        }
    }
    if (!best) {
        for (const auto& img : images) {
            if (!img.data.empty() &&
                (!best || (static_cast<uint64_t>(img.width) * img.height >
                           static_cast<uint64_t>(best->width) * best->height))) {
                best = &img;
            }
        }
    }
    if (!best || best->data.empty()) {
        err = "TinyDNG returned no decoded pixel buffer";
        return false;
    }

    const size_t expectedSamples =
        static_cast<size_t>(meta.width) * meta.height * meta.samplesPerPixel;
    outPixels.resize(expectedSamples);

    if (best->bits_per_sample == 16 && best->data.size() >= expectedSamples * 2u) {
        std::memcpy(outPixels.data(), best->data.data(), expectedSamples * sizeof(uint16_t));
        return true;
    }
    if (best->bits_per_sample == 8 && best->data.size() >= expectedSamples) {
        for (size_t i = 0; i < expectedSamples; ++i) {
            outPixels[i] = static_cast<uint16_t>(best->data[i]) << 8;
        }
        return true;
    }

    err = "TinyDNG decoded unexpected bit depth (" + std::to_string(best->bits_per_sample) +
          ") or buffer size (" + std::to_string(best->data.size()) + ")";
    return false;
}

} // namespace

DngLoadResult loadDngFromMemory(const uint8_t* data, size_t size) {
    DngLoadResult result;
    if (!data || size < 8) {
        result.error = "DNG buffer is null or smaller than 8-byte TIFF header";
        return result;
    }

    TiffReader reader;
    reader.data = data;
    reader.size = size;
    if (data[0] == 'I' && data[1] == 'I') {
        reader.littleEndian = true;
    } else if (data[0] == 'M' && data[1] == 'M') {
        reader.littleEndian = false;
    } else {
        result.error = "Invalid TIFF byte-order marker (expected II or MM)";
        return result;
    }

    const uint16_t magic = reader.u16(2);
    if (magic != 42u) {
        result.error = "Unsupported TIFF magic number: " + std::to_string(magic);
        return result;
    }

    const uint32_t ifd0Offset = reader.u32(4);
    std::set<uint32_t> visited;
    std::vector<ParsedIfd> ifds;
    ExifMeta exif;
    parseIfdRecursive(reader, ifd0Offset, visited, ifds, exif);

    if (ifds.empty()) {
        result.error = "No valid TIFF IFDs found in DNG";
        return result;
    }

    // Pick the primary RAW IFD: prefer NewSubfileType==0 + CFA/LinearRaw + largest resolution
    size_t bestIdx = 0;
    int64_t bestScore = -1;
    for (size_t i = 0; i < ifds.size(); ++i) {
        const auto& ifd = ifds[i];
        if (ifd.width == 0 || ifd.height == 0) continue;
        int64_t score = static_cast<int64_t>(ifd.width) * static_cast<int64_t>(ifd.height);
        if (ifd.photometric == kPhotometricCfa || ifd.photometric == kPhotometricLinearRaw) {
            score += 100000000000LL;
        }
        if (!ifd.hasNewSubfileType || ifd.newSubfileType == 0) {
            score += 10000000000LL;
        }
        if (ifd.bitsPerSample > 8) {
            score += 1000000000LL;
        }
        if (score > bestScore) {
            bestScore = score;
            bestIdx = i;
        }
    }

    const ParsedIfd& ifd0 = ifds[0];
    const ParsedIfd& rawIfd = ifds[bestIdx];

    DngMetadata& meta = result.image.meta;
    meta.width = rawIfd.width;
    meta.height = rawIfd.height;
    meta.compression = rawIfd.compression != 0 ? rawIfd.compression : kCompressionUncompressed;
    meta.photometric = rawIfd.photometric != 0 ? rawIfd.photometric : kPhotometricCfa;
    meta.samplesPerPixel = rawIfd.samplesPerPixel != 0 ? rawIfd.samplesPerPixel : 1u;
    meta.bitsPerSample = rawIfd.bitsPerSample != 0 ? rawIfd.bitsPerSample : 16u;
    meta.orientation = rawIfd.orientation != 0 ? rawIfd.orientation
                     : (ifd0.orientation != 0 ? ifd0.orientation : 1u);

    if (meta.photometric == kPhotometricLinearRaw || meta.samplesPerPixel == 3u) {
        meta.format = RawPixelFormat::LINEAR_RAW_RGB16;
        meta.cfaPattern = CfaPattern::NONE;
    } else {
        meta.format = RawPixelFormat::BAYER_CFA_U16;
        meta.cfaPattern = rawIfd.hasCfaPattern ? rawIfd.cfaPattern
                        : (ifd0.hasCfaPattern ? ifd0.cfaPattern : CfaPattern::RGGB);
    }

    auto setActiveAreaValidated = [&](const std::array<uint32_t, 4>& aa) -> bool {
        if (aa[2] > aa[0] && aa[3] > aa[1] && aa[2] <= meta.height && aa[3] <= meta.width) {
            meta.activeTop = aa[0];
            meta.activeLeft = aa[1];
            meta.activeBottom = aa[2];
            meta.activeRight = aa[3];
            return true;
        }
        return false;
    };

    bool activeValid = false;
    if (rawIfd.hasActiveArea) {
        activeValid = setActiveAreaValidated(rawIfd.activeArea);
    }
    if (!activeValid && ifd0.hasActiveArea) {
        activeValid = setActiveAreaValidated(ifd0.activeArea);
    }
    if (!activeValid) {
        meta.activeTop = 0;
        meta.activeLeft = 0;
        meta.activeBottom = meta.height;
        meta.activeRight = meta.width;
    }

    // Resolve BlackLevel using SamplesPerPixel and BlackLevelRepeatDim (tag 50713)
    const ParsedIfd* blIfd = rawIfd.hasBlackLevel ? &rawIfd : (ifd0.hasBlackLevel ? &ifd0 : nullptr);
    if (blIfd && !blIfd->blackLevelRaw.empty()) {
        const auto& vals = blIfd->blackLevelRaw;
        const std::array<uint32_t, 2> repDim =
            blIfd->hasBlackLevelRepeatDim ? blIfd->blackLevelRepeatDim :
            (ifd0.hasBlackLevelRepeatDim ? ifd0.blackLevelRepeatDim : std::array<uint32_t, 2>{1u, 1u});

        if (vals.size() == 1) {
            meta.blackLevel.fill(static_cast<float>(vals[0]));
        } else if (meta.samplesPerPixel == 3u) {
            // LinearRaw (3-plane interleaved per repeat cell: [row][col][plane])
            if (vals.size() % 3u == 0u) {
                const size_t cellCount = vals.size() / 3u;
                double sumPlane[3] = {0.0, 0.0, 0.0};
                for (size_t c = 0; c < cellCount; ++c) {
                    sumPlane[0] += vals[c * 3u + 0u];
                    sumPlane[1] += vals[c * 3u + 1u];
                    sumPlane[2] += vals[c * 3u + 2u];
                }
                const double inv = 1.0 / static_cast<double>(cellCount);
                meta.blackLevel = {
                    static_cast<float>(sumPlane[0] * inv),
                    static_cast<float>(sumPlane[1] * inv),
                    static_cast<float>(sumPlane[2] * inv),
                    static_cast<float>(sumPlane[1] * inv)
                };
            } else {
                meta.blackLevel = {
                    static_cast<float>(vals[0]),
                    static_cast<float>(vals[1 % vals.size()]),
                    static_cast<float>(vals[2 % vals.size()]),
                    static_cast<float>(vals[1 % vals.size()])
                };
            }
        } else {
            // 1-channel Bayer CFA: map repeat pattern onto 2x2 CFA phase quad
            const uint32_t rRows = repDim[0];
            const uint32_t rCols = repDim[1];
            if (rRows >= 2u && rCols >= 2u &&
                vals.size() >= static_cast<size_t>(rRows) * static_cast<size_t>(rCols)) {
                double phaseSum[4] = {0.0, 0.0, 0.0, 0.0};
                uint32_t phaseCnt[4] = {0u, 0u, 0u, 0u};
                for (uint32_t rr = 0; rr < rRows; ++rr) {
                    for (uint32_t cc = 0; cc < rCols; ++cc) {
                        const uint32_t phase = ((rr & 1u) << 1u) | (cc & 1u);
                        phaseSum[phase] += vals[static_cast<size_t>(rr) * rCols + cc];
                        ++phaseCnt[phase];
                    }
                }
                for (size_t k = 0; k < 4; ++k) {
                    meta.blackLevel[k] = phaseCnt[k] > 0
                        ? static_cast<float>(phaseSum[k] / static_cast<double>(phaseCnt[k]))
                        : 0.f;
                }
            } else {
                for (size_t k = 0; k < 4; ++k) {
                    meta.blackLevel[k] = static_cast<float>(vals[k % vals.size()]);
                }
            }
        }
    }

    if (rawIfd.hasWhiteLevel) {
        meta.whiteLevel = rawIfd.whiteLevel;
    } else if (ifd0.hasWhiteLevel) {
        meta.whiteLevel = ifd0.whiteLevel;
    } else if (meta.bitsPerSample > 0 && meta.bitsPerSample <= 16) {
        const float maxVal = static_cast<float>((1u << meta.bitsPerSample) - 1u);
        meta.whiteLevel.fill(maxVal);
    }

    // DNG camera-wide calibration tags usually live in IFD0, with RAW IFD override if present
    auto pickFromRawOrIfd0 = [&](auto getter, auto hasGetter, auto& dst, bool& hasDst) {
        if (hasGetter(rawIfd)) {
            dst = getter(rawIfd);
            hasDst = true;
        } else if (hasGetter(ifd0)) {
            dst = getter(ifd0);
            hasDst = true;
        }
    };

    bool dummy = false;
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.analogBalance; },
                      [](const ParsedIfd& x) { return x.hasAnalogBalance; },
                      meta.analogBalance, dummy);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.asShotNeutral; },
                      [](const ParsedIfd& x) { return x.hasAsShotNeutral; },
                      meta.asShotNeutral, dummy);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.baselineExposure; },
                      [](const ParsedIfd& x) { return x.hasBaselineExposure; },
                      meta.baselineExposure, dummy);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.calibIllum1; },
                      [](const ParsedIfd& x) { return x.hasCalibIllum1; },
                      meta.calibrationIlluminant1, dummy);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.calibIllum2; },
                      [](const ParsedIfd& x) { return x.hasCalibIllum2; },
                      meta.calibrationIlluminant2, dummy);

    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.colorMatrix1; },
                      [](const ParsedIfd& x) { return x.hasColorMatrix1; },
                      meta.colorMatrix1, meta.hasColorMatrix1);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.colorMatrix2; },
                      [](const ParsedIfd& x) { return x.hasColorMatrix2; },
                      meta.colorMatrix2, meta.hasColorMatrix2);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.cameraCalib1; },
                      [](const ParsedIfd& x) { return x.hasCameraCalib1; },
                      meta.cameraCalibration1, meta.hasCameraCalibration1);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.cameraCalib2; },
                      [](const ParsedIfd& x) { return x.hasCameraCalib2; },
                      meta.cameraCalibration2, meta.hasCameraCalibration2);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.forwardMatrix1; },
                      [](const ParsedIfd& x) { return x.hasForwardMatrix1; },
                      meta.forwardMatrix1, meta.hasForwardMatrix1);
    pickFromRawOrIfd0([](const ParsedIfd& x) { return x.forwardMatrix2; },
                      [](const ParsedIfd& x) { return x.hasForwardMatrix2; },
                      meta.forwardMatrix2, meta.hasForwardMatrix2);

    meta.make = !rawIfd.make.empty() ? rawIfd.make : ifd0.make;
    meta.model = !rawIfd.model.empty() ? rawIfd.model : ifd0.model;
    meta.software = !rawIfd.software.empty() ? rawIfd.software : ifd0.software;
    meta.profileName = !rawIfd.profileName.empty() ? rawIfd.profileName : ifd0.profileName;

    meta.exposureTimeSec = exif.exposureTimeSec;
    meta.iso = exif.iso;
    meta.fNumber = exif.fNumber;
    meta.focalLengthMm = exif.focalLengthMm;

    // Parse Big-Endian OpcodeList2 GainMaps (tag 0xC741 / 51009)
    const ParsedIfd* opIfd = rawIfd.hasOpcodeList2 ? &rawIfd : (ifd0.hasOpcodeList2 ? &ifd0 : nullptr);
    if (opIfd) {
        std::string opErr;
        if (!parseOpcodeList2GainMaps(data + opIfd->opcodeList2Offset,
                                      opIfd->opcodeList2Size,
                                      meta.opcodeList2GainMaps,
                                      &opErr)) {
            result.error = "OpcodeList2 parse error: " + opErr;
            return result;
        }
    }

    // Dual-format pixel decoder dispatch
    std::string decodeErr;
    if (meta.compression == kCompressionJpegXl) {
        if (!decodeJxlRawImage(reader, rawIfd, meta, result.image.pixels, decodeErr)) {
            result.error = "JPEG-XL DNG decode failed: " + decodeErr;
            return result;
        }
    } else {
        if (!decodeWithTinyDng(data, size, meta, result.image.pixels, decodeErr)) {
            if (!decodeUncompressedU16Fallback(reader, rawIfd, meta, result.image.pixels)) {
                result.error = decodeErr;
                return result;
            }
        }
    }

    // Apply DNG LinearizationTable (tag 50712) cleanly right after decoding pixels
    const ParsedIfd* linIfd = rawIfd.hasLinearizationTable
        ? &rawIfd
        : (ifd0.hasLinearizationTable ? &ifd0 : nullptr);
    if (linIfd && !linIfd->linearizationTable.empty()) {
        const auto& lut = linIfd->linearizationTable;
        const size_t maxIdx = lut.size() - 1u;
        for (uint16_t& px : result.image.pixels) {
            px = lut[std::min<size_t>(px, maxIdx)];
        }
    }

    result.ok = true;
    return result;
}

DngLoadResult loadDngFromFile(const std::string& path) {
    DngLoadResult result;
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        result.error = "Failed to open DNG file: " + path;
        return result;
    }
    const std::streamsize fileSize = ifs.tellg();
    if (fileSize <= 0) {
        result.error = "DNG file is empty: " + path;
        return result;
    }
    ifs.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
    if (!ifs.read(reinterpret_cast<char*>(buffer.data()), fileSize)) {
        result.error = "Failed to read DNG file: " + path;
        return result;
    }

    return loadDngFromMemory(buffer.data(), buffer.size());
}

RawImage makeSyntheticBayerTestImage(uint32_t width, uint32_t height) {
    // Enforce even dimensions for clean 2x2 Bayer RGGB alignment
    const uint32_t w = std::max(4u, (width & ~1u));
    const uint32_t h = std::max(4u, (height & ~1u));

    RawImage img;
    DngMetadata& meta = img.meta;
    meta.width = w;
    meta.height = h;
    meta.activeTop = 0;
    meta.activeLeft = 0;
    meta.activeBottom = h;
    meta.activeRight = w;
    meta.orientation = 1;
    meta.compression = kCompressionUncompressed;
    meta.photometric = kPhotometricCfa;
    meta.samplesPerPixel = 1;
    meta.bitsPerSample = 16;
    meta.format = RawPixelFormat::BAYER_CFA_U16;
    meta.cfaPattern = CfaPattern::RGGB;
    meta.blackLevel = {64.f, 64.f, 64.f, 64.f};
    meta.whiteLevel = {16383.f, 16383.f, 16383.f, 16383.f};
    meta.asShotNeutral = {0.5049f, 1.0f, 0.5889f};
    meta.calibrationIlluminant1 = 21; // D65
    meta.calibrationIlluminant2 = 17; // Standard Light A

    // Realistic Galaxy S23+ dual-illuminant calibration matrices
    meta.hasColorMatrix1 = true;
    meta.hasColorMatrix2 = true;
    meta.hasCameraCalibration1 = true;
    meta.hasCameraCalibration2 = true;
    meta.hasForwardMatrix1 = true;
    meta.hasForwardMatrix2 = true;
    meta.colorMatrix1 = {0.793f, -0.2168f, -0.125f, -0.6035f, 1.4941f, 0.0732f, -0.1787f, 0.3379f, 0.4619f};
    meta.colorMatrix2 = {1.6709f, -0.9785f, -0.1201f, -0.4092f, 1.459f, -0.0273f, -0.0254f, 0.1934f, 0.5439f};
    meta.cameraCalibration1 = {0.9893f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.9736f};
    meta.cameraCalibration2 = {0.9893f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.9736f};
    meta.forwardMatrix1 = {0.6064f, 0.1729f, 0.1846f, 0.2441f, 0.749f, 0.0068f, 0.0391f, -0.3633f, 1.1494f};
    meta.forwardMatrix2 = {0.4863f, 0.2559f, 0.2217f, 0.1094f, 0.8086f, 0.0811f, -0.0576f, -0.6836f, 1.5664f};

    meta.make = "AgX Synthetic";
    meta.model = "Bayer Calibration Target";
    meta.software = "agx_dng";
    meta.profileName = "Synthetic S23+ Bayer Profile";
    meta.exposureTimeSec = 1.f / 125.f;
    meta.iso = 100;
    meta.fNumber = 1.8f;
    meta.focalLengthMm = 5.4f;

    // Non-identity 5x5 radial lens-shading GainMap (center = 1.0, corners = 1.35)
    GainMap gm;
    gm.top = 0;
    gm.left = 0;
    gm.bottom = h;
    gm.right = w;
    gm.plane = 0;
    gm.planes = 1;
    gm.rowPitch = 1;
    gm.colPitch = 1;
    gm.mapPointsV = 5;
    gm.mapPointsH = 5;
    gm.mapPlanes = 1;
    gm.mapSpacingV = 0.25;
    gm.mapSpacingH = 0.25;
    gm.mapOriginV = 0.0;
    gm.mapOriginH = 0.0;
    gm.gains.resize(25);
    for (uint32_t v = 0; v < 5; ++v) {
        for (uint32_t u = 0; u < 5; ++u) {
            const float dy = (static_cast<float>(v) * 0.25f - 0.5f) * 2.f;
            const float dx = (static_cast<float>(u) * 0.25f - 0.5f) * 2.f;
            const float r2 = std::min(1.f, (dx * dx + dy * dy) * 0.5f);
            gm.gains[v * 5 + u] = 1.0f + 0.35f * r2;
        }
    }
    meta.opcodeList2GainMaps.push_back(gm);

    img.pixels.resize(static_cast<size_t>(w) * h);
    const float black = meta.blackLevel[0];
    const float span = meta.whiteLevel[0] - black;

    for (uint32_t y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(h - 1);
        for (uint32_t x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(w - 1);

            // Base camera-native scene RGB (neutral gray ramp in top half, color patches in bottom half)
            float rLin = 0.18f;
            float gLin = 0.18f;
            float bLin = 0.18f;

            if (v < 0.45f) {
                // 10-stop horizontal exposure wedge
                const float ev = -5.0f + u * 8.0f;
                const float lum = std::clamp(0.18f * std::pow(2.0f, ev), 0.002f, 0.95f);
                rLin = lum * meta.asShotNeutral[0];
                gLin = lum * meta.asShotNeutral[1];
                bLin = lum * meta.asShotNeutral[2];
            } else {
                // 6-column color target (Red, Green, Blue, Cyan, Magenta, Yellow)
                const int patch = std::min(5, static_cast<int>(u * 6.0f));
                constexpr float kPatchRgb[6][3] = {
                    {0.60f, 0.10f, 0.08f},
                    {0.10f, 0.55f, 0.12f},
                    {0.08f, 0.14f, 0.65f},
                    {0.10f, 0.50f, 0.55f},
                    {0.55f, 0.12f, 0.50f},
                    {0.60f, 0.52f, 0.10f}
                };
                rLin = kPatchRgb[patch][0] * meta.asShotNeutral[0];
                gLin = kPatchRgb[patch][1] * meta.asShotNeutral[1];
                bLin = kPatchRgb[patch][2] * meta.asShotNeutral[2];
            }

            // Bright specular highlight disk near upper-right to exercise Pass 2 halation
            const float hdx = (u - 0.78f) * (static_cast<float>(w) / static_cast<float>(h));
            const float hdy = (v - 0.25f);
            if (hdx * hdx + hdy * hdy < 0.0036f) {
                rLin = 0.95f * meta.asShotNeutral[0];
                gLin = 0.95f * meta.asShotNeutral[1];
                bLin = 0.95f * meta.asShotNeutral[2];
            }

            // Apply optical vignetting (inverse of GainMap) so GainMap restores flat illumination
            const float gmGain = evaluateGainMap(gm, y, x, 0);
            const float invVig = (gmGain > 1e-4f) ? (1.0f / gmGain) : 1.0f;

            // Sample RGGB Bayer CFA site
            const uint32_t phase = ((y & 1u) << 1u) | (x & 1u);
            float sample = gLin;
            if (phase == 0u) sample = rLin;      // R
            else if (phase == 3u) sample = bLin; // B

            const float code = black + std::clamp(sample * invVig, 0.0f, 1.0f) * span;
            img.pixels[static_cast<size_t>(y) * w + x] =
                static_cast<uint16_t>(std::clamp(std::lround(code), 0L, 65535L));
        }
    }

    return img;
}

} // namespace agx
