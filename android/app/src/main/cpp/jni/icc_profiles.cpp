#include "icc_profiles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

namespace agx::android_export {

namespace {

void pushU16BE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void pushU32BE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void pushS15Fixed16BE(std::vector<uint8_t>& out, double v) {
    const auto fixed = static_cast<int32_t>(std::llround(v * 65536.0));
    pushU32BE(out, static_cast<uint32_t>(fixed));
}

void pushTag4(std::vector<uint8_t>& out, const char tag[4]) {
    out.push_back(static_cast<uint8_t>(tag[0]));
    out.push_back(static_cast<uint8_t>(tag[1]));
    out.push_back(static_cast<uint8_t>(tag[2]));
    out.push_back(static_cast<uint8_t>(tag[3]));
}

std::vector<uint8_t> makeDescTag(const std::string& ascii) {
    // ICC v2 textDescriptionType ('desc')
    std::vector<uint8_t> d;
    pushTag4(d, "desc");
    pushU32BE(d, 0); // reserved
    const uint32_t count = static_cast<uint32_t>(ascii.size() + 1);
    pushU32BE(d, count);
    d.insert(d.end(), ascii.begin(), ascii.end());
    d.push_back(0); // NUL terminator
    // Unicode language code (4) + Unicode count (4) = 0
    pushU32BE(d, 0);
    pushU32BE(d, 0);
    // ScriptCode code (2) + count (1) + 67-byte Mac string
    pushU16BE(d, 0);
    d.push_back(0);
    d.resize(d.size() + 67, 0);
    return d;
}

std::vector<uint8_t> makeTextTag(const std::string& ascii) {
    // ICC textType ('text')
    std::vector<uint8_t> d;
    pushTag4(d, "text");
    pushU32BE(d, 0);
    d.insert(d.end(), ascii.begin(), ascii.end());
    d.push_back(0);
    return d;
}

std::vector<uint8_t> makeXyzTag(double x, double y, double z) {
    // ICC XYZType ('XYZ ')
    std::vector<uint8_t> d;
    pushTag4(d, "XYZ ");
    pushU32BE(d, 0);
    pushS15Fixed16BE(d, x);
    pushS15Fixed16BE(d, y);
    pushS15Fixed16BE(d, z);
    return d;
}

std::vector<uint8_t> makeChadTag() {
    // D65 -> D50 Bradford chromatic adaptation matrix (sf32)
    static constexpr double kBradfordD65ToD50[9] = {
         1.0478112,  0.0228866, -0.0501270,
         0.0295424,  0.9904844, -0.0170491,
        -0.0092345,  0.0150436,  0.7521316
    };
    std::vector<uint8_t> d;
    pushTag4(d, "sf32");
    pushU32BE(d, 0);
    for (double v : kBradfordD65ToD50) {
        pushS15Fixed16BE(d, v);
    }
    return d;
}

std::vector<uint8_t> makeSrgbCurveTag() {
    // ICC curveType ('curv') with 1024 entries encoding exact sRGB EOTF
    // (encoded signal [0..1] -> linear [0..1]). Universally supported by
    // ICC v2/v4 CMMs including Android Skia/skcms, Samsung Gallery, and lcms2.
    constexpr uint32_t kEntries = 1024;
    std::vector<uint8_t> d;
    d.reserve(12 + kEntries * 2);
    pushTag4(d, "curv");
    pushU32BE(d, 0);
    pushU32BE(d, kEntries);
    for (uint32_t i = 0; i < kEntries; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(kEntries - 1);
        double y = 0.0;
        if (x <= 0.04045) {
            y = x / 12.92;
        } else {
            y = std::pow((x + 0.055) / 1.055, 2.4);
        }
        const auto u16 = static_cast<uint16_t>(
            std::clamp(std::llround(y * 65535.0), 0LL, 65535LL));
        pushU16BE(d, u16);
    }
    return d;
}

struct IccTagEntry {
    char sig[4];
    std::vector<uint8_t> payload;
    int sharedWithIndex = -1; // >=0 shares offset/size with earlier tag (e.g. gTRC/bTRC -> rTRC)
};

std::vector<uint8_t> assembleRgbIccProfile(
    const std::string& description,
    const std::array<double, 3>& rXyz,
    const std::array<double, 3>& gXyz,
    const std::array<double, 3>& bXyz) {

    std::vector<IccTagEntry> tags;
    tags.push_back({{'d','e','s','c'}, makeDescTag(description), -1});
    tags.push_back({{'c','p','r','t'}, makeTextTag("AgX Darkroom (GPL-3.0)"), -1});
    // D50 media white point (PCS-adapted per ICC v2/v4 with chad tag)
    tags.push_back({{'w','t','p','t'}, makeXyzTag(0.96420288, 1.0, 0.82490540), -1});
    tags.push_back({{'c','h','a','d'}, makeChadTag(), -1});
    tags.push_back({{'r','X','Y','Z'}, makeXyzTag(rXyz[0], rXyz[1], rXyz[2]), -1});
    tags.push_back({{'g','X','Y','Z'}, makeXyzTag(gXyz[0], gXyz[1], gXyz[2]), -1});
    tags.push_back({{'b','X','Y','Z'}, makeXyzTag(bXyz[0], bXyz[1], bXyz[2]), -1});
    const int rTrcIdx = static_cast<int>(tags.size());
    tags.push_back({{'r','T','R','C'}, makeSrgbCurveTag(), -1});
    tags.push_back({{'g','T','R','C'}, {}, rTrcIdx});
    tags.push_back({{'b','T','R','C'}, {}, rTrcIdx});

    const uint32_t tagCount = static_cast<uint32_t>(tags.size());
    const uint32_t headerSize = 128;
    const uint32_t tagTableSize = 4 + tagCount * 12;

    std::vector<uint32_t> offsets(tagCount, 0);
    std::vector<uint32_t> sizes(tagCount, 0);

    uint32_t cursor = headerSize + tagTableSize;
    cursor = (cursor + 3u) & ~3u;

    for (uint32_t i = 0; i < tagCount; ++i) {
        if (tags[i].sharedWithIndex >= 0) {
            offsets[i] = offsets[tags[i].sharedWithIndex];
            sizes[i] = sizes[tags[i].sharedWithIndex];
        } else {
            offsets[i] = cursor;
            sizes[i] = static_cast<uint32_t>(tags[i].payload.size());
            cursor += sizes[i];
            cursor = (cursor + 3u) & ~3u;
        }
    }

    const uint32_t totalSize = cursor;
    std::vector<uint8_t> icc(totalSize, 0);

    auto writeU32 = [&](size_t pos, uint32_t v) {
        icc[pos + 0] = static_cast<uint8_t>((v >> 24) & 0xFF);
        icc[pos + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
        icc[pos + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
        icc[pos + 3] = static_cast<uint8_t>(v & 0xFF);
    };
    auto writeU16 = [&](size_t pos, uint16_t v) {
        icc[pos + 0] = static_cast<uint8_t>((v >> 8) & 0xFF);
        icc[pos + 1] = static_cast<uint8_t>(v & 0xFF);
    };
    auto writeFourCC = [&](size_t pos, const char s[4]) {
        std::memcpy(&icc[pos], s, 4);
    };

    // ICC 128-byte header (v2.1.0.0)
    writeU32(0, totalSize);            // Profile size
    writeFourCC(4, "AGXD");            // Preferred CMM
    writeU32(8, 0x02100000u);          // Version 2.1.0.0
    writeFourCC(12, "mntr");           // Display Device profile
    writeFourCC(16, "RGB ");           // Data colour space
    writeFourCC(20, "XYZ ");           // PCS
    // Creation date: 2026-01-01 00:00:00
    writeU16(24, 2026);
    writeU16(26, 1);
    writeU16(28, 1);
    writeU16(30, 0);
    writeU16(32, 0);
    writeU16(34, 0);
    writeFourCC(36, "acsp");           // Profile file signature
    writeFourCC(40, "APPL");           // Primary platform
    writeU32(44, 0);                   // Profile flags
    writeFourCC(48, "AGXD");           // Device manufacturer
    writeU32(52, 0);                   // Device model
    writeU32(56, 0);                   // Device attributes hi
    writeU32(60, 0);                   // Device attributes lo
    writeU32(64, 0);                   // Rendering intent: Perceptual
    // PCS illuminant D50 (0.9642, 1.0000, 0.8249) in s15Fixed16
    writeU32(68, 0x0000F6D6u);
    writeU32(72, 0x00010000u);
    writeU32(76, 0x0000D32Du);
    writeFourCC(80, "AGXD");           // Profile creator

    // Tag table
    writeU32(128, tagCount);
    for (uint32_t i = 0; i < tagCount; ++i) {
        const size_t entryOff = 132 + i * 12;
        writeFourCC(entryOff, tags[i].sig);
        writeU32(entryOff + 4, offsets[i]);
        writeU32(entryOff + 8, sizes[i]);
        if (tags[i].sharedWithIndex < 0) {
            std::memcpy(&icc[offsets[i]], tags[i].payload.data(), tags[i].payload.size());
        }
    }

    return icc;
}

} // namespace

std::vector<uint8_t> buildDisplayP3IccProfile() {
    // Bradford D65 -> D50 adapted Display P3 primaries (matches Apple/W3C Display P3)
    return assembleRgbIccProfile(
        "Display P3",
        {0.51512146, 0.24119568, -0.00105286},
        {0.29197693, 0.69224548,  0.04188538},
        {0.15710449, 0.06657410,  0.78407288}
    );
}

std::vector<uint8_t> buildSrgbIccProfile() {
    // Bradford D65 -> D50 adapted sRGB IEC61966-2.1 primaries
    return assembleRgbIccProfile(
        "sRGB IEC61966-2.1",
        {0.43606567, 0.22248840, 0.01391602},
        {0.38514709, 0.71687317, 0.09707642},
        {0.14306641, 0.06060791, 0.71409607}
    );
}

} // namespace agx::android_export
