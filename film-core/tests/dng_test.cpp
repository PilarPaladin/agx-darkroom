#include "agx/dng_loader.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    } else {
        std::cout << "[PASS] " << msg << "\n";
    }
}

void pushBE32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

void pushBEF32(std::vector<uint8_t>& buf, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(float));
    pushBE32(buf, bits);
}

void pushBEF64(std::vector<uint8_t>& buf, double d) {
    uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof(double));
    pushBE32(buf, static_cast<uint32_t>(bits >> 32));
    pushBE32(buf, static_cast<uint32_t>(bits & 0xFFFFFFFFu));
}

void testOpcodeList2BigEndianGainMap() {
    // Construct a Big-Endian OpcodeList2 binary payload containing:
    // Op 0: Unknown opcode ID 99 (4 dummy bytes) -> must be skipped cleanly
    // Op 1: GainMap opcode ID 9 with a 2x2 non-identity grid [1.0, 2.0; 3.0, 4.0]
    std::vector<uint8_t> payload;
    pushBE32(payload, 2u); // opCount = 2

    // Op 0: dummy unknown opcode
    pushBE32(payload, 99u); // opcodeId
    pushBE32(payload, 0x01040000u);
    pushBE32(payload, 0u);
    pushBE32(payload, 4u);  // paramSize
    pushBE32(payload, 0xDEADBEEFu);

    // Op 1: GainMap (76-byte header + 4 floats = 92 bytes)
    pushBE32(payload, 9u);
    pushBE32(payload, 0x01040000u);
    pushBE32(payload, 0u);
    pushBE32(payload, 76u + 16u);

    pushBE32(payload, 0u);    // top
    pushBE32(payload, 0u);    // left
    pushBE32(payload, 100u);  // bottom
    pushBE32(payload, 200u);  // right
    pushBE32(payload, 0u);    // plane
    pushBE32(payload, 1u);    // planes
    pushBE32(payload, 1u);    // rowPitch
    pushBE32(payload, 1u);    // colPitch
    pushBE32(payload, 2u);    // mapPointsV
    pushBE32(payload, 2u);    // mapPointsH
    pushBEF64(payload, 1.0);  // mapSpacingV
    pushBEF64(payload, 1.0);  // mapSpacingH
    pushBEF64(payload, 0.0);  // mapOriginV
    pushBEF64(payload, 0.0);  // mapOriginH
    pushBE32(payload, 1u);    // mapPlanes
    pushBEF32(payload, 1.0f); // (0,0)
    pushBEF32(payload, 2.0f); // (0,1)
    pushBEF32(payload, 3.0f); // (1,0)
    pushBEF32(payload, 4.0f); // (1,1)

    std::vector<agx::GainMap> maps;
    std::string err;
    const bool parsed = agx::parseOpcodeList2GainMaps(payload.data(), payload.size(), maps, &err);
    check(parsed && err.empty(), "parseOpcodeList2GainMaps succeeds on Big-Endian stream");
    check(maps.size() == 1, "Exactly 1 GainMap extracted (unknown opcode skipped)");
    if (!maps.empty()) {
        const auto& gm = maps[0];
        check(!gm.isIdentity(), "Non-identity GainMap reports isIdentity() == false");
        const float g00 = agx::evaluateGainMap(gm, 0, 0, 0);
        const float gCenter = agx::evaluateGainMap(gm, 50, 100, 0);
        const float gOutside = agx::evaluateGainMap(gm, 150, 100, 0);
        check(std::fabs(g00 - 1.0f) < 1e-4f, "GainMap corner (0,0) == 1.0");
        check(std::fabs(gCenter - 2.5f) < 1e-4f, "GainMap center bilinear interpolation == 2.5");
        check(std::fabs(gOutside - 1.0f) < 1e-4f, "GainMap outside rect returns 1.0");
    }
}

void testColorMatrixAssistedVsPureAnalog() {
    const agx::RawImage synth = agx::makeSyntheticBayerTestImage(64, 48);
    check(synth.pixels.size() == 64u * 48u, "Synthetic Bayer image has exact w*h samples");
    check(synth.meta.format == agx::RawPixelFormat::BAYER_CFA_U16, "Synthetic format is BAYER_CFA_U16");
    check(!synth.meta.opcodeList2GainMaps.empty() && !synth.meta.opcodeList2GainMaps[0].isIdentity(),
          "Synthetic Bayer image carries non-identity radial GainMap");

    // Assisted mode: AsShotNeutral must map to neutral (R == G == B) in ACEScg
    const auto assisted = agx::computeCameraToAcescg(synth.meta, true, 5500.f, 0.f, 0.f);
    check(assisted.estimatedCctKelvin > 2500.f && assisted.estimatedCctKelvin < 10000.f,
          "Estimated CCT from S23+ AsShotNeutral is physically plausible (" +
              std::to_string(assisted.estimatedCctKelvin) + "K)");

    const auto& M = assisted.cameraToAcescg;
    const auto& n = synth.meta.asShotNeutral;
    const float r = M[0] * n[0] + M[1] * n[1] + M[2] * n[2];
    const float g = M[3] * n[0] + M[4] * n[1] + M[5] * n[2];
    const float b = M[6] * n[0] + M[7] * n[1] + M[8] * n[2];
    check(std::fabs(r - g) < 0.02f && std::fabs(g - b) < 0.02f && std::fabs(g - 1.0f) < 0.05f,
          "Assisted mode maps AsShotNeutral cleanly to neutral ACEScg (1,1,1)");

    // Tint shift [-1.0, +1.0] must produce a clear green (-1) vs magenta (+1) shift in ACEScg
    const auto tintMag = agx::computeCameraToAcescg(synth.meta, true, 5500.f, 0.f, +1.0f);
    const auto tintGrn = agx::computeCameraToAcescg(synth.meta, true, 5500.f, 0.f, -1.0f);
    const float gMag = tintMag.cameraToAcescg[3] * n[0] + tintMag.cameraToAcescg[4] * n[1] + tintMag.cameraToAcescg[5] * n[2];
    const float rMag = tintMag.cameraToAcescg[0] * n[0] + tintMag.cameraToAcescg[1] * n[1] + tintMag.cameraToAcescg[2] * n[2];
    const float gGrn = tintGrn.cameraToAcescg[3] * n[0] + tintGrn.cameraToAcescg[4] * n[1] + tintGrn.cameraToAcescg[5] * n[2];
    const float rGrn = tintGrn.cameraToAcescg[0] * n[0] + tintGrn.cameraToAcescg[1] * n[1] + tintGrn.cameraToAcescg[2] * n[2];
    check((rMag / std::max(gMag, 1e-4f)) > (rGrn / std::max(gGrn, 1e-4f)) + 0.15f,
          "Assisted tintShift +1.0 vs -1.0 produces measurable magenta vs green shift");

    // Pure Analog mode: Tungsten stock (3200K) vs Daylight stock (5500K) on same camera input
    const auto analogDaylight = agx::computeCameraToAcescg(synth.meta, false, 5500.f, 0.f, 0.f);
    const auto analogTungsten = agx::computeCameraToAcescg(synth.meta, false, 3200.f, 0.f, 0.f);
    const float rDay = analogDaylight.cameraToAcescg[0] * n[0] +
                       analogDaylight.cameraToAcescg[1] * n[1] +
                       analogDaylight.cameraToAcescg[2] * n[2];
    const float bDay = analogDaylight.cameraToAcescg[6] * n[0] +
                       analogDaylight.cameraToAcescg[7] * n[1] +
                       analogDaylight.cameraToAcescg[8] * n[2];
    const float rTung = analogTungsten.cameraToAcescg[0] * n[0] +
                        analogTungsten.cameraToAcescg[1] * n[1] +
                        analogTungsten.cameraToAcescg[2] * n[2];
    const float bTung = analogTungsten.cameraToAcescg[6] * n[0] +
                        analogTungsten.cameraToAcescg[7] * n[1] +
                        analogTungsten.cameraToAcescg[8] * n[2];
    check((bTung / std::max(rTung, 1e-4f)) > (bDay / std::max(rDay, 1e-4f)),
          "Pure Analog 3200K tungsten stock renders daylight scene cooler/bluer than 5500K stock");

    // Fallback path without ForwardMatrix must still map AsShotNeutral to neutral ACEScg
    agx::DngMetadata noFm = synth.meta;
    noFm.hasForwardMatrix1 = false;
    noFm.hasForwardMatrix2 = false;
    const auto fallback = agx::computeCameraToAcescg(noFm, true, 5500.f, 0.f, 0.f);
    const auto& MF = fallback.cameraToAcescg;
    const float rf = MF[0] * n[0] + MF[1] * n[1] + MF[2] * n[2];
    const float gf = MF[3] * n[0] + MF[4] * n[1] + MF[5] * n[2];
    const float bf = MF[6] * n[0] + MF[7] * n[1] + MF[8] * n[2];
    check(std::fabs(rf - gf) < 0.02f && std::fabs(gf - bf) < 0.02f && std::fabs(gf - 1.0f) < 0.05f,
          "Fallback inv(CC*CM)+Bradford maps AsShotNeutral to neutral ACEScg (1,1,1)");

    // BaselineExposure (+3.0 EV on Galaxy S23+ Expert RAW) must scale cameraToAcescg by 8x
    agx::DngMetadata s23Ev = synth.meta;
    s23Ev.baselineExposure = 3.0f;
    const auto boosted = agx::computeCameraToAcescg(s23Ev, true, 5500.f, 0.f, 0.f);
    const float gBoost = boosted.cameraToAcescg[3] * n[0] +
                         boosted.cameraToAcescg[4] * n[1] +
                         boosted.cameraToAcescg[5] * n[2];
    check(std::fabs(gBoost - g * 8.0f) < 0.05f,
          "BaselineExposure +3.0 EV scales cameraToAcescg gain by exact 8x");
}

void testRealDngIfProvided(int argc, char** argv) {
    if (argc < 2) {
        return;
    }
    const std::string path = argv[1];
    const agx::DngLoadResult res = agx::loadDngFromFile(path);
    check(res.ok, "Loaded real DNG file: " + path + (res.ok ? "" : (" (" + res.error + ")")));
    if (res.ok) {
        const auto& m = res.image.meta;
        std::cout << "  Dimensions: " << m.width << "x" << m.height
                  << " spp=" << m.samplesPerPixel
                  << " bps=" << m.bitsPerSample
                  << " comp=" << m.compression
                  << " photo=" << m.photometric
                  << " orient=" << m.orientation
                  << " baselineEV=" << m.baselineExposure
                  << " gainMaps=" << m.opcodeList2GainMaps.size()
                  << " model=" << m.model << "\n";
        const size_t expected = static_cast<size_t>(m.width) * m.height * m.samplesPerPixel;
        check(res.image.pixels.size() == expected, "Decoded pixel count matches w*h*spp");
    }
}

} // namespace

int main(int argc, char** argv) {
    testOpcodeList2BigEndianGainMap();
    testColorMatrixAssistedVsPureAnalog();
    testRealDngIfProvided(argc, argv);

    if (gFailures > 0) {
        std::cerr << "dng_test finished with " << gFailures << " failure(s).\n";
        return 1;
    }
    std::cout << "All dng_test checks passed.\n";
    return 0;
}
