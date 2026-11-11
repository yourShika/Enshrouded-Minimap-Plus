#pragma once

// Minimal PNG writer (stored deflate blocks, no compression) for the validators
// and the offscreen renderer test. FROZEN CONTRACT (docs/pergament-rework.md, 3.3).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace MinimapTools
{
    inline std::uint32_t PngCrc32(const std::uint8_t* data, std::size_t size, std::uint32_t crc = 0)
    {
        static std::uint32_t table[256];
        static bool ready = false;
        if (!ready)
        {
            for (std::uint32_t n = 0; n < 256; ++n)
            {
                std::uint32_t c = n;
                for (int k = 0; k < 8; ++k)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[n] = c;
            }
            ready = true;
        }
        crc = ~crc;
        for (std::size_t i = 0; i < size; ++i)
            crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return ~crc;
    }

    // channels: 1 = gray8, 3 = RGB8, 4 = RGBA8 (straight alpha), rows top to bottom.
    inline bool WritePng(const std::wstring& path, std::uint32_t width, std::uint32_t height,
        std::uint32_t channels, const std::uint8_t* pixels)
    {
        if (width == 0 || height == 0 || pixels == nullptr || (channels != 1 && channels != 3 && channels != 4))
            return false;

        const std::size_t rowBytes = static_cast<std::size_t>(width) * channels;
        std::vector<std::uint8_t> raw;
        raw.reserve((rowBytes + 1) * height);
        for (std::uint32_t y = 0; y < height; ++y)
        {
            raw.push_back(0); // filter: none
            raw.insert(raw.end(), pixels + y * rowBytes, pixels + (y + 1) * rowBytes);
        }

        std::vector<std::uint8_t> zlib = { 0x78, 0x01 };
        std::uint32_t a = 1, b = 0;
        for (std::uint8_t value : raw)
        {
            a = (a + value) % 65521u;
            b = (b + a) % 65521u;
        }
        for (std::size_t offset = 0; offset < raw.size() || offset == 0;)
        {
            const std::size_t length = raw.size() - offset < 65535 ? raw.size() - offset : 65535;
            const bool last = offset + length >= raw.size();
            zlib.push_back(last ? 1 : 0);
            zlib.push_back(static_cast<std::uint8_t>(length & 0xFF));
            zlib.push_back(static_cast<std::uint8_t>(length >> 8));
            zlib.push_back(static_cast<std::uint8_t>(~length & 0xFF));
            zlib.push_back(static_cast<std::uint8_t>((~length >> 8) & 0xFF));
            zlib.insert(zlib.end(), raw.begin() + offset, raw.begin() + offset + length);
            offset += length;
            if (last)
                break;
        }
        const std::uint32_t adler = (b << 16) | a;
        for (int shift = 24; shift >= 0; shift -= 8)
            zlib.push_back(static_cast<std::uint8_t>(adler >> shift));

        std::vector<std::uint8_t> file = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        const auto put32 = [&file](std::uint32_t value)
        {
            for (int shift = 24; shift >= 0; shift -= 8)
                file.push_back(static_cast<std::uint8_t>(value >> shift));
        };
        const auto chunk = [&](const char* type, const std::vector<std::uint8_t>& data)
        {
            put32(static_cast<std::uint32_t>(data.size()));
            const std::size_t start = file.size();
            file.insert(file.end(), type, type + 4);
            file.insert(file.end(), data.begin(), data.end());
            put32(PngCrc32(file.data() + start, file.size() - start));
        };

        std::vector<std::uint8_t> header;
        for (std::uint32_t value : { width, height })
            for (int shift = 24; shift >= 0; shift -= 8)
                header.push_back(static_cast<std::uint8_t>(value >> shift));
        header.push_back(8);
        header.push_back(channels == 1 ? 0 : channels == 3 ? 2 : 6);
        header.push_back(0);
        header.push_back(0);
        header.push_back(0);
        chunk("IHDR", header);
        chunk("IDAT", zlib);
        chunk("IEND", {});

        FILE* out = nullptr;
        if (_wfopen_s(&out, path.c_str(), L"wb") != 0 || out == nullptr)
            return false;
        const bool ok = std::fwrite(file.data(), 1, file.size(), out) == file.size();
        std::fclose(out);
        return ok;
    }
}
