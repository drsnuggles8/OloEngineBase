// XXH64 against the reference implementation's published values, and the
// canonicalisation rules of CanonicalHasher (issue #1841): the two things a state
// digest relies on to mean the same thing in every process.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Hash.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace OloEngine;

    u64 XXH64Of(std::string_view text, u64 seed = 0)
    {
        return Hash::XXH64(text.data(), text.size(), seed);
    }

    // Values from the xxHash reference implementation and the python-xxhash
    // documentation: the empty input, the 1-31 byte tail paths, and an input of
    // more than one whole 32-byte stripe.
    TEST(XXH64Test, MatchesTheReferenceValues)
    {
        EXPECT_EQ(XXH64Of(""), 0xEF46DB3751D8E999ull);
        EXPECT_EQ(XXH64Of("a"), 0xD24EC4F1A98C6E5Bull);
        EXPECT_EQ(XXH64Of("abc"), 0x44BC2CF5AD770999ull);
        EXPECT_EQ(XXH64Of("xxhash"), 0x32DD38952C4BC720ull);
        EXPECT_EQ(XXH64Of("xxhash", 20141025), 0xB559B98D844E0635ull);
        EXPECT_EQ(XXH64Of("Nobody inspects the spammish repetition"), 0xFBCEA83C8A378BF1ull);
    }

    TEST(XXH64Test, StreamingInAnySplitEqualsOneCall)
    {
        std::vector<u8> data(1000);
        for (sizet i = 0; i < data.size(); ++i)
            data[i] = static_cast<u8>((i * 131u + 7u) & 0xFFu);

        for (const u64 seed : { 0ull, 1ull, 0x9E3779B97F4A7C15ull })
        {
            const u64 whole = Hash::XXH64(data.data(), data.size(), seed);
            for (const sizet chunk : { sizet{ 1 }, sizet{ 3 }, sizet{ 31 }, sizet{ 32 }, sizet{ 33 }, sizet{ 257 } })
            {
                Hash::XXH64Stream stream(seed);
                for (sizet offset = 0; offset < data.size(); offset += chunk)
                    stream.Update(data.data() + offset, std::min(chunk, data.size() - offset));
                EXPECT_EQ(stream.Digest(), whole) << "seed " << seed << ", chunk " << chunk;
            }
        }

        const Hash::XXH64Stream empty;
        EXPECT_EQ(empty.Digest(), XXH64Of(""));
    }

    TEST(CanonicalHasherTest, NegativeZeroHashesAsPositiveZero)
    {
        CanonicalHasher positive;
        positive.WriteF32(0.0f);
        positive.WriteF64(0.0);
        CanonicalHasher negative;
        negative.WriteF32(-0.0f);
        negative.WriteF64(-0.0);
        EXPECT_EQ(positive.Finish(), negative.Finish());
        EXPECT_EQ(CanonicalHasher::CanonicalBits(-0.0f), 0u);
        EXPECT_EQ(CanonicalHasher::CanonicalBits(-0.0), 0ull);
    }

    TEST(CanonicalHasherTest, EveryNaNHashesAsTheOneCanonicalNaNAndIsCounted)
    {
        const f32 quiet = std::numeric_limits<f32>::quiet_NaN();
        const f32 payload = std::bit_cast<f32>(0x7FC12345u);
        const f32 negative = std::bit_cast<f32>(0xFFC00001u);
        const f64 quiet64 = std::numeric_limits<f64>::quiet_NaN();
        const f64 payload64 = std::bit_cast<f64>(0xFFF8000000ABCDEFull);

        CanonicalHasher a;
        a.WriteF32(quiet);
        a.WriteF64(quiet64);
        CanonicalHasher b;
        b.WriteF32(payload);
        b.WriteF64(payload64);
        CanonicalHasher c;
        c.WriteF32(negative);
        c.WriteF64(quiet64);
        EXPECT_EQ(a.Finish(), b.Finish());
        EXPECT_EQ(a.Finish(), c.Finish());
        EXPECT_EQ(a.GetNaNCount(), 2u);
        EXPECT_EQ(CanonicalHasher::CanonicalBits(payload), 0x7FC00000u);
        EXPECT_EQ(CanonicalHasher::CanonicalBits(payload64), 0x7FF8000000000000ull);
    }

    TEST(CanonicalHasherTest, DistinctFiniteValuesHashDifferently)
    {
        // The rules above fold only -0 and NaN payloads; every other float keeps
        // its bits, including the smallest step and denormals.
        const f32 one = 1.0f;
        const f32 nextAfterOne = std::bit_cast<f32>(std::bit_cast<u32>(one) + 1u);
        const f32 denormal = std::numeric_limits<f32>::denorm_min();
        CanonicalHasher h1;
        h1.WriteF32(one);
        CanonicalHasher h2;
        h2.WriteF32(nextAfterOne);
        CanonicalHasher h3;
        h3.WriteF32(denormal);
        CanonicalHasher h4;
        h4.WriteF32(0.0f);
        EXPECT_NE(h1.Finish(), h2.Finish());
        EXPECT_NE(h3.Finish(), h4.Finish());
        EXPECT_EQ(h1.GetNaNCount(), 0u);
    }

    TEST(CanonicalHasherTest, ValuesAreWrittenLittleEndianAtTheirDeclaredWidth)
    {
        // The hash of the writes equals XXH64 of the documented byte sequence.
        CanonicalHasher hasher(7);
        hasher.WriteU8(0x01);
        hasher.WriteU16(0x0302);
        hasher.WriteU32(0x07060504u);
        hasher.WriteU64(0x0F0E0D0C0B0A0908ull);
        hasher.WriteBool(true);
        hasher.WriteI32(-1);
        hasher.WriteF32(1.0f); // 0x3F800000
        const std::vector<u8> expected = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C,
                                           0x0D, 0x0E, 0x0F, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x80, 0x3F };
        EXPECT_EQ(hasher.Finish(), Hash::XXH64(expected.data(), expected.size(), 7));
        EXPECT_EQ(hasher.GetByteCount(), expected.size());
    }

    TEST(CanonicalHasherTest, AdjacentStringsAndSectionsCannotBeResplit)
    {
        CanonicalHasher abThenC;
        abThenC.WriteString("ab");
        abThenC.WriteString("c");
        CanonicalHasher aThenBc;
        aThenBc.WriteString("a");
        aThenBc.WriteString("bc");
        EXPECT_NE(abThenC.Finish(), aThenBc.Finish());

        CanonicalHasher inFirst;
        inFirst.BeginSection("First");
        inFirst.WriteU32(5);
        inFirst.BeginSection("Second");
        CanonicalHasher inSecond;
        inSecond.BeginSection("First");
        inSecond.BeginSection("Second");
        inSecond.WriteU32(5);
        EXPECT_NE(inFirst.Finish(), inSecond.Finish());
    }

    TEST(CanonicalHasherTest, LongWritesAndManySmallWritesAgree)
    {
        // A string longer than the internal buffer goes to the stream directly; the
        // result must not depend on that path.
        const std::string longText(1000, 'k');
        CanonicalHasher direct;
        direct.WriteU32(1);
        direct.WriteString(longText);
        CanonicalHasher piecewise;
        piecewise.WriteU32(1);
        piecewise.WriteU64(longText.size());
        for (const char ch : longText)
            piecewise.WriteU8(static_cast<u8>(ch));
        EXPECT_EQ(direct.Finish(), piecewise.Finish());

        // Finish() does not end the sequence.
        const u64 before = direct.Finish();
        direct.WriteU8(0);
        EXPECT_NE(direct.Finish(), before);
    }

    TEST(CanonicalHasherTest, TheSeedSeparatesDigests)
    {
        CanonicalHasher zero(0);
        zero.WriteU32(42);
        CanonicalHasher one(1);
        one.WriteU32(42);
        EXPECT_NE(zero.Finish(), one.Finish());
    }
} // namespace
