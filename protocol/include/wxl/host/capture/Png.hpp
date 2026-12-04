// Standalone lossless RGBA PNG encoder (stored DEFLATE blocks + CRC32 + Adler32), for x86 and x64.

#pragma once

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace wxl::host::capture {

    namespace png_detail {
        inline uint32_t Crc32(const uint8_t* data, size_t len, uint32_t crc = 0xFFFFFFFFu) {
            for (size_t i = 0; i < len; i++) {
                crc ^= data[i];
                for (int b = 0; b < 8; b++) {
                    crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
                }
            }
            return crc;
        }

        inline void PutBe32(std::vector<uint8_t>& out, uint32_t v) {
            out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(v & 0xFF));
        }

        inline void PutChunk(std::vector<uint8_t>& out, const char (&type)[5], const uint8_t* data, size_t len) {
            PutBe32(out, static_cast<uint32_t>(len));
            out.insert(out.end(), type, type + 4);
            if (len) {
                out.insert(out.end(), data, data + len);
            }
            uint32_t crc = Crc32(reinterpret_cast<const uint8_t*>(type), 4);
            if (len) {
                crc = Crc32(data, len, crc);
            }
            PutBe32(out, crc ^ 0xFFFFFFFFu);
        }
    } // namespace png_detail

    /// Encodes @p bgra (0xAARRGGBB little-endian = B,G,R,A in memory) as a valid RGBA8 PNG.
    inline bool EncodePngBgra(uint32_t width, uint32_t height, const uint32_t* bgra, std::vector<uint8_t>& out) {
        if (!width || !height || !bgra) {
            return false;
        }

        const size_t rowBytes = 1u + static_cast<size_t>(width) * 4u;
        const size_t rawSize = rowBytes * height;
        std::vector<uint8_t> raw(rawSize);

        for (uint32_t y = 0; y < height; y++) {
            uint8_t* dst = raw.data() + static_cast<size_t>(y) * rowBytes;
            dst[0] = 0; // filter None
            for (uint32_t x = 0; x < width; x++) {
                const uint32_t p = bgra[static_cast<size_t>(y) * width + x];
                dst[1 + x * 4 + 0] = static_cast<uint8_t>((p >> 16) & 0xFF); // R
                dst[1 + x * 4 + 1] = static_cast<uint8_t>((p >> 8) & 0xFF);  // G
                dst[1 + x * 4 + 2] = static_cast<uint8_t>(p & 0xFF);         // B
                dst[1 + x * 4 + 3] = static_cast<uint8_t>((p >> 24) & 0xFF); // A
            }
        }

        // Adler-32 of the raw stream.
        uint32_t s1 = 1, s2 = 0;
        for (uint8_t byte : raw) {
            s1 = (s1 + byte) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        const uint32_t adler = (s2 << 16) | s1;

        std::vector<uint8_t> zlib;
        zlib.reserve(rawSize + (rawSize / 65535u + 1u) * 5u + 6u);
        zlib.push_back(0x78); // CMF: deflate 32K
        zlib.push_back(0x01); // FLG: FCHECK (0x7801 % 31 == 0)

        size_t pos = 0;
        while (pos < rawSize) {
            const size_t avail = rawSize - pos;
            const uint16_t len = static_cast<uint16_t>(avail > 65535u ? 65535u : avail);
            const uint16_t nlen = static_cast<uint16_t>(~len);
            const bool last = (pos + len) == rawSize;
            zlib.push_back(last ? 0x01 : 0x00); // BFINAL + BTYPE=00 (stored)
            zlib.push_back(static_cast<uint8_t>(len & 0xFF));
            zlib.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
            zlib.push_back(static_cast<uint8_t>(nlen & 0xFF));
            zlib.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
            zlib.insert(zlib.end(), raw.data() + pos, raw.data() + pos + len);
            pos += len;
        }
        png_detail::PutBe32(zlib, adler);

        out.clear();
        const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
        out.insert(out.end(), sig, sig + 8);

        std::vector<uint8_t> ihdr;
        png_detail::PutBe32(ihdr, width);
        png_detail::PutBe32(ihdr, height);
        ihdr.push_back(8); // bit depth
        ihdr.push_back(6); // RGBA
        ihdr.push_back(0); // compression
        ihdr.push_back(0); // filter
        ihdr.push_back(0); // interlace
        png_detail::PutChunk(out, "IHDR", ihdr.data(), ihdr.size());
        png_detail::PutChunk(out, "IDAT", zlib.data(), zlib.size());
        png_detail::PutChunk(out, "IEND", nullptr, 0);
        return true;
    }

    inline bool WritePngBgra(const std::string& path, uint32_t width, uint32_t height, const uint32_t* bgra) {
        std::vector<uint8_t> png;
        if (!EncodePngBgra(width, height, bgra, png)) {
            return false;
        }
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) {
            return false;
        }
        const bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
        std::fclose(f);
        return ok;
    }

} // namespace wxl::host::capture
