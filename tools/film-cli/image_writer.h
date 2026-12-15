#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace agx::cli {

inline bool writePpmRgb8(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgb) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << "P6\n" << width << " " << height << "\n255\n";
    f.write(reinterpret_cast<const char*>(rgb),
            static_cast<std::streamsize>(static_cast<size_t>(width) * height * 3u));
    return f.good();
}

namespace detail {

inline void appendBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

inline uint32_t crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

inline uint32_t adler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    constexpr uint32_t kMod = 65521u;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16u) | s1;
}

inline void appendChunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& payload) {
    appendBe32(out, static_cast<uint32_t>(payload.size()));
    const size_t typePos = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    const uint32_t c = crc32(out.data() + typePos, 4u + payload.size());
    appendBe32(out, c);
}

} // namespace detail

// Writes a standards-compliant lossless PNG (uncompressed zlib-stored DEFLATE blocks, zero external deps).
inline bool writePngRgba8(const std::string& path, uint32_t width, uint32_t height,
                          const uint8_t* pixels, uint32_t channels) {
    if (!pixels || width == 0 || height == 0 || (channels != 3u && channels != 4u)) {
        return false;
    }

    const size_t rowBytes = static_cast<size_t>(width) * channels;
    std::vector<uint8_t> raw;
    raw.reserve((rowBytes + 1u) * height);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0u); // Filter type 0 (None)
        const uint8_t* rowPtr = pixels + static_cast<size_t>(y) * rowBytes;
        raw.insert(raw.end(), rowPtr, rowPtr + rowBytes);
    }

    // Wrap raw scanlines in valid zlib stream using stored (non-compressed) DEFLATE blocks
    std::vector<uint8_t> zlibStream;
    zlibStream.reserve(raw.size() + (raw.size() / 65535u + 1u) * 5u + 6u);
    zlibStream.push_back(0x78u); // CMF: DEFLATE, 32K window
    zlibStream.push_back(0x01u); // FLG: no dict, check bits

    size_t offset = 0;
    while (offset < raw.size()) {
        const size_t chunkLen = std::min<size_t>(65535u, raw.size() - offset);
        const bool isFinal = (offset + chunkLen >= raw.size());
        zlibStream.push_back(isFinal ? 0x01u : 0x00u);
        const uint16_t len16 = static_cast<uint16_t>(chunkLen);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlibStream.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zlibStream.push_back(static_cast<uint8_t>((len16 >> 8u) & 0xFFu));
        zlibStream.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zlibStream.push_back(static_cast<uint8_t>((nlen16 >> 8u) & 0xFFu));
        zlibStream.insert(zlibStream.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
                          raw.begin() + static_cast<std::ptrdiff_t>(offset + chunkLen));
        offset += chunkLen;
    }
    detail::appendBe32(zlibStream, detail::adler32(raw.data(), raw.size()));

    std::vector<uint8_t> png;
    const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), sig, sig + 8);

    std::vector<uint8_t> ihdr;
    detail::appendBe32(ihdr, width);
    detail::appendBe32(ihdr, height);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(channels == 4u ? 6u : 2u); // RGBA or RGB
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    detail::appendChunk(png, "IHDR", ihdr);
    detail::appendChunk(png, "IDAT", zlibStream);
    detail::appendChunk(png, "IEND", {});

    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

} // namespace agx::cli
