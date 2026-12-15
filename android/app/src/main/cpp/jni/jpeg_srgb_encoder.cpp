#include "jpeg_srgb_encoder.h"
#include "icc_profiles.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csetjmp>

extern "C" {
#include <jpeglib.h>
}

namespace agx::android_export {

namespace {

struct JpegErrorMgr {
    jpeg_error_mgr pub;
    jmp_buf setjmpBuf;
    char message[JMSG_LENGTH_MAX];
};

void jpegErrorExit(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegErrorMgr*>(cinfo->err);
    (*cinfo->err->format_message)(cinfo, err->message);
    longjmp(err->setjmpBuf, 1);
}

void writeIccProfileApp2(jpeg_compress_struct* cinfo, const std::vector<uint8_t>& icc) {
    if (icc.empty()) return;
    constexpr size_t kHeaderLen = 14; // "ICC_PROFILE\0" (12) + seqNo (1) + count (1)
    constexpr size_t kMaxChunkData = 65533 - kHeaderLen;
    const size_t numChunks = (icc.size() + kMaxChunkData - 1) / kMaxChunkData;
    if (numChunks > 255) return;

    std::vector<uint8_t> marker;
    for (size_t i = 0; i < numChunks; ++i) {
        const size_t offset = i * kMaxChunkData;
        const size_t chunkLen = std::min(kMaxChunkData, icc.size() - offset);
        marker.resize(kHeaderLen + chunkLen);
        std::memcpy(marker.data(), "ICC_PROFILE\0", 12);
        marker[12] = static_cast<uint8_t>(i + 1);
        marker[13] = static_cast<uint8_t>(numChunks);
        std::memcpy(marker.data() + kHeaderLen, icc.data() + offset, chunkLen);
        jpeg_write_marker(
            cinfo, JPEG_APP0 + 2, marker.data(), static_cast<unsigned int>(marker.size()));
    }
}

} // namespace

JpegEncodeResult encodeSrgbJpeg(
    const uint8_t* rgb8Data,
    uint32_t width,
    uint32_t height,
    int quality,
    const ExifExportMeta& exifMeta) {

    JpegEncodeResult res;
    if (!rgb8Data || width == 0 || height == 0) {
        res.error = "Invalid RGB8 input buffer for JPEG encoding";
        return res;
    }

    const int clampedQuality = std::clamp(quality, 50, 100);
    const std::vector<uint8_t> srgbIcc = buildSrgbIccProfile();

    ExifExportMeta meta = exifMeta;
    meta.width = width;
    meta.height = height;
    meta.isSrgbColorSpace = true;
    const std::vector<uint8_t> exifApp1 = buildJpegExifApp1Payload(meta);

    jpeg_compress_struct cinfo{};
    JpegErrorMgr jerr{};
    jerr.message[0] = '\0';

    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    unsigned char* outBuffer = nullptr;
    unsigned long outSize = 0;

    if (setjmp(jerr.setjmpBuf)) {
        res.error = std::string("libjpeg-turbo error: ") + jerr.message;
        jpeg_destroy_compress(&cinfo);
        if (outBuffer) std::free(outBuffer);
        return res;
    }

    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, &outBuffer, &outSize);

    cinfo.image_width = width;
    cinfo.image_height = height;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;

    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, clampedQuality, TRUE);

    // 4:4:4 chroma subsampling at high quality preserves fine film grain & color detail
    cinfo.comp_info[0].h_samp_factor = 1;
    cinfo.comp_info[0].v_samp_factor = 1;
    cinfo.comp_info[1].h_samp_factor = 1;
    cinfo.comp_info[1].v_samp_factor = 1;
    cinfo.comp_info[2].h_samp_factor = 1;
    cinfo.comp_info[2].v_samp_factor = 1;
    cinfo.optimize_coding = TRUE;

    jpeg_start_compress(&cinfo, TRUE);

    // Write APP1 EXIF
    if (!exifApp1.empty() && exifApp1.size() <= 65533) {
        jpeg_write_marker(
            &cinfo, JPEG_APP0 + 1, exifApp1.data(), static_cast<unsigned int>(exifApp1.size()));
    }

    // Write APP2 canonical sRGB ICC profile
    writeIccProfileApp2(&cinfo, srgbIcc);

    const size_t rowStride = static_cast<size_t>(width) * 3;
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW rowPtr = const_cast<JSAMPROW>(rgb8Data + static_cast<size_t>(cinfo.next_scanline) * rowStride);
        jpeg_write_scanlines(&cinfo, &rowPtr, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    if (outBuffer && outSize > 0) {
        res.jpegBytes.assign(outBuffer, outBuffer + outSize);
        std::free(outBuffer);
        res.ok = true;
    } else {
        if (outBuffer) std::free(outBuffer);
        res.error = "libjpeg-turbo produced empty output";
    }

    return res;
}

} // namespace agx::android_export
