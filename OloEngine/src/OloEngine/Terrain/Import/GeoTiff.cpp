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

        // One IFD entry's values, widened. TIFF stores a value either inline
        // or at an offset; this holds whichever, as numbers or as text.
        struct TagValue
        {
            std::vector<f64> Numbers;
            std::string Text;
        };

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
                case 1:  // BYTE
                case 2:  // ASCII
                case 6:  // SBYTE
                case 7:  // UNDEFINED
                    return 1;
                case 3:  // SHORT
                case 8:  // SSHORT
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
                return true;
            }
            out.Numbers.reserve(count);
            for (u32 i = 0; i < count; ++i)
            {
                const u64 p = at + u64{ i } * size;
                switch (type)
                {
                    case 1:
                    case 7:
                        out.Numbers.push_back(in.Span(p, 1)[0]);
                        break;
                    case 6:
                        out.Numbers.push_back(static_cast<i8>(in.Span(p, 1)[0]));
                        break;
                    case 3:
                        out.Numbers.push_back(in.U16(p));
                        break;
                    case 8:
                        out.Numbers.push_back(static_cast<i16>(in.U16(p)));
                        break;
                    case 4:
                        out.Numbers.push_back(in.U32(p));
                        break;
                    case 9:
                        out.Numbers.push_back(static_cast<i32>(in.U32(p)));
                        break;
                    case 11:
                        out.Numbers.push_back(std::bit_cast<f32>(in.U32(p)));
                        break;
                    case 12:
                        out.Numbers.push_back(std::bit_cast<f64>(in.U64(p)));
                        break;
                    case 5:
                    case 10:
                    {
                        const f64 num = type == 5 ? f64(in.U32(p)) : f64(static_cast<i32>(in.U32(p)));
                        const f64 den = type == 5 ? f64(in.U32(p + 4)) : f64(static_cast<i32>(in.U32(p + 4)));
                        out.Numbers.push_back(den != 0.0 ? num / den : std::numeric_limits<f64>::quiet_NaN());
                        break;
                    }
                    default:
                        return false;
                }
            }
            return true;
        }

        [[nodiscard]] f64 First(const std::unordered_map<u16, TagValue>& tags, u16 tag, f64 fallback)
        {
            const auto it = tags.find(tag);
            return (it == tags.end() || it->second.Numbers.empty()) ? fallback : it->second.Numbers[0];
        }

        [[nodiscard]] bool Fail(FString& outError, const std::string& message)
        {
            outError = FString(message);
            return false;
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

    bool ReadGeoTiff(std::span<const u8> bytes, GeoRaster& outRaster, FString& outError)
    {
        OLO_PROFILE_FUNCTION();
        outRaster = GeoRaster{};

        if (bytes.size() < 8)
        {
            return Fail(outError, "not a TIFF (shorter than its header)");
        }
        bool little = false;
        if (bytes[0] == 'I' && bytes[1] == 'I')
            little = true;
        else if (bytes[0] == 'M' && bytes[1] == 'M')
            little = false;
        else
            return Fail(outError, "not a TIFF (no byte-order mark)");

        const ByteReader in(bytes, little);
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

        std::unordered_map<u16, TagValue> tags;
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

        const auto need = [&](u16 tag) { return tags.contains(tag) && !tags[tag].Numbers.empty(); };
        if (!need(TagWidth) || !need(TagHeight))
            return Fail(outError, "no image width / height");

        const u64 width = static_cast<u64>(First(tags, TagWidth, 0));
        const u64 height = static_cast<u64>(First(tags, TagHeight, 0));
        if (width == 0 || height == 0 || width * height > MaxSamples)
            return Fail(outError, std::format("unsupported image size {}x{}", width, height));

        const u32 bits = static_cast<u32>(First(tags, TagBitsPerSample, 1));
        const u16 sampleFormat = static_cast<u16>(First(tags, TagSampleFormat, SampleFormatUInt));
        const u16 compression = static_cast<u16>(First(tags, TagCompression, CompressionNone));
        const u16 predictor = static_cast<u16>(First(tags, TagPredictor, PredictorNone));
        if (First(tags, TagSamplesPerPixel, 1) != 1.0)
            return Fail(outError, "only single-band rasters are supported");
        if (First(tags, TagPlanarConfig, 1) != 1.0)
            return Fail(outError, "only chunky (contiguous) planar configuration is supported");
        const bool float32 = sampleFormat == SampleFormatFloat && bits == 32;
        const bool int16 = (sampleFormat == SampleFormatInt || sampleFormat == SampleFormatUInt) && bits == 16;
        if (!float32 && !int16)
            return Fail(outError, std::format("unsupported samples: format {} at {} bits (Float32, Int16 and UInt16 are read)",
                                              sampleFormat, bits));
        if (compression != CompressionNone && compression != CompressionDeflate && compression != CompressionDeflateLegacy)
            return Fail(outError, std::format("unsupported compression {} (none and DEFLATE are read)", compression));
        if (predictor != PredictorNone && predictor != PredictorHorizontal && predictor != PredictorFloatingPoint)
            return Fail(outError, std::format("unsupported predictor {}", predictor));
        if (predictor == PredictorFloatingPoint && !float32)
            return Fail(outError, "the floating-point predictor on integer samples is malformed");

        // ── Georeferencing ──
        if (tags.contains(TagModelTransformation))
            return Fail(outError, "a ModelTransformation (rotated or sheared raster) is not supported");
        if (!need(TagModelPixelScale) || !need(TagModelTiepoint) || tags[TagModelPixelScale].Numbers.size() < 2 ||
            tags[TagModelTiepoint].Numbers.size() < 6)
            return Fail(outError, "no ModelPixelScale / ModelTiepoint: the raster is not georeferenced");
        if (!need(TagGeoKeyDirectory))
            return Fail(outError, "no GeoKeyDirectory: the raster's coordinate system is unknown");

        std::unordered_map<u16, u16> keys;
        {
            const auto& dir = tags[TagGeoKeyDirectory].Numbers;
            if (dir.size() < 4)
                return Fail(outError, "malformed GeoKeyDirectory");
            const sizet count = static_cast<sizet>(dir[3]);
            if (dir.size() < 4 + 4 * count)
                return Fail(outError, "GeoKeyDirectory is shorter than its key count");
            for (sizet k = 0; k < count; ++k)
            {
                const auto key = static_cast<u16>(dir[4 + 4 * k]);
                const auto location = static_cast<u16>(dir[5 + 4 * k]);
                if (location == 0)
                    keys[key] = static_cast<u16>(dir[7 + 4 * k]);
            }
        }
        if (!keys.contains(KeyModelType) || keys[KeyModelType] != ModelTypeGeographic)
            return Fail(outError, "only geographic (latitude / longitude) rasters are supported; reproject a projected "
                                  "DEM to EPSG:4326 first");
        if (!keys.contains(KeyGeographicType) || keys[KeyGeographicType] != EpsgWgs84)
            return Fail(outError, "only WGS 84 (EPSG:4326) geographic rasters are supported");
        if (keys.contains(KeyGeogAngularUnits) && keys[KeyGeogAngularUnits] != AngularUnitDegree)
            return Fail(outError, "only angular units of degrees are supported");
        const u16 rasterType = keys.contains(KeyRasterType) ? keys[KeyRasterType] : RasterPixelIsArea;
        if (rasterType != RasterPixelIsArea && rasterType != RasterPixelIsPoint)
            return Fail(outError, std::format("unknown raster type {}", rasterType));

        const auto& scale = tags[TagModelPixelScale].Numbers;
        const auto& tie = tags[TagModelTiepoint].Numbers;
        if (!(scale[0] > 0.0) || !(scale[1] > 0.0) || !std::isfinite(scale[0]) || !std::isfinite(scale[1]))
            return Fail(outError, "ModelPixelScale must be positive (a north-up raster)");
        for (sizet i = 0; i < 6; ++i)
        {
            if (!std::isfinite(tie[i]))
                return Fail(outError, "ModelTiepoint is not finite");
        }
        f64 originLon = tie[3] - tie[0] * scale[0];
        f64 originLat = tie[4] + tie[1] * scale[1];
        if (rasterType == RasterPixelIsArea)
        {
            originLon += 0.5 * scale[0];
            originLat -= 0.5 * scale[1];
        }

        std::optional<f32> noData;
        if (tags.contains(TagGdalNoData))
        {
            std::string text = tags[TagGdalNoData].Text;
            text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return c == ' ' || c == '\t'; }), text.end());
            if (!text.empty())
            {
                if (text == "nan" || text == "NaN" || text == "-nan")
                {
                    noData = std::numeric_limits<f32>::quiet_NaN();
                }
                else
                {
                    f64 parsed = 0.0;
                    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                    if (ec != std::errc{} || end != text.data() + text.size())
                        return Fail(outError, std::format("unreadable GDAL no-data value '{}'", text));
                    noData = static_cast<f32>(parsed);
                }
            }
        }

        // ── Pixel blocks ──
        const bool tiled = tags.contains(TagTileWidth);
        u64 blockW = width;
        u64 blockH = height;
        u16 offsetsTag = TagStripOffsets;
        u16 countsTag = TagStripByteCounts;
        if (tiled)
        {
            blockW = static_cast<u64>(First(tags, TagTileWidth, 0));
            blockH = static_cast<u64>(First(tags, TagTileLength, 0));
            offsetsTag = TagTileOffsets;
            countsTag = TagTileByteCounts;
            if (blockW == 0 || blockH == 0 || blockW * blockH > MaxSamples)
                return Fail(outError, "malformed tile size");
        }
        else
        {
            blockH = std::min<u64>(static_cast<u64>(First(tags, TagRowsPerStrip, static_cast<f64>(height))), height);
            if (blockH == 0)
                return Fail(outError, "RowsPerStrip is zero");
        }
        if (!need(offsetsTag) || !need(countsTag))
            return Fail(outError, "no strip / tile offsets");
        const auto& offsets = tags[offsetsTag].Numbers;
        const auto& counts = tags[countsTag].Numbers;
        const u64 across = (width + blockW - 1) / blockW;
        const u64 down = (height + blockH - 1) / blockH;
        if (offsets.size() < across * down || counts.size() < across * down)
            return Fail(outError, "fewer strip / tile offsets than the image needs");

        const u32 bytesPerSample = bits / 8;

        // Every block must lie inside the file, and together they must be able
        // to hold the image (DEFLATE expands at most ~1032:1) before anything
        // is allocated: a corrupt header cannot buy a gigabyte with ten bytes.
        u64 declaredBytes = 0;
        for (u64 index = 0; index < across * down; ++index)
        {
            const u64 offset = static_cast<u64>(offsets[index]);
            const u64 count = static_cast<u64>(counts[index]);
            if (!in.Has(offset, count))
                return Fail(outError, std::format("block {} lies past the end of the file", index));
            declaredBytes += count;
        }
        const u64 imageBytes = width * height * bytesPerSample;
        const u64 maxExpansion = compression == CompressionNone ? 1 : 1100;
        if (declaredBytes * maxExpansion < imageBytes)
            return Fail(outError, std::format("the image's blocks hold {} bytes, too few for {}x{} samples", declaredBytes,
                                              width, height));

        outRaster.Width = static_cast<u32>(width);
        outRaster.Height = static_cast<u32>(height);
        outRaster.Samples.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(width * height));
        std::vector<u8> block;
        for (u64 index = 0; index < across * down; ++index)
        {
            const u64 by = index / across;
            const u64 bx = index % across;
            // A strip at the bottom may be short; a tile is always full size.
            const u64 rowsHere = tiled ? blockH : std::min(blockH, height - by * blockH);
            const u64 expected = rowsHere * blockW * bytesPerSample;
            const u64 offset = static_cast<u64>(offsets[index]);
            const u64 count = static_cast<u64>(counts[index]);
            if (count * maxExpansion < expected)
                return Fail(outError, std::format("block {} holds {} bytes, too few for {} decoded", index, count, expected));

            block.assign(static_cast<sizet>(expected), 0);
            if (compression == CompressionNone)
            {
                if (count < expected)
                    return Fail(outError, std::format("block {} holds {} bytes, expected {}", index, count, expected));
                std::memcpy(block.data(), bytes.data() + offset, static_cast<sizet>(expected));
            }
            else
            {
                uLongf produced = static_cast<uLongf>(expected);
                const int rc = uncompress(block.data(), &produced, bytes.data() + offset, static_cast<uLong>(count));
                if (rc != Z_OK || produced != expected)
                    return Fail(outError, std::format("block {} does not inflate to {} bytes (zlib {})", index, expected, rc));
            }

            const u64 y0 = by * blockH;
            const u64 x0 = bx * blockW;
            const u64 rowsToCopy = std::min(rowsHere, height - y0);
            const u64 colsToCopy = std::min(blockW, width - x0);
            for (u64 r = 0; r < rowsHere; ++r)
            {
                u8* row = block.data() + r * blockW * bytesPerSample;
                if (predictor != PredictorNone)
                    UndoPredictor(row, static_cast<u32>(blockW), bytesPerSample, predictor, little);
                if (r >= rowsToCopy)
                    continue;
                f32* dst = outRaster.Samples.GetData() + (y0 + r) * width + x0;
                for (u64 c = 0; c < colsToCopy; ++c)
                {
                    dst[c] = DecodeSample(row + c * bytesPerSample, sampleFormat, bits, little);
                }
            }
        }

        outRaster.OriginLonDeg = originLon;
        outRaster.OriginLatDeg = originLat;
        outRaster.PixelLonDeg = scale[0];
        outRaster.PixelLatDeg = scale[1];
        outRaster.NoData = noData;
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
            1, 1, 0, 4,
            KeyModelType, 0, 1, ModelTypeGeographic,
            KeyRasterType, 0, 1, RasterPixelIsPoint,
            KeyGeographicType, 0, 1, EpsgWgs84,
            KeyGeogAngularUnits, 0, 1, AngularUnitDegree,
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
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.Tag < b.Tag; });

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
