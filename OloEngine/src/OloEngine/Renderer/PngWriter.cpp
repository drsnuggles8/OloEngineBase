#include "OloEnginePCH.h"
#include "OloEngine/Renderer/PngWriter.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/FileSystem.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <functional>
#include <ostream>

namespace OloEngine
{
    namespace
    {
        constexpr sizet kPngChunkBytes = 1u << 20;
        constexpr u32 kPngPixelBytes = 3;
        // Three filtered copies of a row are held at once.
        constexpr u32 kPngMaxWidth = 1u << 24u;

        void PngPut32(std::ostream& out, const u32 value)
        {
            const std::array<char, 4> bytes{ static_cast<char>(value >> 24u), static_cast<char>(value >> 16u), static_cast<char>(value >> 8u),
                                             static_cast<char>(value) };
            out.write(bytes.data(), bytes.size());
        }

        void PngChunk(std::ostream& out, const char (&type)[5], const std::span<const u8> data)
        {
            PngPut32(out, static_cast<u32>(data.size()));
            out.write(type, 4);
            if (!data.empty())
                out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            uLong crc = ::crc32(0L, reinterpret_cast<const Bytef*>(type), 4);
            if (!data.empty())
                crc = ::crc32(crc, data.data(), static_cast<uInt>(data.size()));
            PngPut32(out, static_cast<u32>(crc));
        }

        [[nodiscard]] u8 PngPaeth(const i32 left, const i32 up, const i32 corner)
        {
            const i32 guess = left + up - corner;
            const i32 byLeft = std::abs(guess - left);
            const i32 byUp = std::abs(guess - up);
            const i32 byCorner = std::abs(guess - corner);
            if (byLeft <= byUp && byLeft <= byCorner)
                return static_cast<u8>(left);
            return static_cast<u8>(byUp <= byCorner ? up : corner);
        }

        // The row as PNG filter `type` (1 Sub, 2 Up, 4 Paeth) stores it, its type byte first.
        // Returns the sum of the differences' sizes, the usual guess at how well it compresses.
        u64 PngFilter(const u8 type, const std::span<const u8> row, const u8* above, const std::span<u8> out)
        {
            out[0] = type;
            u64 sum = 0;
            for (sizet i = 0; i < row.size(); ++i)
            {
                const u8 left = i >= kPngPixelBytes ? row[i - kPngPixelBytes] : u8{ 0 };
                const u8 up = above ? above[i] : u8{ 0 };
                const u8 corner = above && i >= kPngPixelBytes ? above[i - kPngPixelBytes] : u8{ 0 };
                const u8 guess = type == 1 ? left : type == 2 ? up
                                                              : PngPaeth(left, up, corner);
                const u8 difference = static_cast<u8>(row[i] - guess);
                out[i + 1] = difference;
                sum += static_cast<u64>(std::abs(static_cast<i32>(static_cast<i8>(difference))));
            }
            return sum;
        }

        // Compresses the picture's rows into IDAT chunks. False when zlib fails.
        [[nodiscard]] bool WritePngRows(std::ostream& out, const u32 height, const sizet rowBytes, const std::span<const u8> rgb)
        {
            z_stream stream{};
            // A little above the fastest level: a picture is large, and the player waits for it.
            if (deflateInit(&stream, 4) != Z_OK)
                return false;
            struct End
            {
                z_stream& Stream;
                ~End()
                {
                    deflateEnd(&Stream);
                }
            } end{ stream };

            TArray<u8> compressed;
            compressed.SetNumUninitialized(static_cast<i32>(kPngChunkBytes));
            const std::span chunk{ compressed.GetData(), kPngChunkBytes };
            stream.next_out = chunk.data();
            stream.avail_out = static_cast<uInt>(chunk.size());
            const auto flushFull = [&]
            {
                if (stream.avail_out != 0)
                    return;
                PngChunk(out, "IDAT", chunk);
                stream.next_out = chunk.data();
                stream.avail_out = static_cast<uInt>(chunk.size());
            };

            constexpr std::array<u8, 3> kFilters{ 1, 2, 4 };
            const sizet lineBytes = rowBytes + 1;
            TArray<u8> lines; // the row by each filter
            lines.SetNumUninitialized(static_cast<i32>(lineBytes * kFilters.size()));
            const auto filtered = [&lines, lineBytes](const sizet filter)
            { return std::span{ lines.GetData() + filter * lineBytes, lineBytes }; };
            for (u32 y = 0; y < height; ++y)
            {
                const auto row = rgb.subspan(rowBytes * y, rowBytes);
                const u8* above = y > 0 ? rgb.data() + rowBytes * (y - 1) : nullptr;
                sizet best = 0;
                u64 bestSum = ~0ull;
                for (sizet i = 0; i < kFilters.size(); ++i)
                {
                    if (const u64 sum = PngFilter(kFilters[i], row, above, filtered(i)); sum < bestSum)
                    {
                        best = i;
                        bestSum = sum;
                    }
                }
                stream.next_in = filtered(best).data();
                stream.avail_in = static_cast<uInt>(lineBytes);
                while (stream.avail_in > 0)
                {
                    if (deflate(&stream, Z_NO_FLUSH) != Z_OK)
                        return false;
                    flushFull();
                }
            }
            for (int status = Z_OK; status != Z_STREAM_END;)
            {
                status = deflate(&stream, Z_FINISH);
                if (status != Z_OK && status != Z_STREAM_END)
                    return false;
                if (status == Z_OK)
                    flushFull();
            }
            PngChunk(out, "IDAT", chunk.first(chunk.size() - stream.avail_out));
            return true;
        }
    } // namespace

    bool WritePng(const std::filesystem::path& file, const u32 width, const u32 height, const std::span<const u8> rgb, std::string& outReason,
                  const PngExisting existing)
    {
        const sizet rowBytes = static_cast<sizet>(width) * kPngPixelBytes;
        if (width == 0 || height == 0 || width > kPngMaxWidth || height > 0x7FFF'FFFFu || rgb.size() != rowBytes * height)
        {
            outReason = "the picture is too large, or its size does not match its pixels";
            return false;
        }
        AtomicWriteOptions options;
        options.CreateParentDirectories = true;
        options.KeepExisting = existing == PngExisting::Keep;
        bool compressed = true;
        const auto write = [&](std::ostream& out)
        {
            constexpr std::array<u8, 8> signature{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
            out.write(reinterpret_cast<const char*>(signature.data()), signature.size());
            std::array<u8, 13> header{};
            for (u32 i = 0; i < 4; ++i)
            {
                header[i] = static_cast<u8>(width >> (24u - 8u * i));
                header[4 + i] = static_cast<u8>(height >> (24u - 8u * i));
            }
            header[8] = 8; // bits per channel
            header[9] = 2; // RGB
            PngChunk(out, "IHDR", header);
            constexpr std::array<u8, 1> perceptual{ 0 };
            PngChunk(out, "sRGB", perceptual);
            compressed = WritePngRows(out, height, rowBytes, rgb);
            if (!compressed)
                return false;
            PngChunk(out, "IEND", {});
            return true;
        };
        if (FileSystem::WriteFileAtomically(file, std::function<bool(std::ostream&)>(write), options, &outReason))
            return true;
        if (!compressed)
            outReason = "the picture could not be compressed";
        return false;
    }
} // namespace OloEngine
