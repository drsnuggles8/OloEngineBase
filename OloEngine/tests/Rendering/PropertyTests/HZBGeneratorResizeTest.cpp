// =============================================================================
// HZBGeneratorResizeTest.cpp
//
// Regression coverage for the GTAO ghost-halo bug.
//
// HZBGenerator allocates a power-of-2 R32F texture sized to NextPow2(viewport).
// Its m_UVFactor (= viewport / HZB texture size) is what GTAO multiplies its
// screen-space sample UVs by to land inside the live viewport region of the
// HZB. So when the viewport changes but the rounded-up power-of-2 doesn't,
// the texture really doesn't need re-creating — but the UV scale *does* still
// change, because the live viewport-to-HZB ratio shifted.
//
// Previously, HZBGenerator::Resize() updated m_UVFactor only on the
// texture-re-creation path. A viewport drag like 4584x2515 -> 4582x2515 stays
// inside the same 8192x4096 bucket → early-return → m_UVFactor stayed at the
// value computed for the original viewport. GTAO then sampled the HZB at the
// *old* viewport-to-HZB ratio while normals sampled at the live ratio, and
// the AO mask landed offset from the geometry along whichever axis was being
// resized. Persistent for the rest of the session: every subsequent
// same-bucket resize re-hit the early-return.
//
// These tests pin the contract that m_UVFactor reflects the *current* live
// viewport-to-HZB ratio after every Resize(), regardless of whether the HZB
// texture itself had to be re-created.
// =============================================================================

#include "OloEnginePCH.h"

#include "RenderPropertyTest.h"

#include "OloEngine/Renderer/HZBGenerator.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"

#include <gtest/gtest.h>

#include <glad/gl.h>
#include <glm/glm.hpp>

#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // Local mirror of HZBGenerator's private NextPowerOfTwo so the
        // expected-value math below stays self-contained / readable.
        constexpr u32 NextPow2(u32 v)
        {
            --v;
            v |= v >> 1;
            v |= v >> 2;
            v |= v >> 4;
            v |= v >> 8;
            v |= v >> 16;
            ++v;
            return v;
        }

        // Expected UVFactor for a given viewport: viewport / NextPow2(viewport).
        glm::vec2 ExpectedUVFactor(u32 viewportW, u32 viewportH)
        {
            return glm::vec2(
                static_cast<f32>(viewportW) / static_cast<f32>(NextPow2(viewportW)),
                static_cast<f32>(viewportH) / static_cast<f32>(NextPow2(viewportH)));
        }
    } // namespace

    // -----------------------------------------------------------------------
    // First Resize: UVFactor should reflect the new viewport-to-HZB ratio,
    // and HZB texture dimensions should round up to the next power of 2.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, FirstResizeSetsUVFactorAndHZBDimensions)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        HZBGenerator gen;
        gen.Resize(4584u, 2515u);

        EXPECT_EQ(gen.GetHZBWidth(), NextPow2(4584u))
            << "HZB width must round up to next power of two.";
        EXPECT_EQ(gen.GetHZBHeight(), NextPow2(2515u))
            << "HZB height must round up to next power of two.";

        const auto expected = ExpectedUVFactor(4584u, 2515u);
        const auto actual = gen.GetUVFactor();
        EXPECT_FLOAT_EQ(actual.x, expected.x);
        EXPECT_FLOAT_EQ(actual.y, expected.y);
    }

    // -----------------------------------------------------------------------
    // Regression: a same-bucket resize must STILL refresh m_UVFactor, even
    // though the HZB texture itself can be reused. Both axes vary within the
    // same power-of-two range.
    //
    // Concrete: 4584x2515 -> 4578x2515 (both round up to 8192x4096).
    // Pre-fix: UVFactor stayed at (4584/8192, 2515/4096) instead of updating
    // to (4578/8192, 2515/4096) → GTAO sampled the HZB offset by 6 viewport
    // pixels along X, visible as a translucent halo on the right side of
    // every entity until the editor restarted.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, SameBucketResizeRefreshesUVFactor)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        HZBGenerator gen;

        gen.Resize(4584u, 2515u);
        const auto hzbW1 = gen.GetHZBWidth();
        const auto hzbH1 = gen.GetHZBHeight();

        gen.Resize(4578u, 2515u);

        // HZB texture dimensions should be unchanged — both viewports fall
        // inside the same 8192x4096 bucket.
        EXPECT_EQ(gen.GetHZBWidth(), hzbW1);
        EXPECT_EQ(gen.GetHZBHeight(), hzbH1);

        // But the UV factor MUST track the new viewport.
        const auto expected = ExpectedUVFactor(4578u, 2515u);
        const auto actual = gen.GetUVFactor();
        EXPECT_FLOAT_EQ(actual.x, expected.x)
            << "Same-bucket viewport-width change must refresh UVFactor.x.";
        EXPECT_FLOAT_EQ(actual.y, expected.y)
            << "Same-bucket viewport-height (unchanged here) must remain correct.";
    }

    // -----------------------------------------------------------------------
    // Y-only resize within the same bucket: matches the user-visible symptom
    // (drag the bottom viewport edge → ghost halo offset in Y). UVFactor.y
    // must follow the viewport even though hzbH is unchanged.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, SameBucketHeightOnlyResizeRefreshesUVFactorY)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        HZBGenerator gen;

        gen.Resize(1920u, 1080u);
        gen.Resize(1920u, 1054u); // both heights round up to 2048

        EXPECT_EQ(gen.GetHZBHeight(), NextPow2(1080u));
        EXPECT_EQ(gen.GetHZBHeight(), NextPow2(1054u))
            << "Sanity: 1080 and 1054 round up to the same power of two.";

        const auto expected = ExpectedUVFactor(1920u, 1054u);
        const auto actual = gen.GetUVFactor();
        EXPECT_FLOAT_EQ(actual.x, expected.x);
        EXPECT_FLOAT_EQ(actual.y, expected.y);
    }

    // -----------------------------------------------------------------------
    // X-only resize within the same bucket: matches the user-visible symptom
    // (drag the right viewport edge → ghost halo offset in X). Symmetric to
    // the Y-only test above.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, SameBucketWidthOnlyResizeRefreshesUVFactorX)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        HZBGenerator gen;

        gen.Resize(1920u, 1080u);
        gen.Resize(1820u, 1080u); // both widths round up to 2048

        EXPECT_EQ(gen.GetHZBWidth(), NextPow2(1920u));
        EXPECT_EQ(gen.GetHZBWidth(), NextPow2(1820u))
            << "Sanity: 1920 and 1820 round up to the same power of two.";

        const auto expected = ExpectedUVFactor(1820u, 1080u);
        const auto actual = gen.GetUVFactor();
        EXPECT_FLOAT_EQ(actual.x, expected.x);
        EXPECT_FLOAT_EQ(actual.y, expected.y);
    }

    // -----------------------------------------------------------------------
    // Walk a sequence of small same-bucket resizes — the realistic shape of
    // a viewport drag, which is what surfaced the bug originally. Every
    // intermediate state must have the correct UVFactor.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, ChainOfSameBucketResizesAllRefreshUVFactor)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        HZBGenerator gen;

        // Every value must be strictly greater than 1024 so NextPow2(h) is
        // 2048 for the whole walk — the test name says "same-bucket", and
        // 1024u is itself a power of two (NextPow2(1024) == 1024) so any
        // value ≤ 1024 would drop into a different bucket and trigger the
        // texture-re-create path instead of exercising the early-return.
        constexpr u32 kHeights[] = { 1080u, 1054u, 1040u, 1030u, 1027u, 1025u };
        constexpr u32 kExpectedBucket = NextPow2(kHeights[0]);
        for (const u32 h : kHeights)
        {
            ASSERT_EQ(NextPow2(h), kExpectedBucket)
                << "kHeights must all land in the same power-of-2 bucket; "
                   "h="
                << h << " maps to " << NextPow2(h)
                << " but the chain expects " << kExpectedBucket;

            gen.Resize(1920u, h);

            EXPECT_EQ(gen.GetHZBHeight(), kExpectedBucket)
                << "Same-bucket resize must not re-create the HZB texture; "
                   "h="
                << h;
            const auto expected = ExpectedUVFactor(1920u, h);
            const auto actual = gen.GetUVFactor();
            EXPECT_FLOAT_EQ(actual.x, expected.x) << "viewport height " << h;
            EXPECT_FLOAT_EQ(actual.y, expected.y) << "viewport height " << h;
        }
    }

    // -----------------------------------------------------------------------
    // Cross-bucket resize: behaviour should still be correct (this is the
    // non-buggy code path pre-fix). Guards against a regression where the
    // fix accidentally breaks the texture-re-create path.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, CrossBucketResizeUpdatesBothTextureAndUVFactor)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        HZBGenerator gen;

        gen.Resize(1920u, 1080u); // bucket 2048x2048
        const auto hzbW1 = gen.GetHZBWidth();
        const auto hzbH1 = gen.GetHZBHeight();

        gen.Resize(4584u, 2515u); // bucket 8192x4096 — different

        EXPECT_NE(gen.GetHZBWidth(), hzbW1)
            << "Cross-bucket resize must re-create the HZB texture (new width).";
        EXPECT_NE(gen.GetHZBHeight(), hzbH1)
            << "Cross-bucket resize must re-create the HZB texture (new height).";

        const auto expected = ExpectedUVFactor(4584u, 2515u);
        const auto actual = gen.GetUVFactor();
        EXPECT_FLOAT_EQ(actual.x, expected.x);
        EXPECT_FLOAT_EQ(actual.y, expected.y);
    }

    // -----------------------------------------------------------------------
    // Issue #1503: every level is the true reduce of its parent, including the
    // levels of the SECOND dispatch batch (mip 4 up), which read their parent
    // back through the HZB's own sampler. On GL a compute-written chain never
    // counts as mipmapped, so that sampler had no mip filter and textureLod
    // read LEVEL 0 at the parent's texel centres. Occlusion culling and SSR's
    // HiZ read these levels with texelFetch and got the under-reduced values.
    //
    // Input: 64 x 64 depth 0.5, with ONE far texel (0.9) at (1, 1). Mip 4's
    // texel (0, 0) is the max over the 16 x 16 block holding it: 0.9. The
    // level-0 read lands between texels 3 and 4 of that block and misses the
    // far texel: 0.5.
    // -----------------------------------------------------------------------
    TEST(HZBGeneratorResizeTest, SecondBatchLevelsAreTheTrueReduceOfTheirParent)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        constexpr u32 kSize = 64u;
        std::vector<f32> depth(static_cast<std::size_t>(kSize) * kSize, 0.5f);
        depth[1u * kSize + 1u] = 0.9f;
        TextureSpecification spec;
        spec.Width = kSize;
        spec.Height = kSize;
        spec.Format = ImageFormat::R32F;
        spec.GenerateMips = false;
        Ref<Texture2D> sceneDepth = Texture2D::Create(spec);
        ASSERT_TRUE(sceneDepth);
        sceneDepth->SetData(depth.data(), static_cast<u32>(depth.size() * sizeof(f32)));

        HZBGenerator gen;
        gen.Initialize();
        gen.SetReduceMode(HZBGenerator::ReduceMode::Max);
        gen.Resize(kSize, kSize);
        ASSERT_GE(gen.GetMipCount(), 5u) << "a 64 x 64 HZB must reach mip 4, the first second-batch level";
        gen.Generate(sceneDepth->GetRHIHandle());
        ::glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

        const auto hzb = static_cast<GLuint>(RHI::ResourceRegistry::Get().ResolveNativeForBackend(gen.GetHZBTexture()));
        ASSERT_NE(hzb, 0u);
        const auto readLevel = [hzb](GLint level, GLint side)
        {
            std::vector<f32> texels(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), -1.0f);
            ::glGetTextureImage(hzb, level, GL_RED, GL_FLOAT, static_cast<GLsizei>(texels.size() * sizeof(f32)),
                                texels.data());
            return texels;
        };
        // First batch (shared-memory reduce) as the control, then the level the
        // parent read produces.
        EXPECT_FLOAT_EQ(readLevel(3, 8)[0], 0.9f) << "mip 3, first batch: the control this test's input is built on";
        EXPECT_FLOAT_EQ(readLevel(4, 4)[0], 0.9f)
            << "mip 4 is not the max of its parent: the second batch read the parent at level 0 (issue #1503)";
        EXPECT_FLOAT_EQ(readLevel(4, 4)[1], 0.5f) << "a block without the far texel must stay at the base depth";

        gen.Shutdown();
    }

    // -----------------------------------------------------------------------
    // Under a dynamic render scale the frame fills only the [0, render)
    // corner of the depth (#1537). With the source extent set, the margin's
    // depth reaches no level: the mip-0 copy repeats the frame's edge, so a
    // coarse texel at or past the edge reduces only rendered depth. Run for
    // both reduce operators, with margin depth on the side each would pick
    // (far for Max, near for Min), and the same pyramid without the extent as
    // the control that shows the margin otherwise leaks in.
    //
    // Input: 64 x 64, rendered corner 32 x 32 at 0.5, margin at `margin`.
    // -----------------------------------------------------------------------
    // The occlusion cull reads the retained pyramid a frame after it was built,
    // and the render scale can change in between (Renderer3D::SetRenderScale,
    // an upscale preset holding the scale at 1.0, a frozen culling camera). The
    // reader maps FRAME uv through the corner the pyramid was BUILT from, which
    // only a generate may change: a SetSourceExtent for the next generate must
    // not move it (#1822).
    TEST(HZBGeneratorResizeTest, TheGeneratedUVFactorIsTheBuiltCornerUntilTheNextGenerate)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        constexpr u32 kWidth = 100u; // a 128 x 64 pyramid
        constexpr u32 kHeight = 60u;
        TextureSpecification spec;
        spec.Width = kWidth;
        spec.Height = kHeight;
        spec.Format = ImageFormat::R32F;
        spec.GenerateMips = false;
        Ref<Texture2D> sceneDepth = Texture2D::Create(spec);
        ASSERT_TRUE(sceneDepth);
        std::vector<f32> depth(static_cast<std::size_t>(kWidth) * kHeight, 0.5f);
        sceneDepth->SetData(depth.data(), static_cast<u32>(depth.size() * sizeof(f32)));

        HZBGenerator gen;
        gen.Initialize();
        gen.Resize(kWidth, kHeight);
        ASSERT_EQ(gen.GetHZBWidth(), 128u);
        ASSERT_EQ(gen.GetHZBHeight(), 64u);

        // Built at half scale: the 50 x 30 corner.
        gen.SetSourceExtent(50u, 30u);
        gen.Generate(sceneDepth->GetRHIHandle());
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().x, 50.0f / 128.0f);
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().y, 30.0f / 64.0f);

        // The scale changes before the read: the extent for the NEXT generate
        // moves, the pyramid in hand does not.
        gen.SetSourceExtent(75u, 45u);
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().x, 50.0f / 128.0f) << "a SetSourceExtent moved the built corner";
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().y, 30.0f / 64.0f) << "a SetSourceExtent moved the built corner";

        gen.Generate(sceneDepth->GetRHIHandle());
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().x, 75.0f / 128.0f);
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().y, 45.0f / 64.0f);

        // No extent: the whole source, the generator's own viewport factor.
        gen.SetSourceExtent(0u, 0u);
        gen.Generate(sceneDepth->GetRHIHandle());
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().x, gen.GetUVFactor().x);
        EXPECT_FLOAT_EQ(gen.GetGeneratedUVFactor().y, gen.GetUVFactor().y);
        gen.Shutdown();
    }

    TEST(HZBGeneratorResizeTest, ASourceExtentKeepsTheUnrenderedMarginOutOfEveryLevel)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        constexpr u32 kSize = 64u;
        constexpr u32 kRendered = 32u;
        struct Case
        {
            HZBGenerator::ReduceMode Mode;
            f32 Margin;
            const char* Name;
        };
        for (const Case c : { Case{ HZBGenerator::ReduceMode::Max, 0.9f, "max" }, Case{ HZBGenerator::ReduceMode::Min, 0.1f, "min" } })
        {
            SCOPED_TRACE(c.Name);
            std::vector<f32> depth(static_cast<std::size_t>(kSize) * kSize, c.Margin);
            for (u32 y = 0; y < kRendered; ++y)
                for (u32 x = 0; x < kRendered; ++x)
                    depth[(y * kSize) + x] = 0.5f;
            TextureSpecification spec;
            spec.Width = kSize;
            spec.Height = kSize;
            spec.Format = ImageFormat::R32F;
            spec.GenerateMips = false;
            Ref<Texture2D> sceneDepth = Texture2D::Create(spec);
            ASSERT_TRUE(sceneDepth);
            sceneDepth->SetData(depth.data(), static_cast<u32>(depth.size() * sizeof(f32)));

            const auto build = [&](u32 extent, auto&& check)
            {
                HZBGenerator gen;
                gen.Initialize();
                gen.SetReduceMode(c.Mode);
                gen.Resize(kSize, kSize);
                ASSERT_GE(gen.GetMipCount(), 6u);
                gen.SetSourceExtent(extent, extent);
                gen.Generate(sceneDepth->GetRHIHandle());
                ::glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
                const auto hzb = static_cast<GLuint>(RHI::ResourceRegistry::Get().ResolveNativeForBackend(gen.GetHZBTexture()));
                ASSERT_NE(hzb, 0u);
                const auto readLevel = [hzb](GLint level, GLint side)
                {
                    std::vector<f32> texels(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), -1.0f);
                    ::glGetTextureImage(hzb, level, GL_RED, GL_FLOAT, static_cast<GLsizei>(texels.size() * sizeof(f32)),
                                        texels.data());
                    return texels;
                };
                check(readLevel);
                gen.Shutdown();
            };

            // The control: without an extent the margin reaches the levels
            // past the edge.
            build(0u, [&](const auto& readLevel)
                  { EXPECT_FLOAT_EQ(readLevel(4, 4)[2], c.Margin) << "control: mip 4 past the edge must see the margin"; });

            build(kRendered, [&](const auto& readLevel)
                  {
                      // Mip 1, the last rendered column pair and the first past it.
                      const auto mip1 = readLevel(1, 32);
                      EXPECT_FLOAT_EQ(mip1[(15u * 32u) + 15u], 0.5f) << "mip 1 at the rendered edge";
                      EXPECT_FLOAT_EQ(mip1[(15u * 32u) + 16u], 0.5f) << "mip 1 past the edge repeats the frame's edge";
                      // Mip 4 (16 x 16 blocks): inside, and the block past the edge.
                      const auto mip4 = readLevel(4, 4);
                      EXPECT_FLOAT_EQ(mip4[(1u * 4u) + 1u], 0.5f) << "mip 4 at the rendered edge";
                      EXPECT_FLOAT_EQ(mip4[2], 0.5f) << "mip 4 past the edge must not reduce the margin";
                      EXPECT_FLOAT_EQ(mip4[(3u * 4u) + 3u], 0.5f) << "mip 4 in the far corner of the margin";
                      // Mip 5 (32 x 32 blocks): the block that is all margin.
                      EXPECT_FLOAT_EQ(readLevel(5, 2)[1], 0.5f) << "mip 5 over the margin"; });
        }
    }
} // namespace OloEngine::Tests
