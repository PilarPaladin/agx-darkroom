#include "agx/dng_loader.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace agx {
namespace {

inline uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t readBE64(const uint8_t* p) {
    return (static_cast<uint64_t>(readBE32(p)) << 32) |
           static_cast<uint64_t>(readBE32(p + 4));
}

inline float readBEF32(const uint8_t* p) {
    const uint32_t bits = readBE32(p);
    float val = 0.f;
    std::memcpy(&val, &bits, sizeof(float));
    return val;
}

inline double readBEF64(const uint8_t* p) {
    const uint64_t bits = readBE64(p);
    double val = 0.0;
    std::memcpy(&val, &bits, sizeof(double));
    return val;
}

} // namespace

bool GainMap::isIdentity() const {
    if (gains.empty()) {
        return true;
    }
    for (float g : gains) {
        if (!std::isfinite(g) || std::fabs(g - 1.0f) > 1e-5f) {
            return false;
        }
    }
    return true;
}

bool parseOpcodeList2GainMaps(const uint8_t* data,
                              size_t size,
                              std::vector<GainMap>& outMaps,
                              std::string* err) {
    outMaps.clear();
    if (!data || size == 0) {
        return true;
    }
    if (size < 4) {
        if (err) {
            *err = "OpcodeList2 buffer truncated before opcode count (< 4 bytes)";
        }
        return false;
    }

    // DNG Specification: OpcodeList payloads are ALWAYS Big-Endian regardless of TIFF BOM.
    const uint32_t opCount = readBE32(data);
    size_t pos = 4;

    constexpr uint32_t kOpcodeGainMap = 9u;
    constexpr size_t kOpcodeHeaderBytes = 16u;
    constexpr size_t kGainMapFixedHeaderBytes = 76u;

    for (uint32_t i = 0; i < opCount; ++i) {
        if (size - pos < kOpcodeHeaderBytes) {
            if (err) {
                *err = "OpcodeList2 truncated inside opcode header at index " + std::to_string(i);
            }
            return false;
        }

        const uint32_t opcodeId = readBE32(data + pos);
        // uint32_t dngVersion = readBE32(data + pos + 4);
        // uint32_t flags      = readBE32(data + pos + 8);
        const uint32_t paramSize = readBE32(data + pos + 12);
        pos += kOpcodeHeaderBytes;

        if (paramSize > size - pos) {
            if (err) {
                *err = "OpcodeList2 opcode payload exceeds buffer bounds at index " + std::to_string(i);
            }
            return false;
        }

        if (opcodeId == kOpcodeGainMap) {
            if (paramSize < kGainMapFixedHeaderBytes) {
                if (err) {
                    *err = "GainMap opcode payload smaller than 76-byte header";
                }
                return false;
            }

            const uint8_t* p = data + pos;
            GainMap gm;
            gm.top = readBE32(p + 0);
            gm.left = readBE32(p + 4);
            gm.bottom = readBE32(p + 8);
            gm.right = readBE32(p + 12);
            gm.plane = readBE32(p + 16);
            gm.planes = readBE32(p + 20);
            gm.rowPitch = readBE32(p + 24);
            gm.colPitch = readBE32(p + 28);
            gm.mapPointsV = readBE32(p + 32);
            gm.mapPointsH = readBE32(p + 36);
            gm.mapSpacingV = readBEF64(p + 40);
            gm.mapSpacingH = readBEF64(p + 48);
            gm.mapOriginV = readBEF64(p + 56);
            gm.mapOriginH = readBEF64(p + 64);
            gm.mapPlanes = readBE32(p + 72);

            if (gm.mapPointsV == 0 || gm.mapPointsH == 0 || gm.mapPlanes == 0) {
                if (err) {
                    *err = "GainMap has zero grid dimensions";
                }
                return false;
            }

            const uint64_t totalFloats =
                static_cast<uint64_t>(gm.mapPointsV) *
                static_cast<uint64_t>(gm.mapPointsH) *
                static_cast<uint64_t>(gm.mapPlanes);
            const uint64_t maxFloats = (paramSize - kGainMapFixedHeaderBytes) / 4u;
            if (totalFloats > maxFloats || totalFloats > (1ull << 26)) {
                if (err) {
                    *err = "GainMap sample count exceeds opcode payload size";
                }
                return false;
            }

            gm.gains.resize(static_cast<size_t>(totalFloats));
            const uint8_t* gainPtr = p + kGainMapFixedHeaderBytes;
            for (size_t g = 0; g < gm.gains.size(); ++g) {
                gm.gains[g] = readBEF32(gainPtr + g * 4u);
            }

            outMaps.push_back(std::move(gm));
        }

        pos += paramSize;
    }

    return true;
}

float evaluateGainMap(const GainMap& gm,
                      uint32_t row,
                      uint32_t col,
                      uint32_t planeIdx) {
    if (gm.gains.empty() || gm.mapPointsV == 0 || gm.mapPointsH == 0 || gm.mapPlanes == 0) {
        return 1.0f;
    }
    if (gm.bottom <= gm.top || gm.right <= gm.left) {
        return 1.0f;
    }
    if (row < gm.top || row >= gm.bottom || col < gm.left || col >= gm.right) {
        return 1.0f;
    }
    if (planeIdx < gm.plane || planeIdx >= gm.plane + gm.planes) {
        return 1.0f;
    }

    const uint32_t rPitch = (gm.rowPitch == 0) ? 1u : gm.rowPitch;
    const uint32_t cPitch = (gm.colPitch == 0) ? 1u : gm.colPitch;
    if (((row - gm.top) % rPitch) != 0 || ((col - gm.left) % cPitch) != 0) {
        return 1.0f;
    }

    const uint32_t mp = (gm.mapPlanes == 1u)
        ? 0u
        : std::min(planeIdx - gm.plane, gm.mapPlanes - 1u);

    const size_t expectedSize =
        static_cast<size_t>(gm.mapPointsV) *
        static_cast<size_t>(gm.mapPointsH) *
        static_cast<size_t>(gm.mapPlanes);
    if (gm.gains.size() < expectedSize) {
        return 1.0f;
    }

    auto sampleGrid = [&](uint32_t vi, uint32_t hi) -> float {
        const size_t idx =
            (static_cast<size_t>(vi) * gm.mapPointsH + hi) * gm.mapPlanes + mp;
        return gm.gains[idx];
    };

    if (gm.mapPointsV == 1u && gm.mapPointsH == 1u) {
        return sampleGrid(0u, 0u);
    }

    const double areaH = static_cast<double>(gm.bottom - gm.top);
    const double areaW = static_cast<double>(gm.right - gm.left);
    const double relV = static_cast<double>(row - gm.top) / areaH;
    const double relH = static_cast<double>(col - gm.left) / areaW;

    double vCoord = 0.0;
    if (gm.mapPointsV > 1u) {
        if (gm.mapSpacingV > 1e-12) {
            vCoord = (relV - gm.mapOriginV) / gm.mapSpacingV;
        } else {
            vCoord = relV * static_cast<double>(gm.mapPointsV - 1u);
        }
    }

    double hCoord = 0.0;
    if (gm.mapPointsH > 1u) {
        if (gm.mapSpacingH > 1e-12) {
            hCoord = (relH - gm.mapOriginH) / gm.mapSpacingH;
        } else {
            hCoord = relH * static_cast<double>(gm.mapPointsH - 1u);
        }
    }

    vCoord = std::clamp(vCoord, 0.0, static_cast<double>(gm.mapPointsV - 1u));
    hCoord = std::clamp(hCoord, 0.0, static_cast<double>(gm.mapPointsH - 1u));

    const uint32_t v0 = static_cast<uint32_t>(std::floor(vCoord));
    const uint32_t h0 = static_cast<uint32_t>(std::floor(hCoord));
    const uint32_t v1 = std::min(v0 + 1u, gm.mapPointsV - 1u);
    const uint32_t h1 = std::min(h0 + 1u, gm.mapPointsH - 1u);

    const double fv = vCoord - static_cast<double>(v0);
    const double fh = hCoord - static_cast<double>(h0);

    const double g00 = sampleGrid(v0, h0);
    const double g01 = sampleGrid(v0, h1);
    const double g10 = sampleGrid(v1, h0);
    const double g11 = sampleGrid(v1, h1);

    const double g0 = g00 * (1.0 - fh) + g01 * fh;
    const double g1 = g10 * (1.0 - fh) + g11 * fh;
    return static_cast<float>(g0 * (1.0 - fv) + g1 * fv);
}

} // namespace agx
