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
    uint8_t generalLevelIdc = 153; // Level 5.1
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
            // VCL slice NALUs + SEI: write as 4-byte length-prefixed HVCC sample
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

    // Build canonical Display P3 ICC profile & EXIF TIFF payload
    const std::vector<uint8_t> displayP3Icc = buildDisplayP3IccProfile();
    const uint8_t irotAngle = exifOrientationToIrotAngle(input.exifOrientation);

    ExifExportMeta exifMeta = input.exifMeta;
    exifMeta.width = input.width;
    exifMeta.height = input.height;
    exifMeta.isSrgbColorSpace = false; // Display P3 -> Exif ColorSpace = 65535 (Uncalibrated)
    // When irot rotates the HEIF item, write Orientation=1 in EXIF to avoid double-rotation.
    exifMeta.orientation = (irotAngle != 0) ? 1 : input.exifOrientation;

    const std::vector<uint8_t> exifTiff = buildExifTiffPayload(exifMeta);
    // ISO/IEC 23008-12 Exif item payload = 4-byte exif_tiff_header_offset (0) + TIFF header
    std::vector<uint8_t> exifItemPayload;
    exifItemPayload.reserve(4 + exifTiff.size());
    pushU32BE(exifItemPayload, 0);
    exifItemPayload.insert(exifItemPayload.end(), exifTiff.begin(), exifTiff.end());

    // 1. ftyp box
    std::vector<uint8_t> ftypPayload;
    pushFourCC(ftypPayload, "heic");
    pushU32BE(ftypPayload, 0);
    pushFourCC(ftypPayload, "mif1");
    pushFourCC(ftypPayload, "heic");
    pushFourCC(ftypPayload, "heix");
    const std::vector<uint8_t> ftypBox = wrapBox("ftyp", ftypPayload);

    // 2. hdlr box (pict)
    std::vector<uint8_t> hdlrPayload;
    pushU32BE(hdlrPayload, 0); // pre_defined
    pushFourCC(hdlrPayload, "pict");
    pushU32BE(hdlrPayload, 0);
    pushU32BE(hdlrPayload, 0);
    pushU32BE(hdlrPayload, 0);
    pushU8(hdlrPayload, 0);    // empty NUL-terminated name
    const std::vector<uint8_t> hdlrBox = wrapFullBox("hdlr", 0, 0, hdlrPayload);

    // 3. pitm box (primary item ID = 1)
    std::vector<uint8_t> pitmPayload;
    pushU16BE(pitmPayload, 1);
    const std::vector<uint8_t> pitmBox = wrapFullBox("pitm", 0, 0, pitmPayload);

    // 4. iinf box (item 1 = hvc1 image, item 2 = Exif)
    auto makeInfeV2 = [](uint16_t itemId, const char itemType[4], const char* name) {
        std::vector<uint8_t> p;
        pushU16BE(p, itemId);
        pushU16BE(p, 0); // protection index
        pushFourCC(p, itemType);
        while (*name) {
            pushU8(p, static_cast<uint8_t>(*name++));
        }
        pushU8(p, 0);
        return wrapFullBox("infe", 2, 0, p);
    };
    std::vector<uint8_t> iinfPayload;
    pushU16BE(iinfPayload, 2); // entry_count = 2
    const auto infe1 = makeInfeV2(1, "hvc1", "Image");
    const auto infe2 = makeInfeV2(2, "Exif", "Exif");
    iinfPayload.insert(iinfPayload.end(), infe1.begin(), infe1.end());
    iinfPayload.insert(iinfPayload.end(), infe2.begin(), infe2.end());
    const std::vector<uint8_t> iinfBox = wrapFullBox("iinf", 0, 0, iinfPayload);

    // 5. iref box (cdsc: item 2 Exif describes item 1 hvc1)
    std::vector<uint8_t> cdscPayload;
    pushU16BE(cdscPayload, 2); // from_item_ID = 2 (Exif)
    pushU16BE(cdscPayload, 1); // reference_count = 1
    pushU16BE(cdscPayload, 1); // to_item_ID = 1 (hvc1)
    const std::vector<uint8_t> irefBox = wrapFullBox("iref", 0, 0, wrapBox("cdsc", cdscPayload));

    // 6. iprp -> ipco + ipma
    std::vector<uint8_t> ipcoPayload;
    std::vector<std::pair<uint8_t, bool>> propAssocs; // (1-based index, essential)

    auto addProp = [&](const std::vector<uint8_t>& propBox, bool essential) {
        ipcoPayload.insert(ipcoPayload.end(), propBox.begin(), propBox.end());
        propAssocs.emplace_back(static_cast<uint8_t>(propAssocs.size() + 1), essential);
    };

    // Prop 1: hvcC (essential)
    addProp(buildHvcCBox(spsInfo, vpsList, spsList, ppsList), true);

    // Prop 2: ispe (essential)
    {
        std::vector<uint8_t> ispePayload;
        pushU32BE(ispePayload, input.width);
        pushU32BE(ispePayload, input.height);
        addProp(wrapFullBox("ispe", 0, 0, ispePayload), true);
    }

    // Prop 3: pixi (10-10-10 bits)
    {
        const uint8_t bd = static_cast<uint8_t>(spsInfo.bitDepthLumaMinus8 + 8);
        std::vector<uint8_t> pixiPayload = {3, bd, bd, bd};
        addProp(wrapFullBox("pixi", 0, 0, pixiPayload), false);
    }

    // Prop 4: colr ('prof' — canonical Display P3 ICC profile)
    {
        std::vector<uint8_t> colrProfPayload;
        colrProfPayload.reserve(4 + displayP3Icc.size());
        pushFourCC(colrProfPayload, "prof");
        colrProfPayload.insert(colrProfPayload.end(), displayP3Icc.begin(), displayP3Icc.end());
        addProp(wrapBox("colr", colrProfPayload), false);
    }

    // Prop 5: colr ('nclx' — primaries=12 Display P3, transfer=13 sRGB, matrix=6 BT.601, full_range=1)
    {
        std::vector<uint8_t> colrNclxPayload;
        pushFourCC(colrNclxPayload, "nclx");
        pushU16BE(colrNclxPayload, 12);   // Display P3 (SMPTE EG 432-1)
        pushU16BE(colrNclxPayload, 13);   // sRGB / IEC 61966-2-1 transfer
        pushU16BE(colrNclxPayload, 6);    // BT.601 matrix (matches Vulkan Pass 4 P010)
        pushU8(colrNclxPayload, 0x80u);   // full_range_flag = 1
        addProp(wrapBox("colr", colrNclxPayload), false);
    }

    // Prop 6 (optional): irot (essential)
    if (irotAngle != 0) {
        std::vector<uint8_t> irotPayload = {static_cast<uint8_t>(irotAngle & 0x03)};
        addProp(wrapBox("irot", irotPayload), true);
    }

    const std::vector<uint8_t> ipcoBox = wrapBox("ipco", ipcoPayload);

    std::vector<uint8_t> ipmaPayload;
    pushU32BE(ipmaPayload, 1); // entry_count = 1 (item 1)
    pushU16BE(ipmaPayload, 1); // item_ID = 1
    pushU8(ipmaPayload, static_cast<uint8_t>(propAssocs.size()));
    for (const auto& [idx, essential] : propAssocs) {
        pushU8(ipmaPayload, static_cast<uint8_t>((essential ? 0x80u : 0x00u) | (idx & 0x7Fu)));
    }
    const std::vector<uint8_t> ipmaBox = wrapFullBox("ipma", 0, 0, ipmaPayload);

    std::vector<uint8_t> iprpPayload;
    iprpPayload.insert(iprpPayload.end(), ipcoBox.begin(), ipcoBox.end());
    iprpPayload.insert(iprpPayload.end(), ipmaBox.begin(), ipmaBox.end());
    const std::vector<uint8_t> iprpBox = wrapBox("iprp", iprpPayload);

    // 7. iloc box (version 0: offset_size=4, length_size=4, base_offset_size=0)
    // Build with placeholder offsets first, then patch exact file offsets into mdat!
    std::vector<uint8_t> ilocPayload;
    pushU8(ilocPayload, 0x44); // offset_size=4, length_size=4
    pushU8(ilocPayload, 0x00); // base_offset_size=0, reserved=0
    pushU16BE(ilocPayload, 2); // item_count = 2

    // Item 1 (hvc1)
    pushU16BE(ilocPayload, 1); // item_ID
    pushU16BE(ilocPayload, 0); // data_reference_index = 0 (this file)
    pushU16BE(ilocPayload, 1); // extent_count = 1
    const size_t item1OffsetPosInIlocPayload = ilocPayload.size();
    pushU32BE(ilocPayload, 0); // extent_offset (patched)
    pushU32BE(ilocPayload, static_cast<uint32_t>(hvccFrameData.size()));

    // Item 2 (Exif)
    pushU16BE(ilocPayload, 2);
    pushU16BE(ilocPayload, 0);
    pushU16BE(ilocPayload, 1);
    const size_t item2OffsetPosInIlocPayload = ilocPayload.size();
    pushU32BE(ilocPayload, 0); // extent_offset (patched)
    pushU32BE(ilocPayload, static_cast<uint32_t>(exifItemPayload.size()));

    const std::vector<uint8_t> ilocBox = wrapFullBox("iloc", 0, 0, ilocPayload);

    // Assemble meta box
    std::vector<uint8_t> metaPayload;
    metaPayload.insert(metaPayload.end(), hdlrBox.begin(), hdlrBox.end());
    metaPayload.insert(metaPayload.end(), pitmBox.begin(), pitmBox.end());
    metaPayload.insert(metaPayload.end(), iinfBox.begin(), iinfBox.end());
    metaPayload.insert(metaPayload.end(), irefBox.begin(), irefBox.end());
    metaPayload.insert(metaPayload.end(), iprpBox.begin(), iprpBox.end());
    const size_t ilocStartInMetaPayload = metaPayload.size();
    metaPayload.insert(metaPayload.end(), ilocBox.begin(), ilocBox.end());
    const std::vector<uint8_t> metaBox = wrapFullBox("meta", 0, 0, metaPayload);

    // Assemble mdat box
    std::vector<uint8_t> mdatPayload;
    mdatPayload.reserve(hvccFrameData.size() + exifItemPayload.size());
    mdatPayload.insert(mdatPayload.end(), hvccFrameData.begin(), hvccFrameData.end());
    mdatPayload.insert(mdatPayload.end(), exifItemPayload.begin(), exifItemPayload.end());
    const std::vector<uint8_t> mdatBox = wrapBox("mdat", mdatPayload);

    // Final file assembly: ftyp + meta + mdat
    res.heicBytes.reserve(ftypBox.size() + metaBox.size() + mdatBox.size());
    res.heicBytes.insert(res.heicBytes.end(), ftypBox.begin(), ftypBox.end());
    const size_t metaStartInFile = res.heicBytes.size();
    res.heicBytes.insert(res.heicBytes.end(), metaBox.begin(), metaBox.end());
    const size_t mdatPayloadStartInFile = res.heicBytes.size() + 8; // skip mdat 8-byte box header
    res.heicBytes.insert(res.heicBytes.end(), mdatBox.begin(), mdatBox.end());

    // Patch iloc offsets (meta FullBox header = 12 bytes, iloc FullBox header = 12 bytes)
    const size_t ilocPayloadStartInFile = metaStartInFile + 12 + ilocStartInMetaPayload + 12;
    const uint32_t item1FileOffset = static_cast<uint32_t>(mdatPayloadStartInFile);
    const uint32_t item2FileOffset = static_cast<uint32_t>(mdatPayloadStartInFile + hvccFrameData.size());

    writeU32BEAt(res.heicBytes, ilocPayloadStartInFile + item1OffsetPosInIlocPayload, item1FileOffset);
    writeU32BEAt(res.heicBytes, ilocPayloadStartInFile + item2OffsetPosInIlocPayload, item2FileOffset);

    res.ok = true;
    return res;
}

} // namespace agx::android_export
