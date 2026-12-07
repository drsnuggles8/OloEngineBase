#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Import/GeoTiff.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Math/Math.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <string>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <string_view>

namespace OloEngine
{
    namespace
    {
        // Every value the reader takes from a file, and its rule, is listed in
        // docs/guides/geotiff-reader-inventory.md; the inventory's ids (F1,
        // I3, G12, ...) name the checks below, and ElevationImport.ReaderInventory
        // tests each.
        constexpr u16 TagNewSubfileType = 254;
        constexpr u16 TagSubfileType = 255;
        constexpr u16 TagWidth = 256;
        constexpr u16 TagHeight = 257;
        constexpr u16 TagBitsPerSample = 258;
        constexpr u16 TagCompression = 259;
        constexpr u16 TagPhotometric = 262;
        constexpr u16 TagFillOrder = 266;
        constexpr u16 TagStripOffsets = 273;
        constexpr u16 TagOrientation = 274;
        constexpr u16 TagSamplesPerPixel = 277;
        constexpr u16 TagRowsPerStrip = 278;
        constexpr u16 TagStripByteCounts = 279;
        constexpr u16 TagPlanarConfig = 284;
        constexpr u16 TagPredictor = 317;
        constexpr u16 TagTileWidth = 322;
        constexpr u16 TagTileLength = 323;
        constexpr u16 TagTileOffsets = 324;
        constexpr u16 TagTileByteCounts = 325;
        constexpr u16 TagExtraSamples = 338;
        constexpr u16 TagSampleFormat = 339;
        constexpr u16 TagModelPixelScale = 33550;
        constexpr u16 TagModelTiepoint = 33922;
        constexpr u16 TagModelTransformation = 34264;
        constexpr u16 TagGeoKeyDirectory = 34735;
        constexpr u16 TagGeoDoubleParams = 34736;
        constexpr u16 TagGdalMetadata = 42112;
        constexpr u16 TagGdalNoData = 42113;

        constexpr u16 KeyModelType = 1024;
        constexpr u16 KeyRasterType = 1025;
        constexpr u16 KeyCitation = 1026;
        constexpr u16 KeyGeographicType = 2048;
        constexpr u16 KeyGeogCitation = 2049;
        constexpr u16 KeyGeodeticDatum = 2050;
        constexpr u16 KeyPrimeMeridian = 2051;
        constexpr u16 KeyGeogLinearUnits = 2052;
        constexpr u16 KeyGeogAngularUnits = 2054;
        constexpr u16 KeyEllipsoid = 2056;
        constexpr u16 KeySemiMajorAxis = 2057;
        constexpr u16 KeySemiMinorAxis = 2058;
        constexpr u16 KeyInvFlattening = 2059;
        constexpr u16 KeyPrimeMeridianLong = 2061;
        constexpr u16 KeyVertical = 4096; // VerticalGeoKey (VerticalCSTypeGeoKey in GeoTIFF 1.0)
        constexpr u16 KeyVerticalCitation = 4097;
        constexpr u16 KeyVerticalDatum = 4098;
        constexpr u16 KeyVerticalUnits = 4099; // VerticalUnitsGeoKey

        constexpr u16 ModelTypeGeographic = 2;
        constexpr u16 RasterPixelIsArea = 1;
        constexpr u16 RasterPixelIsPoint = 2;
        constexpr u16 EpsgWgs84 = 4326;
        constexpr u16 AngularUnitDegree = 9102;
        constexpr u16 LinearUnitMetre = 9001;
        constexpr u16 UserDefined = 32767;

        // Vertical CRSs whose heights are metres: EGM2008 (GLO-30's), EGM96,
        // mean sea level, NAVD88 in metres. Any other is refused rather than
        // guessed: NAVD88 in US survey feet (6360) would read 3.28x too high.
        [[nodiscard]] bool IsMetreVerticalCrs(u64 code)
        {
            return code == 3855 || code == 5773 || code == 5714 || code == 5703;
        }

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
        constexpr u64 MaxSamples = GeoTiffMaxSamples;

        // One IFD entry's values. TIFF stores a value either inline or at an
        // offset; this holds whichever. `Unsigned` carries the value only when
        // the entry is an integer type and every element is non-negative: a
        // size, count, offset or enum read from a FLOAT, a RATIONAL or a
        // negative SLONG is refused, never cast (casting NaN or -1 to an
        // unsigned type is undefined behaviour).
        struct TagValue
        {
            TArray<f64> Numbers;
            TArray<u64> Unsigned;
            bool AllUnsigned = true;
            bool IsText = false; // an ASCII entry
            u16 Type = 0;        // the TIFF field type
            FString Text;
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
                out.Text = FString(std::string_view(reinterpret_cast<const char*>(text.data()), static_cast<sizet>(end - text.begin())));
                out.AllUnsigned = false;
                out.IsText = true;
                return true;
            }
            out.Numbers.Reserve(static_cast<TArray<f64>::SizeType>(count));
            const auto integer = [&out](i64 v)
            {
                out.Numbers.Add(static_cast<f64>(v));
                if (v < 0)
                    out.AllUnsigned = false;
                else
                    out.Unsigned.Add(static_cast<u64>(v));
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
                        out.Numbers.Add(std::bit_cast<f32>(in.U32(p)));
                        out.AllUnsigned = false;
                        break;
                    case 12:
                        out.Numbers.Add(std::bit_cast<f64>(in.U64(p)));
                        out.AllUnsigned = false;
                        break;
                    case 5:
                    case 10:
                    {
                        const u32 rawNum = in.U32(p);
                        const u32 rawDen = in.U32(p + 4);
                        const f64 num = type == 5 ? f64(rawNum) : f64(static_cast<i32>(rawNum));
                        const f64 den = type == 5 ? f64(rawDen) : f64(static_cast<i32>(rawDen));
                        out.Numbers.Add(rawDen == 0 ? std::numeric_limits<f64>::quiet_NaN() : num / den);
                        out.AllUnsigned = false;
                        break;
                    }
                    default:
                        return false;
                }
            }
            return true;
        }

        // The types a size, count, offset or enum may use (TIFF 6.0): BYTE,
        // SHORT and LONG.
        [[nodiscard]] bool IsIntegerType(u16 type)
        {
            return type == 1 || type == 3 || type == 4;
        }

        [[nodiscard]] bool FailTiff(FString& outError, std::string_view message)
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
                    return FailTiff(outError, std::format("required tag {} is missing", tag));
                out = *fallback;
                return true;
            }
            const TagValue& v = it->second;
            if (!IsIntegerType(v.Type) || !v.AllUnsigned || v.Unsigned.IsEmpty() || v.Unsigned[0] > max)
                return FailTiff(outError, std::format("tag {} is not an unsigned integer up to {}", tag, max));
            out = v.Unsigned[0];
            return true;
        }

        // Every element of a structural array tag (strip / tile offsets and
        // byte counts, the GeoKey directory), refused like Structural().
        [[nodiscard]] const TArray<u64>* StructuralArray(const TagMap& tags, u16 tag, FString& outError)
        {
            const auto it = tags.find(tag);
            if (it == tags.end() || !IsIntegerType(it->second.Type) || !it->second.AllUnsigned || it->second.Unsigned.IsEmpty())
            {
                (void)FailTiff(outError, std::format("tag {} is missing or not a list of unsigned integers", tag));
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
                TArray<u8> planes;
                planes.SetNumUninitialized(static_cast<TArray<u8>::SizeType>(rowBytes));
                std::memcpy(planes.GetData(), row, rowBytes);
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
        outRaster = GeoRaster{}; // empty on any failure, as the span overload leaves it
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
        {
            return FailTiff(outError, std::format("cannot open '{}'", path.string()));
        }
        const std::streamoff size = file.tellg();
        if (size <= 0)
        {
            return FailTiff(outError, std::format("'{}' is empty", path.string()));
        }
        if (size > std::numeric_limits<i32>::max())
        {
            return FailTiff(outError, std::format("'{}' is larger than 2 GiB", path.string()));
        }
        // The fixed header first: a file that is not a classic TIFF is refused
        // before its bytes are read into memory.
        {
            std::array<u8, 8> header{};
            file.seekg(0);
            if (size < 8 || !file.read(reinterpret_cast<char*>(header.data()), 8))
                return FailTiff(outError, std::format("'{}': not a TIFF (shorter than its header)", path.string()));
            const bool little = header[0] == 'I' && header[1] == 'I';
            const bool big = header[0] == 'M' && header[1] == 'M';
            const u16 magic = little ? static_cast<u16>(header[2] | (header[3] << 8)) : static_cast<u16>((header[2] << 8) | header[3]);
            if (!little && !big)
                return FailTiff(outError, std::format("'{}': not a TIFF (no byte-order mark)", path.string()));
            if (magic != 42)
                return FailTiff(outError, std::format("'{}': {}", path.string(),
                                                      magic == 43 ? std::string("BigTIFF is not supported")
                                                                  : std::format("not a TIFF (magic {})", magic)));
        }
        TArray<u8> bytes;
        bytes.SetNumUninitialized(static_cast<TArray<u8>::SizeType>(size));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.GetData()), size))
        {
            return FailTiff(outError, std::format("cannot read '{}'", path.string()));
        }
        if (!ReadGeoTiff(std::span<const u8>(bytes.GetData(), static_cast<sizet>(bytes.Num())), outRaster, outError))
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
            u64 SampleBudget = 0; // the caller's sample ceiling: bounds the raster AND each tile
            const TArray<u64>* Offsets = nullptr;
            const TArray<u64>* Counts = nullptr;
        };

        [[nodiscard]] u64 RoundUp16(u64 v)
        {
            return (v + 15) / 16 * 16;
        }

        // An image smaller than one tile may still use tiles up to this side
        // (GDAL writes 256 x 256 tiles by default even for a tiny raster),
        // and its tile area up to this side squared (1 MiB of Float32), so a
        // tiny file cannot buy a large decode buffer.
        constexpr u64 MaxPaddedTileSide = 512;

        // Every tag of the first IFD is read (and checked), ignored (metadata
        // that cannot change what a sample means, never parsed) or refused
        // (inventory F9 / F10): a tag the reader does not know might.
        enum class TagUse : u8
        {
            Read,
            Ignored,
            Refused,
        };

        [[nodiscard]] TagUse ClassifyTag(u16 tag)
        {
            switch (tag)
            {
                case TagNewSubfileType:
                case TagSubfileType:
                case TagPhotometric:
                case TagFillOrder:
                case TagOrientation:
                case TagExtraSamples:
                case TagGeoDoubleParams:
                case TagWidth:
                case TagHeight:
                case TagBitsPerSample:
                case TagCompression:
                case TagStripOffsets:
                case TagSamplesPerPixel:
                case TagRowsPerStrip:
                case TagStripByteCounts:
                case TagPlanarConfig:
                case TagPredictor:
                case TagTileWidth:
                case TagTileLength:
                case TagTileOffsets:
                case TagTileByteCounts:
                case TagSampleFormat:
                case TagModelPixelScale:
                case TagModelTiepoint:
                case TagModelTransformation:
                case TagGeoKeyDirectory:
                case TagGdalMetadata:
                case TagGdalNoData:
                    return TagUse::Read;
                case 269:   // DocumentName
                case 270:   // ImageDescription
                case 271:   // Make
                case 272:   // Model
                case 280:   // MinSampleValue
                case 281:   // MaxSampleValue
                case 282:   // XResolution
                case 283:   // YResolution
                case 285:   // PageName
                case 296:   // ResolutionUnit
                case 305:   // Software
                case 306:   // DateTime
                case 315:   // Artist
                case 316:   // HostComputer
                case 340:   // SMinSampleValue
                case 341:   // SMaxSampleValue
                case 33432: // Copyright
                case 34737: // GeoAsciiParams: only citations point into it
                    return TagUse::Ignored;
                default:
                    return TagUse::Refused;
            }
        }

        // The most values a used tag may declare, checked BEFORE its values
        // are decoded: a width tag holding 32 MiB of BYTEs, or several tags
        // pointing at the same bytes, would otherwise allocate long before
        // any range check reads them.
        [[nodiscard]] u64 MaxValueCount(u16 tag)
        {
            switch (tag)
            {
                case TagStripOffsets:
                case TagStripByteCounts:
                case TagTileOffsets:
                case TagTileByteCounts:
                    return u64{ 1 } << 20; // a million blocks: 8 MiB each as u64
                case TagGeoKeyDirectory:
                    return 4 + 4 * 1024;
                case TagModelTiepoint:
                    return 6 * 16; // room to say "only one" below, not to decode a flood
                case TagModelTransformation:
                    return 16;
                case TagModelPixelScale:
                    return 3;
                case TagGeoDoubleParams:
                    return 64;
                case TagGdalMetadata:
                    return 1u << 16; // XML text
                case TagExtraSamples:
                case TagGdalNoData:
                    return 128;
                case TagBitsPerSample:
                case TagSampleFormat:
                    return 1; // one per sample, and one band
                default:
                    return 1;
            }
        }

        [[nodiscard]] bool ParseFirstIfd(const ByteReader& in, TagMap& tags, FString& outError)
        {
            const u16 magic = in.U16(2);
            if (magic == 43)
                return FailTiff(outError, "BigTIFF is not supported");
            if (magic != 42)
                return FailTiff(outError, std::format("not a TIFF (magic {})", magic));

            const u64 ifd = in.U32(4);
            if (!in.Has(ifd, 2))
                return FailTiff(outError, "first IFD lies past the end of the file");
            const u16 entryCount = in.U16(ifd);
            if (!in.Has(ifd + 2, u64{ entryCount } * 12))
                return FailTiff(outError, "first IFD runs past the end of the file");

            for (u16 e = 0; e < entryCount; ++e)
            {
                const u64 entry = ifd + 2 + u64{ e } * 12;
                const u16 tag = in.U16(entry);
                const u16 type = in.U16(entry + 2);
                const u32 count = in.U32(entry + 4);
                const u32 size = TypeSize(type);
                // Only the tags this reader reads are materialised, so a file
                // cannot spend memory on metadata it never reads; ignored
                // ones are skipped unread, any other is refused. A read tag
                // of an unknown type is an error, not "absent": a default
                // would misread the file.
                const TagUse use = ClassifyTag(tag);
                if (use == TagUse::Refused)
                    return FailTiff(outError, std::format("tag {} is not supported (not in the reader's inventory)", tag));
                if (use == TagUse::Ignored)
                    continue;
                if (size == 0)
                    return FailTiff(outError, std::format("tag {} has an unknown field type {}", tag, type));
                if (tags.contains(tag))
                    return FailTiff(outError, std::format("tag {} appears twice", tag));
                if (u64{ count } > MaxValueCount(tag))
                    return FailTiff(outError, std::format("tag {} declares {} values, more than the {} it may hold", tag,
                                                          count, MaxValueCount(tag)));
                const u64 total = u64{ size } * count;
                const u64 at = total <= 4 ? entry + 8 : in.U32(entry + 8);
                if (!in.Has(at, total))
                    return FailTiff(outError, std::format("tag {} runs past the end of the file", tag));
                TagValue value;
                value.Type = type;
                if (!ReadTagValue(in, type, count, at, value))
                    return FailTiff(outError, std::format("tag {} has an unreadable type {}", tag, type));
                tags.emplace(tag, std::move(value));
            }
            return true;
        }

        [[nodiscard]] bool ReadSampleEncoding(const TagMap& tags, PixelLayout& p, u64 maxSamples, FString& outError)
        {
            u64 width = 0;
            u64 height = 0;
            u64 bits = 0;
            u64 format = 0;
            u64 compression = 0;
            u64 predictor = 0;
            u64 samplesPerPixel = 0;
            u64 planar = 0;
            u64 photometric = 0;
            u64 newSubfile = 0;
            u64 subfile = 0;
            u64 fillOrder = 0;
            u64 orientation = 0;
            constexpr u64 U16Max = std::numeric_limits<u16>::max();
            constexpr u64 U32Max = std::numeric_limits<u32>::max();
            if (!Structural(tags, TagWidth, std::nullopt, U32Max, width, outError) ||
                !Structural(tags, TagHeight, std::nullopt, U32Max, height, outError) ||
                !Structural(tags, TagBitsPerSample, 1, U16Max, bits, outError) ||
                !Structural(tags, TagSampleFormat, SampleFormatUInt, U16Max, format, outError) ||
                !Structural(tags, TagCompression, CompressionNone, U16Max, compression, outError) ||
                !Structural(tags, TagPredictor, PredictorNone, U16Max, predictor, outError) ||
                !Structural(tags, TagSamplesPerPixel, 1, U16Max, samplesPerPixel, outError) ||
                !Structural(tags, TagPlanarConfig, 1, U16Max, planar, outError) ||
                !Structural(tags, TagPhotometric, 1, U16Max, photometric, outError) ||
                !Structural(tags, TagNewSubfileType, 0, U32Max, newSubfile, outError) ||
                !Structural(tags, TagSubfileType, 1, U16Max, subfile, outError) ||
                !Structural(tags, TagFillOrder, 1, U16Max, fillOrder, outError) ||
                !Structural(tags, TagOrientation, 1, U16Max, orientation, outError))
                return false;
            // A palette, RGB or other interpretation is not an elevation band.
            // BlackIsZero; WhiteIsZero (0) inverts an integer sample's meaning.
            if (photometric != 1)
                return FailTiff(outError, std::format("photometric interpretation {} is not BlackIsZero (1)", photometric));
            // The first image must be the full-resolution raster, not an
            // overview, a page of a multi-page file or a mask.
            if (newSubfile != 0 || subfile != 1)
                return FailTiff(outError, "the first image is not the full-resolution raster (NewSubfileType / SubfileType)");
            if (fillOrder != 1)
                return FailTiff(outError, std::format("fill order {} is not supported", fillOrder));
            // Any other orientation flips or rotates the raster against its
            // georeferencing.
            if (orientation != 1)
                return FailTiff(outError, std::format("orientation {} is not supported (only top-left)", orientation));
            if (tags.contains(TagExtraSamples))
                return FailTiff(outError, "extra samples are not supported");
            if (width == 0 || height == 0 || width * height > maxSamples)
                return FailTiff(outError, std::format("unsupported image size {}x{}", width, height));
            if (samplesPerPixel != 1)
                return FailTiff(outError, "only single-band rasters are supported");
            if (planar != 1)
                return FailTiff(outError, "only chunky (contiguous) planar configuration is supported");

            const bool float32 = format == SampleFormatFloat && bits == 32;
            const bool int16 = (format == SampleFormatInt || format == SampleFormatUInt) && bits == 16;
            if (!float32 && !int16)
                return FailTiff(outError, std::format("unsupported samples: format {} at {} bits (Float32, Int16 and UInt16 "
                                                      "are read)",
                                                      format, bits));
            if (compression != CompressionNone && compression != CompressionDeflate &&
                compression != CompressionDeflateLegacy)
                return FailTiff(outError, std::format("unsupported compression {} (none and DEFLATE are read)", compression));
            if (predictor != PredictorNone && predictor != PredictorHorizontal && predictor != PredictorFloatingPoint)
                return FailTiff(outError, std::format("unsupported predictor {}", predictor));
            if (predictor == PredictorFloatingPoint && !float32)
                return FailTiff(outError, "the floating-point predictor on integer samples is malformed");

            p.Width = width;
            p.Height = height;
            p.Bits = static_cast<u32>(bits);
            p.BytesPerSample = static_cast<u32>(bits / 8);
            p.SampleFormat = static_cast<u16>(format);
            p.Compression = static_cast<u16>(compression);
            p.Predictor = static_cast<u16>(predictor);
            // DEFLATE expands at most ~1032:1.
            p.MaxExpansion = p.Compression == CompressionNone ? 1 : 1100;
            p.SampleBudget = maxSamples;
            return true;
        }

        [[nodiscard]] bool ReadBlockLayout(const TagMap& tags, const ByteReader& in, PixelLayout& p, FString& outError)
        {
            // Exactly one storage layout (inventory B9): with both, which one
            // holds the elevations would be the reader's guess.
            const bool anyTile = tags.contains(TagTileWidth) || tags.contains(TagTileLength) ||
                                 tags.contains(TagTileOffsets) || tags.contains(TagTileByteCounts);
            const bool anyStrip = tags.contains(TagStripOffsets) || tags.contains(TagStripByteCounts) ||
                                  tags.contains(TagRowsPerStrip);
            if (anyTile && anyStrip)
                return FailTiff(outError, "the file declares both a strip and a tile layout");
            p.Tiled = tags.contains(TagTileWidth);
            u16 offsetsTag = TagStripOffsets;
            u16 countsTag = TagStripByteCounts;
            if (p.Tiled)
            {
                // A tile side up to the image rounded up to 16, or up to 512
                // for an image smaller than that (GDAL's default 256 x 256
                // tiles on a small raster are valid, padded TIFF).
                if (!Structural(tags, TagTileWidth, std::nullopt, std::max(RoundUp16(p.Width), MaxPaddedTileSide), p.BlockW,
                                outError) ||
                    !Structural(tags, TagTileLength, std::nullopt, std::max(RoundUp16(p.Height), MaxPaddedTileSide), p.BlockH,
                                outError))
                    return false;
                // TIFF 6.0 asks for multiples of 16, but GDAL and libtiff read
                // other sizes with a warning, so only the memory bounds refuse:
                // the side bound above, and an area no larger than the image's
                // own (rounded up to 16, or 512 x 512 for a small image) and
                // under its sample ceiling.
                const u64 paddedArea = std::max(RoundUp16(p.Width) * RoundUp16(p.Height), MaxPaddedTileSide * MaxPaddedTileSide);
                if (p.BlockW == 0 || p.BlockH == 0 || p.BlockW * p.BlockH > p.SampleBudget || p.BlockW * p.BlockH > paddedArea)
                    return FailTiff(outError, std::format("malformed tile size {}x{}", p.BlockW, p.BlockH));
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
                    return FailTiff(outError, "RowsPerStrip is zero");
            }
            p.Offsets = StructuralArray(tags, offsetsTag, outError);
            p.Counts = StructuralArray(tags, countsTag, outError);
            if (p.Offsets == nullptr || p.Counts == nullptr)
                return false;
            p.Across = (p.Width + p.BlockW - 1) / p.BlockW;
            p.Down = (p.Height + p.BlockH - 1) / p.BlockH;
            const u64 blocks = p.Across * p.Down;
            if (static_cast<u64>(p.Offsets->Num()) < blocks || static_cast<u64>(p.Counts->Num()) < blocks)
                return FailTiff(outError, "fewer strip / tile offsets than the image needs");

            // Every block must lie inside the file, and together they must be
            // able to hold the image before anything is allocated: a corrupt
            // header cannot buy a gigabyte with ten bytes.
            // Each block on its own, too: one short block must not hide behind
            // another's surplus until the raster is already allocated.
            u64 declaredBytes = 0;
            u64 decodedBytes = 0;
            for (u64 index = 0; index < blocks; ++index)
            {
                const u64 count = (*p.Counts)[index];
                if (!in.Has((*p.Offsets)[index], count))
                    return FailTiff(outError, std::format("block {} lies past the end of the file", index));
                const u64 by = index / p.Across;
                // A strip at the bottom may be short; a tile is always full size.
                const u64 rowsHere = p.Tiled ? p.BlockH : std::min(p.BlockH, p.Height - by * p.BlockH);
                const u64 expected = rowsHere * p.BlockW * p.BytesPerSample;
                if (count * p.MaxExpansion < expected)
                    return FailTiff(outError, std::format("block {} holds {} bytes, too few for {} decoded", index, count,
                                                          expected));
                declaredBytes += count;
                decodedBytes += expected;
            }
            if (declaredBytes * p.MaxExpansion < p.Width * p.Height * p.BytesPerSample)
                return FailTiff(outError, std::format("the image's blocks hold {} bytes, too few for {}x{} samples",
                                                      declaredBytes, p.Width, p.Height));
            // The decode work across all blocks: tiles padded past the image
            // edge may cost at most twice the image (a GLO-30 tile's 1024
            // tiles over 3600 posts cost 1.3x), or a 512 x 512 tile for a
            // tiny image. A one-column image in 512-wide tiles would decode
            // 512 times its samples.
            const u64 workBudget = std::max(2 * p.Width * p.Height, MaxPaddedTileSide * MaxPaddedTileSide) * p.BytesPerSample;
            if (decodedBytes > workBudget)
                return FailTiff(outError, std::format("the blocks decode {} bytes for a {}x{} image", decodedBytes, p.Width,
                                                      p.Height));
            return true;
        }

        [[nodiscard]] bool ReadGeoKeys(const TagMap& tags, std::unordered_map<u16, u64>& keys, FString& outError)
        {
            std::unordered_map<u16, f64> doubles;
            if (const auto params = tags.find(TagGeoDoubleParams); params != tags.end() && params->second.Type != 12)
                return FailTiff(outError, "GeoDoubleParams must be DOUBLE");
            const TArray<u64>* dir = StructuralArray(tags, TagGeoKeyDirectory, outError);
            // SHORT only: a LONG directory's key 66560 would narrow to 1024.
            if (dir == nullptr || tags.at(TagGeoKeyDirectory).Type != 3)
                return FailTiff(outError, "no SHORT GeoKeyDirectory: the raster's coordinate system is unknown");
            if (dir->Num() < 4)
                return FailTiff(outError, "malformed GeoKeyDirectory");
            // GeoTIFF 1.0 (1.1.0) or 1.1 (1.1.1); a later revision may change
            // what a key means.
            if ((*dir)[0] != 1 || (*dir)[1] != 1 || (*dir)[2] > 1)
                return FailTiff(outError, std::format("GeoKeyDirectory version {}.{}.{} is not 1.1.0 or 1.1.1", (*dir)[0],
                                                      (*dir)[1], (*dir)[2]));
            const u64 count = (*dir)[3];
            if ((static_cast<u64>(dir->Num()) - 4) / 4 < count)
                return FailTiff(outError, "GeoKeyDirectory is shorter than its key count");
            for (u64 k = 0; k < count; ++k)
            {
                const auto at = static_cast<sizet>(4 + 4 * k);
                const auto key = static_cast<u16>((*dir)[at]);
                if (keys.contains(key))
                    // A second PixelIsArea after a PixelIsPoint would move the
                    // grid by half a post depending on the order.
                    return FailTiff(outError, std::format("GeoKey {} appears twice", key));
                const u64 location = (*dir)[at + 1];
                const u64 valueCount = (*dir)[at + 2];
                const u64 value = (*dir)[at + 3];
                switch (key)
                {
                    case KeyModelType:
                    case KeyRasterType:
                    case KeyGeographicType:
                    case KeyGeodeticDatum:
                    case KeyPrimeMeridian:
                    case KeyGeogLinearUnits:
                    case KeyGeogAngularUnits:
                    case KeyEllipsoid:
                    case KeyVertical:
                    case KeyVerticalDatum:
                    case KeyVerticalUnits:
                        // SHORT keys a conforming file stores inline, one
                        // value each; a default for a misplaced one could
                        // shift the grid by half a post.
                        if (location != 0 || valueCount != 1)
                            return FailTiff(outError, std::format("GeoKey {} must be one inline value", key));
                        keys[key] = value;
                        break;
                    case KeySemiMajorAxis:
                    case KeySemiMinorAxis:
                    case KeyInvFlattening:
                    case KeyPrimeMeridianLong:
                    {
                        // One DOUBLE in GeoDoubleParams; checked against WGS 84 below.
                        const auto params = tags.find(TagGeoDoubleParams);
                        if (location != TagGeoDoubleParams || valueCount != 1 || params == tags.end() ||
                            params->second.Type != 12 || value >= static_cast<u64>(params->second.Numbers.Num()))
                            return FailTiff(outError, std::format("GeoKey {} must be one value in GeoDoubleParams", key));
                        doubles[key] = params->second.Numbers[static_cast<TArray<f64>::SizeType>(value)];
                        keys[key] = 0; // present
                        break;
                    }
                    case KeyCitation:
                    case KeyGeogCitation:
                    case KeyVerticalCitation:
                        keys[key] = 0; // text for people; not read
                        break;
                    default:
                        return FailTiff(outError, std::format("GeoKey {} is not supported (not in the reader's inventory)", key));
                }
            }
            const auto key = [&keys](u16 id) -> std::optional<u64>
            {
                const auto it = keys.find(id);
                return it == keys.end() ? std::nullopt : std::optional<u64>(it->second);
            };
            if (key(KeyModelType) != std::optional<u64>(ModelTypeGeographic))
                return FailTiff(outError, "only geographic (latitude / longitude) rasters are supported; reproject a "
                                          "projected DEM to EPSG:4326 first");
            if (key(KeyGeographicType) != std::optional<u64>(EpsgWgs84))
                return FailTiff(outError, "only WGS 84 (EPSG:4326) geographic rasters are supported");
            if (const auto units = key(KeyGeogAngularUnits); units.has_value() && *units != AngularUnitDegree)
                return FailTiff(outError, "only angular units of degrees are supported");
            // EPSG:4326 already fixes its datum, ellipsoid and prime meridian;
            // a file may restate them, but only with WGS 84's values.
            for (const auto& [id, wgs84] : { std::pair<u16, u64>{ KeyGeodeticDatum, 6326 }, { KeyPrimeMeridian, 8901 }, { KeyGeogLinearUnits, LinearUnitMetre }, { KeyEllipsoid, 7030 } })
            {
                if (const auto stated = key(id); stated.has_value() && *stated != wgs84)
                    return FailTiff(outError, std::format("GeoKey {} = {} contradicts WGS 84 (EPSG:4326)", id, *stated));
            }
            for (const auto& [id, wgs84, tolerance] :
                 { std::tuple<u16, f64, f64>{ KeySemiMajorAxis, 6378137.0, 1.0e-6 },
                   { KeySemiMinorAxis, 6356752.314245179, 1.0e-3 },
                   { KeyInvFlattening, 298.257223563, 1.0e-9 },
                   { KeyPrimeMeridianLong, 0.0, 1.0e-12 } })
            {
                if (const auto it = doubles.find(id); it != doubles.end() && !(std::abs(it->second - wgs84) <= tolerance))
                    return FailTiff(outError, std::format("GeoKey {} = {} contradicts WGS 84 (EPSG:4326)", id, it->second));
            }
            const u64 rasterType = key(KeyRasterType).value_or(RasterPixelIsArea);
            if (rasterType != RasterPixelIsArea && rasterType != RasterPixelIsPoint)
                return FailTiff(outError, std::format("unknown raster type {}", rasterType));
            // Samples are read as metres: a declared vertical unit or vertical
            // CRS must say so. A file without vertical keys (GLO-30) is metres.
            const std::optional<u64> verticalUnits = key(KeyVerticalUnits);
            if (verticalUnits.has_value() && *verticalUnits != LinearUnitMetre)
                return FailTiff(outError, std::format("vertical unit {} is not metres (EPSG 9001)", *verticalUnits));
            // A vertical datum alone says nothing about units; with a vertical
            // CRS, the CRS (checked next) decides.
            if (key(KeyVerticalDatum).has_value() && !key(KeyVertical).has_value())
                return FailTiff(outError, "a VerticalDatum without a VerticalGeoKey is not supported");
            if (const auto vertical = key(KeyVertical); vertical.has_value())
            {
                const bool userDefinedInMetres = *vertical == UserDefined && verticalUnits.has_value();
                if (!IsMetreVerticalCrs(*vertical) && !userDefinedInMetres)
                    return FailTiff(outError,
                                    std::format("vertical CRS {} is not one whose heights are known to be metres", *vertical));
            }
            return true;
        }

        [[nodiscard]] bool ReadGeoreference(const TagMap& tags, GeoRaster& out, FString& outError)
        {
            if (tags.contains(TagModelTransformation))
                return FailTiff(outError, "a ModelTransformation (rotated or sheared raster) is not supported");
            const auto scaleIt = tags.find(TagModelPixelScale);
            const auto tieIt = tags.find(TagModelTiepoint);
            if (scaleIt == tags.end() || tieIt == tags.end() || scaleIt->second.Numbers.Num() < 2 ||
                tieIt->second.Numbers.Num() < 6)
                return FailTiff(outError, "no ModelPixelScale / ModelTiepoint: the raster is not georeferenced");
            if (tieIt->second.Numbers.Num() != 6)
                // Several tiepoints may disagree with the scale; placing the
                // grid from the first alone would ignore the rest.
                return FailTiff(outError, "only a single ModelTiepoint is supported");
            if (scaleIt->second.Type != 12 || tieIt->second.Type != 12)
                return FailTiff(outError, "ModelPixelScale and ModelTiepoint must be DOUBLE");
            if (scaleIt->second.Numbers.Num() != 3)
                return FailTiff(outError, "ModelPixelScale must hold three values (x, y, z)");
            std::unordered_map<u16, u64> keys;
            if (!ReadGeoKeys(tags, keys, outError))
                return false;

            const auto& scale = scaleIt->second.Numbers;
            const auto& tie = tieIt->second.Numbers;
            if (!std::isfinite(scale[0]) || !std::isfinite(scale[1]) || !(scale[0] > 0.0) || !(scale[1] > 0.0))
                return FailTiff(outError, "ModelPixelScale must be positive (a north-up raster)");
            for (TArray<f64>::SizeType i = 0; i < 6; ++i)
            {
                if (!std::isfinite(tie[i]))
                    return FailTiff(outError, "ModelTiepoint is not finite");
            }
            // A vertical mapping (ScaleZ, or a tiepoint raster K / model Z)
            // would turn stored values into elevations the importer never
            // applies; only the no-mapping convention (ScaleZ 0, or 1 as
            // identity, with K = Z = 0) is read.
            const auto isZero = [](f64 v)
            { return std::fpclassify(v) == FP_ZERO; };
            const f64 scaleZ = scale.Num() > 2 ? scale[2] : 0.0;
            if (!(isZero(scaleZ) || Math::BitwiseEqual(scaleZ, 1.0)) || !isZero(tie[2]) || !isZero(tie[5]))
                return FailTiff(outError, "a vertical (ScaleZ / tiepoint Z) mapping is not supported");
            out.OriginLonDeg = tie[3] - tie[0] * scale[0];
            out.OriginLatDeg = tie[4] + tie[1] * scale[1];
            const auto rasterType = keys.find(KeyRasterType);
            if (rasterType == keys.end() || rasterType->second == RasterPixelIsArea)
            {
                // A PixelIsArea tiepoint names the pixel's corner; keep centres.
                out.OriginLonDeg += 0.5 * scale[0];
                out.OriginLatDeg -= 0.5 * scale[1];
            }
            // Finite operands can still overflow (a 1e308 scale times a column).
            if (!std::isfinite(out.OriginLonDeg) || !std::isfinite(out.OriginLatDeg))
                return FailTiff(outError, "the raster's origin is not finite");
            out.PixelLonDeg = scale[0];
            out.PixelLatDeg = scale[1];
            return true;
        }

        [[nodiscard]] std::string_view TrimXml(std::string_view v)
        {
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n'))
                v.remove_prefix(1);
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n'))
                v.remove_suffix(1);
            return v;
        }

        [[nodiscard]] std::string LowerAscii(std::string_view v)
        {
            std::string out(v);
            std::ranges::transform(out, out.begin(), [](char c)
                                   { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            return out;
        }

        // XML text with its references decoded (&amp; &lt; &gt; &quot; &apos;
        // and &#N; / &#xH; for ASCII), as GDAL's parser decodes them. False for
        // a reference it cannot decode, a non-ASCII one, or markup inside the
        // text (CDATA, nested elements): what the reader cannot interpret
        // exactly is refused, not guessed.
        [[nodiscard]] bool DecodeXmlText(std::string_view v, std::string& out)
        {
            out.clear();
            for (sizet i = 0; i < v.size(); ++i)
            {
                if (v[i] == '<')
                    return false;
                if (v[i] != '&')
                {
                    out += v[i];
                    continue;
                }
                const sizet end = v.find(';', i);
                if (end == std::string_view::npos)
                    return false;
                const std::string_view ref = v.substr(i + 1, end - i - 1);
                if (ref == "amp")
                    out += '&';
                else if (ref == "lt")
                    out += '<';
                else if (ref == "gt")
                    out += '>';
                else if (ref == "quot")
                    out += '"';
                else if (ref == "apos")
                    out += '\'';
                else if (ref.size() > 1 && ref[0] == '#')
                {
                    const bool hex = ref[1] == 'x' || ref[1] == 'X';
                    const std::string_view digits = ref.substr(hex ? 2 : 1);
                    u32 code = 0;
                    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 10);
                    if (digits.empty() || ec != std::errc{} || ptr != digits.data() + digits.size() || code == 0 || code > 127)
                        return false;
                    out += static_cast<char>(code);
                }
                else
                    return false;
                i = end;
            }
            return true;
        }

        // GDAL_METADATA's band items that change what a sample means: a scale
        // must be 1, an offset 0 and a unit type metres (inventory I14). Read
        // as GDAL reads it: <Item> elements and their attribute names match
        // case-insensitively, attribute values and item text have their XML
        // references decoded, and the role compares case-insensitively; an
        // Item that does not parse, or a reference that cannot be decoded, is
        // refused. Other items (statistics, descriptions) are not read.
        [[nodiscard]] bool ReadGdalMetadata(const TagMap& tags, FString& outError)
        {
            const auto it = tags.find(TagGdalMetadata);
            if (it == tags.end())
                return true;
            if (!it->second.IsText)
                return FailTiff(outError, "the GDAL metadata tag is not ASCII");
            // XML comments blanked out first (same length, so offsets hold): an
            // <Item> inside a comment is not an item. An unterminated comment
            // does not parse.
            std::string uncommented(it->second.Text.ToView());
            for (sizet open = uncommented.find("<!--"); open != std::string::npos; open = uncommented.find("<!--", open))
            {
                const sizet close = uncommented.find("-->", open + 4);
                if (close == std::string::npos)
                    return FailTiff(outError, "unreadable GDAL metadata (an unterminated comment)");
                std::fill(uncommented.begin() + static_cast<std::ptrdiff_t>(open),
                          uncommented.begin() + static_cast<std::ptrdiff_t>(close + 3), ' ');
                open = close + 3;
            }
            const std::string_view xml = uncommented;
            const std::string lower = LowerAscii(xml); // same offsets: ASCII
            const auto isSpace = [](char c)
            { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
            const auto unreadable = [&outError]
            { return FailTiff(outError, "unreadable GDAL metadata (an Item element does not parse)"); };
            for (sizet at = lower.find("<item"); at != std::string::npos; at = lower.find("<item", at + 1))
            {
                sizet i = at + 5;
                if (i < xml.size() && !isSpace(xml[i]) && xml[i] != '>' && xml[i] != '/')
                    continue; // <items...>, not an Item
                std::string role;
                std::vector<std::string> names; // an attribute twice (in any case) is refused:
                bool duplicate = false;         // GDAL reads the first, a last-wins reader the last
                bool parsed = false;
                bool selfClosed = false;
                while (i < xml.size())
                {
                    while (i < xml.size() && isSpace(xml[i]))
                        ++i;
                    if (i < xml.size() && xml[i] == '>')
                    {
                        parsed = true;
                        break;
                    }
                    if (i + 1 < xml.size() && xml[i] == '/' && xml[i + 1] == '>')
                    {
                        parsed = true;
                        selfClosed = true;
                        ++i;
                        break;
                    }
                    const sizet nameStart = i;
                    while (i < xml.size() && !isSpace(xml[i]) && xml[i] != '=' && xml[i] != '>' && xml[i] != '/')
                        ++i;
                    const std::string name = LowerAscii(xml.substr(nameStart, i - nameStart));
                    duplicate = duplicate || std::ranges::find(names, name) != names.end();
                    names.push_back(name);
                    while (i < xml.size() && isSpace(xml[i]))
                        ++i;
                    if (name.empty() || i >= xml.size() || xml[i] != '=')
                        break;
                    ++i;
                    while (i < xml.size() && isSpace(xml[i]))
                        ++i;
                    if (i >= xml.size() || (xml[i] != '"' && xml[i] != '\''))
                        break;
                    const char quote = xml[i++];
                    const sizet valueEnd = xml.find(quote, i);
                    if (valueEnd == std::string_view::npos)
                        break;
                    if (name == "role")
                    {
                        std::string decoded;
                        if (!DecodeXmlText(xml.substr(i, valueEnd - i), decoded))
                            return unreadable();
                        role = LowerAscii(TrimXml(decoded));
                    }
                    i = valueEnd + 1;
                }
                if (!parsed || duplicate)
                    return unreadable();
                if (role != "scale" && role != "offset" && role != "unittype")
                    continue;
                std::string decodedValue;
                if (!selfClosed)
                {
                    const sizet close = lower.find("</item>", i);
                    if (close == std::string::npos || !DecodeXmlText(xml.substr(i + 1, close - i - 1), decodedValue))
                        return unreadable();
                }
                const std::string_view value = TrimXml(decodedValue);
                if (role == "unittype")
                {
                    const std::string unit = LowerAscii(value);
                    if (!unit.empty() && unit != "m" && unit != "metre" && unit != "metres" && unit != "meter" && unit != "meters")
                        return FailTiff(outError, std::format("the band's unit '{}' is not metres", value));
                    continue;
                }
                f64 number = 0.0;
                const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), number);
                const bool identity = ec == std::errc{} && end == value.data() + value.size() &&
                                      (role == "scale" ? Math::BitwiseEqual(number, 1.0) : std::fpclassify(number) == FP_ZERO);
                if (!identity)
                    return FailTiff(outError, std::format("a band {} of '{}' is not supported (stored values are read as metres)",
                                                          role, value));
            }
            return true;
        }

        [[nodiscard]] bool ReadNoData(const TagMap& tags, std::optional<f32>& out, FString& outError)
        {
            const auto it = tags.find(TagGdalNoData);
            if (it == tags.end())
                return true;
            if (!it->second.IsText)
                // A numeric entry would read as "no marker" and let a sentinel
                // such as -32767 pass as an elevation.
                return FailTiff(outError, "the GDAL no-data tag is not ASCII");
            FString text;
            for (const char c : it->second.Text.ToView())
            {
                if (c != ' ' && c != '\t')
                    text += c;
            }
            if (text.IsEmpty())
                return true;
            // from_chars' grammar, which the Python reader mirrors: an optional
            // '-' (no '+'), a decimal number, or inf / infinity / nan / nan(...)
            // in any case.
            const std::string_view value = text.ToView();
            f64 parsed = 0.0;
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (ec != std::errc{} || end != value.data() + value.size())
                return FailTiff(outError, std::format("unreadable GDAL no-data value '{}'", value));
            if (std::isnan(parsed))
            {
                out = std::numeric_limits<f32>::quiet_NaN();
                return true;
            }
            // Values that round to float32's largest magnitude are that
            // maximum (tools print it as 3.4028235e+38, a hair above it); at
            // or past the rounding midpoint 2^128 - 2^103 it does not fit.
            // Clamped explicitly: narrowing a double above FLT_MAX is UB.
            constexpr f64 floatMax = static_cast<f64>(std::numeric_limits<f32>::max());
            const f64 midpoint = std::ldexp(1.0, 128) - std::ldexp(1.0, 103);
            // A non-zero marker that would round to a zero float does not fit
            // either (a float subnormal such as 2^-140 is kept); from_chars
            // already refuses (out of range) what overflows or underflows a double.
            const bool tiny = std::fpclassify(parsed) != FP_ZERO &&
                              std::abs(parsed) <= 0.5 * static_cast<f64>(std::numeric_limits<f32>::denorm_min());
            if ((std::isfinite(parsed) && std::abs(parsed) >= midpoint) || tiny)
                return FailTiff(outError, std::format("GDAL no-data value '{}' does not fit a float", value));
            out = std::isfinite(parsed) && std::abs(parsed) > floatMax ? static_cast<f32>(std::copysign(floatMax, parsed))
                                                                       : static_cast<f32>(parsed);
            return true;
        }

        [[nodiscard]] bool DecodeBlocks(std::span<const u8> bytes, bool little, const PixelLayout& p, GeoRaster& out,
                                        FString& outError)
        {
            out.Width = static_cast<u32>(p.Width);
            out.Height = static_cast<u32>(p.Height);
            out.Samples.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(p.Width * p.Height));
            TArray<u8> block;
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
                    return FailTiff(outError, std::format("block {} holds {} bytes, too few for {} decoded", index, count,
                                                          expected));

                block.SetNumZeroed(static_cast<TArray<u8>::SizeType>(expected), EAllowShrinking::No);
                if (p.Compression == CompressionNone)
                {
                    std::memcpy(block.GetData(), bytes.data() + offset, static_cast<sizet>(expected));
                }
                else
                {
                    uLongf produced = static_cast<uLongf>(expected);
                    const int rc = uncompress(block.GetData(), &produced, bytes.data() + offset, static_cast<uLong>(count));
                    if (rc != Z_OK || produced != expected)
                        return FailTiff(outError, std::format("block {} does not inflate to {} bytes (zlib {})", index,
                                                              expected, rc));
                }

                const u64 y0 = by * p.BlockH;
                const u64 x0 = bx * p.BlockW;
                const u64 rowsToCopy = std::min(rowsHere, p.Height - y0);
                const u64 colsToCopy = std::min(p.BlockW, p.Width - x0);
                for (u64 r = 0; r < rowsHere; ++r)
                {
                    u8* row = block.GetData() + r * p.BlockW * p.BytesPerSample;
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

    bool ReadGeoTiff(std::span<const u8> bytes, GeoRaster& outRaster, FString& outError, u64 maxSamples)
    {
        OLO_PROFILE_FUNCTION();
        maxSamples = std::min(maxSamples, MaxSamples);
        outRaster = GeoRaster{};

        if (bytes.size() < 8)
            return FailTiff(outError, "not a TIFF (shorter than its header)");
        const bool little = bytes[0] == 'I' && bytes[1] == 'I';
        if (!little && !(bytes[0] == 'M' && bytes[1] == 'M'))
            return FailTiff(outError, "not a TIFF (no byte-order mark)");

        const ByteReader in(bytes, little);
        TagMap tags;
        PixelLayout layout;
        GeoRaster raster;
        if (!ParseFirstIfd(in, tags, outError) || !ReadSampleEncoding(tags, layout, maxSamples, outError) ||
            !ReadBlockLayout(tags, in, layout, outError) || !ReadGeoreference(tags, raster, outError) ||
            !ReadNoData(tags, raster.NoData, outError) || !ReadGdalMetadata(tags, outError))
            return false;
        // Every post centre is a real latitude (inventory G3): a raster
        // starting at 90.5 N would hand the importer posts past the pole.
        if (raster.OriginLatDeg > 90.0 || raster.OriginLatDeg - static_cast<f64>(layout.Height - 1) * raster.PixelLatDeg < -90.0)
            return FailTiff(outError, "the raster's post centres extend beyond a pole");
        if (!DecodeBlocks(bytes, little, layout, raster, outError))
            return false;
        outRaster = std::move(raster);
        return true;
    }

    bool WriteGeoTiff(const std::filesystem::path& path, const GeoRaster& raster, FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        if (raster.Width == 0 || raster.Height == 0 ||
            static_cast<sizet>(raster.Samples.Num()) != static_cast<sizet>(raster.Width) * raster.Height)
            return FailTiff(outError, "raster has no samples or the wrong number of them");
        // What the reader accepts back: finite positive pixel sizes and a
        // finite origin (so a finite tiepoint).
        if (!std::isfinite(raster.PixelLonDeg) || !std::isfinite(raster.PixelLatDeg) || !(raster.PixelLonDeg > 0.0) ||
            !(raster.PixelLatDeg > 0.0))
            return FailTiff(outError, "pixel size must be finite and positive");
        if (!std::isfinite(raster.OriginLonDeg) || !std::isfinite(raster.OriginLatDeg))
            return FailTiff(outError, "origin must be finite");
        if (raster.OriginLatDeg > 90.0 || raster.OriginLatDeg - static_cast<f64>(raster.Height - 1) * raster.PixelLatDeg < -90.0)
            return FailTiff(outError, "the raster's post centres extend beyond a pole");
        if (static_cast<u64>(raster.Width) * raster.Height > MaxSamples)
            return FailTiff(outError, std::format("{}x{} is more samples than the reader accepts", raster.Width, raster.Height));
        // One strip; the reader and every TIFF reader take any strip height.
        const u64 dataBytes = static_cast<u64>(raster.Samples.Num()) * 4;
        if (dataBytes > static_cast<u64>(std::numeric_limits<i32>::max()) - 4096)
            return FailTiff(outError, "raster too large to write");

        // The fixed tag set, in ascending tag order as TIFF requires. Values
        // over four bytes live after the IFD, in this order: pixel scale (3
        // doubles), tiepoint (6 doubles), GeoKey directory (20 shorts), then
        // the GDAL no-data text when it does not fit inline.
        FString noData;
        if (raster.NoData.has_value())
            // At double precision: float32's largest value printed as a float
            // ("3.4028235e+38") parses as a double above it, which the reader
            // would refuse.
            noData = std::isnan(*raster.NoData) ? FString("nan")
                                                : FString(std::format("{}", static_cast<f64>(*raster.NoData)));
        const u32 noDataBytes = noData.IsEmpty() ? 0u : static_cast<u32>(noData.ToView().size()) + 1u; // with NUL
        const u32 entryCount = noDataBytes == 0 ? 14u : 15u;
        const u32 ifdOffset = 8;
        const u32 scaleAt = ifdOffset + 2 + 12 * entryCount + 4;
        const u32 tieAt = scaleAt + 3 * 8;
        const u32 keysAt = tieAt + 6 * 8;
        const u32 noDataAt = keysAt + 20 * 2;
        const u32 extraEnd = noDataAt + (noDataBytes > 4 ? noDataBytes : 0u);
        const u32 dataAt = (extraEnd + 3u) & ~3u;

        TArray<u8> out;
        out.Reserve(static_cast<TArray<u8>::SizeType>(dataAt + dataBytes));
        const auto put16 = [&out](u16 v)
        {
            out.Add(static_cast<u8>(v & 0xFF));
            out.Add(static_cast<u8>(v >> 8));
        };
        const auto put32 = [&out](u32 v)
        {
            for (u32 b = 0; b < 4; ++b)
                out.Add(static_cast<u8>((v >> (8 * b)) & 0xFF));
        };
        const auto putF64 = [&out](f64 d)
        {
            const u64 v = std::bit_cast<u64>(d);
            for (u32 b = 0; b < 8; ++b)
                out.Add(static_cast<u8>((v >> (8 * b)) & 0xFF));
        };
        // An entry whose value fits in its four bytes, or points past the IFD.
        const auto entry = [&](u16 tag, u16 type, u32 count, u32 valueOrOffset)
        {
            put16(tag);
            put16(type);
            put32(count);
            put32(valueOrOffset); // little-endian: a SHORT value lands in the first two bytes
        };

        out.Add('I');
        out.Add('I');
        put16(42);
        put32(ifdOffset);
        put16(static_cast<u16>(entryCount));
        entry(TagWidth, 4, 1, raster.Width);
        entry(TagHeight, 4, 1, raster.Height);
        entry(TagBitsPerSample, 3, 1, 32);
        entry(TagCompression, 3, 1, CompressionNone);
        entry(TagPhotometric, 3, 1, 1); // BlackIsZero
        entry(TagStripOffsets, 4, 1, dataAt);
        entry(TagSamplesPerPixel, 3, 1, 1);
        entry(TagRowsPerStrip, 4, 1, raster.Height);
        entry(TagStripByteCounts, 4, 1, static_cast<u32>(dataBytes));
        entry(TagPlanarConfig, 3, 1, 1);
        entry(TagSampleFormat, 3, 1, SampleFormatFloat);
        entry(TagModelPixelScale, 12, 3, scaleAt);
        entry(TagModelTiepoint, 12, 6, tieAt);
        entry(TagGeoKeyDirectory, 3, 20, keysAt);
        if (noDataBytes > 0)
        {
            put16(TagGdalNoData);
            put16(2); // ASCII
            put32(noDataBytes);
            if (noDataBytes > 4)
            {
                put32(noDataAt);
            }
            else
            {
                const std::string_view text = noData.ToView();
                for (u32 b = 0; b < 4; ++b)
                    out.Add(b < text.size() ? static_cast<u8>(text[b]) : u8{ 0 });
            }
        }
        put32(0); // no further IFD

        putF64(raster.PixelLonDeg);
        putF64(raster.PixelLatDeg);
        putF64(0.0);
        for (const f64 v : { 0.0, 0.0, 0.0, raster.OriginLonDeg, raster.OriginLatDeg, 0.0 })
            putF64(v);
        for (const u16 v : { u16{ 1 }, u16{ 1 }, u16{ 0 }, u16{ 4 },
                             KeyModelType, u16{ 0 }, u16{ 1 }, ModelTypeGeographic,
                             KeyRasterType, u16{ 0 }, u16{ 1 }, RasterPixelIsPoint,
                             KeyGeographicType, u16{ 0 }, u16{ 1 }, EpsgWgs84,
                             KeyGeogAngularUnits, u16{ 0 }, u16{ 1 }, AngularUnitDegree })
            put16(v);
        if (noDataBytes > 4)
        {
            for (const char c : noData.ToView())
                out.Add(static_cast<u8>(c));
            out.Add(0);
        }
        while (static_cast<u32>(out.Num()) < dataAt)
            out.Add(0);
        for (const f32 v : raster.Samples)
            put32(std::bit_cast<u32>(v));

        // Atomically: a failed write leaves the previous file in place.
        std::string writeError;
        if (!FileSystem::WriteFileAtomically(path, std::span<const u8>(out.GetData(), static_cast<sizet>(out.Num())), {},
                                             &writeError))
            return FailTiff(outError, std::format("cannot write '{}': {}", path.string(), writeError));
        return true;
    }
} // namespace OloEngine
