#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GroomLodRoundTripTest — issue #1252, the cooked format's half of criterion 1.
//
// "LOD assets and selection thresholds are authored/cooked" is a claim about
// BYTES, and the things that can go wrong with bytes are not the things that
// can go wrong with the ladder:
//
//   * a level that does not survive the cook — which would look exactly like a
//     feature that does nothing, because the runtime's answer for a groom with
//     no level is to stay on strands and say LevelNotCooked;
//   * a cook that is not deterministic, which breaks the contract the whole
//     .ologroom format exists to hold (GroomCooker.h);
//   * a FILE FROM BEFORE THIS CHANGE, which the version policy says must be
//     rejected by version rather than mis-parsed — and the readable refusal is
//     the whole cost of that policy, so it is worth a case;
//   * a corrupt or hostile level header, which is the one place in this
//     feature where a file-supplied count sizes an allocation and a
//     file-supplied index reaches an array the renderer dereferences every
//     frame.
//
// The handover's verification grid calls the third of these "prior on-disk
// version" and flags it as the cell most likely to be quietly skipped. It is
// here, and it is an assertion rather than a note.
// =============================================================================

#include <gtest/gtest.h>

#include "GroomLodFixture.h"
#include "GroomStrandFixture.h"

#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Groom/GroomAmbientDepth.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomCooker.h"
#include "OloEngine/Groom/GroomLodBuilder.h"
#include "OloEngine/Serialization/GroomBinaryFormat.h"
#include "OloEngine/Serialization/ZlibSection.h"

#include <bit>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace OloEngine;

namespace
{
    // A pelt with a card level already attached, and the level it was given.
    struct CookedCoat
    {
        Ref<GroomAsset> Groom;
        GroomLodLevel Level;
    };

    // What follows a single level's coverage growth in the payload since format
    // v7 (#1815, #1898): the level's ambient depth (three bytes a point), then
    // section 11's frame and the base points' ambient depth (three bytes a
    // point).
    [[nodiscard]] sizet BytesAfterCoverageGrowth(const GroomAsset& groom, const GroomLodLevel& level)
    {
        return (level.Points.size() * GroomAmbientDepth::kCodeBytes) + sizeof(OloGroomFormat::SectionFrame) +
               (static_cast<sizet>(groom.GetPointCount()) * GroomAmbientDepth::kCodeBytes);
    }

    // `bakeAmbientDepth` cooks the base's ambient depth (#1815) before the
    // card level, which then pools it, as the importer does.
    [[nodiscard]] CookedCoat MakeCoatWithCards(bool bakeAmbientDepth = false)
    {
        CookedCoat coat;
        auto source = Tests::GroomStrandFixture::MakePelt(2000u, 4u);
        EXPECT_TRUE(source.Groom) << source.FailureReason;
        if (!source.Groom)
        {
            return coat;
        }
        // Root UVs folded into the unit chart: #1246's generator records an
        // unwrapped `phi / 2pi`, which is exactly the groom GroomLodBuilder
        // refuses (see GroomLodContractTest's case for that refusal).
        std::string reason;
        Ref<GroomAsset> pelt = Tests::GroomLodFixture::RebuildWithWrappedRootUVs(*source.Groom, reason);
        EXPECT_TRUE(pelt) << reason;
        if (!pelt)
        {
            return coat;
        }

        if (bakeAmbientDepth)
        {
            GroomAmbientDepth::BakeSettings bake;
            bake.Resolution = 64; // a Debug-sized cook of a small pelt
            if (!GroomLodBuilder::BakeAmbientDepth(*pelt, bake, reason))
            {
                ADD_FAILURE() << "ambient depth cook failed: " << reason;
                return coat;
            }
        }
        GroomCardSettings settings;
        if (!GroomLodBuilder::BuildCardLevel(*pelt, settings, coat.Level, reason, nullptr))
        {
            ADD_FAILURE() << "card cook failed: " << reason;
            return coat;
        }
        if (!GroomLodBuilder::AttachLodLevels(*pelt, { coat.Level }, reason))
        {
            ADD_FAILURE() << "attach failed: " << reason;
            return coat;
        }
        coat.Groom = pelt;
        return coat;
    }
} // namespace

TEST(GroomLodRoundTrip, ACookedCardLevelComesBackByteIdentical)
{
    const CookedCoat coat = MakeCoatWithCards();
    ASSERT_TRUE(coat.Groom);

    std::vector<u8> bytes;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, bytes, reason)) << reason;

    Ref<GroomAsset> reloaded;
    ASSERT_TRUE(GroomSerializer::DecodeFromBytes(bytes.data(), bytes.size(), reloaded, reason)) << reason;
    ASSERT_TRUE(reloaded);

    ASSERT_EQ(reloaded->GetLodLevels().size(), 1u) << "the cook dropped the level";
    const GroomLodLevel* cards = reloaded->FindLodLevel(GroomRepresentation::Card);
    ASSERT_NE(cards, nullptr);

    // WHOLE-LEVEL equality, not a field sample. GroomLodLevel::operator==
    // compares the float arrays as BYTES, so a stage that quietly rescaled or
    // rounded one shows here — which is the same reason GroomRoundTripTest
    // compares positions and widths exactly.
    EXPECT_TRUE(*cards == coat.Level) << "the level did not survive the cook unchanged";

    // And the source map still points into the base groom, which is the one
    // invariant a reorder could break silently.
    std::string levelReason;
    EXPECT_TRUE(cards->Validate(reloaded->GetCurveCount(), reloaded->GetGroupCount(), levelReason)) << levelReason;
}

TEST(GroomLodRoundTrip, CookingTwiceProducesTheSameBytes)
{
    // The format's contract, extended to the new section. A sorted vector
    // rather than an iterated hash map in GroomLodBuilder is what makes it
    // true; this is the case that would catch a regression to the latter, from
    // the outside, on the actual file.
    const CookedCoat coat = MakeCoatWithCards();
    ASSERT_TRUE(coat.Groom);

    std::vector<u8> first;
    std::vector<u8> second;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, first, reason)) << reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, second, reason)) << reason;
    EXPECT_EQ(first, second);
}

TEST(GroomLodRoundTrip, AFileFromBeforeThisChangeIsRefusedByVersionAndSaysSo)
{
    // .ologroom is a DERIVED artifact, so its minimum supported version moves
    // with its current one (binary-format-versioning.md). The cost of that
    // policy is that every cooked groom on disk must be re-imported — and the
    // benefit is that the failure is a readable version error rather than a
    // reader confidently mis-parsing section 9 as section 10.
    //
    // Forged from a REAL current file by rewriting the version word, so the
    // case tests the version gate rather than a hand-built header that would
    // have failed for some other reason first.
    const CookedCoat coat = MakeCoatWithCards();
    ASSERT_TRUE(coat.Groom);

    std::vector<u8> bytes;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, bytes, reason)) << reason;
    ASSERT_GE(bytes.size(), sizeof(OloGroomFormat::FileHeader));

    OloGroomFormat::FileHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    ASSERT_EQ(header.Version, OloGroomFormat::CurrentVersion);
    // Version 6 is the cook with a two-byte ambient depth (#1815's branch,
    // before #1898): its section 11 is two thirds the size, so read as version
    // 7 it would be refused as a truncated section, not by version.
    header.Version = OloGroomFormat::CurrentVersion - 1u;
    std::memcpy(bytes.data(), &header, sizeof(header));

    Ref<GroomAsset> reloaded;
    reason.clear();
    EXPECT_FALSE(GroomSerializer::DecodeFromBytes(bytes.data(), bytes.size(), reloaded, reason));
    EXPECT_EQ(reloaded, nullptr);
    EXPECT_NE(reason.find("version"), std::string::npos)
        << "the refusal did not name the version, so an artist would have no idea to re-import: " << reason;
}

TEST(GroomLodRoundTrip, AHostileLevelHeaderIsRefusedBeforeItSizesAnything)
{
    // The level's counts are FILE-SUPPLIED and size allocations; its source map
    // is FILE-SUPPLIED and indexes an array the renderer dereferences in its
    // innermost loop. Both are bounded at the reader, and a file that trips
    // either must fail rather than allocate or index.
    //
    // THIS case covers the WRITER's half only: AttachLodLevels refuses the
    // corruption before it can be cooked, and the level's own Validate refuses
    // it directly. Neither is the decoder.
    // AChecksumValidFileWithACorruptSourceMapIsRejectedByTheDECODER below is
    // the other half, and it exists because this one cannot be: nothing here
    // ever hands GroomSerializer::DecodeFromBytes an invalid level.
    CookedCoat coat = MakeCoatWithCards();
    ASSERT_TRUE(coat.Groom);
    GroomLodLevel level = coat.Level;
    std::string reason;

    // Out of range by one. The renderer would read one past the end of the
    // binding's root-transform array for this card, every frame, forever.
    level.SourceCurves.back() = coat.Groom->GetCurveCount();

    // AttachLodLevels validates, so the corruption cannot even reach the cook —
    // which is the first of the two guards, and worth asserting as such. The
    // groom is left holding the level it HAD, which is the good one.
    EXPECT_FALSE(GroomLodBuilder::AttachLodLevels(*coat.Groom, { level }, reason));
    EXPECT_NE(reason.find("maps to base curve"), std::string::npos) << reason;
    ASSERT_EQ(coat.Groom->GetLodLevels().size(), 1u) << "a rejected attach dropped the level the groom had";
    EXPECT_TRUE(coat.Groom->GetLodLevels()[0] == coat.Level);

    // The level's own guard, asserted directly. The decoder's is the next case
    // down, on a genuinely forged and re-checksummed file.
    std::string levelReason;
    EXPECT_FALSE(level.Validate(coat.Groom->GetCurveCount(), coat.Groom->GetGroupCount(), levelReason));
}

TEST(GroomLodRoundTrip, AChecksumValidFileWithACorruptSourceMapIsRejectedByTheDECODER)
{
    // THE CASE THE ONE ABOVE DOES NOT COVER, and the distinction matters: that
    // one proves the WRITER's guard (AttachLodLevels refuses before cooking)
    // and the level's own Validate. Neither is the code a shipped game runs. A
    // file that arrives corrupt — a bad disk, a truncated download, a patcher
    // that wrote half a file — reaches GroomSerializer::DecodeFromBytes with a
    // CRC that matches, because whatever produced it produced a consistent
    // file. That path had no coverage at all.
    //
    // So this builds one: decompress the real payload, corrupt it, recompress,
    // recompute the CRC, and hand the decoder a file it cannot tell from a
    // legitimate one by checksum.
    const CookedCoat coat = MakeCoatWithCards();
    ASSERT_TRUE(coat.Groom);
    ASSERT_FALSE(coat.Level.SourceCurves.empty());

    std::vector<u8> bytes;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, bytes, reason)) << reason;
    ASSERT_GT(bytes.size(), sizeof(OloGroomFormat::FileHeader));

    OloGroomFormat::FileHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    ASSERT_EQ(header.Flags & OloGroomFormat::FlagCompressed, OloGroomFormat::FlagCompressed);

    std::vector<u8> payload = ZlibSection::Decompress(
        bytes.data() + sizeof(header), bytes.size() - sizeof(header), header.UncompressedPayloadSize,
        OloGroomFormat::MaxUncompressedPayloadSize, "GroomLodRoundTripTest");
    ASSERT_EQ(payload.size(), header.UncompressedPayloadSize);
    ASSERT_GE(payload.size(), sizeof(u32));

    // THE LAST CARD'S SOURCE MAP ENTRY ENDS JUST BEFORE THE LEVEL'S COVERAGE
    // GROWTH. There is one level, and since format v5 (#1558) a level's
    // SourceCurves is followed by its PointCoverageGrowth (f32 * PointCount);
    // since v6 (#1815) the level's ambient depth and section 11 follow that
    // (BytesAfterCoverageGrowth) -- so that u32 sits that many bytes before the
    // payload's end.
    //
    // ASSERTED, NOT ASSUMED. If the layout ever changes this reads back
    // something else and the case fails HERE, naming the reason, rather than
    // silently patching an unrelated field and then "passing" because the
    // decoder rejected the file for a completely different reason. That is the
    // difference between testing the prediction and testing a coincidence.
    const sizet growthBytes = coat.Level.PointCoverageGrowth.Num() * sizeof(f32);
    const sizet afterGrowth = BytesAfterCoverageGrowth(*coat.Groom, coat.Level);
    ASSERT_GE(payload.size(), afterGrowth + growthBytes + sizeof(u32));
    const sizet entry = payload.size() - afterGrowth - growthBytes - sizeof(u32);
    u32 tail = 0;
    std::memcpy(&tail, payload.data() + entry, sizeof(u32));
    ASSERT_EQ(tail, coat.Level.SourceCurves.back())
        << "the level's source map no longer ends where the format says; this case is patching the wrong bytes";

    // One past the end of the base groom — the index that would read past the
    // binding's root-transform array in the renderer's innermost loop.
    const u32 corrupt = coat.Groom->GetCurveCount();
    std::memcpy(payload.data() + entry, &corrupt, sizeof(corrupt));

    std::vector<u8> recompressed = ZlibSection::Compress(payload.data(), payload.size(), "GroomLodRoundTripTest");
    ASSERT_FALSE(recompressed.empty());

    std::vector<u8> forged;
    OloGroomFormat::FileHeader forgedHeader = header;
    forgedHeader.Checksum = Hash::CRC32(recompressed.data(), recompressed.size());
    forgedHeader.UncompressedPayloadSize = payload.size();
    forged.resize(sizeof(forgedHeader) + recompressed.size());
    std::memcpy(forged.data(), &forgedHeader, sizeof(forgedHeader));
    std::memcpy(forged.data() + sizeof(forgedHeader), recompressed.data(), recompressed.size());

    Ref<GroomAsset> reloaded;
    reason.clear();
    EXPECT_FALSE(GroomSerializer::DecodeFromBytes(forged.data(), forged.size(), reloaded, reason))
        << "the decoder accepted a level whose source map points past the base groom";
    EXPECT_EQ(reloaded, nullptr);
    EXPECT_NE(reason.find("maps to base curve"), std::string::npos)
        << "the refusal did not name the source map: " << reason;

    // The control: the SAME forging path with the ORIGINAL value put back must
    // produce a file that loads. Without it, this case would pass for a
    // decoder that rejected every re-compressed file — which is a different
    // bug wearing this one's clothes.
    std::memcpy(payload.data() + entry, &tail, sizeof(tail));
    std::vector<u8> clean = ZlibSection::Compress(payload.data(), payload.size(), "GroomLodRoundTripTest");
    ASSERT_FALSE(clean.empty());
    OloGroomFormat::FileHeader cleanHeader = header;
    cleanHeader.Checksum = Hash::CRC32(clean.data(), clean.size());
    cleanHeader.UncompressedPayloadSize = payload.size();
    std::vector<u8> rebuilt(sizeof(cleanHeader) + clean.size());
    std::memcpy(rebuilt.data(), &cleanHeader, sizeof(cleanHeader));
    std::memcpy(rebuilt.data() + sizeof(cleanHeader), clean.data(), clean.size());

    Ref<GroomAsset> control;
    reason.clear();
    EXPECT_TRUE(GroomSerializer::DecodeFromBytes(rebuilt.data(), rebuilt.size(), control, reason)) << reason;
    EXPECT_TRUE(control);
}

TEST(GroomLodRoundTrip, AChecksumValidFileWithACorruptCoverageGrowthIsRejectedByTheDECODER)
{
    // #1558's array, held to the same standard as the source map: the shader
    // widens a card by it with no bound of its own, so a file that arrives with
    // a growth under 1 (or a NaN) must be refused at load, not drawn.
    const CookedCoat coat = MakeCoatWithCards();
    ASSERT_TRUE(coat.Groom);
    ASSERT_FALSE(coat.Level.PointCoverageGrowth.IsEmpty());

    std::vector<u8> bytes;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, bytes, reason)) << reason;
    OloGroomFormat::FileHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    std::vector<u8> payload = ZlibSection::Decompress(
        bytes.data() + sizeof(header), bytes.size() - sizeof(header), header.UncompressedPayloadSize,
        OloGroomFormat::MaxUncompressedPayloadSize, "GroomLodRoundTripTest");
    ASSERT_EQ(payload.size(), header.UncompressedPayloadSize);

    // The last card point's growth is the f32 just before what format v6 put
    // after a level's growth (one level; BytesAfterCoverageGrowth). Asserted, as
    // above.
    const sizet afterGrowth = BytesAfterCoverageGrowth(*coat.Groom, coat.Level);
    ASSERT_GE(payload.size(), afterGrowth + sizeof(f32));
    const sizet growthEntry = payload.size() - afterGrowth - sizeof(f32);
    f32 tail = 0.0f;
    std::memcpy(&tail, payload.data() + growthEntry, sizeof(f32));
    ASSERT_EQ(std::bit_cast<u32>(tail), std::bit_cast<u32>(coat.Level.PointCoverageGrowth.Last()))
        << "the level's coverage growth no longer ends where the format says; this case is patching the wrong "
           "bytes";

    const auto forge = [&](f32 value)
    {
        std::vector<u8> patched = payload;
        std::memcpy(patched.data() + growthEntry, &value, sizeof(value));
        std::vector<u8> recompressed = ZlibSection::Compress(patched.data(), patched.size(), "GroomLodRoundTripTest");
        OloGroomFormat::FileHeader forgedHeader = header;
        forgedHeader.Checksum = Hash::CRC32(recompressed.data(), recompressed.size());
        forgedHeader.UncompressedPayloadSize = patched.size();
        std::vector<u8> forged(sizeof(forgedHeader) + recompressed.size());
        std::memcpy(forged.data(), &forgedHeader, sizeof(forgedHeader));
        std::memcpy(forged.data() + sizeof(forgedHeader), recompressed.data(), recompressed.size());
        return forged;
    };
    for (const f32 corrupt : { 0.5f, std::numeric_limits<f32>::quiet_NaN() })
    {
        const std::vector<u8> forged = forge(corrupt);
        Ref<GroomAsset> reloaded;
        reason.clear();
        EXPECT_FALSE(GroomSerializer::DecodeFromBytes(forged.data(), forged.size(), reloaded, reason)) << corrupt;
        EXPECT_EQ(reloaded, nullptr);
        EXPECT_NE(reason.find("coverage growth"), std::string::npos) << "the refusal did not name it: " << reason;
    }
    // The control: the same forging with the original value loads.
    const std::vector<u8> clean = forge(tail);
    Ref<GroomAsset> control;
    reason.clear();
    EXPECT_TRUE(GroomSerializer::DecodeFromBytes(clean.data(), clean.size(), control, reason)) << reason;
    EXPECT_TRUE(control);
}

TEST(GroomLodRoundTrip, AChecksumValidFileWithACorruptAmbientDepthIsRejectedByTheDECODER)
{
    // #1815 / #1898: section 11 is three bytes a point (tau, far tau, the
    // resolve length's code 1..127), and the strand pass reads the code back by
    // its bits with no bound of its own. A file that arrives with a length
    // byte past the last code, or with one point not cooked among cooked ones,
    // must be refused at load and say what it refused.
    const CookedCoat coat = MakeCoatWithCards(true);
    ASSERT_TRUE(coat.Groom);
    const TArray<GroomAmbientDepth::Code>& codes = coat.Groom->GetPointAmbientDepth();
    ASSERT_EQ(static_cast<u32>(codes.Num()), coat.Groom->GetPointCount());
    ASSERT_FALSE(coat.Level.PointAmbientDepth.IsEmpty()) << "the card level did not pool the base's depth";

    std::vector<u8> bytes;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*coat.Groom, bytes, reason)) << reason;
    OloGroomFormat::FileHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    std::vector<u8> payload = ZlibSection::Decompress(
        bytes.data() + sizeof(header), bytes.size() - sizeof(header), header.UncompressedPayloadSize,
        OloGroomFormat::MaxUncompressedPayloadSize, "GroomLodRoundTripTest");
    ASSERT_EQ(payload.size(), header.UncompressedPayloadSize);

    // Section 11 ends the payload: the last point's three bytes are its last
    // three. Asserted against the code in memory, so a layout change fails
    // here and not by patching the wrong bytes.
    const sizet lastCode = payload.size() - GroomAmbientDepth::kCodeBytes;
    const GroomAmbientDepth::Code last = codes.Last();
    ASSERT_EQ(payload[lastCode + 0u], static_cast<u8>(last & 0xFFu));
    ASSERT_EQ(payload[lastCode + 1u], static_cast<u8>((last >> 8u) & 0xFFu));
    ASSERT_EQ(payload[lastCode + 2u], static_cast<u8>(GroomAmbientDepth::ResolveCode(last)));
    ASSERT_GE(payload[lastCode + 2u], 1u);

    const auto forge = [&](u8 lengthByte)
    {
        std::vector<u8> patched = payload;
        patched[lastCode + 2u] = lengthByte;
        std::vector<u8> recompressed = ZlibSection::Compress(patched.data(), patched.size(), "GroomLodRoundTripTest");
        OloGroomFormat::FileHeader forgedHeader = header;
        forgedHeader.Checksum = Hash::CRC32(recompressed.data(), recompressed.size());
        forgedHeader.UncompressedPayloadSize = patched.size();
        std::vector<u8> forged(sizeof(forgedHeader) + recompressed.size());
        std::memcpy(forged.data(), &forgedHeader, sizeof(forgedHeader));
        std::memcpy(forged.data() + sizeof(forgedHeader), recompressed.data(), recompressed.size());
        return forged;
    };
    // 0 under depth bytes is a point not cooked in an array that is; 128 and
    // 255 are past the last length code.
    for (const u8 corrupt : { u8{ 0 }, u8{ 128 }, u8{ 255 } })
    {
        const std::vector<u8> forged = forge(corrupt);
        Ref<GroomAsset> reloaded;
        reason.clear();
        EXPECT_FALSE(GroomSerializer::DecodeFromBytes(forged.data(), forged.size(), reloaded, reason))
            << static_cast<u32>(corrupt);
        EXPECT_EQ(reloaded, nullptr);
        EXPECT_NE(reason.find("ambient depth"), std::string::npos) << "the refusal did not name it: " << reason;
    }
    // The control: the same forging with the original byte loads, and every
    // code comes back as it was cooked, base and level.
    const std::vector<u8> clean = forge(payload[lastCode + 2u]);
    Ref<GroomAsset> control;
    reason.clear();
    ASSERT_TRUE(GroomSerializer::DecodeFromBytes(clean.data(), clean.size(), control, reason)) << reason;
    ASSERT_TRUE(control);
    ASSERT_EQ(control->GetPointAmbientDepth().Num(), codes.Num());
    for (i32 p = 0; p < codes.Num(); ++p)
    {
        ASSERT_EQ(control->GetPointAmbientDepth()[p], codes[p]) << "base point " << p;
    }
    ASSERT_EQ(control->GetLodLevels().size(), 1u);
    ASSERT_EQ(control->GetLodLevels()[0].PointAmbientDepth.Num(), coat.Level.PointAmbientDepth.Num());
    for (i32 p = 0; p < coat.Level.PointAmbientDepth.Num(); ++p)
    {
        ASSERT_EQ(control->GetLodLevels()[0].PointAmbientDepth[p], coat.Level.PointAmbientDepth[p]) << "card point " << p;
    }
}

TEST(GroomLodRoundTrip, AGroomWithNoLevelsStillRoundTrips)
{
    // The common case, and the one that would break if section 10 were written
    // only when there was something to put in it: the reader would then have to
    // decide whether a missing section meant "old file" or "no levels", and the
    // version already answers that.
    auto pelt = Tests::GroomStrandFixture::MakePelt(200u, 4u);
    ASSERT_TRUE(pelt.Groom) << pelt.FailureReason;
    ASSERT_TRUE(pelt.Groom->GetLodLevels().empty());

    std::vector<u8> bytes;
    std::string reason;
    ASSERT_TRUE(GroomCooker::CookToBytes(*pelt.Groom, bytes, reason)) << reason;

    Ref<GroomAsset> reloaded;
    ASSERT_TRUE(GroomSerializer::DecodeFromBytes(bytes.data(), bytes.size(), reloaded, reason)) << reason;
    ASSERT_TRUE(reloaded);
    EXPECT_TRUE(reloaded->GetLodLevels().empty());
    EXPECT_EQ(reloaded->FindLodLevel(GroomRepresentation::Card), nullptr);
}
