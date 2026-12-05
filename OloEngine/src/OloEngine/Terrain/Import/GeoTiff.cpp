#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Import/GeoTiff.h"

#include <zlib.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    namespace
    {
        constexpr u16 TagWidth = 256;
        constexpr u16 TagHeight = 257;
        constexpr u16 TagBitsPerSample = 258;
        constexpr u16 TagCompression = 259;
        constexpr u16 TagPhotometric = 262;
        constexpr u16 TagStripOffsets = 273;
        constexpr u16 TagSamplesPerPixel = 277;
        constexpr u16 TagRowsPerStrip = 278;
        constexpr u16 TagStripByteCounts = 279;
        constexpr u16 TagPlanarConfig = 284;
        constexpr u16 TagPredictor = 317;
        constexpr u16 TagTileWidth = 322;
        constexpr u16 TagTileLength = 323;
        constexpr u16 TagTileOffsets = 324;
        constexpr u16 TagTileByteCounts = 325;
        constexpr u16 TagSampleFormat = 339;
        constexpr u16 TagModelPixelScale = 33550;
        constexpr u16 TagModelTiepoint = 33922;
        constexpr u16 TagModelTransformation = 34264;
        constexpr u16 TagGeoKeyDirectory = 34735;
        constexpr u16 TagGdalNoData = 42113;

        constexpr u16 KeyModelType = 1024;
        constexpr u16 KeyRasterType = 1025;
        constexpr u16 KeyGeographicType = 2048;
        constexpr u16 KeyGeogAngularUnits = 2054;

        constexpr u16 ModelTypeGeographic = 2;
        constexpr u16 RasterPixelIsArea = 1;
        constexpr u16 RasterPixelIsPoint = 2;
        constexpr u16 EpsgWgs84 = 4326;
        constexpr u16 AngularUnitDegree = 9102;

        constexpr u16 CompressionNone = 1;
        constexpr u16 CompressionDeflate = 8;
        constexpr u16 CompressionDeflateLegacy = 32946;

        constexpr u16 PredictorNone = 1;
        constexpr u16 PredictorHorizontal = 2;
        constexpr u16 PredictorFloatingPoint = 3;

        constexpr u16 SampleFormatUInt = 1;
        constexpr u16 SampleFormatInt = 2;
        constexpr u16 SampleFormatFloat = 3;

        // 16 k x 16 k samples: four GLO-30 tiles' worth on each side, far past
        // anything a terrain import reads, and a bound a hostile header cannot
        // turn into a multi-gigabyte allocation.
        constexpr u64 MaxSamples = u64{ 1 } << 28;

        // One IFD entry's values. TIFF stores a value either inline or at an
        // offset; this holds whichever. `Unsigned` carries the value only when
        // the entry is an integer type and every element is non-negative: a
        // size, count, offset or enum read from a FLOAT, a RATIONAL or a
        // negative SLONG is refused, never cast (casting NaN or -1 to an
        // unsigned type is undefined behaviour).
        struct TagValue
        {
            std::vector<f64> Numbers;
            std::vector<u64> Unsigned;
            bool AllUnsigned = true;
            std::string Text;
        };

        using TagMap = std::unordered_map<u16, TagValue>;

        class ByteReader
        {
          public:
            ByteReader(std::span<const u8> bytes, bool littleEndian) : m_Bytes(bytes), m_Little(littleEndian) {}

            [[nodiscard]] bool Has(u64 offset, u64 count) const
            {
                return offset <= m_Bytes.size() && count <= m_Bytes.size() - offset;
            }
            [[nodiscard]] u16 U16(u64 offset) const
            {
                const u8* p = m_Bytes.data() + offset;
                return m_Little ? static_cast<u16>(p[0] | (p[1] << 8)) : static_cast<u16>((p[0] << 8) | p[1]);
            }
            [[nodiscard]] u32 U32(u64 offset) const
            {
                const u8* p = m_Bytes.data() + offset;
                return m_Little ? (u32{ p[0] } | (u32{ p[1] } << 8) | (u32{ p[2] } << 16) | (u32{ p[3] } << 24))
                                : ((u32{ p[0] } << 24) | (u32{ p[1] } << 16) | (u32{ p[2] } << 8) | u32{ p[3] });
            }
            [[nodiscard]] u64 U64(u64 offset) const
            {
                const u64 a = U32(offset);
                const u64 b = U32(offset + 4);
                return m_Little ? (a | (b << 32)) : ((a << 32) | b);
            }
            [[nodiscard]] std::span<const u8> Span(u64 offset, u64 count) const
            {
                return m_Bytes.subspan(static_cast<sizet>(offset), static_cast<sizet>(count));
            }
            [[nodiscard]] bool Little() const
            {
                return m_Little;
            }

          private:
            std::span<const u8> m_Bytes;
            bool m_Little;
        };

        [[nodiscard]] u32 TypeSize(u16 type)
        {
            switch (type)
            {
                case 1: // BYTE
                case 2: // ASCII
                case 6: // SBYTE
                case 7: // UNDEFINED
                    return 1;
                case 3: // SHORT
                case 8: // SSHORT
                    return 2;
                case 4:  // LONG
                case 9:  // SLONG
                case 11: // FLOAT
                    return 4;
                case 5:  // RATIONAL
                case 10: // SRATIONAL
                case 12: // DOUBLE
                    return 8;
                default:
                    return 0;
            }
        }

        [[nodiscard]] bool ReadTagValue(const ByteReader& in, u16 type, u32 count, u64 at, TagValue& out)
        {
            const u32 size = TypeSize(type);
            if (type == 2)
            {
                const auto text = in.Span(at, count);
                const auto end = std::find(text.begin(), text.end(), u8{ 0 });
                out.Text.assign(reinterpret_cast<const char*>(text.data()), static_cast<sizet>(end - text.begin()));
                out.AllUnsigned = false;
                return true;
            }
            out.Numbers.reserve(count);
            const auto integer = [&out](i64 v)
            {
                out.Numbers.push_back(static_cast<f64>(v));
                if (v < 0)
                    out.AllUnsigned = false;
                else
                    out.Unsigned.push_back(static_cast<u64>(v));
            };
            for (u32 i = 0; i < count; ++i)
            {
                const u64 p = at + u64{ i } * size;
                switch (type)
                {
                    case 1:
                    case 7:
                        integer(in.Span(p, 1)[0]);
                        break;
                    case 6:
                        integer(static_cast<i8>(in.Span(p, 1)[0]));
                        break;
                    case 3:
                        integer(in.U16(p));
                        break;
                    case 8:
                        integer(static_cast<i16>(in.U16(p)));
                        break;
                    case 4:
                        integer(in.U32(p));
                        break;
                    case 9:
                        integer(static_cast<i32>(in.U32(p)));
                        break;
                    case 11:
                        out.Numbers.push_back(std::bit_cast<f32>(in.U32(p)));
                        out.AllUnsigned = false;
                        break;
                    case 12:
                        out.Numbers.push_back(std::bit_cast<f64>(in.U64(p)));
                        out.AllUnsigned = false;
                        break;
                    case 5:
                    case 10:
                    {
                        const u32 rawNum = in.U32(p);
                        const u32 rawDen = in.U32(p + 4);
                        const f64 num = type == 5 ? f64(rawNum) : f64(static_cast<i32>(rawNum));
                        const f64 den = type == 5 ? f64(rawDen) : f64(static_cast<i32>(rawDen));
                        out.Numbers.push_back(rawDen == 0 ? std::numeric_limits<f64>::quiet_NaN() : num / den);
                        out.AllUnsigned = false;
                        break;
                    }
                    default:
                        return false;
                }
            }
            return true;
        }

        [[nodiscard]] bool Fail(FString& outError, const std::string& message)
        {
            outError = FString(message);
            return false;
        }

        // A structural tag (a size, count, offset or enum) as an unsigned
        // integer no larger than `max`. Absent: `fallback` (nullopt makes it
        // required). Present but not a non-negative integer, or out of range:
        // an error naming the tag.
        [[nodiscard]] bool Structural(const TagMap& tags, u16 tag, std::optional<u64> fallback, u64 max, u64& out,
                                      FString& outError)
        {
            const auto it = tags.find(tag);
            if (it == tags.end())
            {
                if (!fallback.has_value())
                    return Fail(outError, std::format("required tag {} is missing", tag));
                out = *fallback;
                return true;
            }
            const TagValue& v = it->second;
            if (!v.AllUnsigned || v.Unsigned.empty() || v.Unsigned[0] > max)
                return Fail(outError, std::format("tag {} is not an unsigned integer up to {}", tag, max));
            out = v.Unsigned[0];
            return true;
        }

        // Every element of a structural array tag (strip / tile offsets and
        // byte counts, the GeoKey directory), refused like Structural().
        [[nodiscard]] const std::vector<u64>* StructuralArray(const TagMap& tags, u16 tag, FString& outError)
        {
            const auto it = tags.find(tag);
            if (it == tags.end() || !it->second.AllUnsigned || it->second.Unsigned.empty())
            {
                (void)Fail(outError, std::format("tag {} is missing or not a list of unsigned integers", tag));
                return nullptr;
            }
            return &it->second.Unsigned;
        }

        // Reverses the TIFF predictor over one decoded row of `rowBytes` bytes,
        // leaving the samples in the FILE's byte order.
        void UndoPredictor(u8* row, u32 samples, u32 bytesPerSample, u16 predictor, bool little)
        {
            const u32 rowBytes = samples * bytesPerSample;
            if (predictor == PredictorHorizontal)
            {
                if (bytesPerSample == 2)
                {
                    u16 previous = 0;
                    for (u32 i = 0; i < samples; ++i)
                    {
                        u8* p = row + 2 * i;
                        u16 delta = little ? static_cast<u16>(p[0] | (p[1] << 8)) : static_cast<u16>((p[0] << 8) | p[1]);
                        previous = static_cast<u16>(previous + delta);
                        p[little ? 0 : 1] = static_cast<u8>(previous & 0xFF);
                        p[little ? 1 : 0] = static_cast<u8>(previous >> 8);
                    }
                }
                else if (bytesPerSample == 4)
                {
                    u32 previous = 0;
                    for (u32 i = 0; i < samples; ++i)
                    {
                        u8* p = row + 4 * i;
                        u32 delta = little ? (u32{ p[0] } | (u32{ p[1] } << 8) | (u32{ p[2] } << 16) | (u32{ p[3] } << 24))
                                           : ((u32{ p[0] } << 24) | (u32{ p[1] } << 16) | (u32{ p[2] } << 8) | u32{ p[3] });
                        previous += delta;
                        for (u32 b = 0; b < 4; ++b)
                        {
                            const u32 shift = little ? 8 * b : 8 * (3 - b);
                            p[b] = static_cast<u8>((previous >> shift) & 0xFF);
                        }
                    }
                }
                return;
            }
            if (predictor == PredictorFloatingPoint)
            {
                // Adobe TIFF Technical Note 3: the row holds every sample's most
                // significant byte, then every next byte, ..., and the whole
                // byte row is differenced. Undo the difference, then interleave
                // back into samples in the file's byte order.
                for (u32 i = 1; i < rowBytes; ++i)
                {
                    row[i] = static_cast<u8>(row[i] + row[i - 1]);
                }
                std::vector<u8> planes(row, row + rowBytes);
                for (u32 i = 0; i < samples; ++i)
                {
                    for (u32 b = 0; b < bytesPerSample; ++b)
                    {
                        // planes[b] is byte b counted from the most significant.
                        const u8 value = planes[static_cast<sizet>(b) * samples + i];
                        const u32 slot = little ? (bytesPerSample - 1 - b) : b;
                        row[static_cast<sizet>(i) * bytesPerSample + slot] = value;
                    }
                }
            }
        }

        [[nodiscard]] f32 DecodeSample(const u8* p, u16 sampleFormat, u32 bits, bool little)
        {
            if (bits == 32)
            {
                const u32 raw = little ? (u32{ p[0] } | (u32{ p[1] } << 8) | (u32{ p[2] } << 16) | (u32{ p[3] } << 24))
                                       : ((u32{ p[0] } << 24) | (u32{ p[1] } << 16) | (u32{ p[2] } << 8) | u32{ p[3] });
                return std::bit_cast<f32>(raw);
            }
            const u16 raw = little ? static_cast<u16>(p[0] | (p[1] << 8)) : static_cast<u16>((p[0] << 8) | p[1]);
            return sampleFormat == SampleFormatInt ? static_cast<f32>(static_cast<i16>(raw)) : static_cast<f32>(raw);
        }
    } // namespace

    bool ReadGeoTiff(const std::filesystem::path& path, GeoRaster& outRaster, FString& outError)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
        {
            return Fail(outError, std::format("cannot open '{}'", path.string()));
        }
        const std::streamoff size = file.tellg();
        if (size <= 0)
        {
            return Fail(outError, std::format("'{}' is empty", path.string()));
        }
        std::vector<u8> bytes(static_cast<sizet>(size));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
        {
            return Fail(outError, std::format("cannot read '{}'", path.string()));
        }
        if (!ReadGeoTiff(std::span<const u8>(bytes), outRaster, outError))
        {
            outError = FString(std::format("'{}': {}", path.string(), outError.ToView()));
            return false;
        }
        return true;
    }

    namespace
    {
        // The image's sample encoding and block layout, validated.
        struct PixelLayout
        {
            u64 Width = 0;
            u64 Height = 0;
            u32 Bits = 0;
            u32 BytesPerSample = 0;
            u16 SampleFormat = SampleFormatUInt;
            u16 Compression = CompressionNone;
            u16 Predictor = PredictorNone;
            bool Tiled = false;
            u64 BlockW = 0;
            u64 BlockH = 0;
            u64 Across = 0;
            u64 Down = 0;
            u64 MaxExpansion = 1; // decoded bytes per stored byte, at most
            const std::vector<u64>* Offsets = nullptr;
            const std::vector<u64>* Counts = nullptr;
        };

        [[nodiscard]] u64 RoundUp16(u64 v)
        {
            return (v + 15) / 16 * 16;
        }

        [[nodiscard]] bool ParseFirstIfd(const ByteReader& in, TagMap& tags, FString& outError)
        {
            const u16 magic = in.U16(2);
            if (magic == 43)
                return Fail(outError, "BigTIFF is not supported");
            if (magic != 42)
                return Fail(outError, std::format("not a TIFF (magic {})", magic));

            const u64 ifd = in.U32(4);
            if (!in.Has(ifd, 2))
                return Fail(outError, "first IFD lies past the end of the file");
            const u16 entryCount = in.U16(ifd);
            if (!in.Has(ifd + 2, u64{ entryCount } * 12))
                return Fail(outError, "first IFD runs past the end of the file");

            for (u16 e = 0; e < entryCount; ++e)
            {
                const u64 entry = ifd + 2 + u64{ e } * 12;
                const u16 tag = in.U16(entry);
                const u16 type = in.U16(entry + 2);
                const u32 count = in.U32(entry + 4);
                const u32 size = TypeSize(type);
                if (size == 0)
                    continue; // An unknown type: a tag this reader never needs.
                const u64 total = u64{ size } * count;
                const u64 at = total <= 4 ? entry + 8 : in.U32(entry + 8);
                if (!in.Has(at, total))
                    return Fail(outError, std::format("tag {} runs past the end of the file", tag));
                TagValue value;
                if (!ReadTagValue(in, type, count, at, value))
                    return Fail(outError, std::format("tag {} has an unreadable type {}", tag, type));
                tags.emplace(tag, std::move(value));
            }
            return true;
        }

        [[nodiscard]] bool ReadSampleEncoding(const TagMap& tags, PixelLayout& p, FString& outError)
        {
            u64 width = 0;
            u64 height = 0;
            u64 bits = 0;
            u64 format = 0;
            u64 compression = 0;
            u64 predictor = 0;
            u64 samplesPerPixel = 0;
            u64 planar = 0;
            constexpr u64 U16Max = std::numeric_limits<u16>::max();
            constexpr u64 U32Max = std::numeric_limits<u32>::max();
            if (!Structural(tags, TagWidth, std::nullopt, U32Max, width, outError) ||
                !Structural(tags, TagHeight, std::nullopt, U32Max, height, outError) ||
                !Structural(tags, TagBitsPerSample, 1, U16Max, bits, outError) ||
                !Structural(tags, TagSampleFormat, SampleFormatUInt, U16Max, format, outError) ||
                !Structural(tags, TagCompression, CompressionNone, U16Max, compression, outError) ||
                !Structural(tags, TagPredictor, PredictorNone, U16Max, predictor, outError) ||
                !Structural(tags, TagSamplesPerPixel, 1, U16Max, samplesPerPixel, outError) ||
                !Structural(tags, TagPlanarConfig, 1, U16Max, planar, outError))
                return false;
            if (width == 0 || height == 0 || width * height > MaxSamples)
                return Fail(outError, std::format("unsupported image size {}x{}", width, height));
            if (samplesPerPixel != 1)
                return Fail(outError, "only single-band rasters are supported");
            if (planar != 1)
                return Fail(outError, "only chunky (contiguous) planar configuration is supported");

            const bool float32 = format == SampleFormatFloat && bits == 32;
            const bool int16 = (format == SampleFormatInt || format == SampleFormatUInt) && bits == 16;
            if (!float32 && !int16)
                return Fail(outError, std::format("unsupported samples: format {} at {} bits (Float32, Int16 and UInt16 "
                                                  "are read)",
                                                  format, bits));
            if (compression != CompressionNone && compression != CompressionDeflate &&
                compression != CompressionDeflateLegacy)
                return Fail(outError, std::format("unsupported compression {} (none and DEFLATE are read)", compression));
            if (predictor != PredictorNone && predictor != PredictorHorizontal && predictor != PredictorFloatingPoint)
                return Fail(outError, std::format("unsupported predictor {}", predictor));
            if (predictor == PredictorFloatingPoint && !float32)
                return Fail(outError, "the floating-point predictor on integer samples is malformed");

            p.Width = width;
            p.Height = height;
            p.Bits = static_cast<u32>(bits);
            p.BytesPerSample = static_cast<u32>(bits / 8);
            p.SampleFormat = static_cast<u16>(format);
            p.Compression = static_cast<u16>(compression);
            p.Predictor = static_cast<u16>(predictor);
            // DEFLATE expands at most ~1032:1.
            p.MaxExpansion = p.Compression == CompressionNone ? 1 : 1100;
            return true;
        }

        [[nodiscard]] bool ReadBlockLayout(const TagMap& tags, const ByteReader& in, PixelLayout& p, FString& outError)
        {
            p.Tiled = tags.contains(TagTileWidth);
            u16 offsetsTag = TagStripOffsets;
            u16 countsTag = TagStripByteCounts;
            if (p.Tiled)
            {
                // A tile is a multiple of 16 and never larger than the image
                // rounded up to one: a 1 x 1 image cannot declare 16 k tiles.
                if (!Structural(tags, TagTileWidth, std::nullopt, RoundUp16(p.Width), p.BlockW, outError) ||
                    !Structural(tags, TagTileLength, std::nullopt, RoundUp16(p.Height), p.BlockH, outError))
                    return false;
                if (p.BlockW == 0 || p.BlockH == 0)
                    return Fail(outError, "malformed tile size");
                offsetsTag = TagTileOffsets;
                countsTag = TagTileByteCounts;
            }
            else
            {
                u64 rowsPerStrip = 0;
                if (!Structural(tags, TagRowsPerStrip, p.Height, std::numeric_limits<u32>::max(), rowsPerStrip, outError))
                    return false;
                p.BlockW = p.Width;
                p.BlockH = std::min(rowsPerStrip, p.Height);
                if (p.BlockH == 0)
                    return Fail(outError, "RowsPerStrip is zero");
            }
            p.Offsets = StructuralArray(tags, offsetsTag, outError);
            p.Counts = StructuralArray(tags, countsTag, outError);
            if (p.Offsets == nullptr || p.Counts == nullptr)
                return false;
            p.Across = (p.Width + p.BlockW - 1) / p.BlockW;
            p.Down = (p.Height + p.BlockH - 1) / p.BlockH;
            const u64 blocks = p.Across * p.Down;
            if (p.Offsets->size() < blocks || p.Counts->size() < blocks)
                return Fail(outError, "fewer strip / tile offsets than the image needs");

            // Every block must lie inside the file, and together they must be
            // able to hold the image before anything is allocated: a corrupt
            // header cannot buy a gigabyte with ten bytes.
            u64 declaredBytes = 0;
            for (u64 index = 0; index < blocks; ++index)
            {
                if (!in.Has((*p.Offsets)[index], (*p.Counts)[index]))
                    return Fail(outError, std::format("block {} lies past the end of the file", index));
                declaredBytes += (*p.Counts)[index];
            }
            if (declaredBytes * p.MaxExpansion < p.Width * p.Height * p.BytesPerSample)
                return Fail(outError, std::format("the image's blocks hold {} bytes, too few for {}x{} samples",
                                                  declaredBytes, p.Width, p.Height));
            return true;
        }

        [[nodiscard]] bool ReadGeoKeys(const TagMap& tags, std::unordered_map<u16, u64>& keys, FString& outError)
        {
            const std::vector<u64>* dir = StructuralArray(tags, TagGeoKeyDirectory, outError);
            if (dir == nullptr)
                return Fail(outError, "no readable GeoKeyDirectory: the raster's coordinate system is unknown");
            if (dir->size() < 4)
                return Fail(outError, "malformed GeoKeyDirectory");
            const u64 count = (*dir)[3];
            if ((dir->size() - 4) / 4 < count)
                return Fail(outError, "GeoKeyDirectory is shorter than its key count");
            for (u64 k = 0; k < count; ++k)
            {
                const auto at = static_cast<sizet>(4 + 4 * k);
                if ((*dir)[at + 1] == 0) // the value is inline
                    keys[static_cast<u16>((*dir)[at])] = (*dir)[at + 3];
            }
            const auto key = [&keys](u16 id) -> std::optional<u64>
            {
                const auto it = keys.find(id);
                return it == keys.end() ? std::nullopt : std::optional<u64>(it->second);
            };
            if (key(KeyModelType) != std::optional<u64>(ModelTypeGeographic))
                return Fail(outError, "only geographic (latitude / longitude) rasters are supported; reproject a "
                                      "projected DEM to EPSG:4326 first");
            if (key(KeyGeographicType) != std::optional<u64>(EpsgWgs84))
                return Fail(outError, "only WGS 84 (EPSG:4326) geographic rasters are supported");
            if (const auto units = key(KeyGeogAngularUnits); units.has_value() && *units != AngularUnitDegree)
                return Fail(outError, "only angular units of degrees are supported");
            const u64 rasterType = key(KeyRasterType).value_or(RasterPixelIsArea);
            if (rasterType != RasterPixelIsArea && rasterType != RasterPixelIsPoint)
                return Fail(outError, std::format("unknown raster type {}", rasterType));
            return true;
        }

        [[nodiscard]] bool ReadGeoreference(const TagMap& tags, GeoRaster& out, FString& outError)
        {
            if (tags.contains(TagModelTransformation))
                return Fail(outError, "a ModelTransformation (rotated or sheared raster) is not supported");
            const auto scaleIt = tags.find(TagModelPixelScale);
            const auto tieIt = tags.find(TagModelTiepoint);
            if (scaleIt == tags.end() || tieIt == tags.end() || scaleIt->second.Numbers.size() < 2 ||
                tieIt->second.Numbers.size() < 6)
                return Fail(outError, "no ModelPixelScale / ModelTiepoint: the raster is not georeferenced");
            std::unordered_map<u16, u64> keys;
            if (!ReadGeoKeys(tags, keys, outError))
                return false;

            const auto& scale = scaleIt->second.Numbers;
            const auto& tie = tieIt->second.Numbers;
            if (!std::isfinite(scale[0]) || !std::isfinite(scale[1]) || !(scale[0] > 0.0) || !(scale[1] > 0.0))
                return Fail(outError, "ModelPixelScale must be positive (a north-up raster)");
            if (!std::all_of(tie.begin(), tie.begin() + 6, [](f64 v)
                             { return std::isfinite(v); }))
                return Fail(outError, "ModelTiepoint is not finite");
            out.OriginLonDeg = tie[3] - tie[0] * scale[0];
            out.OriginLatDeg = tie[4] + tie[1] * scale[1];
            const auto rasterType = keys.find(KeyRasterType);
            if (rasterType == keys.end() || rasterType->second == RasterPixelIsArea)
            {
                // A PixelIsArea tiepoint names the pixel's corner; keep centres.
                out.OriginLonDeg += 0.5 * scale[0];
                out.OriginLatDeg -= 0.5 * scale[1];
            }
            out.PixelLonDeg = scale[0];
            out.PixelLatDeg = scale[1];
            return true;
        }

        [[nodiscard]] bool ReadNoData(const TagMap& tags, std::optional<f32>& out, FString& outError)
        {
            const auto it = tags.find(TagGdalNoData);
            if (it == tags.end())
                return true;
            std::string text = it->second.Text;
            std::erase_if(text, [](char c)
                          { return c == ' ' || c == '\t'; });
            if (text.empty())
                return true;
            if (text == "nan" || text == "NaN" || text == "-nan")
            {
                out = std::numeric_limits<f32>::quiet_NaN();
                return true;
            }
            f64 parsed = 0.0;
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
            if (ec != std::errc{} || end != text.data() + text.size())
                return Fail(outError, std::format("unreadable GDAL no-data value '{}'", text));
            out = static_cast<f32>(parsed);
            return true;
        }

        [[nodiscard]] bool DecodeBlocks(std::span<const u8> bytes, bool little, const PixelLayout& p, GeoRaster& out,
                                        FString& outError)
        {
            out.Width = static_cast<u32>(p.Width);
            out.Height = static_cast<u32>(p.Height);
            out.Samples.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(p.Width * p.Height));
            std::vector<u8> block;
            for (u64 index = 0; index < p.Across * p.Down; ++index)
            {
                const u64 by = index / p.Across;
                const u64 bx = index % p.Across;
                // A strip at the bottom may be short; a tile is always full size.
                const u64 rowsHere = p.Tiled ? p.BlockH : std::min(p.BlockH, p.Height - by * p.BlockH);
                const u64 expected = rowsHere * p.BlockW * p.BytesPerSample;
                const u64 offset = (*p.Offsets)[index];
                const u64 count = (*p.Counts)[index];
                if (count * p.MaxExpansion < expected)
                    return Fail(outError, std::format("block {} holds {} bytes, too few for {} decoded", index, count,
                                                      expected));

                block.assign(static_cast<sizet>(expected), 0);
                if (p.Compression == CompressionNone)
                {
                    std::memcpy(block.data(), bytes.data() + offset, static_cast<sizet>(expected));
                }
                else
                {
                    uLongf produced = static_cast<uLongf>(expected);
                    const int rc = uncompress(block.data(), &produced, bytes.data() + offset, static_cast<uLong>(count));
                    if (rc != Z_OK || produced != expected)
                        return Fail(outError, std::format("block {} does not inflate to {} bytes (zlib {})", index,
                                                          expected, rc));
                }

                const u64 y0 = by * p.BlockH;
                const u64 x0 = bx * p.BlockW;
                const u64 rowsToCopy = std::min(rowsHere, p.Height - y0);
                const u64 colsToCopy = std::min(p.BlockW, p.Width - x0);
                for (u64 r = 0; r < rowsHere; ++r)
                {
                    u8* row = block.data() + r * p.BlockW * p.BytesPerSample;
                    if (p.Predictor != PredictorNone)
                        UndoPredictor(row, static_cast<u32>(p.BlockW), p.BytesPerSample, p.Predictor, little);
                    if (r >= rowsToCopy)
                        continue;
                    f32* dst = out.Samples.GetData() + (y0 + r) * p.Width + x0;
                    for (u64 c = 0; c < colsToCopy; ++c)
                        dst[c] = DecodeSample(row + c * p.BytesPerSample, p.SampleFormat, p.Bits, little);
                }
            }
            return true;
        }
    } // namespace

    bool ReadGeoTiff(std::span<const u8> bytes, GeoRaster& outRaster, FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        outRaster = GeoRaster{};

        if (bytes.size() < 8)
            return Fail(outError, "not a TIFF (shorter than its header)");
        const bool little = bytes[0] == 'I' && bytes[1] == 'I';
        if (!little && !(bytes[0] == 'M' && bytes[1] == 'M'))
            return Fail(outError, "not a TIFF (no byte-order mark)");

        const ByteReader in(bytes, little);
        TagMap tags;
        PixelLayout layout;
        GeoRaster raster;
        if (!ParseFirstIfd(in, tags, outError) || !ReadSampleEncoding(tags, layout, outError) ||
            !ReadBlockLayout(tags, in, layout, outError) || !ReadGeoreference(tags, raster, outError) ||
            !ReadNoData(tags, raster.NoData, outError) || !DecodeBlocks(bytes, little, layout, raster, outError))
            return false;
        outRaster = std::move(raster);
        return true;
    }

    bool WriteGeoTiff(const std::filesystem::path& path, const GeoRaster& raster, FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        if (raster.Width == 0 || raster.Height == 0 ||
            static_cast<sizet>(raster.Samples.Num()) != static_cast<sizet>(raster.Width) * raster.Height)
            return Fail(outError, "raster has no samples or the wrong number of them");
        if (!(raster.PixelLonDeg > 0.0) || !(raster.PixelLatDeg > 0.0))
            return Fail(outError, "pixel size must be positive");

        std::vector<u8> out;
        const auto put16 = [&](u16 v)
        {
            out.push_back(static_cast<u8>(v & 0xFF));
            out.push_back(static_cast<u8>(v >> 8));
        };
        const auto put32 = [&](u32 v)
        {
            for (u32 b = 0; b < 4; ++b)
                out.push_back(static_cast<u8>((v >> (8 * b)) & 0xFF));
        };

        // One strip; the reader and every TIFF reader take any strip height.
        const u64 dataBytes = static_cast<u64>(raster.Samples.Num()) * 4;
        if (dataBytes > std::numeric_limits<u32>::max() - 4096)
            return Fail(outError, "raster too large for a classic TIFF");

        const std::vector<u16> keyDirectory = {
            1,
            1,
            0,
            4,
            KeyModelType,
            0,
            1,
            ModelTypeGeographic,
            KeyRasterType,
            0,
            1,
            RasterPixelIsPoint,
            KeyGeographicType,
            0,
            1,
            EpsgWgs84,
            KeyGeogAngularUnits,
            0,
            1,
            AngularUnitDegree,
        };
        std::string noDataText;
        if (raster.NoData.has_value())
            noDataText = std::isnan(*raster.NoData) ? std::string("nan") : std::format("{}", *raster.NoData);

        struct Entry
        {
            u16 Tag;
            u16 Type;
            u32 Count;
            std::vector<u8> Payload;
        };
        std::vector<Entry> entries;
        const auto shorts = [](std::initializer_list<u16> v)
        {
            std::vector<u8> p;
            for (u16 s : v)
            {
                p.push_back(static_cast<u8>(s & 0xFF));
                p.push_back(static_cast<u8>(s >> 8));
            }
            return p;
        };
        const auto longs = [](std::initializer_list<u32> v)
        {
            std::vector<u8> p;
            for (u32 l : v)
                for (u32 b = 0; b < 4; ++b)
                    p.push_back(static_cast<u8>((l >> (8 * b)) & 0xFF));
            return p;
        };
        const auto doubles = [](std::initializer_list<f64> v)
        {
            std::vector<u8> p;
            for (f64 d : v)
            {
                const u64 bitsOf = std::bit_cast<u64>(d);
                for (u32 b = 0; b < 8; ++b)
                    p.push_back(static_cast<u8>((bitsOf >> (8 * b)) & 0xFF));
            }
            return p;
        };
        std::vector<u8> keyPayload;
        for (u16 s : keyDirectory)
        {
            keyPayload.push_back(static_cast<u8>(s & 0xFF));
            keyPayload.push_back(static_cast<u8>(s >> 8));
        }

        entries.push_back({ TagWidth, 4, 1, longs({ raster.Width }) });
        entries.push_back({ TagHeight, 4, 1, longs({ raster.Height }) });
        entries.push_back({ TagBitsPerSample, 3, 1, shorts({ 32 }) });
        entries.push_back({ TagCompression, 3, 1, shorts({ CompressionNone }) });
        entries.push_back({ TagPhotometric, 3, 1, shorts({ 1 }) });
        entries.push_back({ TagStripOffsets, 4, 1, longs({ 0 }) }); // patched below
        entries.push_back({ TagSamplesPerPixel, 3, 1, shorts({ 1 }) });
        entries.push_back({ TagRowsPerStrip, 4, 1, longs({ raster.Height }) });
        entries.push_back({ TagStripByteCounts, 4, 1, longs({ static_cast<u32>(dataBytes) }) });
        entries.push_back({ TagPlanarConfig, 3, 1, shorts({ 1 }) });
        entries.push_back({ TagSampleFormat, 3, 1, shorts({ SampleFormatFloat }) });
        entries.push_back({ TagModelPixelScale, 12, 3, doubles({ raster.PixelLonDeg, raster.PixelLatDeg, 0.0 }) });
        entries.push_back({ TagModelTiepoint, 12, 6, doubles({ 0.0, 0.0, 0.0, raster.OriginLonDeg, raster.OriginLatDeg, 0.0 }) });
        entries.push_back({ TagGeoKeyDirectory, 3, static_cast<u32>(keyDirectory.size()), keyPayload });
        if (!noDataText.empty())
        {
            std::vector<u8> text(noDataText.begin(), noDataText.end());
            text.push_back(0);
            entries.push_back({ TagGdalNoData, 2, static_cast<u32>(text.size()), text });
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b)
                  { return a.Tag < b.Tag; });

        // Header, IFD, out-of-line values, then the pixels on a 4-byte boundary.
        const u32 ifdOffset = 8;
        const u32 ifdSize = 2 + 12 * static_cast<u32>(entries.size()) + 4;
        u32 extraCursor = ifdOffset + ifdSize;
        std::vector<u32> valueOffsets(entries.size(), 0);
        for (sizet i = 0; i < entries.size(); ++i)
        {
            if (entries[i].Payload.size() > 4)
            {
                extraCursor += extraCursor & 1u; // word-align each out-of-line value
                valueOffsets[i] = extraCursor;
                extraCursor += static_cast<u32>(entries[i].Payload.size());
            }
        }
        const u32 dataOffset = (extraCursor + 3u) & ~3u;
        for (auto& e : entries)
        {
            if (e.Tag == TagStripOffsets)
                e.Payload = longs({ dataOffset });
        }

        out.reserve(static_cast<sizet>(dataOffset + dataBytes));
        out.push_back('I');
        out.push_back('I');
        put16(42);
        put32(ifdOffset);
        put16(static_cast<u16>(entries.size()));
        for (sizet i = 0; i < entries.size(); ++i)
        {
            const auto& e = entries[i];
            put16(e.Tag);
            put16(e.Type);
            put32(e.Count);
            if (e.Payload.size() <= 4)
            {
                for (sizet b = 0; b < 4; ++b)
                    out.push_back(b < e.Payload.size() ? e.Payload[b] : u8{ 0 });
            }
            else
            {
                put32(valueOffsets[i]);
            }
        }
        put32(0); // no further IFD
        for (sizet i = 0; i < entries.size(); ++i)
        {
            if (entries[i].Payload.size() > 4)
            {
                out.resize(valueOffsets[i], 0);
                out.insert(out.end(), entries[i].Payload.begin(), entries[i].Payload.end());
            }
        }
        out.resize(dataOffset, 0);
        for (f32 v : raster.Samples)
            put32(std::bit_cast<u32>(v));

        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file || !file.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size())))
            return Fail(outError, std::format("cannot write '{}'", path.string()));
        return true;
    }
} // namespace OloEngine
