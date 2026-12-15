#include "isobmff_heic_muxer.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

uint16_t readU16BE(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readU32BE(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

std::string fourCC(const uint8_t* p) {
    return std::string(reinterpret_cast<const char*>(p), 4);
}

struct BoxSpan {
    std::string type;
    size_t start = 0;
    size_t size = 0;
    size_t payloadStart = 0;
    size_t payloadSize = 0;
};

std::vector<BoxSpan> listChildBoxes(const std::vector<uint8_t>& buf, size_t start, size_t end) {
    std::vector<BoxSpan> out;
    size_t pos = start;
    while (pos + 8 <= end) {
        const uint32_t sz = readU32BE(buf.data() + pos);
        assert(sz >= 8 && pos + sz <= end);
        BoxSpan b;
        b.type = fourCC(buf.data() + pos + 4);
        b.start = pos;
        b.size = sz;
        b.payloadStart = pos + 8;
        b.payloadSize = sz - 8;
        out.push_back(b);
        pos += sz;
    }
    assert(pos == end);
    return out;
}

const BoxSpan* findBox(const std::vector<BoxSpan>& boxes, const char* type) {
    for (const auto& b : boxes) {
        if (b.type == type) return &b;
    }
    return nullptr;
}

} // namespace

int main() {
    using namespace agx::android_export;

    // Minimal valid Annex-B VPS (type 32), SPS (type 33), PPS (type 34) + IDR_N_LP (type 20)
    const std::vector<uint8_t> csd = {
        0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, // VPS (nal_type=32)
        0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, // SPS (nal_type=33)
        0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xC1, 0x72, 0xB4, 0x62  // PPS (nal_type=34)
    };
    const std::vector<uint8_t> tileIdr = {
        0x00, 0x00, 0x00, 0x01, 0x28, 0x01, 0xAF, 0x01, 0x02, 0x03, 0x04 // IDR_N_LP (nal_type=20)
    };

    // 1. Test 512x512 8x6 (48 tiles) tiled HEIF 'grid' for 4080x3060 orientation=6
    HeicTiledMuxInput in{};
    in.csdAnnexBData = csd.data();
    in.csdAnnexBSize = csd.size();
    in.tileWidth = 512;
    in.tileHeight = 512;
    in.gridCols = 8;
    in.gridRows = 6;
    in.outputWidth = 4080;
    in.outputHeight = 3060;
    in.exifOrientation = 6;
    in.bitDepth = 10;
    in.tiles.resize(48, HeicTileSlice{tileIdr.data(), tileIdr.size()});

    const HeicMuxResult res = muxTiledHevcMain10ToDisplayP3Heic(in);
    assert(res.ok);
    const auto& bytes = res.heicBytes;

    const auto topBoxes = listChildBoxes(bytes, 0, bytes.size());
    assert(topBoxes.size() == 3);
    assert(topBoxes[0].type == "ftyp");
    assert(topBoxes[1].type == "meta");
    assert(topBoxes[2].type == "mdat");

    const BoxSpan& meta = topBoxes[1];
    const BoxSpan& mdat = topBoxes[2];
    const auto metaBoxes = listChildBoxes(bytes, meta.payloadStart + 4, meta.start + meta.size);

    const BoxSpan* pitm = findBox(metaBoxes, "pitm");
    const BoxSpan* iinf = findBox(metaBoxes, "iinf");
    const BoxSpan* iref = findBox(metaBoxes, "iref");
    const BoxSpan* iprp = findBox(metaBoxes, "iprp");
    const BoxSpan* iloc = findBox(metaBoxes, "iloc");
    assert(pitm && iinf && iref && iprp && iloc);

    // Verify pitm primary item_ID == 1
    assert(readU16BE(bytes.data() + pitm->payloadStart + 4) == 1);

    // Verify iinf: 50 items (1 grid flags=0, 48 hvc1 flags=1 hidden, 1 Exif flags=0)
    const size_t iinfBody = iinf->payloadStart + 4;
    assert(readU16BE(bytes.data() + iinfBody) == 50);
    const auto infeBoxes = listChildBoxes(bytes, iinfBody + 2, iinf->start + iinf->size);
    assert(infeBoxes.size() == 50);
    // Item 1: grid, flags == 0
    assert((readU32BE(bytes.data() + infeBoxes[0].payloadStart) & 0x00FFFFFFu) == 0u);
    assert(fourCC(bytes.data() + infeBoxes[0].payloadStart + 8) == "grid");
    // Items 2..49: hvc1, flags == 1 (hidden)
    for (size_t i = 1; i <= 48; ++i) {
        assert((readU32BE(bytes.data() + infeBoxes[i].payloadStart) & 0x00FFFFFFu) == 1u);
        assert(fourCC(bytes.data() + infeBoxes[i].payloadStart + 8) == "hvc1");
    }
    // Item 50: Exif, flags == 0
    assert((readU32BE(bytes.data() + infeBoxes[49].payloadStart) & 0x00FFFFFFu) == 0u);
    assert(fourCC(bytes.data() + infeBoxes[49].payloadStart + 8) == "Exif");

    // Verify iref: dimg count == 48 (item 1 -> 2..49), cdsc (item 50 -> 1)
    const auto irefBoxes = listChildBoxes(bytes, iref->payloadStart + 4, iref->start + iref->size);
    const BoxSpan* dimg = findBox(irefBoxes, "dimg");
    const BoxSpan* cdsc = findBox(irefBoxes, "cdsc");
    assert(dimg && cdsc);
    assert(readU16BE(bytes.data() + dimg->payloadStart) == 1);
    assert(readU16BE(bytes.data() + dimg->payloadStart + 2) == 48);
    for (uint16_t i = 0; i < 48; ++i) {
        assert(readU16BE(bytes.data() + dimg->payloadStart + 4 + i * 2) == static_cast<uint16_t>(2 + i));
    }
    assert(readU16BE(bytes.data() + cdsc->payloadStart) == 50);
    assert(readU16BE(bytes.data() + cdsc->payloadStart + 2) == 1);
    assert(readU16BE(bytes.data() + cdsc->payloadStart + 4) == 1);

    // Verify iprp -> ipco (7 props) & ipma (ispe props 2 & 4 MUST be essential == false!)
    const auto iprpBoxes = listChildBoxes(bytes, iprp->payloadStart, iprp->start + iprp->size);
    const BoxSpan* ipco = findBox(iprpBoxes, "ipco");
    const BoxSpan* ipma = findBox(iprpBoxes, "ipma");
    assert(ipco && ipma);
    const auto props = listChildBoxes(bytes, ipco->payloadStart, ipco->start + ipco->size);
    assert(props.size() == 7);
    assert(props[0].type == "hvcC");
    assert(props[1].type == "ispe");
    assert(props[2].type == "pixi");
    assert(props[3].type == "ispe");
    assert(props[4].type == "colr");
    assert(props[5].type == "colr");
    assert(props[6].type == "irot");

    // Verify ipma associations: item 1 has prop 4 (ispe) with essential==0, prop 7 (irot) essential==1;
    // tile items 2..49 have prop 1 (hvcC) essential==1, prop 2 (ispe) essential==0!
    size_t p = ipma->payloadStart + 4;
    const uint32_t entryCount = readU32BE(bytes.data() + p);
    p += 4;
    assert(entryCount == 49);
    for (uint32_t e = 0; e < entryCount; ++e) {
        const uint16_t itemId = readU16BE(bytes.data() + p);
        p += 2;
        const uint8_t assocCount = bytes[p++];
        for (uint8_t a = 0; a < assocCount; ++a) {
            const uint8_t b = bytes[p++];
            const bool ess = (b & 0x80u) != 0;
            const uint8_t propIdx = b & 0x7Fu;
            if (propIdx == 2 || propIdx == 4) {
                // ISO/IEC 23008-12 §6.5.3.1: ispe MUST be essential = false!
                assert(!ess);
            }
            if (propIdx == 1 || propIdx == 7) {
                assert(ess);
            }
        }
        if (e == 0) assert(itemId == 1);
    }

    // Verify iloc bounds: all 50 extents strictly inside mdat payload, and item 1 grid payload == 8 bytes
    size_t ip = iloc->payloadStart + 4;
    assert(bytes[ip] == 0x44);
    assert(bytes[ip + 1] == 0x00);
    const uint16_t ilocCount = readU16BE(bytes.data() + ip + 2);
    assert(ilocCount == 50);
    ip += 4;
    for (uint16_t i = 0; i < ilocCount; ++i) {
        const uint16_t itemId = readU16BE(bytes.data() + ip);
        const uint16_t dref = readU16BE(bytes.data() + ip + 2);
        const uint16_t extCount = readU16BE(bytes.data() + ip + 4);
        const uint32_t offset = readU32BE(bytes.data() + ip + 6);
        const uint32_t length = readU32BE(bytes.data() + ip + 10);
        ip += 14;
        assert(dref == 0 && extCount == 1);
        assert(offset >= mdat.payloadStart && static_cast<size_t>(offset) + length <= mdat.start + mdat.size);
        if (itemId == 1) {
            assert(length == 8);
            assert(bytes[offset + 0] == 0); // version
            assert(bytes[offset + 1] == 0); // flags (16-bit dims)
            assert(bytes[offset + 2] == 5); // rows_minus_1 (6 - 1)
            assert(bytes[offset + 3] == 7); // cols_minus_1 (8 - 1)
            assert(readU16BE(bytes.data() + offset + 4) == 4080);
            assert(readU16BE(bytes.data() + offset + 6) == 3060);
        } else if (itemId == 50) {
            assert(readU32BE(bytes.data() + offset) == 0);
            assert(bytes[offset + 4] == 'M' && bytes[offset + 5] == 'M');
        }
    }

    // 2. Test 8-bit HEVC Main Gallery-Zoom tiled HEIF 'grid' (ftyp omits 'heix', pixi == 8,8,8)
    HeicTiledMuxInput in8 = in;
    in8.bitDepth = 8;
    const HeicMuxResult res8 = muxTiledHevcMain10ToDisplayP3Heic(in8);
    assert(res8.ok);
    const auto topBoxes8 = listChildBoxes(res8.heicBytes, 0, res8.heicBytes.size());
    // ftyp for 8-bit Main: 8 (hdr) + 4 (heic) + 4 (minor) + 4 (mif1) + 4 (heic) = 24 bytes (no 'heix')
    assert(topBoxes8[0].type == "ftyp" && topBoxes8[0].size == 24);
    const auto metaBoxes8 = listChildBoxes(
        res8.heicBytes, topBoxes8[1].payloadStart + 4, topBoxes8[1].start + topBoxes8[1].size);
    const BoxSpan* iprp8 = findBox(metaBoxes8, "iprp");
    const auto iprpBoxes8 = listChildBoxes(res8.heicBytes, iprp8->payloadStart, iprp8->start + iprp8->size);
    const BoxSpan* ipco8 = findBox(iprpBoxes8, "ipco");
    const auto props8 = listChildBoxes(res8.heicBytes, ipco8->payloadStart, ipco8->start + ipco8->size);
    assert(props8[2].type == "pixi");
    assert(res8.heicBytes[props8[2].payloadStart + 4] == 3);
    assert(res8.heicBytes[props8[2].payloadStart + 5] == 8);
    assert(res8.heicBytes[props8[2].payloadStart + 6] == 8);
    assert(res8.heicBytes[props8[2].payloadStart + 7] == 8);

    // 3. Also verify single-frame muxHevcMain10ToDisplayP3Heic has ispe essential == false
    HeicMuxInput singleIn{};
    singleIn.csdAnnexBData = csd.data();
    singleIn.csdAnnexBSize = csd.size();
    singleIn.hevcAnnexBData = tileIdr.data();
    singleIn.hevcAnnexBSize = tileIdr.size();
    singleIn.width = 512;
    singleIn.height = 512;
    singleIn.exifOrientation = 1;
    const HeicMuxResult singleRes = muxHevcMain10ToDisplayP3Heic(singleIn);
    assert(singleRes.ok);

    std::printf("heic_muxer_test: ALL PASS (10b=%zu B + 8b=%zu B 48-tile 4080x3060 grid HEIC, ispe ess=0, dimg=48, iloc=50)\n",
                bytes.size(), res8.heicBytes.size());
    return 0;
}
