#include "isobmff_heic_muxer.h"
#include "icc_profiles.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace agx::android_export {

namespace {

void pushU8(std::vector<uint8_t>& out, uint8_t v) {
    out.push_back(v);
}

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

void writeU32BEAt(std::vector<uint8_t>& out, size_t offset, uint32_t v) {
    out[offset + 0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    out[offset + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    out[offset + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    out[offset + 3] = static_cast<uint8_t>(v & 0xFF);
}

void pushFourCC(std::vector<uint8_t>& out, const char fcc[4]) {
    out.push_back(static_cast<uint8_t>(fcc[0]));
    out.push_back(static_cast<uint8_t>(fcc[1]));
    out.push_back(static_cast<uint8_t>(fcc[2]));
    out.push_back(static_cast<uint8_t>(fcc[3]));
}

std::vector<uint8_t> wrapBox(const char type[4], const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> box;
    box.reserve(8 + payload.size());
    pushU32BE(box, static_cast<uint32_t>(8 + payload.size()));
    pushFourCC(box, type);
    box.insert(box.end(), payload.begin(), payload.end());
    return box;
}

std::vector<uint8_t> wrapFullBox(
    const char type[4], uint8_t version, uint32_t flags, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> box;
    box.reserve(12 + payload.size());
    pushU32BE(box, static_cast<uint32_t>(12 + payload.size()));
    pushFourCC(box, type);
    pushU8(box, version);
    pushU8(box, static_cast<uint8_t>((flags >> 16) & 0xFF));
    pushU8(box, static_cast<uint8_t>((flags >> 8) & 0xFF));
    pushU8(box, static_cast<uint8_t>(flags & 0xFF));
    box.insert(box.end(), payload.begin(), payload.end());
    return box;
}

struct Nalu {
    uint8_t type = 0;
    std::vector<uint8_t> data;
};

void parseAnnexBNalus(const uint8_t* data, size_t size, std::vector<Nalu>& outNalus) {
    if (!data || size < 4) return;

    auto findStartCode = [&](size_t from, size_t& outCodeLen) -> size_t {
        for (size_t i = from; i + 2 < size; ++i) {
            if (data[i] == 0x00 && data[i + 1] == 0x00) {
                if (data[i + 2] == 0x01) {
                    outCodeLen = 3;
                    return i;
                }
                if (i + 3 < size && data[i + 2] == 0x00 && data[i + 3] == 0x01) {
                    outCodeLen = 4;
                    return i;
                }
            }
        }
        outCodeLen = 0;
        return size;
    };

    size_t codeLen = 0;
    size_t pos = findStartCode(0, codeLen);
    while (pos < size) {
        const size_t naluStart = pos + codeLen;
        size_t nextCodeLen = 0;
        const size_t nextPos = findStartCode(naluStart, nextCodeLen);
        if (naluStart < nextPos) {
            const uint8_t nalHeader0 = data[naluStart];
            const uint8_t nalType = static_cast<uint8_t>((nalHeader0 >> 1) & 0x3F);
            Nalu nalu;
            nalu.type = nalType;
            nalu.data.assign(data + naluStart, data + nextPos);
            outNalus.push_back(std::move(nalu));
        }
        pos = nextPos;
        codeLen = nextCodeLen;
    }
}

// Removes HEVC RBSP emulation prevention 0x03 bytes from 0x00 0x00 0x03 sequences.
std::vector<uint8_t> extractRbsp(const std::vector<uint8_t>& nalu) {
    std::vector<uint8_t> rbsp;
    if (nalu.size() <= 2) return rbsp;
    rbsp.reserve(nalu.size() - 2);
    size_t zeros = 0;
    for (size_t i = 2; i < nalu.size(); ++i) {
        if (zeros == 2 && nalu[i] == 0x03) {
            zeros = 0;
            continue;
        }
        rbsp.push_back(nalu[i]);
        zeros = (nalu[i] == 0x00) ? (zeros + 1) : 0;
    }
    return rbsp;
}

class BitReader {
public:
    explicit BitReader(const std::vector<uint8_t>& buf) : buf_(buf) {}

    bool readBits(uint32_t count, uint64_t& out) {
        out = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (bitPos_ >= buf_.size() * 8) return false;
            const uint8_t bit = (buf_[bitPos_ >> 3] >> (7 - (bitPos_ & 7))) & 1u;
            out = (out << 1) | bit;
            ++bitPos_;
        }
        return true;
    }

    bool readUE(uint32_t& out) {
        uint32_t leadingZeros = 0;
        uint64_t bit = 0;
        while (true) {
            if (!readBits(1, bit)) return false;
            if (bit == 1) break;
            ++leadingZeros;
            if (leadingZeros > 31) return false;
        }
        if (leadingZeros == 0) {
            out = 0;
            return true;
        }
        uint64_t suffix = 0;
        if (!readBits(leadingZeros, suffix)) return false;
        out = static_cast<uint32_t>(((1ULL << leadingZeros) - 1ULL) + suffix);
        return true;
    }

private:
    const std::vector<uint8_t>& buf_;
    size_t bitPos_ = 0;
};

struct HevcSpsInfo {
    uint8_t generalProfileSpace = 0;
    uint8_t generalTierFlag = 0;
    uint8_t generalProfileIdc = 2; // Main10
    uint32_t generalProfileCompatibilityFlags = 0x20000000u;
    std::array<uint8_t, 6> generalConstraintIndicatorFlags{0xB0, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t generalLevelIdc = 120; // Level 4.0 default for 512x512 tiles
    uint8_t chromaFormatIdc = 1;   // 4:2:0
    uint8_t bitDepthLumaMinus8 = 2;   // 10-bit
    uint8_t bitDepthChromaMinus8 = 2; // 10-bit
};

void parseHevcSps(const std::vector<uint8_t>& spsNalu, uint8_t fallbackBitDepth, HevcSpsInfo& info) {
    info.bitDepthLumaMinus8 = (fallbackBitDepth >= 8) ? static_cast<uint8_t>(fallbackBitDepth - 8) : 2;
    info.bitDepthChromaMinus8 = info.bitDepthLumaMinus8;
    info.generalProfileIdc = (fallbackBitDepth >= 10) ? 2 : 1;

    const auto rbsp = extractRbsp(spsNalu);
    BitReader br(rbsp);
    uint64_t v = 0;
    if (!br.readBits(4, v)) return; // sps_video_parameter_set_id
    uint64_t maxSubLayersMinus1 = 0;
    if (!br.readBits(3, maxSubLayersMinus1)) return;
    if (!br.readBits(1, v)) return; // sps_temporal_id_nesting_flag

    // profile_tier_level(1, sps_max_sub_layers_minus1)
    if (!br.readBits(2, v)) return;
    info.generalProfileSpace = static_cast<uint8_t>(v);
    if (!br.readBits(1, v)) return;
    info.generalTierFlag = static_cast<uint8_t>(v);
    if (!br.readBits(5, v)) return;
    info.generalProfileIdc = static_cast<uint8_t>(v);
    if (!br.readBits(32, v)) return;
    info.generalProfileCompatibilityFlags = static_cast<uint32_t>(v);
    for (int i = 0; i < 6; ++i) {
        if (!br.readBits(8, v)) return;
        info.generalConstraintIndicatorFlags[i] = static_cast<uint8_t>(v);
    }
    if (!br.readBits(8, v)) return;
    info.generalLevelIdc = static_cast<uint8_t>(v);

    std::vector<uint8_t> subLayerProfilePresent(maxSubLayersMinus1, 0);
    std::vector<uint8_t> subLayerLevelPresent(maxSubLayersMinus1, 0);
    for (uint64_t i = 0; i < maxSubLayersMinus1; ++i) {
        if (!br.readBits(1, v)) return;
        subLayerProfilePresent[i] = static_cast<uint8_t>(v);
        if (!br.readBits(1, v)) return;
        subLayerLevelPresent[i] = static_cast<uint8_t>(v);
    }
    if (maxSubLayersMinus1 > 0) {
        for (uint64_t i = maxSubLayersMinus1; i < 8; ++i) {
            if (!br.readBits(2, v)) return;
        }
    }
    for (uint64_t i = 0; i < maxSubLayersMinus1; ++i) {
        if (subLayerProfilePresent[i]) {
            if (!br.readBits(44, v)) return;
            if (!br.readBits(44, v)) return;
        }
        if (subLayerLevelPresent[i]) {
            if (!br.readBits(8, v)) return;
        }
    }

    uint32_t ue = 0;
    if (!br.readUE(ue)) return; // sps_seq_parameter_set_id
    uint32_t chromaFmt = 1;
    if (!br.readUE(chromaFmt)) return;
    info.chromaFormatIdc = static_cast<uint8_t>(chromaFmt & 0x03);
    if (chromaFmt == 3) {
        if (!br.readBits(1, v)) return; // separate_colour_plane_flag
    }
    if (!br.readUE(ue)) return; // pic_width_in_luma_samples
    if (!br.readUE(ue)) return; // pic_height_in_luma_samples
    uint64_t conformanceWindowFlag = 0;
    if (!br.readBits(1, conformanceWindowFlag)) return;
    if (conformanceWindowFlag) {
        if (!br.readUE(ue)) return;
        if (!br.readUE(ue)) return;
        if (!br.readUE(ue)) return;
        if (!br.readUE(ue)) return;
    }
    uint32_t bdLuma = 2, bdChroma = 2;
    if (!br.readUE(bdLuma)) return;
    if (!br.readUE(bdChroma)) return;
    info.bitDepthLumaMinus8 = static_cast<uint8_t>(bdLuma & 0x07);
    info.bitDepthChromaMinus8 = static_cast<uint8_t>(bdChroma & 0x07);
}

std::vector<uint8_t> buildHvcCBox(
    const HevcSpsInfo& spsInfo,
    const std::vector<std::vector<uint8_t>>& vpsList,
    const std::vector<std::vector<uint8_t>>& spsList,
    const std::vector<std::vector<uint8_t>>& ppsList) {

    std::vector<uint8_t> p;
    p.reserve(128);

    pushU8(p, 1); // configurationVersion = 1
    pushU8(p, static_cast<uint8_t>(
        ((spsInfo.generalProfileSpace & 0x03) << 6) |
        ((spsInfo.generalTierFlag & 0x01) << 5) |
        (spsInfo.generalProfileIdc & 0x1F)));
    pushU32BE(p, spsInfo.generalProfileCompatibilityFlags);
    for (uint8_t b : spsInfo.generalConstraintIndicatorFlags) {
        pushU8(p, b);
    }
    pushU8(p, spsInfo.generalLevelIdc);
    pushU16BE(p, 0xF000u); // min_spatial_segmentation_idc = 0
    pushU8(p, 0xFCu);      // parallelismType = 0
    pushU8(p, static_cast<uint8_t>(0xFCu | (spsInfo.chromaFormatIdc & 0x03)));
    pushU8(p, static_cast<uint8_t>(0xF8u | (spsInfo.bitDepthLumaMinus8 & 0x07)));
    pushU8(p, static_cast<uint8_t>(0xF8u | (spsInfo.bitDepthChromaMinus8 & 0x07)));
    pushU16BE(p, 0);       // avgFrameRate = 0 (still image)
    // constantFrameRate(2)=0, numTemporalLayers(3)=1, temporalIdNested(1)=1, lengthSizeMinusOne(2)=3
    pushU8(p, static_cast<uint8_t>((0 << 6) | (1 << 3) | (1 << 2) | 3));

    uint8_t numArrays = 0;
    if (!vpsList.empty()) ++numArrays;
    if (!spsList.empty()) ++numArrays;
    if (!ppsList.empty()) ++numArrays;
    pushU8(p, numArrays);

    auto appendArray = [&](uint8_t nalUnitType, const std::vector<std::vector<uint8_t>>& list) {
        if (list.empty()) return;
        // array_completeness=1 (bit 7), reserved=0 (bit 6), NAL_unit_type (6 bits)
        pushU8(p, static_cast<uint8_t>(0x80u | (nalUnitType & 0x3F)));
        pushU16BE(p, static_cast<uint16_t>(list.size()));
        for (const auto& n : list) {
            pushU16BE(p, static_cast<uint16_t>(n.size()));
            p.insert(p.end(), n.begin(), n.end());
        }
    };

    appendArray(32, vpsList);
    appendArray(33, spsList);
    appendArray(34, ppsList);

    return wrapBox("hvcC", p);
}

uint8_t exifOrientationToIrotAngle(uint16_t exifOrientation) {
    // ISO/IEC 23008-12 irot angle is counter-clockwise in 90-degree increments.
    switch (exifOrientation) {
        case 6: return 3; // 90 deg CW == 270 deg CCW
        case 3: return 2; // 180 deg
        case 8: return 1; // 90 deg CCW
        default: return 0;
    }
}

std::vector<uint8_t> makeFtypBox(uint8_t bitDepth) {
    std::vector<uint8_t> ftypPayload;
    pushFourCC(ftypPayload, "heic");
    pushU32BE(ftypPayload, 0);
    pushFourCC(ftypPayload, "mif1");
    pushFourCC(ftypPayload, "heic");
    if (bitDepth > 8) {
        pushFourCC(ftypPayload, "heix");
    }
    return wrapBox("ftyp", ftypPayload);
}

std::vector<uint8_t> makeHdlrPictBox() {
    std::vector<uint8_t> hdlrPayload;
    pushU32BE(hdlrPayload, 0); // pre_defined
    pushFourCC(hdlrPayload, "pict");
    pushU32BE(hdlrPayload, 0);
    pushU32BE(hdlrPayload, 0);
    pushU32BE(hdlrPayload, 0);
    pushU8(hdlrPayload, 0);    // empty NUL-terminated name
    return wrapFullBox("hdlr", 0, 0, hdlrPayload);
}

std::vector<uint8_t> makeInfeV2(uint16_t itemId, uint32_t flags, const char itemType[4], const char* name) {
    std::vector<uint8_t> p;
    pushU16BE(p, itemId);
    pushU16BE(p, 0); // protection index
    pushFourCC(p, itemType);
    while (*name) {
        pushU8(p, static_cast<uint8_t>(*name++));
    }
    pushU8(p, 0);
    return wrapFullBox("infe", 2, flags, p);
}

std::vector<uint8_t> makeIspeBox(uint32_t width, uint32_t height) {
    std::vector<uint8_t> ispePayload;
    pushU32BE(ispePayload, width);
    pushU32BE(ispePayload, height);
    return wrapFullBox("ispe", 0, 0, ispePayload);
}

std::vector<uint8_t> makePixiBox(uint8_t bitDepth) {
    std::vector<uint8_t> pixiPayload = {3, bitDepth, bitDepth, bitDepth};
    return wrapFullBox("pixi", 0, 0, pixiPayload);
}

std::vector<uint8_t> makeColrProfBox(const std::vector<uint8_t>& icc) {
    std::vector<uint8_t> payload;
    payload.reserve(4 + icc.size());
    pushFourCC(payload, "prof");
    payload.insert(payload.end(), icc.begin(), icc.end());
    return wrapBox("colr", payload);
}

std::vector<uint8_t> makeColrNclxDisplayP3Box() {
    std::vector<uint8_t> payload;
    pushFourCC(payload, "nclx");
    pushU16BE(payload, 12);   // Display P3 (SMPTE EG 432-1)
    pushU16BE(payload, 13);   // sRGB / IEC 61966-2-1 transfer
    pushU16BE(payload, 6);    // BT.601 matrix (matches Vulkan Pass 4 P010)
    pushU8(payload, 0x80u);   // full_range_flag = 1
    return wrapBox("colr", payload);
}

std::vector<uint8_t> buildExifItemPayload(
    const ExifExportMeta& srcMeta,
    uint32_t width,
    uint32_t height,
    uint16_t exifOrientation,
    uint8_t irotAngle) {

    ExifExportMeta exifMeta = srcMeta;
    exifMeta.width = width;
    exifMeta.height = height;
    exifMeta.isSrgbColorSpace = false; // Display P3 -> Exif ColorSpace = 65535 (Uncalibrated)
    // When irot rotates the HEIF item, write Orientation=1 in EXIF to avoid double-rotation.
    exifMeta.orientation = (irotAngle != 0) ? 1 : exifOrientation;

    const std::vector<uint8_t> exifTiff = buildExifTiffPayload(exifMeta);
    // ISO/IEC 23008-12 Exif item payload = 4-byte exif_tiff_header_offset (0) + TIFF header
    std::vector<uint8_t> exifItemPayload;
    exifItemPayload.reserve(4 + exifTiff.size());
    pushU32BE(exifItemPayload, 0);
    exifItemPayload.insert(exifItemPayload.end(), exifTiff.begin(), exifTiff.end());
    return exifItemPayload;
}

} // namespace

HeicMuxResult muxHevcMain10ToDisplayP3Heic(const HeicMuxInput& input) {
    HeicMuxResult res;
    if (!input.hevcAnnexBData || input.hevcAnnexBSize == 0) {
        res.error = "Empty HEVC Annex-B bitstream";
        return res;
    }
    if (input.width == 0 || input.height == 0) {
        res.error = "Invalid HEIC dimensions";
        return res;
    }

    std::vector<Nalu> allNalus;
    if (input.csdAnnexBData && input.csdAnnexBSize > 0) {
        parseAnnexBNalus(input.csdAnnexBData, input.csdAnnexBSize, allNalus);
    }
    parseAnnexBNalus(input.hevcAnnexBData, input.hevcAnnexBSize, allNalus);

    std::vector<std::vector<uint8_t>> vpsList, spsList, ppsList;
    std::vector<uint8_t> hvccFrameData;

    for (const auto& nalu : allNalus) {
        if (nalu.type == 32) {
            if (vpsList.empty()) vpsList.push_back(nalu.data);
        } else if (nalu.type == 33) {
            if (spsList.empty()) spsList.push_back(nalu.data);
        } else if (nalu.type == 34) {
            if (ppsList.empty()) ppsList.push_back(nalu.data);
        } else if (nalu.type <= 31 || nalu.type == 39 || nalu.type == 40) {
            pushU32BE(hvccFrameData, static_cast<uint32_t>(nalu.data.size()));
            hvccFrameData.insert(hvccFrameData.end(), nalu.data.begin(), nalu.data.end());
        }
    }

    if (spsList.empty() || ppsList.empty()) {
        res.error = "HEVC bitstream missing SPS/PPS parameter sets";
        return res;
    }
    if (hvccFrameData.empty()) {
        res.error = "HEVC bitstream missing VCL IDR image frame";
        return res;
    }

    HevcSpsInfo spsInfo;
    parseHevcSps(spsList.front(), input.bitDepth, spsInfo);

    const std::vector<uint8_t> displayP3Icc = buildDisplayP3IccProfile();
    const uint8_t irotAngle = exifOrientationToIrotAngle(input.exifOrientation);
    const std::vector<uint8_t> exifItemPayload = buildExifItemPayload(
        input.exifMeta, input.width, input.height, input.exifOrientation, irotAngle);

    const std::vector<uint8_t> ftypBox = makeFtypBox(static_cast<uint8_t>(spsInfo.bitDepthLumaMinus8 + 8));
    const std::vector<uint8_t> hdlrBox = makeHdlrPictBox();

    std::vector<uint8_t> pitmPayload;
    pushU16BE(pitmPayload, 1);
    const std::vector<uint8_t> pitmBox = wrapFullBox("pitm", 0, 0, pitmPayload);

    std::vector<uint8_t> iinfPayload;
    pushU16BE(iinfPayload, 2);
    const auto infe1 = makeInfeV2(1, 0, "hvc1", "Image");
    const auto infe2 = makeInfeV2(2, 0, "Exif", "Exif");
    iinfPayload.insert(iinfPayload.end(), infe1.begin(), infe1.end());
    iinfPayload.insert(iinfPayload.end(), infe2.begin(), infe2.end());
    const std::vector<uint8_t> iinfBox = wrapFullBox("iinf", 0, 0, iinfPayload);

    std::vector<uint8_t> cdscPayload;
    pushU16BE(cdscPayload, 2);
    pushU16BE(cdscPayload, 1);
    pushU16BE(cdscPayload, 1);
    const std::vector<uint8_t> irefBox = wrapFullBox("iref", 0, 0, wrapBox("cdsc", cdscPayload));

    std::vector<uint8_t> ipcoPayload;
    std::vector<std::pair<uint8_t, bool>> propAssocs;
    auto addProp = [&](const std::vector<uint8_t>& propBox, bool essential) {
        ipcoPayload.insert(ipcoPayload.end(), propBox.begin(), propBox.end());
        propAssocs.emplace_back(static_cast<uint8_t>(propAssocs.size() + 1), essential);
    };

    const uint8_t bd = static_cast<uint8_t>(spsInfo.bitDepthLumaMinus8 + 8);
    addProp(buildHvcCBox(spsInfo, vpsList, spsList, ppsList), true);
    // ISO/IEC 23008-12 §6.5.3.1: ispe MUST have essential = false
    addProp(makeIspeBox(input.width, input.height), false);
    addProp(makePixiBox(bd), false);
    addProp(makeColrProfBox(displayP3Icc), false);
    addProp(makeColrNclxDisplayP3Box(), false);
    if (irotAngle != 0) {
        addProp(wrapBox("irot", {static_cast<uint8_t>(irotAngle & 0x03)}), true);
    }

    const std::vector<uint8_t> ipcoBox = wrapBox("ipco", ipcoPayload);

    std::vector<uint8_t> ipmaPayload;
    pushU32BE(ipmaPayload, 1);
    pushU16BE(ipmaPayload, 1);
    pushU8(ipmaPayload, static_cast<uint8_t>(propAssocs.size()));
    for (const auto& [idx, essential] : propAssocs) {
        pushU8(ipmaPayload, static_cast<uint8_t>((essential ? 0x80u : 0x00u) | (idx & 0x7Fu)));
    }
    const std::vector<uint8_t> ipmaBox = wrapFullBox("ipma", 0, 0, ipmaPayload);

    std::vector<uint8_t> iprpPayload;
    iprpPayload.insert(iprpPayload.end(), ipcoBox.begin(), ipcoBox.end());
    iprpPayload.insert(iprpPayload.end(), ipmaBox.begin(), ipmaBox.end());
    const std::vector<uint8_t> iprpBox = wrapBox("iprp", iprpPayload);

    std::vector<uint8_t> ilocPayload;
    pushU8(ilocPayload, 0x44);
    pushU8(ilocPayload, 0x00);
    pushU16BE(ilocPayload, 2);

    pushU16BE(ilocPayload, 1);
    pushU16BE(ilocPayload, 0);
    pushU16BE(ilocPayload, 1);
    const size_t item1OffsetPos = ilocPayload.size();
    pushU32BE(ilocPayload, 0);
    pushU32BE(ilocPayload, static_cast<uint32_t>(hvccFrameData.size()));

    pushU16BE(ilocPayload, 2);
    pushU16BE(ilocPayload, 0);
    pushU16BE(ilocPayload, 1);
    const size_t item2OffsetPos = ilocPayload.size();
    pushU32BE(ilocPayload, 0);
    pushU32BE(ilocPayload, static_cast<uint32_t>(exifItemPayload.size()));

    const std::vector<uint8_t> ilocBox = wrapFullBox("iloc", 0, 0, ilocPayload);

    std::vector<uint8_t> metaPayload;
    metaPayload.insert(metaPayload.end(), hdlrBox.begin(), hdlrBox.end());
    metaPayload.insert(metaPayload.end(), pitmBox.begin(), pitmBox.end());
    metaPayload.insert(metaPayload.end(), iinfBox.begin(), iinfBox.end());
    metaPayload.insert(metaPayload.end(), irefBox.begin(), irefBox.end());
    metaPayload.insert(metaPayload.end(), iprpBox.begin(), iprpBox.end());
    const size_t ilocStartInMetaPayload = metaPayload.size();
    metaPayload.insert(metaPayload.end(), ilocBox.begin(), ilocBox.end());
    const std::vector<uint8_t> metaBox = wrapFullBox("meta", 0, 0, metaPayload);

    std::vector<uint8_t> mdatPayload;
    mdatPayload.reserve(hvccFrameData.size() + exifItemPayload.size());
    mdatPayload.insert(mdatPayload.end(), hvccFrameData.begin(), hvccFrameData.end());
    mdatPayload.insert(mdatPayload.end(), exifItemPayload.begin(), exifItemPayload.end());
    const std::vector<uint8_t> mdatBox = wrapBox("mdat", mdatPayload);

    res.heicBytes.reserve(ftypBox.size() + metaBox.size() + mdatBox.size());
    res.heicBytes.insert(res.heicBytes.end(), ftypBox.begin(), ftypBox.end());
    const size_t metaStartInFile = res.heicBytes.size();
    res.heicBytes.insert(res.heicBytes.end(), metaBox.begin(), metaBox.end());
    const size_t mdatPayloadStartInFile = res.heicBytes.size() + 8;
    res.heicBytes.insert(res.heicBytes.end(), mdatBox.begin(), mdatBox.end());

    const size_t ilocPayloadStartInFile = metaStartInFile + 12 + ilocStartInMetaPayload + 12;
    writeU32BEAt(res.heicBytes, ilocPayloadStartInFile + item1OffsetPos, static_cast<uint32_t>(mdatPayloadStartInFile));
    writeU32BEAt(res.heicBytes, ilocPayloadStartInFile + item2OffsetPos, static_cast<uint32_t>(mdatPayloadStartInFile + hvccFrameData.size()));

    res.ok = true;
    return res;
}

HeicMuxResult muxTiledHevcMain10ToDisplayP3Heic(const HeicTiledMuxInput& input) {
    HeicMuxResult res;
    if (input.gridCols == 0 || input.gridRows == 0 || input.gridCols > 256 || input.gridRows > 256) {
        res.error = "Invalid HEIF grid dimensions";
        return res;
    }
    if (input.tileWidth == 0 || input.tileHeight == 0 || input.outputWidth == 0 || input.outputHeight == 0) {
        res.error = "Invalid HEIC tile/output dimensions";
        return res;
    }
    const size_t expectedTiles = static_cast<size_t>(input.gridCols) * static_cast<size_t>(input.gridRows);
    if (input.tiles.size() != expectedTiles || expectedTiles == 0 || expectedTiles > 65000) {
        res.error = "HEIF grid tile count mismatch";
        return res;
    }

    // 1. Extract shared VPS/SPS/PPS from CSD (and fall back to scanning tiles if inline)
    std::vector<std::vector<uint8_t>> vpsList, spsList, ppsList;
    if (input.csdAnnexBData && input.csdAnnexBSize > 0) {
        std::vector<Nalu> csdNalus;
        parseAnnexBNalus(input.csdAnnexBData, input.csdAnnexBSize, csdNalus);
        for (const auto& n : csdNalus) {
            if (n.type == 32 && vpsList.empty()) vpsList.push_back(n.data);
            else if (n.type == 33 && spsList.empty()) spsList.push_back(n.data);
            else if (n.type == 34 && ppsList.empty()) ppsList.push_back(n.data);
        }
    }

    // 2. Convert every tile from Annex-B to 4-byte length-prefixed HVCC sample bytes
    std::vector<std::vector<uint8_t>> tilePayloads(expectedTiles);
    size_t totalTileBytes = 0;
    for (size_t i = 0; i < expectedTiles; ++i) {
        const auto& slice = input.tiles[i];
        if (!slice.annexBData || slice.annexBSize == 0) {
            res.error = "Empty tile bitstream at index " + std::to_string(i);
            return res;
        }
        std::vector<Nalu> tileNalus;
        parseAnnexBNalus(slice.annexBData, slice.annexBSize, tileNalus);
        auto& hvcc = tilePayloads[i];
        hvcc.reserve(slice.annexBSize);
        for (const auto& n : tileNalus) {
            if (n.type == 32) {
                if (vpsList.empty()) vpsList.push_back(n.data);
            } else if (n.type == 33) {
                if (spsList.empty()) spsList.push_back(n.data);
            } else if (n.type == 34) {
                if (ppsList.empty()) ppsList.push_back(n.data);
            } else if (n.type <= 31 || n.type == 39 || n.type == 40) {
                pushU32BE(hvcc, static_cast<uint32_t>(n.data.size()));
                hvcc.insert(hvcc.end(), n.data.begin(), n.data.end());
            }
        }
        if (hvcc.empty()) {
            res.error = "Missing VCL IDR frame in tile " + std::to_string(i);
            return res;
        }
        totalTileBytes += hvcc.size();
    }

    if (spsList.empty() || ppsList.empty()) {
        res.error = "Tiled HEVC bitstream missing SPS/PPS parameter sets";
        return res;
    }

    HevcSpsInfo spsInfo;
    parseHevcSps(spsList.front(), input.bitDepth, spsInfo);
    const uint8_t bd = static_cast<uint8_t>(spsInfo.bitDepthLumaMinus8 + 8);

    const std::vector<uint8_t> displayP3Icc = buildDisplayP3IccProfile();
    const uint8_t irotAngle = exifOrientationToIrotAngle(input.exifOrientation);
    const std::vector<uint8_t> exifItemPayload = buildExifItemPayload(
        input.exifMeta, input.outputWidth, input.outputHeight, input.exifOrientation, irotAngle);

    // ISO/IEC 23008-12 §6.6.2.3.2 ImageGrid payload (item 1)
    std::vector<uint8_t> gridItemPayload;
    const bool use32BitDims = (input.outputWidth > 65535u || input.outputHeight > 65535u);
    pushU8(gridItemPayload, 0); // version = 0
    pushU8(gridItemPayload, use32BitDims ? 1u : 0u); // flags: bit 0 = FieldLength
    pushU8(gridItemPayload, static_cast<uint8_t>(input.gridRows - 1));
    pushU8(gridItemPayload, static_cast<uint8_t>(input.gridCols - 1));
    if (use32BitDims) {
        pushU32BE(gridItemPayload, input.outputWidth);
        pushU32BE(gridItemPayload, input.outputHeight);
    } else {
        pushU16BE(gridItemPayload, static_cast<uint16_t>(input.outputWidth));
        pushU16BE(gridItemPayload, static_cast<uint16_t>(input.outputHeight));
    }

    const uint16_t gridItemId = 1;
    const uint16_t firstTileItemId = 2;
    const uint16_t exifItemId = static_cast<uint16_t>(expectedTiles + 2);
    const uint16_t totalItems = static_cast<uint16_t>(expectedTiles + 2);

    // 1. ftyp & hdlr & pitm
    const std::vector<uint8_t> ftypBox = makeFtypBox(static_cast<uint8_t>(spsInfo.bitDepthLumaMinus8 + 8));
    const std::vector<uint8_t> hdlrBox = makeHdlrPictBox();

    std::vector<uint8_t> pitmPayload;
    pushU16BE(pitmPayload, gridItemId);
    const std::vector<uint8_t> pitmBox = wrapFullBox("pitm", 0, 0, pitmPayload);

    // 2. iinf: item 1 (grid, visible), items 2..N+1 (hvc1, HIDDEN flags=1), item N+2 (Exif, visible)
    std::vector<uint8_t> iinfPayload;
    pushU16BE(iinfPayload, totalItems);
    {
        const auto infeGrid = makeInfeV2(gridItemId, 0, "grid", "");
        iinfPayload.insert(iinfPayload.end(), infeGrid.begin(), infeGrid.end());
        for (size_t i = 0; i < expectedTiles; ++i) {
            const auto infeTile = makeInfeV2(static_cast<uint16_t>(firstTileItemId + i), 1u, "hvc1", "");
            iinfPayload.insert(iinfPayload.end(), infeTile.begin(), infeTile.end());
        }
        const auto infeExif = makeInfeV2(exifItemId, 0, "Exif", "Exif");
        iinfPayload.insert(iinfPayload.end(), infeExif.begin(), infeExif.end());
    }
    const std::vector<uint8_t> iinfBox = wrapFullBox("iinf", 0, 0, iinfPayload);

    // 3. iref: dimg (grid 1 -> tiles 2..N+1) + cdsc (Exif N+2 -> grid 1)
    std::vector<uint8_t> dimgPayload;
    pushU16BE(dimgPayload, gridItemId);
    pushU16BE(dimgPayload, static_cast<uint16_t>(expectedTiles));
    for (size_t i = 0; i < expectedTiles; ++i) {
        pushU16BE(dimgPayload, static_cast<uint16_t>(firstTileItemId + i));
    }
    std::vector<uint8_t> cdscPayload;
    pushU16BE(cdscPayload, exifItemId);
    pushU16BE(cdscPayload, 1);
    pushU16BE(cdscPayload, gridItemId);

    std::vector<uint8_t> irefPayload;
    const auto dimgBox = wrapBox("dimg", dimgPayload);
    const auto cdscBox = wrapBox("cdsc", cdscPayload);
    irefPayload.insert(irefPayload.end(), dimgBox.begin(), dimgBox.end());
    irefPayload.insert(irefPayload.end(), cdscBox.begin(), cdscBox.end());
    const std::vector<uint8_t> irefBox = wrapFullBox("iref", 0, 0, irefPayload);

    // 4. iprp -> ipco + ipma
    // Prop 1: hvcC (512x512 tiles, ess=1)
    // Prop 2: ispe(tileW, tileH) (ess=0 per ISO/IEC 23008-12 §6.5.3.1!)
    // Prop 3: pixi(3, 10, 10, 10) (ess=0)
    // Prop 4: ispe(outputW, outputH) (ess=0 per ISO/IEC 23008-12 §6.5.3.1!)
    // Prop 5: colr('prof') Display P3 ICC (ess=0)
    // Prop 6: colr('nclx') Display P3 primaries=12, sRGB=13, BT.601=6, full_range=1 (ess=0)
    // Prop 7 (optional): irot(angle) (ess=1)
    std::vector<uint8_t> ipcoPayload;
    auto appendIpco = [&](const std::vector<uint8_t>& box) {
        ipcoPayload.insert(ipcoPayload.end(), box.begin(), box.end());
    };
    appendIpco(buildHvcCBox(spsInfo, vpsList, spsList, ppsList)); // 1
    appendIpco(makeIspeBox(input.tileWidth, input.tileHeight));   // 2
    appendIpco(makePixiBox(bd));                                  // 3
    appendIpco(makeIspeBox(input.outputWidth, input.outputHeight));// 4
    appendIpco(makeColrProfBox(displayP3Icc));                    // 5
    appendIpco(makeColrNclxDisplayP3Box());                       // 6
    if (irotAngle != 0) {
        appendIpco(wrapBox("irot", {static_cast<uint8_t>(irotAngle & 0x03)})); // 7
    }
    const std::vector<uint8_t> ipcoBox = wrapBox("ipco", ipcoPayload);

    std::vector<uint8_t> ipmaPayload;
    pushU32BE(ipmaPayload, static_cast<uint32_t>(1 + expectedTiles)); // entry_count: grid + all tiles

    // Grid item (item 1) associations: 4(non-ess), 3(non-ess), 5(non-ess), 6(non-ess), [7(ess)]
    pushU16BE(ipmaPayload, gridItemId);
    const uint8_t gridPropCount = (irotAngle != 0) ? 5u : 4u;
    pushU8(ipmaPayload, gridPropCount);
    pushU8(ipmaPayload, 4u);            // ispe(outputW, outputH), essential = 0
    pushU8(ipmaPayload, 3u);            // pixi, essential = 0
    pushU8(ipmaPayload, 5u);            // colr(prof), essential = 0
    pushU8(ipmaPayload, 6u);            // colr(nclx), essential = 0
    if (irotAngle != 0) {
        pushU8(ipmaPayload, 0x80u | 7u);// irot, essential = 1
    }

    // Tile items (2..N+1) associations: 1(ess), 2(non-ess), 3(non-ess)
    for (size_t i = 0; i < expectedTiles; ++i) {
        pushU16BE(ipmaPayload, static_cast<uint16_t>(firstTileItemId + i));
        pushU8(ipmaPayload, 3u);
        pushU8(ipmaPayload, 0x80u | 1u); // hvcC, essential = 1
        pushU8(ipmaPayload, 2u);         // ispe(tileW, tileH), essential = 0
        pushU8(ipmaPayload, 3u);         // pixi, essential = 0
    }
    const std::vector<uint8_t> ipmaBox = wrapFullBox("ipma", 0, 0, ipmaPayload);

    std::vector<uint8_t> iprpPayload;
    iprpPayload.insert(iprpPayload.end(), ipcoBox.begin(), ipcoBox.end());
    iprpPayload.insert(iprpPayload.end(), ipmaBox.begin(), ipmaBox.end());
    const std::vector<uint8_t> iprpBox = wrapBox("iprp", iprpPayload);

    // 5. iloc (v0: offset_size=4, length_size=4, base_offset_size=0)
    std::vector<uint8_t> ilocPayload;
    pushU8(ilocPayload, 0x44);
    pushU8(ilocPayload, 0x00);
    pushU16BE(ilocPayload, totalItems);

    std::vector<size_t> ilocOffsetPositions;
    ilocOffsetPositions.reserve(totalItems);

    auto appendIlocItem = [&](uint16_t itemId, uint32_t length) {
        pushU16BE(ilocPayload, itemId);
        pushU16BE(ilocPayload, 0); // data_reference_index = 0
        pushU16BE(ilocPayload, 1); // extent_count = 1
        ilocOffsetPositions.push_back(ilocPayload.size());
        pushU32BE(ilocPayload, 0); // extent_offset (patched below)
        pushU32BE(ilocPayload, length);
    };

    appendIlocItem(gridItemId, static_cast<uint32_t>(gridItemPayload.size()));
    for (size_t i = 0; i < expectedTiles; ++i) {
        appendIlocItem(
            static_cast<uint16_t>(firstTileItemId + i),
            static_cast<uint32_t>(tilePayloads[i].size()));
    }
    appendIlocItem(exifItemId, static_cast<uint32_t>(exifItemPayload.size()));

    const std::vector<uint8_t> ilocBox = wrapFullBox("iloc", 0, 0, ilocPayload);

    // 6. Assemble meta box
    std::vector<uint8_t> metaPayload;
    metaPayload.insert(metaPayload.end(), hdlrBox.begin(), hdlrBox.end());
    metaPayload.insert(metaPayload.end(), pitmBox.begin(), pitmBox.end());
    metaPayload.insert(metaPayload.end(), iinfBox.begin(), iinfBox.end());
    metaPayload.insert(metaPayload.end(), irefBox.begin(), irefBox.end());
    metaPayload.insert(metaPayload.end(), iprpBox.begin(), iprpBox.end());
    const size_t ilocStartInMetaPayload = metaPayload.size();
    metaPayload.insert(metaPayload.end(), ilocBox.begin(), ilocBox.end());
    const std::vector<uint8_t> metaBox = wrapFullBox("meta", 0, 0, metaPayload);

    // 7. Assemble mdat payload: [gridItemPayload] + [tile 0..N-1 HVCC] + [exifItemPayload]
    std::vector<uint8_t> mdatPayload;
    mdatPayload.reserve(gridItemPayload.size() + totalTileBytes + exifItemPayload.size());

    std::vector<uint32_t> itemRelOffsets;
    itemRelOffsets.reserve(totalItems);

    itemRelOffsets.push_back(static_cast<uint32_t>(mdatPayload.size()));
    mdatPayload.insert(mdatPayload.end(), gridItemPayload.begin(), gridItemPayload.end());

    for (size_t i = 0; i < expectedTiles; ++i) {
        itemRelOffsets.push_back(static_cast<uint32_t>(mdatPayload.size()));
        mdatPayload.insert(mdatPayload.end(), tilePayloads[i].begin(), tilePayloads[i].end());
    }

    itemRelOffsets.push_back(static_cast<uint32_t>(mdatPayload.size()));
    mdatPayload.insert(mdatPayload.end(), exifItemPayload.begin(), exifItemPayload.end());

    const std::vector<uint8_t> mdatBox = wrapBox("mdat", mdatPayload);

    // 8. Final file assembly: ftyp + meta + mdat, then patch all iloc offsets
    res.heicBytes.reserve(ftypBox.size() + metaBox.size() + mdatBox.size());
    res.heicBytes.insert(res.heicBytes.end(), ftypBox.begin(), ftypBox.end());
    const size_t metaStartInFile = res.heicBytes.size();
    res.heicBytes.insert(res.heicBytes.end(), metaBox.begin(), metaBox.end());
    const size_t mdatPayloadStartInFile = res.heicBytes.size() + 8;
    res.heicBytes.insert(res.heicBytes.end(), mdatBox.begin(), mdatBox.end());

    const size_t ilocPayloadStartInFile = metaStartInFile + 12 + ilocStartInMetaPayload + 12;
    for (size_t idx = 0; idx < ilocOffsetPositions.size(); ++idx) {
        const uint32_t absOffset = static_cast<uint32_t>(mdatPayloadStartInFile + itemRelOffsets[idx]);
        writeU32BEAt(res.heicBytes, ilocPayloadStartInFile + ilocOffsetPositions[idx], absOffset);
    }

    res.ok = true;
    return res;
}

} // namespace agx::android_export
