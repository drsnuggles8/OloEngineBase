// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Terrain/Import/GeoTiff.h"

#include <array>
#include <bit>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// =============================================================================
// docs/guides/geotiff-reader-inventory.md lists every value ReadGeoTiff takes
// from a file and the one rule it is checked against. This file tests each
// rule: one row per inventory id, a valid 4 x 4 Float32 file with one value
// changed, and the refusal (or, at a boundary, the acceptance) the rule names.
// Classification: unit (CPU only; builds its files in memory).
// =============================================================================

namespace OloEngine::Tests
{
    namespace
    {
        struct InvTag
        {
            u16 Type = 3;
            std::vector<u64> Ints;
            std::vector<f64> Reals;
            std::string Text;
        };

        // A first IFD as a tag map, serialised with its values after the IFD
        // and its blocks (zeros unless the test says otherwise) after those.
        struct InvTiff
        {
            bool BigEndian = false;
            std::map<u16, InvTag> Tags;
            std::vector<std::pair<u16, InvTag>> Extra; // appended unsorted: duplicates
            u64 BlockBytesOverride = 0;                // stored bytes per block, when not the decoded size
            u8 BlockFill = 0;
        };

        [[nodiscard]] InvTag Short(u64 v)
        {
            return InvTag{ 3, { v }, {}, {} };
        }
        [[nodiscard]] InvTag Long(std::vector<u64> v)
        {
            return InvTag{ 4, std::move(v), {}, {} };
        }
        [[nodiscard]] InvTag Doubles(std::vector<f64> v)
        {
            return InvTag{ 12, {}, std::move(v), {} };
        }
        [[nodiscard]] InvTag Ascii(std::string v)
        {
            return InvTag{ 2, {}, {}, std::move(v) };
        }

        // The GeoKey directory, version 1.1.0, from (key, location, count, value) entries.
        [[nodiscard]] InvTag Keys(const std::vector<std::array<u64, 4>>& keys)
        {
            InvTag dir{ 3, { 1, 1, 0, keys.size() }, {}, {} };
            for (const auto& k : keys)
                dir.Ints.insert(dir.Ints.end(), k.begin(), k.end());
            return dir;
        }

        [[nodiscard]] std::vector<std::array<u64, 4>> GeographicKeys()
        {
            return { { 1024, 0, 1, 2 }, { 1025, 0, 1, 2 }, { 2048, 0, 1, 4326 }, { 2054, 0, 1, 9102 } };
        }

        [[nodiscard]] InvTiff ValidTiff()
        {
            InvTiff t;
            t.Tags[256] = Long({ 4 });
            t.Tags[257] = Long({ 4 });
            t.Tags[258] = Short(32);
            t.Tags[259] = Short(1);
            t.Tags[262] = Short(1);
            t.Tags[273] = Long({}); // filled in
            t.Tags[277] = Short(1);
            t.Tags[278] = Long({ 4 });
            t.Tags[279] = Long({}); // filled in
            t.Tags[284] = Short(1);
            t.Tags[339] = Short(3);
            t.Tags[33550] = Doubles({ 1.0 / 3600.0, 1.0 / 3600.0, 0.0 });
            t.Tags[33922] = Doubles({ 0.0, 0.0, 0.0, 12.0, 47.0, 0.0 });
            t.Tags[34735] = Keys(GeographicKeys());
            return t;
        }

        [[nodiscard]] u32 TypeBytes(u16 type)
        {
            switch (type)
            {
                case 1:
                case 2:
                case 6:
                case 7:
                    return 1;
                case 3:
                case 8:
                    return 2;
                case 4:
                case 9:
                case 11:
                    return 4;
                case 5:
                case 10:
                case 12:
                    return 8;
                default:
                    return 4; // an unknown type: one 4-byte value
            }
        }

        [[nodiscard]] u64 First(const InvTiff& t, u16 tag, u64 fallback)
        {
            const auto it = t.Tags.find(tag);
            return it == t.Tags.end() || it->second.Ints.empty() ? fallback : it->second.Ints[0];
        }

        [[nodiscard]] std::vector<u8> Serialise(InvTiff t)
        {
            const bool be = t.BigEndian;
            // At least one: a refused zero width still gets a file to refuse.
            const u64 width = std::max<u64>(1, First(t, 256, 4));
            const u64 height = std::max<u64>(1, First(t, 257, 4));
            const u64 bytesPerSample = std::max<u64>(1, First(t, 258, 32) / 8);
            const bool tiled = t.Tags.contains(322);
            u64 blockW = width;
            u64 blockH = std::max<u64>(1, std::min(First(t, 278, height), height));
            if (tiled)
            {
                blockW = std::max<u64>(1, First(t, 322, 16));
                blockH = std::max<u64>(1, First(t, 323, 16));
            }
            const u64 across = (width + blockW - 1) / blockW;
            const u64 down = (height + blockH - 1) / blockH;
            std::vector<u64> blockBytes;
            for (u64 b = 0; b < across * down; ++b)
            {
                const u64 rows = tiled ? blockH : std::min(blockH, height - (b / across) * blockH);
                blockBytes.push_back(t.BlockBytesOverride != 0 ? t.BlockBytesOverride : rows * blockW * bytesPerSample);
            }
            const u16 offsetsTag = tiled ? 324 : 273;
            const u16 countsTag = tiled ? 325 : 279;
            const bool autoOffsets = t.Tags.contains(offsetsTag) && t.Tags[offsetsTag].Ints.empty();
            if (autoOffsets)
                t.Tags[offsetsTag].Ints.assign(blockBytes.size(), 0);
            if (t.Tags.contains(countsTag) && t.Tags[countsTag].Ints.empty())
                t.Tags[countsTag].Ints = blockBytes;

            std::vector<std::pair<u16, InvTag>> entries(t.Tags.begin(), t.Tags.end());
            entries.insert(entries.end(), t.Extra.begin(), t.Extra.end());
            const auto count = [](const InvTag& v) -> u64
            {
                if (v.Type == 2)
                    return v.Text.size() + 1;
                if (v.Type == 11 || v.Type == 12)
                    return v.Reals.empty() ? v.Ints.size() : v.Reals.size();
                if (TypeBytes(v.Type) == 4 && v.Type != 4 && v.Type != 9)
                    return 1; // unknown type
                return v.Ints.size();
            };

            // Pass 1: where everything goes.
            const u64 ifdAt = 8;
            u64 valuesAt = ifdAt + 2 + 12 * entries.size() + 4;
            u64 cursor = valuesAt;
            std::vector<u64> valueOffsets;
            for (const auto& [tag, v] : entries)
            {
                const u64 bytes = count(v) * TypeBytes(v.Type);
                valueOffsets.push_back(bytes > 4 ? cursor : 0);
                if (bytes > 4)
                    cursor += (bytes + 1) & ~u64{ 1 };
            }
            u64 dataAt = cursor;
            if (autoOffsets)
            {
                u64 at = dataAt;
                for (sizet b = 0; b < blockBytes.size(); ++b)
                {
                    t.Tags[offsetsTag].Ints[b] = at;
                    at += blockBytes[b];
                }
                for (auto& [tag, v] : entries)
                {
                    if (tag == offsetsTag)
                        v.Ints = t.Tags[offsetsTag].Ints;
                }
            }

            // Pass 2: the bytes.
            std::vector<u8> out;
            const auto put = [&](u64 v, u32 n)
            {
                for (u32 i = 0; i < n; ++i)
                {
                    const u32 shift = be ? 8 * (n - 1 - i) : 8 * i;
                    out.push_back(static_cast<u8>((v >> shift) & 0xFF));
                }
            };
            const auto packValues = [&](const InvTag& v, std::vector<u8>& into)
            {
                std::vector<u8> saved;
                std::swap(saved, out);
                if (v.Type == 2)
                {
                    for (const char c : v.Text)
                        out.push_back(static_cast<u8>(c));
                    out.push_back(0);
                }
                else if (v.Type == 11 || v.Type == 12)
                {
                    const sizet n = v.Reals.empty() ? v.Ints.size() : v.Reals.size();
                    for (sizet i = 0; i < n; ++i)
                    {
                        const f64 r = v.Reals.empty() ? static_cast<f64>(v.Ints[i]) : v.Reals[i];
                        if (v.Type == 12)
                            put(std::bit_cast<u64>(r), 8);
                        else
                            put(std::bit_cast<u32>(static_cast<f32>(r)), 4);
                    }
                }
                else if (count(v) == 1 && v.Ints.empty())
                {
                    put(0, 4); // unknown type
                }
                else
                {
                    for (const u64 i : v.Ints)
                        put(i, TypeBytes(v.Type));
                }
                std::swap(saved, out);
                into = std::move(saved);
            };
            out.push_back(be ? 'M' : 'I');
            out.push_back(be ? 'M' : 'I');
            put(42, 2);
            put(ifdAt, 4);
            put(entries.size(), 2);
            std::vector<std::vector<u8>> outOfLine;
            for (sizet e = 0; e < entries.size(); ++e)
            {
                const auto& [tag, v] = entries[e];
                std::vector<u8> payload;
                packValues(v, payload);
                put(tag, 2);
                put(v.Type, 2);
                put(count(v), 4);
                if (payload.size() > 4)
                {
                    put(valueOffsets[e], 4);
                    outOfLine.push_back(std::move(payload));
                }
                else
                {
                    payload.resize(4, 0);
                    out.insert(out.end(), payload.begin(), payload.end());
                }
            }
            put(0, 4); // no next IFD
            for (auto& payload : outOfLine)
            {
                if (payload.size() % 2 != 0)
                    payload.push_back(0);
                out.insert(out.end(), payload.begin(), payload.end());
            }
            out.resize(static_cast<sizet>(dataAt), 0);
            for (const u64 bytes : blockBytes)
                out.insert(out.end(), static_cast<sizet>(bytes), t.BlockFill);
            return out;
        }

        // The byte offset of an IFD entry's field (0 tag, 2 type, 4 count, 8 value) in a little-endian file.
        [[nodiscard]] sizet EntryAt(const std::vector<u8>& bytes, u16 tag)
        {
            const sizet n = bytes[8] | (bytes[9] << 8);
            for (sizet e = 0; e < n; ++e)
            {
                const sizet at = 10 + 12 * e;
                if ((bytes[at] | (bytes[at + 1] << 8)) == tag)
                    return at;
            }
            ADD_FAILURE() << "no tag " << tag;
            return 0;
        }

        void Put32(std::vector<u8>& bytes, sizet at, u32 v)
        {
            for (u32 b = 0; b < 4; ++b)
                bytes[at + b] = static_cast<u8>((v >> (8 * b)) & 0xFF);
        }

        struct Row
        {
            const char* Id;
            std::function<void(InvTiff&)> Change;
            const char* Refusal; // nullptr: the file reads
            std::function<void(std::vector<u8>&)> Patch = {};
            u64 MaxSamples = GeoTiffMaxSamples;
        };

        void SetKey(InvTiff& t, std::array<u64, 4> key)
        {
            auto keys = GeographicKeys();
            for (auto& k : keys)
            {
                if (k[0] == key[0])
                {
                    k = key;
                    t.Tags[34735] = Keys(keys);
                    return;
                }
            }
            keys.push_back(key);
            t.Tags[34735] = Keys(keys);
        }

        void SetNoData(InvTiff& t, std::string text)
        {
            t.Tags[42113] = Ascii(std::move(text));
        }
    } // namespace

    TEST(ElevationImport, ReaderInventory)
    {
        constexpr f64 nan = std::numeric_limits<f64>::quiet_NaN();
        const std::vector<Row> rows = {
            // ── file structure ──
            { "F1 a byte-order mark", [](InvTiff&) {}, "byte-order mark", [](std::vector<u8>& b)
              { b[0] = 'X'; } },
            { "F1 big-endian reads", [](InvTiff& t)
              { t.BigEndian = true; }, nullptr },
            { "F2 BigTIFF", [](InvTiff&) {}, "BigTIFF", [](std::vector<u8>& b)
              { b[2] = 43; } },
            { "F2 magic", [](InvTiff&) {}, "not a TIFF (magic", [](std::vector<u8>& b)
              { b[2] = 41; } },
            { "F3 IFD inside the file", [](InvTiff&) {}, "first IFD lies past", [](std::vector<u8>& b)
              { Put32(b, 4, 0xFFFFFF00u); } },
            { "F4 entries inside the file", [](InvTiff&) {}, "first IFD runs past", [](std::vector<u8>& b)
              { b[8] = 0xFF; b[9] = 0xFF; } },
            { "F5 a read tag's type is known", [](InvTiff& t)
              { t.Tags[258].Type = 13; }, "unknown field type" },
            { "F6 a tag appears once", [](InvTiff& t)
              { t.Extra.push_back({ 259, Short(1) }); }, "appears twice" },
            { "F7 value count", [](InvTiff& t)
              { t.Tags[256] = Long({ 4, 4 }); }, "declares 2 values" },
            { "F8 values inside the file", [](InvTiff&) {}, "runs past the end", [](std::vector<u8>& b)
              { Put32(b, EntryAt(b, 33550) + 8, 0xFFFFFF00u); } },
            { "F9 an unknown tag", [](InvTiff& t)
              { t.Tags[50000] = Short(1); }, "tag 50000 is not supported" },
            { "F10 metadata is ignored", [](InvTiff& t)
              {
                  t.Tags[305] = Ascii("GDAL 3.8");
                  t.Tags[34737] = Ascii("WGS 84|");
              },
              nullptr },
            { "F11 later IFDs are ignored", [](InvTiff&) {}, nullptr, [](std::vector<u8>& b)
              { Put32(b, 10 + 12 * (b[8] | (b[9] << 8)), 0xFFFFFFF0u); } },

            // ── image ──
            { "I1 width required", [](InvTiff& t)
              { t.Tags.erase(256); }, "required tag 256" },
            { "I1 width non-zero", [](InvTiff& t)
              { t.Tags[256] = Long({ 0 }); }, "unsupported image size" },
            { "I1 the sample budget", [](InvTiff&) {}, "unsupported image size", {}, 15 },
            { "I2 one band", [](InvTiff& t)
              { t.Tags[277] = Short(2); }, "single-band" },
            { "I3 contiguous planes", [](InvTiff& t)
              { t.Tags[284] = Short(2); }, "planar" },
            { "I4 sample encoding", [](InvTiff& t)
              { t.Tags[258] = Short(64); }, "unsupported samples" },
            { "I4 Int16 reads", [](InvTiff& t)
              {
                  t.Tags[258] = Short(16);
                  t.Tags[339] = Short(2);
              },
              nullptr },
            { "I5 compression", [](InvTiff& t)
              { t.Tags[259] = Short(5); }, "unsupported compression" },
            { "I6 predictor", [](InvTiff& t)
              { t.Tags[317] = Short(4); }, "unsupported predictor" },
            { "I6 floating-point predictor needs floats", [](InvTiff& t)
              {
                  t.Tags[258] = Short(16);
                  t.Tags[339] = Short(2);
                  t.Tags[317] = Short(3);
              },
              "floating-point predictor" },
            { "I7 photometric", [](InvTiff& t)
              { t.Tags[262] = Short(0); }, "photometric interpretation 0" },
            { "I8 full-resolution image", [](InvTiff& t)
              { t.Tags[254] = Long({ 1 }); }, "full-resolution" },
            { "I9 subfile type", [](InvTiff& t)
              { t.Tags[255] = Short(2); }, "full-resolution" },
            { "I10 fill order", [](InvTiff& t)
              { t.Tags[266] = Short(2); }, "fill order 2" },
            { "I11 orientation", [](InvTiff& t)
              { t.Tags[274] = Short(3); }, "orientation 3" },
            { "I12 extra samples", [](InvTiff& t)
              { t.Tags[338] = Short(0); }, "extra samples" },
            { "I13 structural tags are BYTE / SHORT / LONG", [](InvTiff& t)
              { t.Tags[256] = InvTag{ 8, { 4 }, {}, {} }; }, "tag 256 is not an unsigned integer" },
            { "I13 not FLOAT either", [](InvTiff& t)
              { t.Tags[256] = InvTag{ 11, {}, { 4.0 }, {} }; }, "tag 256 is not an unsigned integer" },

            { "I14 GDAL metadata: identity items and statistics read", [](InvTiff& t)
              {
                  t.Tags[42112] = Ascii("<GDALMetadata><Item name=\"STATISTICS_MEAN\" sample=\"0\">1200</Item>"
                                        "<Item name=\"SCALE\" sample=\"0\" role=\"scale\">1</Item>"
                                        "<Item name=\"OFFSET\" sample=\"0\" role=\"offset\">0</Item>"
                                        "<Item name=\"UNITTYPE\" sample=\"0\" role=\"unittype\">metre</Item></GDALMetadata>");
              },
              nullptr },
            { "I14 a band scale", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item name=\"SCALE\" sample=\"0\" role=\"scale\">0.1</Item></GDALMetadata>"); }, "band scale of '0.1'" },
            { "I14 a band offset", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item name=\"OFFSET\" sample=\"0\" role=\"offset\">-500</Item></GDALMetadata>"); }, "band offset of '-500'" },
            { "I14 a band unit", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item name=\"UNITTYPE\" sample=\"0\" role=\"unittype\">ft</Item></GDALMetadata>"); }, "unit 'ft' is not metres" },

            { "I4 one SampleFormat value", [](InvTiff& t)
              { t.Tags[339] = InvTag{ 3, { 3, 2 }, {}, {} }; }, "declares 2 values" },
            { "I4 one BitsPerSample value", [](InvTiff& t)
              { t.Tags[258] = InvTag{ 3, { 32, 16 }, {}, {} }; }, "declares 2 values" },
            { "I14 any attribute spelling", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item name='SCALE' sample = \"0\" role = 'scale' >0.5</Item></GDALMetadata>"); }, "band scale of '0.5'" },
            { "I14 a role spelled with a character reference", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item name=\"SCALE\" sample=\"0\" role=\"&#115;cale\">0.5</Item></GDALMetadata>"); }, "band scale of '0.5'" },
            { "I14 a role in another case, in an ITEM element", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><ITEM ROLE=\"Scale\" sample=\"0\">0.5</ITEM></GDALMetadata>"); }, "band scale of '0.5'" },
            { "I14 an attribute twice, in two cases", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item role=\"scale\" ROLE=\"offset\" sample=\"0\">0.5</Item></GDALMetadata>"); }, "does not parse" },
            { "I14 a commented-out item is not read", [](InvTiff& t)
              {
                  t.Tags[42112] = Ascii("<GDALMetadata><!-- <Item role=\"scale\" sample=\"0\">0.5</Item> -->"
                                        "<Item role=\"scale\" sample=\"0\">1</Item></GDALMetadata>");
              },
              nullptr },
            { "I14 an undecodable reference", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item role=\"&bogus;\">0.5</Item></GDALMetadata>"); }, "does not parse" },
            { "I14 metadata that does not parse", [](InvTiff& t)
              { t.Tags[42112] = Ascii("<GDALMetadata><Item role=scale>0.5</Item></GDALMetadata>"); }, "does not parse" },
            // ── blocks ──
            { "B1 RowsPerStrip", [](InvTiff& t)
              { t.Tags[278] = Long({ 0 }); }, "RowsPerStrip is zero" },
            { "B2 tile side", [](InvTiff& t)
              {
                  t.Tags.erase(273);
                  t.Tags.erase(279);
                  t.Tags.erase(278);
                  t.Tags[322] = Short(1024);
                  t.Tags[323] = Short(16);
                  t.Tags[324] = Long({});
                  t.Tags[325] = Long({});
              },
              "tag 322 is not an unsigned integer up to 512" },
            { "B3 tile area within the caller's budget", [](InvTiff& t)
              {
                  t.Tags.erase(273);
                  t.Tags.erase(279);
                  t.Tags.erase(278);
                  t.Tags[322] = Short(256);
                  t.Tags[323] = Short(256);
                  t.Tags[324] = Long({});
                  t.Tags[325] = Long({});
              },
              "malformed tile size",
              {},
              256 * 256 - 1 },
            { "B4 an offset per block", [](InvTiff& t)
              {
                  t.Tags[278] = Long({ 1 });
                  t.Tags[273] = Long({ 300 });
                  t.Tags[279] = Long({ 16 });
              },
              "fewer strip / tile offsets" },
            { "B5 blocks inside the file", [](InvTiff& t)
              { t.Tags[273] = Long({ 0xFFFFFFu }); }, "lies past the end" },
            { "B6 a block holds its samples", [](InvTiff& t)
              { t.Tags[279] = Long({ 8 }); }, "holds 8 bytes" },
            { "B7 decode work", [](InvTiff& t)
              {
                  t.Tags[256] = Long({ 1 });
                  t.Tags[257] = Long({ 2048 });
                  t.Tags[259] = Short(8);
                  t.Tags.erase(273);
                  t.Tags.erase(278);
                  t.Tags.erase(279);
                  t.Tags[322] = Short(512);
                  t.Tags[323] = Short(16);
                  t.Tags[324] = Long({});
                  t.Tags[325] = Long({});
                  t.BlockBytesOverride = 32;
              },
              "the blocks decode" },
            { "B8 DEFLATE inflates to the block", [](InvTiff& t)
              {
                  t.Tags[259] = Short(8);
                  t.BlockFill = 0xAB;
              },
              "does not inflate" },

            { "B9 strips or tiles, not both", [](InvTiff& t)
              {
                  t.Tags[322] = Short(16);
                  t.Tags[323] = Short(16);
              },
              "both a strip and a tile layout" },

            // ── georeferencing ──
            { "G1 no ModelTransformation", [](InvTiff& t)
              { t.Tags[34264] = Doubles(std::vector<f64>(16, 0.0)); }, "ModelTransformation" },
            { "G2 a pixel scale", [](InvTiff& t)
              { t.Tags.erase(33550); }, "not georeferenced" },
            { "G2 DOUBLE", [](InvTiff& t)
              { t.Tags[33550].Type = 11; }, "must be DOUBLE" },
            { "G2 positive", [](InvTiff& t)
              { t.Tags[33550] = Doubles({ 0.0, 1.0 / 3600.0, 0.0 }); }, "must be positive" },
            { "G2 no ScaleZ mapping", [](InvTiff& t)
              { t.Tags[33550] = Doubles({ 1.0 / 3600.0, 1.0 / 3600.0, 2.0 }); }, "vertical" },
            { "G2 three values", [](InvTiff& t)
              { t.Tags[33550] = Doubles({ 1.0 / 3600.0, 1.0 / 3600.0 }); }, "must hold three values" },
            { "G3 a finite derived origin", [](InvTiff& t)
              {
                  t.Tags[33550] = Doubles({ 1.0e308, 1.0 / 3600.0, 0.0 });
                  t.Tags[33922] = Doubles({ 2.0, 0.0, 0.0, -1.7e308, 47.0, 0.0 });
              },
              "origin is not finite" },
            { "G3 post centres within the poles", [](InvTiff& t)
              { t.Tags[33922] = Doubles({ 0.0, 0.0, 0.0, 12.0, 90.5, 0.0 }); }, "beyond a pole" },
            { "G3 one tiepoint", [](InvTiff& t)
              { t.Tags[33922] = Doubles({ 0.0, 0.0, 0.0, 12.0, 47.0, 0.0, 1.0, 1.0, 0.0, 12.1, 46.9, 0.0 }); }, "single ModelTiepoint" },
            { "G3 finite", [nan](InvTiff& t)
              { t.Tags[33922] = Doubles({ 0.0, 0.0, 0.0, nan, 47.0, 0.0 }); }, "not finite" },
            { "G3 no Z mapping", [](InvTiff& t)
              { t.Tags[33922] = Doubles({ 0.0, 0.0, 0.0, 12.0, 47.0, 100.0 }); }, "vertical" },
            { "G4 a SHORT directory", [](InvTiff& t)
              { t.Tags[34735].Type = 4; }, "no SHORT GeoKeyDirectory" },
            { "G4 version", [](InvTiff& t)
              { t.Tags[34735].Ints[0] = 2; }, "version 2.1.0" },
            { "G4 key count", [](InvTiff& t)
              { t.Tags[34735].Ints[3] = 5; }, "shorter than its key count" },
            { "G5 a key appears once", [](InvTiff& t)
              {
                  auto keys = GeographicKeys();
                  keys.push_back({ 1025, 0, 1, 1 });
                  t.Tags[34735] = Keys(keys);
              },
              "appears twice" },
            { "G6 consumed keys inline", [](InvTiff& t)
              { SetKey(t, { 1025, 0, 2, 2 }); }, "must be one inline value" },
            { "G7 geographic", [](InvTiff& t)
              { SetKey(t, { 1024, 0, 1, 1 }); }, "only geographic" },
            { "G8 WGS 84", [](InvTiff& t)
              { SetKey(t, { 2048, 0, 1, 4269 }); }, "only WGS 84" },
            { "G9 degrees", [](InvTiff& t)
              { SetKey(t, { 2054, 0, 1, 9101 }); }, "angular units" },
            { "G10 raster type", [](InvTiff& t)
              { SetKey(t, { 1025, 0, 1, 3 }); }, "unknown raster type" },
            { "G10 PixelIsArea reads", [](InvTiff& t)
              { SetKey(t, { 1025, 0, 1, 1 }); }, nullptr },
            { "G11 vertical unit", [](InvTiff& t)
              { SetKey(t, { 4099, 0, 1, 9002 }); }, "vertical unit 9002" },
            { "G11 metres read", [](InvTiff& t)
              { SetKey(t, { 4099, 0, 1, 9001 }); }, nullptr },
            { "G12 vertical CRS", [](InvTiff& t)
              { SetKey(t, { 4096, 0, 1, 6360 }); }, "vertical CRS 6360" },
            { "G12 EGM2008 reads", [](InvTiff& t)
              { SetKey(t, { 4096, 0, 1, 3855 }); }, nullptr },
            { "G13 vertical datum alone", [](InvTiff& t)
              { SetKey(t, { 4098, 0, 1, 1027 }); }, "VerticalDatum without" },
            { "G14 citations are ignored", [](InvTiff& t)
              {
                  SetKey(t, { 2049, 34737, 7, 0 });
                  t.Tags[34737] = Ascii("WGS 84|");
              },
              nullptr },
            { "G15 restated WGS 84 parameters read (GLO-30's keys)", [](InvTiff& t)
              {
                  auto keys = GeographicKeys();
                  keys.push_back({ 2049, 34737, 7, 0 });
                  keys.push_back({ 2050, 0, 1, 6326 });
                  keys.push_back({ 2057, 34736, 1, 1 });
                  keys.push_back({ 2059, 34736, 1, 0 });
                  t.Tags[34735] = Keys(keys);
                  t.Tags[34736] = Doubles({ 298.257223563, 6378137.0 });
                  t.Tags[34737] = Ascii("WGS 84|");
              },
              nullptr },
            { "G15 a contradicting datum", [](InvTiff& t)
              { SetKey(t, { 2050, 0, 1, 6269 }); }, "contradicts WGS 84" },
            { "G15 a contradicting ellipsoid", [](InvTiff& t)
              {
                  SetKey(t, { 2057, 34736, 1, 0 });
                  t.Tags[34736] = Doubles({ 6378206.4 });
              },
              "contradicts WGS 84" },
            { "G15 an index inside GeoDoubleParams", [](InvTiff& t)
              {
                  SetKey(t, { 2057, 34736, 1, 3 });
                  t.Tags[34736] = Doubles({ 6378137.0 });
              },
              "must be one value in GeoDoubleParams" },
            { "G16 any other key", [](InvTiff& t)
              { SetKey(t, { 3072, 0, 1, 32633 }); }, "GeoKey 3072 is not supported" },
            { "G17 GeoDoubleParams are DOUBLE, referenced or not", [](InvTiff& t)
              { t.Tags[34736] = InvTag{ 3, { 1 }, {}, {} }; }, "GeoDoubleParams must be DOUBLE" },

            // ── no-data ──
            { "N1 ASCII", [](InvTiff& t)
              { t.Tags[42113] = Short(0); }, "not ASCII" },
            { "N2 blank is no marker", [](InvTiff& t)
              { SetNoData(t, " \t "); }, nullptr },
            { "N3 grammar", [](InvTiff& t)
              { SetNoData(t, "+5"); }, "unreadable GDAL no-data value" },
            { "N4 too large for a float", [](InvTiff& t)
              { SetNoData(t, "3.5e38"); }, "does not fit a float" },
            { "N4 rounds to zero", [](InvTiff& t)
              { SetNoData(t, "1e-46"); }, "does not fit a float" },
        };

        for (const Row& row : rows)
        {
            SCOPED_TRACE(row.Id);
            InvTiff tiff = ValidTiff();
            row.Change(tiff);
            std::vector<u8> bytes = Serialise(tiff);
            if (row.Patch)
                row.Patch(bytes);
            GeoRaster raster;
            FString error;
            const bool read = ReadGeoTiff(std::span<const u8>(bytes), raster, error, row.MaxSamples);
            if (row.Refusal == nullptr)
            {
                EXPECT_TRUE(read) << error.ToView();
                continue;
            }
            EXPECT_FALSE(read);
            EXPECT_NE(error.ToView().find(row.Refusal), std::string_view::npos)
                << "expected '" << row.Refusal << "', got '" << error.ToView() << "'";
        }

        // N2 / N4 values: spaces removed, float32's largest value as tools print it.
        InvTiff spaced = ValidTiff();
        SetNoData(spaced, " -32 767 ");
        GeoRaster raster;
        FString error;
        std::vector<u8> bytes = Serialise(spaced);
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(bytes), raster, error)) << error.ToView();
        ASSERT_TRUE(raster.NoData.has_value());
        EXPECT_EQ(std::bit_cast<u32>(*raster.NoData), std::bit_cast<u32>(-32767.0f));
        InvTiff largest = ValidTiff();
        SetNoData(largest, "3.4028235e+38");
        bytes = Serialise(largest);
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(bytes), raster, error)) << error.ToView();
        EXPECT_EQ(std::bit_cast<u32>(*raster.NoData), std::bit_cast<u32>(std::numeric_limits<f32>::max()));
    }
} // namespace OloEngine::Tests
