#include "exif_builder.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace agx::android_export {

namespace {

enum class TiffType : uint16_t {
    ASCII = 2,
    SHORT = 3,
    LONG = 4,
    RATIONAL = 5,
    UNDEFINED = 7
};

struct IfdEntry {
    uint16_t tag;
    TiffType type;
    uint32_t count;
    std::vector<uint8_t> rawValue; // Big-endian encoded bytes
};

void appendU16BE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void appendU32BE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void writeU32BEAt(std::vector<uint8_t>& out, size_t pos, uint32_t v) {
    out[pos + 0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    out[pos + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    out[pos + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    out[pos + 3] = static_cast<uint8_t>(v & 0xFF);
}

IfdEntry makeAsciiEntry(uint16_t tag, const std::string& s) {
    std::vector<uint8_t> bytes(s.begin(), s.end());
    bytes.push_back(0);
    return {tag, TiffType::ASCII, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
}

IfdEntry makeShortEntry(uint16_t tag, uint16_t v) {
    std::vector<uint8_t> bytes;
    appendU16BE(bytes, v);
    return {tag, TiffType::SHORT, 1, std::move(bytes)};
}

IfdEntry makeLongEntry(uint16_t tag, uint32_t v) {
    std::vector<uint8_t> bytes;
    appendU32BE(bytes, v);
    return {tag, TiffType::LONG, 1, std::move(bytes)};
}

IfdEntry makeRationalEntry(uint16_t tag, uint32_t num, uint32_t den) {
    std::vector<uint8_t> bytes;
    appendU32BE(bytes, num);
    appendU32BE(bytes, den == 0 ? 1u : den);
    return {tag, TiffType::RATIONAL, 1, std::move(bytes)};
}

IfdEntry makeUndefinedEntry(uint16_t tag, const std::vector<uint8_t>& data) {
    return {tag, TiffType::UNDEFINED, static_cast<uint32_t>(data.size()), data};
}

// Writes an IFD sorted by tag ID at the end of `buf`, returning its byte offset.
// If `patchTagOffset` is non-zero, returns the file position of that tag's 4-byte value slot.
uint32_t writeIfd(
    std::vector<uint8_t>& buf,
    std::vector<IfdEntry>& entries,
    uint16_t patchTagId = 0,
    size_t* outPatchPos = nullptr) {

    std::sort(entries.begin(), entries.end(),
              [](const IfdEntry& a, const IfdEntry& b) { return a.tag < b.tag; });

    if (buf.size() & 1u) {
        buf.push_back(0);
    }
    const uint32_t ifdOffset = static_cast<uint32_t>(buf.size());
    appendU16BE(buf, static_cast<uint16_t>(entries.size()));

    // Reserve entries (12 bytes each) + next IFD offset (4 bytes = 0)
    const size_t entriesStart = buf.size();
    buf.resize(entriesStart + entries.size() * 12 + 4, 0);

    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        const size_t pos = entriesStart + i * 12;
        buf[pos + 0] = static_cast<uint8_t>((e.tag >> 8) & 0xFF);
        buf[pos + 1] = static_cast<uint8_t>(e.tag & 0xFF);
        const auto typeVal = static_cast<uint16_t>(e.type);
        buf[pos + 2] = static_cast<uint8_t>((typeVal >> 8) & 0xFF);
        buf[pos + 3] = static_cast<uint8_t>(typeVal & 0xFF);
        writeU32BEAt(buf, pos + 4, e.count);

        if (patchTagId != 0 && e.tag == patchTagId && outPatchPos != nullptr) {
            *outPatchPos = pos + 8;
        }

        if (e.rawValue.size() <= 4) {
            for (size_t b = 0; b < e.rawValue.size(); ++b) {
                buf[pos + 8 + b] = e.rawValue[b];
            }
        } else {
            if (buf.size() & 1u) {
                buf.push_back(0);
            }
            const uint32_t valOff = static_cast<uint32_t>(buf.size());
            writeU32BEAt(buf, pos + 8, valOff);
            buf.insert(buf.end(), e.rawValue.begin(), e.rawValue.end());
        }
    }
    return ifdOffset;
}

} // namespace

std::vector<uint8_t> buildExifTiffPayload(const ExifExportMeta& meta) {
    std::vector<uint8_t> tiff;
    tiff.reserve(512);

    // Big-endian TIFF header: "MM", 0x002A, offset to IFD0 = 8
    tiff.push_back('M');
    tiff.push_back('M');
    appendU16BE(tiff, 0x002A);
    appendU32BE(tiff, 8);

    const std::string description = "AgX Darkroom | " + meta.stockName + " (" + meta.emulsionMode + ")";

    std::vector<IfdEntry> ifd0;
    ifd0.push_back(makeAsciiEntry(0x010E, description));                              // ImageDescription
    ifd0.push_back(makeAsciiEntry(0x010F, meta.make.empty() ? "samsung" : meta.make));// Make
    ifd0.push_back(makeAsciiEntry(0x0110, meta.model.empty() ? "SM-S916B" : meta.model));// Model
    ifd0.push_back(makeShortEntry(0x0112, meta.orientation == 0 ? 1 : meta.orientation));// Orientation
    ifd0.push_back(makeAsciiEntry(0x0131, meta.software.empty() ? "AgX Darkroom" : meta.software));// Software
    ifd0.push_back(makeLongEntry(0x8769, 0));                                         // ExifIFDPointer (patched)

    size_t exifIfdPatchPos = 0;
    writeIfd(tiff, ifd0, 0x8769, &exifIfdPatchPos);

    std::vector<IfdEntry> exifIfd;
    if (meta.exposureTimeSec > 0.0f) {
        if (meta.exposureTimeSec < 1.0f) {
            const auto denom = static_cast<uint32_t>(
                std::max(1.0, std::round(1.0 / static_cast<double>(meta.exposureTimeSec))));
            exifIfd.push_back(makeRationalEntry(0x829A, 1, denom));
        } else {
            const auto num = static_cast<uint32_t>(std::round(meta.exposureTimeSec * 1000.0f));
            exifIfd.push_back(makeRationalEntry(0x829A, num, 1000));
        }
    }
    if (meta.fNumber > 0.0f) {
        exifIfd.push_back(makeRationalEntry(
            0x829D, static_cast<uint32_t>(std::round(meta.fNumber * 100.0f)), 100));
    }
    if (meta.iso > 0) {
        exifIfd.push_back(makeShortEntry(
            0x8827, static_cast<uint16_t>(std::min<uint32_t>(meta.iso, 65535u))));
    }
    exifIfd.push_back(makeUndefinedEntry(0x9000, {'0', '2', '3', '2'})); // ExifVersion 0232
    if (meta.focalLengthMm > 0.0f) {
        exifIfd.push_back(makeRationalEntry(
            0x920A, static_cast<uint32_t>(std::round(meta.focalLengthMm * 100.0f)), 100));
    }
    {
        std::vector<uint8_t> userComment = {'A', 'S', 'C', 'I', 'I', 0, 0, 0};
        userComment.insert(userComment.end(), description.begin(), description.end());
        exifIfd.push_back(makeUndefinedEntry(0x9286, userComment));
    }
    exifIfd.push_back(makeShortEntry(0xA001, meta.isSrgbColorSpace ? 1 : 65535)); // ColorSpace
    if (meta.width > 0) {
        exifIfd.push_back(makeLongEntry(0xA002, meta.width));
    }
    if (meta.height > 0) {
        exifIfd.push_back(makeLongEntry(0xA003, meta.height));
    }

    const uint32_t exifIfdOffset = writeIfd(tiff, exifIfd);
    if (exifIfdPatchPos != 0) {
        writeU32BEAt(tiff, exifIfdPatchPos, exifIfdOffset);
    }

    return tiff;
}

std::vector<uint8_t> buildJpegExifApp1Payload(const ExifExportMeta& meta) {
    auto tiff = buildExifTiffPayload(meta);
    std::vector<uint8_t> app1;
    app1.reserve(6 + tiff.size());
    app1.insert(app1.end(), {'E', 'x', 'i', 'f', 0, 0});
    app1.insert(app1.end(), tiff.begin(), tiff.end());
    return app1;
}

} // namespace agx::android_export
