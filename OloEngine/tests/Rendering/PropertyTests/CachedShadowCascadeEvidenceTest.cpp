// OLO_TEST_LAYER: integration
// =============================================================================
// CachedShadowCascadeEvidenceTest.cpp
//
// The rendered contract of the cached directional cascades (#2091,
// CascadeShadowCache.h): a cached cascade keeps its static casters' depth and
// draws only the moving ones each frame, and that must not be visible.
//
// THE REFERENCE is the same pass with the cache's matrices and split but its
// static layers redrawn every frame (OLO_CSM_STATIC_CACHE_REBUILD_EVERY_FRAME),
// run through the identical frame sequence from a ResetFrameSequences. A
// correct cache gives the same frame BYTE FOR BYTE:
//
//   * Steady: nothing static changes; a small cube alternating between two
//     spots keeps the moving half (and the restore copy) busy.
//   * Edit:   on the last frame a static tower moves and a static block is
//     destroyed -- a building moved, a clearing cut -- and the frame that
//     shows it must already match: invalidated within one frame.
//   * Sun:    on the last frame the sun steps 2 degrees.
//   * TargetLost: the edit, and the cached arm's rebuilds lose their depth
//     target (OLO_FAULT_CSM_STATIC_REBUILD_TARGET_LOST, as a failed Vulkan
//     attachment view): those cascades must draw uncached that frame, still
//     matching, and rebuild on the next instead of keeping the lost layer.
//   * Masked: a resting caster that draws into the uncached cascade only is in
//     no static layer, so neither its rest nor its departure redraws one.
//   * Leaves: the moving cube disappears from a picture that is otherwise
//     still: no cascade may be kept whole with its shadow in it.
//   * Turned: a moving caster reached over the edge of the visible slice, then
//     the camera turns to where its far end was drawn.
//   * GuestsLeave, PlantsLeave: the same turn after a crowd of guests, and
//     after plants the GPU did not cull, left from all around the camera.
//   * ShaftBeyondTheSlice: the light shaft of a moving caster the fog shows
//     behind the last split, against the whole cascade (OLO_SHADOW_SAVINGS=0).
//
// THE NEGATIVE CONTROL, OLO_FAULT_CSM_STATIC_CACHE_NO_INVALIDATION, keeps the
// static layers through the edit: the old tower and the destroyed block stay
// in the shadow, and the comparison must see it. Every arm starts with one
// frame of the uncached path, so its static layers are drawn from its own
// scene and not inherited from the arm before.
//
// Forward, Forward+ and Deferred, in the default process and the
// --olo-rhi=vulkan one. PNGs: OloEditor/assets/tests/visual/
// CachedShadowCascade_<Backend>_<Path>_<Case>_<Arm>.png.
//
// Classification: integration (full pipeline, RGBA8 readback, PNG).
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "../../TestTempDir.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/AnimatedModel.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/RenderGraphDebugRuntime.h"
#include "OloEngine/Renderer/Passes/ShadowRenderPass.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/Shadow/ShadowCasterTransform.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth = 640;
        constexpr u32 kHeight = 360;
        // Frames per arm: past StaticAfterFrames (kStaticAfter), so the static
        // casters sit in the static layers and several frames reuse them.
        constexpr u32 kFrames = 10;
        constexpr u32 kStaticAfter = 3;

        const glm::vec3 kSun = glm::normalize(glm::vec3(0.3f, -0.6f, 0.55f));
        const glm::vec3 kTowerHome{ -6.0f, 7.0f, -35.0f };
        const glm::vec3 kTowerMoved{ 4.0f, 7.0f, -38.0f };
        const glm::vec3 kMoverA{ 0.0f, 3.0f, -24.0f };
        const glm::vec3 kMoverB{ 2.0f, 3.0f, -24.0f };

        enum class Arm : u8
        {
            Cached,
            RebuildEveryFrame,
            NoInvalidation, // the negative control, from the last frame on
            NoShadows,
            Uncached, // the pre-#2091 path (OLO_CSM_STATIC_CACHE=0), matrices included
        };

        [[nodiscard]] const char* ArmName(const Arm arm)
        {
            switch (arm)
            {
                case Arm::Cached:
                    return "Cached";
                case Arm::RebuildEveryFrame:
                    return "Rebuild";
                case Arm::NoInvalidation:
                    return "NoInvalidation";
                case Arm::NoShadows:
                    return "NoShadows";
                case Arm::Uncached:
                    return "Uncached";
            }
            return "?";
        }

        struct FrameDiff
        {
            sizet Differing = 0;
            u32 MaxDelta = 0;
        };

        [[nodiscard]] FrameDiff Compare(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            FrameDiff diff;
            for (sizet pixel = 0; pixel + 3 < a.size() && pixel + 3 < b.size(); pixel += 4)
            {
                u32 delta = 0;
                for (sizet c = 0; c < 3; ++c)
                    delta = std::max<u32>(delta, static_cast<u32>(std::abs(static_cast<int>(a[pixel + c]) - static_cast<int>(b[pixel + c]))));
                if (delta > 0u)
                    ++diff.Differing;
                diff.MaxDelta = std::max(diff.MaxDelta, delta);
            }
            return diff;
        }

        // Pixels a shadow darkens: lit in `unshadowed`, clearly darker in `shadowed`.
        [[nodiscard]] sizet ShadowedPixels(const std::vector<u8>& shadowed, const std::vector<u8>& unshadowed)
        {
            const auto luma = [](const std::vector<u8>& rgba, const sizet i)
            { return 0.2126f * rgba[i] + 0.7152f * rgba[i + 1] + 0.0722f * rgba[i + 2]; };
            sizet count = 0;
            for (sizet pixel = 0; pixel + 3 < shadowed.size() && pixel + 3 < unshadowed.size(); pixel += 4)
            {
                if (luma(shadowed, pixel) < luma(unshadowed, pixel) - 20.0f)
                    ++count;
            }
            return count;
        }
    } // namespace

    class CachedShadowCascadeEvidenceTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        // Submit through the real facade AFTER a rendered frame, while its
        // links are resolved. Remove both probes before the next frame draws.
        void CheckCasterLinks()
        {
            const auto& graph = RenderGraphDebugRuntime::GetActiveGraph();
            ASSERT_TRUE(graph);
            auto pass = graph->GetNode<ShadowRenderPass>("ShadowPass");
            ASSERT_TRUE(pass);
            constexpr u32 index = 1; // ground and three cubes have records
            const auto* link = Renderer3D::GetGPUSceneDrawLink(index);
            ASSERT_TRUE(link && link->m_Resolved);
            const glm::vec3 origin = Renderer3D::GetRenderOrigin();
            glm::mat4 world = link->m_CurrentTransform;
            world[3] += glm::vec4(origin + glm::vec3(32.0f, 0.0f, 0.0f), 0.0f);
            for (const u32 requested : { index, GPUSceneDrawLinkNone })
            {
                const auto rigidCount = pass->m_MeshCasters.Num();
                const auto skinCount = pass->m_SkinnedCasters.Num();
                Renderer3D::AddMeshShadowCaster({}, 3, 0, world, {}, NoBounds, false, 0xFFu, false, requested);
                Renderer3D::AddSkinnedShadowCaster({}, 3, 0, world, 0, 1, NoBounds, 0xFFu, requested);
                if (pass->m_MeshCasters.Num() != rigidCount + 1 || pass->m_SkinnedCasters.Num() != skinCount + 1)
                {
                    pass->m_MeshCasters.SetNum(rigidCount, EAllowShrinking::No);
                    pass->m_SkinnedCasters.SetNum(skinCount, EAllowShrinking::No);
                    FAIL() << "shadow submission did not reach both caster lists";
                }
                const auto rigid = pass->m_MeshCasters.Last();
                const auto skin = pass->m_SkinnedCasters.Last();
                pass->m_MeshCasters.Pop(EAllowShrinking::No);
                pass->m_SkinnedCasters.Pop(EAllowShrinking::No);
                EXPECT_EQ(rigid.drawLink, requested);
                EXPECT_EQ(skin.drawLink, requested);
                const f32 expected = link->m_CurrentTransform[3].x + (requested == index ? 0.0f : 32.0f);
                EXPECT_NEAR(ShadowCasterRelative(rigid, origin)[3].x, expected, 1.0e-4f);
                EXPECT_NEAR(ShadowCasterRelative(skin, origin)[3].x, expected, 1.0e-4f);
            }
        }

        void BuildScene() override
        {
            Scene& scene = GetScene();
            EnableRendering(kWidth, kHeight);

            m_Sun = scene.CreateEntity("Sun");
            auto& light = m_Sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = kSun;
            light.m_Color = glm::vec3(1.0f, 0.98f, 0.95f);
            light.m_Intensity = 3.5f;
            light.m_CastShadows = true;
            // Splits near 15, 31 and 54 m: the subjects 25-60 m away cast into
            // cascades 1-3, the cached ones, and the near ground into cascade 0.
            light.m_MaxShadowDistance = 120.0f;
            light.m_CascadeSplitLambda = 0.5f;

            AddPrimitive("Ground", MeshPrimitive::Plane, glm::vec3(0.0f, 0.0f, -40.0f), glm::vec3(120.0f, 1.0f, 120.0f),
                         glm::vec3(0.72f, 0.72f, 0.74f));
            ResetSubjects();
        }

        void TearDown() override
        {
            RestoreLevers();
            Levers::SetShadowSavings(m_SavingsWas);
            // A case that stops at an assertion skips its own ClearMockTime.
            Time::ClearMockTime();
            RendererAttachedTest::TearDown();
        }

        // Back to the values the process started this test with, not to
        // Unset: a run under OLO_CSM_STATIC_CACHE=0 keeps the later tests on
        // the forced-off path.
        void RestoreLevers() const
        {
            Levers::SetCsmStaticCache(m_CacheWas);
            Levers::SetCsmStaticCacheRebuildEveryFrame(m_RebuildWas);
            Levers::SetFaultCsmStaticCacheNoInvalidation(m_NoInvalidationWas);
            Levers::SetFaultCsmStaticRebuildTargetLost(m_TargetLostWas);
            Levers::SetFaultCsmMovingTargetLost(m_MovingLostWas);
        }

        Entity AddPrimitive(const char* name, MeshPrimitive primitive, const glm::vec3& position, const glm::vec3& scale,
                            const glm::vec3& albedo)
        {
            Entity entity = GetScene().CreateEntity(name);
            auto& tc = entity.GetComponent<TransformComponent>();
            tc.Translation = position;
            tc.Scale = scale;
            auto& mc = entity.AddComponent<MeshComponent>();
            mc.m_Primitive = primitive;
            Ref<Mesh> mesh = primitive == MeshPrimitive::Plane ? MeshPrimitives::CreatePlane() : MeshPrimitives::CreateCube();
            if (mesh)
                mc.m_MeshSource = mesh->GetMeshSource();
            auto& material = entity.AddComponent<MaterialComponent>();
            material.m_Material.SetBaseColorFactor(glm::vec4(albedo, 1.0f));
            return entity;
        }

        // The subjects as every arm starts them: a tall tower and a block
        // (static), and the cube that moves every frame.
        void ResetSubjects()
        {
            Scene& scene = GetScene();
            for (Entity* entity : { &m_Tower, &m_Block, &m_Mover })
            {
                if (*entity)
                    scene.DestroyEntity(*entity);
                *entity = {};
            }
            m_Tower = AddPrimitive("Tower", MeshPrimitive::Cube, kTowerHome, glm::vec3(3.0f, 14.0f, 3.0f), glm::vec3(0.55f));
            m_Block = AddPrimitive("Block", MeshPrimitive::Cube, glm::vec3(8.0f, 3.0f, -50.0f), glm::vec3(9.0f, 6.0f, 9.0f),
                                   glm::vec3(0.6f, 0.3f, 0.25f));
            m_Mover = AddPrimitive("Mover", MeshPrimitive::Cube, kMoverA, glm::vec3(2.0f), glm::vec3(0.3f, 0.4f, 0.7f));
            m_Sun.GetComponent<DirectionalLightComponent>().m_Direction = m_SunDirection;
        }

        [[nodiscard]] EditorCamera MakeCamera() const
        {
            EditorCamera camera(50.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(m_Eye, 0.0f, m_Pitch);
            return camera;
        }

        // One arm: the subjects reset, one uncached frame (so the arm's static
        // layers are drawn from its own scene), then kFrames frames from a
        // frame-sequence restart, `lastFrame` applied before the last one.
        // Returns the last frame, top row first, and its cache stats.
        void RunArm(const std::string& tag, const Arm arm, const std::function<void()>& lastFrame,
                    std::vector<u8>& outPixels, CascadeShadowCache::Stats& outStats)
        {
            ResetSubjects();
            m_Arm = arm;
            // No fault from the process's environment: an arm applies its own
            // (the negative control, a case's lastFrame) before its last frame.
            Levers::SetFaultCsmStaticCacheNoInvalidation(false);
            Levers::SetFaultCsmStaticRebuildTargetLost(false);
            Levers::SetFaultCsmMovingTargetLost(false);
            ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings();
            settings.Enabled = true;
            settings.CascadeCache.Enabled = true;
            settings.CascadeCache.FirstCachedCascade = 1;
            settings.CascadeCache.StaticAfterFrames = kStaticAfter;
            Renderer3D::GetShadowMap().SetSettings(settings);
            m_Sun.GetComponent<DirectionalLightComponent>().m_CastShadows = arm != Arm::NoShadows;

            EditorCamera camera = MakeCamera();
            Levers::SetCsmStaticCache(Levers::Tristate::Off);
            RunEditorFrames(camera, 1);
            Levers::SetCsmStaticCache(arm == Arm::Uncached ? Levers::Tristate::Off : Levers::Tristate::Unset);
            Levers::SetCsmStaticCacheRebuildEveryFrame(arm == Arm::RebuildEveryFrame);

            Renderer3D::ResetFrameSequences();
            for (u32 frame = 0; frame < kFrames; ++frame)
            {
                m_Mover.GetComponent<TransformComponent>().Translation = (m_MoverRests || frame % 2u == 0u) ? kMoverA : kMoverB;
                if (frame + 1u == kFrames)
                {
                    // The negative control drops only the edit's invalidation:
                    // the static layers were drawn right, then kept through it.
                    Levers::SetFaultCsmStaticCacheNoInvalidation(arm == Arm::NoInvalidation);
                    if (lastFrame)
                        lastFrame();
                }
                if (m_SubmitExtraCasters)
                    m_SubmitExtraCasters(frame);
                if (frame + 1u == kFrames && m_LastYaw != 0.0f)
                    camera.SetPose(m_Eye, m_LastYaw, m_Pitch);
                RunEditorFrames(camera, 1);
                if (frame + 2u == kFrames)
                    m_StatsBeforeLast = Renderer3D::GetCascadeCacheStats();
            }
            outStats = Renderer3D::GetCascadeCacheStats();
            RestoreLevers();
            CaptureFrame(tag, ArmName(arm), outPixels);
        }

        // The composited frame, top row first, written as evidence.
        void CaptureFrame(const std::string& tag, const std::string& name, std::vector<u8>& outPixels)
        {
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(outPixels, width, height)) << "no composited frame for '" << tag << "'";
            ASSERT_EQ(width, kWidth);
            ASSERT_EQ(height, kHeight);
            const sizet rowBytes = static_cast<sizet>(kWidth) * 4u;
            std::vector<u8> scratch(rowBytes);
            for (u32 y = 0; y < kHeight / 2u; ++y)
            {
                u8* top = outPixels.data() + static_cast<sizet>(y) * rowBytes;
                u8* bottom = outPixels.data() + static_cast<sizet>(kHeight - 1u - y) * rowBytes;
                std::memcpy(scratch.data(), top, rowBytes);
                std::memcpy(top, bottom, rowBytes);
                std::memcpy(bottom, scratch.data(), rowBytes);
            }
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            const std::string path =
                (dir / (TestRenderBackend::EvidenceName("CachedShadowCascade") + tag + "_" + name + ".png")).string();
            ASSERT_NE(::stbi_write_png(path.c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4, outPixels.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "stbi_write_png failed for '" << path << "'";
        }

        // The case on every rendering path: the cached arm must match the
        // rebuild-every-frame arm exactly.
        template<typename Check>
        void ForEachPath(const char* caseName, const std::function<void()>& lastFrame, Check&& check)
        {
            const struct
            {
                RenderingPath Path;
                const char* Name;
            } paths[] = { { RenderingPath::Forward, "Forward" },
                          { RenderingPath::ForwardPlus, "ForwardPlus" },
                          { RenderingPath::Deferred, "Deferred" } };
            for (const auto& path : paths)
            {
                Renderer3D::GetRendererSettings().Path = path.Path;
                Renderer3D::ApplyRendererSettings();
                const std::string tag = std::string(path.Name) + "_" + caseName;
                SCOPED_TRACE(tag);

                std::vector<u8> cached;
                CascadeShadowCache::Stats cachedStats;
                ASSERT_NO_FATAL_FAILURE(RunArm(tag, Arm::Cached, lastFrame, cached, cachedStats));
                const CascadeShadowCache::Stats beforeLast = m_StatsBeforeLast;
                std::vector<u8> rebuilt;
                CascadeShadowCache::Stats rebuiltStats;
                ASSERT_NO_FATAL_FAILURE(RunArm(tag, Arm::RebuildEveryFrame, lastFrame, rebuilt, rebuiltStats));

                const FrameDiff diff = Compare(cached, rebuilt);
                std::printf("[CachedShadowCascade] %s: cached vs rebuilt %zu px differ (max %u); last frame rebuilt %u, "
                            "restored %u, reused %u of %u cached cascades; %u static / %u moving mesh casters\n",
                            tag.c_str(), diff.Differing, diff.MaxDelta, cachedStats.Rebuilt, cachedStats.Restored,
                            cachedStats.Reused, cachedStats.CachedCascades, cachedStats.StaticMeshCasters,
                            cachedStats.DynamicMeshCasters);
                // The cascades the subjects cast into are cached, and the
                // moving cube draws over a static copy every frame.
                EXPECT_EQ(cachedStats.CachedCascades, 3u);
                EXPECT_EQ(rebuiltStats.Rebuilt, rebuiltStats.CachedCascades) << "the reference redraws every static layer";
                EXPECT_EQ(diff.Differing, 0u) << "the cached cascades changed the frame";
                check(tag, cached, cachedStats, beforeLast);
                if (::testing::Test::HasFatalFailure())
                    return;
            }
        }

        Entity m_Sun;
        Entity m_Tower;
        Entity m_Block;
        Entity m_Mover;
        CascadeShadowCache::Stats m_StatsBeforeLast;
        Arm m_Arm = Arm::Cached;
        // Casters no entity submits, added before frame `frame` of an arm.
        std::function<void(u32 frame)> m_SubmitExtraCasters;
        bool m_MoverRests = false; // the cube stands at kMoverA: nothing moves
        glm::vec3 m_SunDirection = kSun;
        f32 m_Pitch = 0.42f;
        glm::vec3 m_Eye{ 0.0f, 18.0f, 20.0f };
        f32 m_LastYaw = 0.0f; // the camera turns to this before the last frame
        const Levers::Tristate m_CacheWas = Levers::CsmStaticCache();
        const Levers::Tristate m_SavingsWas = Levers::ShadowSavings();
        const bool m_RebuildWas = Levers::CsmStaticCacheRebuildEveryFrame();
        const bool m_NoInvalidationWas = Levers::FaultCsmStaticCacheNoInvalidation();
        const bool m_TargetLostWas = Levers::FaultCsmStaticRebuildTargetLost();
        const bool m_MovingLostWas = Levers::FaultCsmMovingTargetLost();
    };

    TEST_F(CachedShadowCascadeEvidenceTest, RigidAndSkinnedCastersKeepTheirSubmittedLinks)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        for (const auto path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            SCOPED_TRACE(::testing::PrintToString(path));
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            RunEditorFrames(MakeCamera(), 2);
            const auto& resolution = Renderer3D::GetUpscaleResolution();
            ASSERT_TRUE(resolution.Latched);
            ASSERT_EQ(resolution.Path, path);
            ASSERT_NO_FATAL_FAILURE(CheckCasterLinks());
        }
    }

    TEST_F(CachedShadowCascadeEvidenceTest, ASteadyFrameFromTheCacheMatchesOneRedrawnWhole)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        ForEachPath("Steady", {},
                    [&](const std::string& tag, const std::vector<u8>& cached, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats&)
                    {
                        // Nothing static changed: no layer was redrawn, and the
                        // ones the cube moved over were restored, not redrawn.
                        EXPECT_EQ(stats.StaticMeshCasters, 3u) << "ground, tower and block";
                        EXPECT_EQ(stats.DynamicMeshCasters, 1u) << "the moving cube";
                        EXPECT_EQ(stats.Rebuilt, 0u);
                        EXPECT_GE(stats.Restored, 1u);
                        EXPECT_LT(stats.TexelsRestored, 3ull * 1024ull * 1024ull) << "a restore copied whole layers";

                        // ...and the frame holds real shadows, not a frame both
                        // arms would agree on because neither drew any.
                        std::vector<u8> unshadowed;
                        CascadeShadowCache::Stats unused;
                        RunArm(tag, Arm::NoShadows, {}, unshadowed, unused);
                        const sizet shadowed = ShadowedPixels(cached, unshadowed);
                        EXPECT_GT(shadowed, 1000u) << "the frame holds no real shadow";

                        // Against the pre-#2091 cascades: the same shadows, at a
                        // resolution SnapTexels/resolution lower and on another
                        // texel grid, so their edges move by up to a texel.
                        std::vector<u8> uncached;
                        RunArm(tag, Arm::Uncached, {}, uncached, unused);
                        const sizet shadowedBefore = ShadowedPixels(uncached, unshadowed);
                        const FrameDiff before = Compare(cached, uncached);
                        std::printf("[CachedShadowCascade] %s: %zu shadowed px (uncached %zu); against the uncached path %zu px "
                                    "differ (max %u)\n",
                                    tag.c_str(), shadowed, shadowedBefore, before.Differing, before.MaxDelta);
                        EXPECT_NEAR(static_cast<f64>(shadowed), static_cast<f64>(shadowedBefore), 0.1 * static_cast<f64>(shadowedBefore));
                    });
        Time::ClearMockTime();
    }

    TEST_F(CachedShadowCascadeEvidenceTest, AStaticEditInvalidatesTheCascadesItTouchesWithinOneFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        const auto edit = [this]()
        {
            m_Tower.GetComponent<TransformComponent>().Translation = kTowerMoved;
            GetScene().DestroyEntity(m_Block);
            m_Block = {};
        };
        ForEachPath("Edit", edit,
                    [&](const std::string& tag, const std::vector<u8>& cached, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats& beforeLast)
                    {
                        EXPECT_EQ(beforeLast.Rebuilt, 0u) << "the frame before the edit was served from the cache";
                        EXPECT_GE(stats.Rebuilt, 1u) << "the edit redrew no cascade";

                        // The negative control keeps the static layers through the
                        // edit: the comparison must see the stale shadows.
                        std::vector<u8> stale;
                        CascadeShadowCache::Stats staleStats;
                        RunArm(tag, Arm::NoInvalidation, edit, stale, staleStats);
                        const FrameDiff diff = Compare(cached, stale);
                        std::printf("[CachedShadowCascade] %s: without invalidation %zu px differ (max %u)\n", tag.c_str(),
                                    diff.Differing, diff.MaxDelta);
                        EXPECT_EQ(staleStats.Rebuilt, 0u);
                        EXPECT_GT(diff.Differing, 500u) << "the stale static layers left no visible shadow";
                    });
        Time::ClearMockTime();
    }

    // A caster can be limited to some cascades: the crowd's (#2086), or a level of
    // detail's (#2196). One that only the uncached cascade draws is in no static
    // layer. Tracked as static it redrew them twice, when it came to rest and
    // when it left.
    TEST_F(CachedShadowCascadeEvidenceTest, ACasterOnlyAnUncachedCascadeDrawsRedrawsNoStaticLayer)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        Ref<Mesh> const cube = MeshPrimitives::CreateCube();
        ASSERT_TRUE(cube && cube->GetVertexArray());
        const glm::mat4 world = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(-2.0f, 3.0f, -30.0f)), glm::vec3(2.0f));
        // At rest for longer than kStaticAfter, and gone in the last frame.
        m_SubmitExtraCasters = [&](const u32 frame)
        {
            if (frame + 1u < kFrames)
                Renderer3D::AddMeshShadowCaster(cube->GetVertexArray()->GetRHIHandle(), cube->GetIndexCount(), cube->GetBaseIndex(),
                                                world, {}, cube->GetBoundingBox().Transform(world), false, 0x1u);
        };
        ForEachPath("Masked", {},
                    [&](const std::string&, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats& beforeLast)
                    {
                        EXPECT_EQ(beforeLast.StaticMeshCasters, 3u) << "ground, tower and block";
                        EXPECT_EQ(beforeLast.DynamicMeshCasters, 2u) << "the moving cube and the masked caster";
                        EXPECT_EQ(stats.DynamicMeshCasters, 1u) << "the masked caster is still submitted";
                        EXPECT_EQ(stats.Rebuilt, 0u) << "the departure of a caster no static layer holds redrew one";
                    });
        m_SubmitExtraCasters = {};
        Time::ClearMockTime();
    }

    // In a still picture the cascades are reused whole. A guest, an animal or a
    // deforming mesh is in no signature, so when it leaves such a picture its
    // shadow must not stay behind: not in the uncached cascade (the caster 8 m
    // before the camera) and not in a cached one.
    TEST_F(CachedShadowCascadeEvidenceTest, AMovingCasterThatLeavesAStillPictureTakesItsShadowAlong)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        Ref<Mesh> const cube = MeshPrimitives::CreateCube();
        ASSERT_TRUE(cube && cube->GetVertexArray());
        m_MoverRests = true;
        for (const bool deforming : { true, false })
        {
            m_SubmitExtraCasters = [&](const u32 frame)
            {
                if (frame + 1u == kFrames)
                    return;
                for (const glm::vec3 at : { glm::vec3(-3.0f, 8.0f, 6.0f), glm::vec3(-1.0f, 3.0f, -30.0f) })
                {
                    const glm::mat4 world = glm::scale(glm::translate(glm::mat4(1.0f), at), glm::vec3(3.0f));
                    if (deforming)
                        Renderer3D::AddMeshShadowCaster(cube->GetVertexArray()->GetRHIHandle(), cube->GetIndexCount(), cube->GetBaseIndex(),
                                                        world, {}, cube->GetBoundingBox().Transform(world), false, 0xFFu, true);
                    else // no bounds: a voxel mesh that counts as moving
                        Renderer3D::AddVoxelShadowCaster(cube->GetVertexArray()->GetRHIHandle(), cube->GetIndexCount(), world);
                }
            };
            ForEachPath(deforming ? "DeformingLeaves" : "MovingLeaves", {},
                        [&](const std::string& tag, const std::vector<u8>& cached, const CascadeShadowCache::Stats& stats,
                            const CascadeShadowCache::Stats& beforeLast)
                        {
                            EXPECT_EQ(beforeLast.StillReusedMask, 0u) << "a cascade with a moving caster was reused whole";
                            EXPECT_EQ(stats.StillReusedMask, 0u) << "the frame in which it left was reused";
                            // The caster was seen: with it, the frame is another one.
                            const auto submit = m_SubmitExtraCasters;
                            m_SubmitExtraCasters = [&](const u32)
                            { submit(0); };
                            std::vector<u8> with;
                            CascadeShadowCache::Stats unused;
                            RunArm(tag, Arm::Uncached, {}, with, unused);
                            m_SubmitExtraCasters = submit;
                            std::vector<u8> without;
                            RunArm(tag, Arm::Uncached, {}, without, unused);
                            EXPECT_GT(Compare(with, without).Differing, 150u) << "the caster left no shadow in the picture";
                            EXPECT_FALSE(cached.empty());
                        });
        }
        m_SubmitExtraCasters = {};
        m_MoverRests = false;
        Time::ClearMockTime();
    }

    // The moving casters are culled to what the camera sees, but one that
    // reaches over that edge is drawn whole. The next frame must take all of it
    // back, or a camera that turns there finds the shadow of a caster that left.
    // The wall runs past the camera, from before it to behind it.
    TEST_F(CachedShadowCascadeEvidenceTest, ATurnedCameraFindsNoShadowOfACasterThatReachedOverTheEdge)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        Ref<Mesh> const cube = MeshPrimitives::CreateCube();
        ASSERT_TRUE(cube && cube->GetVertexArray());
        const auto submitWall = [&](const u32 frame)
        {
            const glm::mat4 world = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(8.0f, (frame % 2u == 0u) ? 6.0f : 7.0f, -40.0f)),
                                               glm::vec3(2.0f, 5.0f, 110.0f));
            Renderer3D::AddMeshShadowCaster(cube->GetVertexArray()->GetRHIHandle(), cube->GetIndexCount(), cube->GetBaseIndex(), world, {},
                                            cube->GetBoundingBox().Transform(world));
        };
        m_Eye = { 0.0f, 18.0f, -40.0f }; // the middle of the ground
        m_LastYaw = 2.9f;
        m_SubmitExtraCasters = [&](const u32 frame)
        {
            if (frame + 1u < kFrames)
                submitWall(frame);
        };
        ForEachPath("WallOverTheEdge", {},
                    [&](const std::string& tag, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats&)
                    {
                        EXPECT_EQ(stats.Rebuilt, 0u) << "turning redrew the static layers, so nothing stale could show";
                        // The turned view holds the wall's shadow while it stands.
                        const auto submit = m_SubmitExtraCasters;
                        std::vector<u8> without;
                        CascadeShadowCache::Stats unused;
                        RunArm(tag, Arm::Uncached, {}, without, unused);
                        m_SubmitExtraCasters = submitWall;
                        std::vector<u8> with;
                        RunArm(tag, Arm::Uncached, {}, with, unused);
                        m_SubmitExtraCasters = submit;
                        EXPECT_GT(Compare(with, without).Differing, 500u) << "the turned view does not see the wall's shadow";
                    });
        m_SubmitExtraCasters = {};
        m_LastYaw = 0.0f;
        m_Eye = { 0.0f, 18.0f, 20.0f };
        Time::ClearMockTime();
    }

    // The same with guests, which the GPU culls one by one: several stand all
    // around the camera, leave, and the camera turns to where those behind it
    // stood. All are enlarged and some sheared, so the size of the model does
    // not say how far a shadow reaches.
    TEST_F(CachedShadowCascadeEvidenceTest, ATurnedCameraFindsNoShadowOfGuestsThatLeft)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        Entity crowd = GetScene().CreateEntity("Crowd");
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           {
            const auto model = Ref<AnimatedModel>::Create("assets/models/CesiumMan/CesiumMan.gltf");
            ASSERT_TRUE(model->HasSkeleton());
            ModelImporter::PopulateAnimatedEntity(crowd, model, "assets/models/CesiumMan/CesiumMan.gltf"); }));
        crowd.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        crowd.AddComponent<CrowdAnimationComponent>();
        crowd.AddComponent<InstancedMeshComponent>();
        m_Eye = { 0.0f, 18.0f, -40.0f }; // the middle of the ground
        m_LastYaw = 2.9f;
        TArray<InstanceData> guests;
        for (u32 i = 0; i < 24u; ++i)
        {
            const f32 angle = glm::radians(15.0f * static_cast<f32>(i));
            const f32 distance = 16.0f + 9.0f * static_cast<f32>(i % 4u);
            InstanceData guest;
            guest.StableID = i + 1u;
            guest.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(distance * std::sin(angle), 0.0f, -40.0f + distance * std::cos(angle)));
            if (i % 6u == 0u)
                guest.Transform[1] = glm::vec4(0.5f, 1.0f, 0.5f, 0.0f);
            guest.Transform = glm::scale(guest.Transform, glm::vec3(4.0f));
            guests.Add(guest);
        }
        const auto place = [&](const bool present)
        {
            auto& instances = crowd.GetComponent<InstancedMeshComponent>();
            instances.Instances.Reset();
            if (present)
                instances.Instances = guests;
            instances.InvalidateMergedCache();
        };
        m_SubmitExtraCasters = [&](const u32 frame)
        {
            if (frame == 0u || frame + 1u == kFrames)
                place(frame == 0u);
            if (frame + 1u == kFrames)
                EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << "the guests cast from no crowd";
        };
        ForEachPath("GuestsLeave", {},
                    [&](const std::string& tag, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats&)
                    {
                        EXPECT_EQ(stats.Rebuilt, 0u) << "turning redrew the static layers, so nothing stale could show";
                        // The turned view holds the guests' shadows while they stand.
                        const auto submit = m_SubmitExtraCasters;
                        m_SubmitExtraCasters = [&](const u32 frame)
                        {
                            if (frame == 0u)
                                place(true);
                        };
                        std::vector<u8> with;
                        std::vector<u8> without;
                        CascadeShadowCache::Stats unused;
                        RunArm(tag, Arm::Uncached, {}, with, unused);
                        crowd.GetComponent<InstancedMeshComponent>().CastShadows = false;
                        RunArm(tag, Arm::Uncached, {}, without, unused);
                        crowd.GetComponent<InstancedMeshComponent>().CastShadows = true;
                        m_SubmitExtraCasters = submit;
                        const sizet seen = Compare(with, without).Differing;
                        std::printf("[CachedShadowCascade] %s: the guests' shadows change %zu px\n", tag.c_str(), seen);
                        EXPECT_GT(seen, 500u) << "the turned view does not see the guests' shadows";
                    });
        m_SubmitExtraCasters = {};
        Time::ClearMockTime();
    }

    // The same with plants the GPU does not cull (the lever, or a cull that
    // could not run): every one is drawn, wherever the camera looks.
    TEST_F(CachedShadowCascadeEvidenceTest, ATurnedCameraFindsNoShadowOfPlantsThatWereDrawnWithoutACull)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        constexpr f32 kMeadowSize = 110.0f;
        Entity meadow = GetScene().CreateEntity("Meadow");
        meadow.GetComponent<TransformComponent>().Translation = { -0.5f * kMeadowSize, 0.05f, -40.0f - 0.5f * kMeadowSize };
        auto& terrain = meadow.AddComponent<TerrainComponent>();
        terrain.m_WorldSizeX = kMeadowSize;
        terrain.m_WorldSizeZ = kMeadowSize;
        terrain.m_ProceduralEnabled = false;
        constexpr int kFlatSize = 33;
        const fs::path flat = TempDir("CachedShadowMeadow") / "flat.png";
        const std::vector<u8> zeros(static_cast<sizet>(kFlatSize) * kFlatSize, u8{ 0 });
        ASSERT_NE(::stbi_write_png(flat.string().c_str(), kFlatSize, kFlatSize, 1, zeros.data(), kFlatSize), 0);
        terrain.m_HeightmapPath = flat.generic_string();
        terrain.m_HeightScale = 1.0f;
        terrain.m_TessellationEnabled = false;
        terrain.m_Material = Ref<TerrainMaterial>::Create();
        TerrainLayer turf;
        turf.Name = "Turf";
        turf.BaseColor = glm::vec3(0.72f);
        terrain.m_Material->AddLayer(turf);
        terrain.m_AutoMaterial = true;
        TerrainLayerRule everywhere;
        everywhere.LayerIndex = 0;
        everywhere.HeightBlend = 0.0f;
        terrain.m_LayerRules.Add(everywhere);
        auto& foliage = meadow.AddComponent<FoliageComponent>();
        FoliageLayer reeds;
        reeds.Name = "Reeds";
        reeds.AlbedoPath = "assets/textures/grass.png";
        reeds.Density = 0.05f;
        reeds.SplatmapChannel = -1;
        reeds.MinSlopeAngle = 0.0f;
        reeds.MaxSlopeAngle = 70.0f;
        reeds.MinHeight = 3.0f;
        reeds.MaxHeight = 4.0f;
        reeds.ViewDistance = 200.0f;
        reeds.FadeStartDistance = 180.0f;
        reeds.UseAuthoredMesh = false;
        reeds.UseImpostor = false;
        reeds.AlphaCutoff = 0.25f;
        // Strong enough that the plants are moving casters in every cascade.
        reeds.WindStrength = 2.0f;
        reeds.WindSpeed = 1.0f;
        foliage.m_Layers.Add(reeds);
        foliage.m_Enabled = true;
        foliage.m_NeedsRebuild = true;

        const auto planted = [&]()
        {
            const auto& component = meadow.GetComponent<FoliageComponent>();
            return component.m_Renderer && !component.m_NeedsRebuild && !component.m_Renderer->IsRebuilding() &&
                   component.m_Renderer->GetTotalInstanceCount() > 0u;
        };
        const auto castPlantShadows = [&](const bool cast)
        {
            auto& component = meadow.GetComponent<FoliageComponent>();
            component.m_Enabled = true;
            component.m_Layers[0].CastShadows = cast;
            component.m_NeedsRebuild = true;
            for (u32 frame = 0; frame < 240u && (frame == 0u || !planted()); ++frame)
                RunEditorFrames(MakeCamera(), 1);
            ASSERT_TRUE(planted()) << "the meadow published no plants";
        };
        ASSERT_NO_FATAL_FAILURE(castPlantShadows(true));

        m_Eye = { 0.0f, 18.0f, -40.0f }; // the middle of the ground
        m_LastYaw = 2.9f;
        m_SubmitExtraCasters = [&](const u32 frame)
        {
            meadow.GetComponent<FoliageComponent>().m_Enabled = frame + 1u < kFrames;
            if (frame + 1u == kFrames)
                EXPECT_TRUE(planted()) << "no plant stood before they left";
        };
        struct RestoreCulling
        {
            const bool Was = FoliageRenderer::IsGPUCullingEnabled();
            ~RestoreCulling()
            {
                FoliageRenderer::SetGPUCullingEnabled(Was);
            }
        } const restoreCulling;
        for (const bool gpuCull : { false, true })
        {
            FoliageRenderer::SetGPUCullingEnabled(gpuCull);
            ForEachPath(gpuCull ? "PlantsLeaveCulled" : "PlantsLeave", {},
                        [&](const std::string& tag, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                            const CascadeShadowCache::Stats& beforeLast)
                        {
                            EXPECT_EQ(beforeLast.Rebuilt, 0u) << "the plants were static casters";
                            EXPECT_EQ(stats.Rebuilt, 0u) << "turning redrew the static layers, so nothing stale could show";
                            // The turned view holds the plants' shadows while they stand. Only theirs
                            // go for the picture without: the other subjects cast here too.
                            const auto submit = m_SubmitExtraCasters;
                            m_SubmitExtraCasters = [&](const u32)
                            { meadow.GetComponent<FoliageComponent>().m_Enabled = true; };
                            std::vector<u8> with;
                            std::vector<u8> without;
                            CascadeShadowCache::Stats unused;
                            RunArm(tag, Arm::Uncached, {}, with, unused);
                            ASSERT_NO_FATAL_FAILURE(castPlantShadows(false));
                            RunArm(tag, Arm::Uncached, {}, without, unused);
                            ASSERT_NO_FATAL_FAILURE(castPlantShadows(true));
                            m_SubmitExtraCasters = submit;
                            const sizet seen = ShadowedPixels(with, without);
                            std::printf("[CachedShadowCascade] %s: the plants' shadows darken %zu px\n", tag.c_str(), seen);
                            EXPECT_GT(seen, 500u) << "the turned view does not see the plants' shadows";
                        });
        }
        m_SubmitExtraCasters = {};
        Time::ClearMockTime();
    }

    // Beyond the last split no surface is shadowed, but the fog's light shafts still sample the last
    // cascade there, as far as its map reaches. A bar that moves every frame hangs behind that split,
    // outside what the splits alone make visible: its shaft must be in the fog, as with the whole
    // cascade drawn.
    TEST_F(CachedShadowCascadeEvidenceTest, TheFogShowsTheLightShaftOfACasterBeyondTheLastSplit)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        struct RestoreFog
        {
            const FogSettings Was = Renderer3D::GetFogSettings();
            ~RestoreFog()
            {
                Renderer3D::GetFogSettings() = Was;
            }
        } const restoreFog;
        FogSettings fog;
        fog.Enabled = true;
        fog.Mode = FogMode::Exponential;
        fog.Density = 0.006f;
        fog.End = 400.0f;
        fog.HeightFalloff = 0.0f;
        fog.EnableVolumetric = true;
        fog.EnableLightShafts = true;
        fog.EnableVolumetricSelfShadow = false;
        Renderer3D::GetFogSettings() = fog;
        // The sun behind the camera, which looks level: the bar hangs above the picture, and its shaft
        // runs down through the air in front of the sky, 150 to 300 m out.
        m_Pitch = 0.0f;
        m_SunDirection = glm::normalize(glm::vec3(0.0f, -0.8f, -0.4f));
        Ref<Mesh> const cube = MeshPrimitives::CreateCube();
        ASSERT_TRUE(cube && cube->GetVertexArray());
        const auto submitBar = [&](const u32 frame)
        {
            const glm::mat4 world = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, (frame % 2u == 0u) ? 92.5f : 93.5f, -110.0f)),
                                               glm::vec3(120.0f, 10.0f, 12.0f));
            Renderer3D::AddMeshShadowCaster(cube->GetVertexArray()->GetRHIHandle(), cube->GetIndexCount(), cube->GetBaseIndex(), world, {},
                                            cube->GetBoundingBox().Transform(world));
        };
        const struct
        {
            RenderingPath Path;
            const char* Name;
        } paths[] = { { RenderingPath::Forward, "Forward" },
                      { RenderingPath::ForwardPlus, "ForwardPlus" },
                      { RenderingPath::Deferred, "Deferred" } };
        for (const auto& path : paths)
        {
            Renderer3D::GetRendererSettings().Path = path.Path;
            Renderer3D::ApplyRendererSettings();
            const std::string tag = std::string(path.Name) + "_ShaftBeyondTheSlice";
            SCOPED_TRACE(tag);

            std::vector<u8> culled;
            std::vector<u8> whole;
            std::vector<u8> without;
            CascadeShadowCache::Stats unused;
            m_SubmitExtraCasters = submitBar;
            Levers::SetShadowSavings(Levers::Tristate::On);
            ASSERT_NO_FATAL_FAILURE(RunArm(tag + "_Culled", Arm::Cached, {}, culled, unused));
            Levers::SetShadowSavings(Levers::Tristate::Off);
            ASSERT_NO_FATAL_FAILURE(RunArm(tag + "_Whole", Arm::Cached, {}, whole, unused));
            m_SubmitExtraCasters = {};
            ASSERT_NO_FATAL_FAILURE(RunArm(tag + "_NoBar", Arm::Cached, {}, without, unused));
            const FrameDiff diff = Compare(culled, whole);
            const sizet seen = Compare(whole, without).Differing;
            std::printf("[CachedShadowCascade] %s: culled vs whole %zu px differ (max %u); the bar's shaft changes %zu px\n", tag.c_str(),
                        diff.Differing, diff.MaxDelta, seen);
            EXPECT_EQ(diff.Differing, 0u) << "the visible slice left out a caster whose shaft the fog shows";
            EXPECT_GT(seen, 500u) << "the bar casts no visible shaft";
        }
        Time::ClearMockTime();
    }

    TEST_F(CachedShadowCascadeEvidenceTest, ASunStepRedrawsTheCachedCascadesWithinOneFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        const auto step = [this]()
        {
            const glm::vec3 stepped =
                glm::vec3(glm::rotate(glm::mat4(1.0f), glm::radians(2.0f), glm::vec3(0, 1, 0)) * glm::vec4(kSun, 0.0f));
            m_Sun.GetComponent<DirectionalLightComponent>().m_Direction = stepped;
        };
        ForEachPath("SunStep", step,
                    [&](const std::string&, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats& beforeLast)
                    {
                        EXPECT_EQ(beforeLast.Rebuilt, 0u);
                        EXPECT_EQ(stats.Rebuilt, stats.CachedCascades) << "a sun step moves every cached cascade";
                    });
        Time::ClearMockTime();
    }

    // A hot reload keeps the shader's identity, so nothing else the cache
    // compares moves: the mesh depth program reloaded (the file unchanged, as
    // Refresh All does) must still redraw every cached static layer, for that
    // reason (CodeRabbit on #2105). The frame before is the control: nothing
    // rebuilt. That a reload redraws only once is the tracker's contract,
    // CascadeShadowCacheTest.ARefreshAllReloadRedrawsTheStaticLayersOnce.
    TEST_F(CachedShadowCascadeEvidenceTest, AReloadedDepthProgramRedrawsTheCachedCascades)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        // Called once per arm (ForEachPath runs two), so each call checks
        // its own step: one successful reload, one revision.
        const auto reload = []()
        {
            Ref<Shader> depth = Renderer3D::GetShaderLibrary().Get("ShadowDepth");
            ASSERT_TRUE(depth);
            const u64 revisionBefore = depth->GetReloadRevision();
            EXPECT_TRUE(depth->Reload()) << "the unchanged ShadowDepth.glsl did not rebuild";
            EXPECT_EQ(depth->GetReloadRevision(), revisionBefore + 1u);
        };
        ForEachPath("DepthReload", reload,
                    [&](const std::string& tag, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats& beforeLast)
                    {
                        EXPECT_EQ(beforeLast.Rebuilt, 0u);
                        EXPECT_GT(stats.CachedCascades, 0u);
                        EXPECT_EQ(stats.Rebuilt, stats.CachedCascades) << "a reloaded depth program redraws every cached cascade";
                        for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
                        {
                            if (((stats.RebuiltMask >> cascade) & 1u) == 0u)
                                continue;
                            const char* reason = stats.RebuildReason[cascade];
                            EXPECT_STREQ(reason, "depth program reloaded") << tag << " cascade " << cascade;
                        }
                    });
        Time::ClearMockTime();
    }

    TEST_F(CachedShadowCascadeEvidenceTest, ARebuildWhoseTargetWasLostKeepsNothingAndRetries)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        // The edit makes the cascades the tower meets rebuild; the fault then
        // loses those rebuilds' depth target in the cached arm only, so the
        // rebuild-every-frame arm stays the reference.
        const auto edit = [this]()
        {
            m_Tower.GetComponent<TransformComponent>().Translation = kTowerMoved;
            Levers::SetFaultCsmStaticRebuildTargetLost(m_Arm == Arm::Cached);
        };
        ForEachPath("TargetLost", edit,
                    [&](const std::string& tag, const std::vector<u8>&, const CascadeShadowCache::Stats& stats,
                        const CascadeShadowCache::Stats& beforeLast)
                    {
                        // The frame matched the reference (ForEachPath): the
                        // lost cascades drew uncached, not from a stale layer.
                        EXPECT_EQ(beforeLast.Rebuilt, 0u);
                        EXPECT_NE(stats.RebuildFailedMask, 0u) << "the edit's rebuilds lost no target";
                        EXPECT_EQ(stats.Rebuilt, 0u) << "a rebuild whose target was lost was stored";
                        EXPECT_EQ(stats.RebuiltMask & stats.RebuildFailedMask, 0u);

                        // The next frame, the fault gone, rebuilds every lost
                        // cascade instead of reusing what it never drew. It
                        // runs on the cached arm's levers, not the process's
                        // (RunArm restored those).
                        std::vector<u8> again;
                        CascadeShadowCache::Stats againStats;
                        RunArm(tag, Arm::Cached, edit, again, againStats);
                        ASSERT_EQ(againStats.RebuildFailedMask, stats.RebuildFailedMask);
                        Levers::SetCsmStaticCache(Levers::Tristate::Unset);
                        Levers::SetCsmStaticCacheRebuildEveryFrame(false);
                        Levers::SetFaultCsmStaticCacheNoInvalidation(false);
                        Levers::SetFaultCsmStaticRebuildTargetLost(false);
                        RunEditorFrames(MakeCamera(), 1);
                        const CascadeShadowCache::Stats next = Renderer3D::GetCascadeCacheStats();
                        RestoreLevers();
                        std::printf("[CachedShadowCascade] %s: lost mask 0x%x, next frame rebuilt mask 0x%x\n", tag.c_str(),
                                    stats.RebuildFailedMask, next.RebuiltMask);
                        EXPECT_EQ(next.RebuildFailedMask, 0u);
                        EXPECT_EQ(next.RebuiltMask & stats.RebuildFailedMask, stats.RebuildFailedMask)
                            << "a cascade whose rebuild lost its target was kept, not rebuilt";
                    });
        Time::ClearMockTime();
    }

    TEST_F(CachedShadowCascadeEvidenceTest, AMovingLayerWhoseTargetWasLostIsRebuiltOnTheNextFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Time::SetMockTime(5.0f);
        // The last frame of the cached arm loses the main region's target for
        // every cached cascade, after their restores removed last frame's
        // moving casters: that frame is wrong by construction. The cascades
        // must not keep it: the next frame rebuilds them and matches the
        // rebuild-every-frame reference.
        const auto loseMoving = []()
        { Levers::SetFaultCsmMovingTargetLost(true); };
        const struct
        {
            RenderingPath Path;
            const char* Name;
        } paths[] = { { RenderingPath::Forward, "Forward" },
                      { RenderingPath::ForwardPlus, "ForwardPlus" },
                      { RenderingPath::Deferred, "Deferred" } };
        for (const auto& path : paths)
        {
            Renderer3D::GetRendererSettings().Path = path.Path;
            Renderer3D::ApplyRendererSettings();
            const std::string tag = std::string(path.Name) + "_MovingLost";
            SCOPED_TRACE(tag);

            std::vector<u8> reference;
            CascadeShadowCache::Stats referenceStats;
            ASSERT_NO_FATAL_FAILURE(RunArm(tag, Arm::RebuildEveryFrame, {}, reference, referenceStats));
            // The reference one frame on, as the cached arm's next frame runs:
            // on the reference arm's levers, not the process's.
            Levers::SetCsmStaticCache(Levers::Tristate::Unset);
            Levers::SetCsmStaticCacheRebuildEveryFrame(true);
            Levers::SetFaultCsmStaticCacheNoInvalidation(false);
            Levers::SetFaultCsmStaticRebuildTargetLost(false);
            Levers::SetFaultCsmMovingTargetLost(false);
            RunEditorFrames(MakeCamera(), 1);
            RestoreLevers();
            std::vector<u8> referenceNext;
            ASSERT_NO_FATAL_FAILURE(CaptureFrame(tag, "RebuildEveryFrameNext", referenceNext));
            std::vector<u8> lost;
            CascadeShadowCache::Stats lostStats;
            ASSERT_NO_FATAL_FAILURE(RunArm(tag, Arm::Cached, loseMoving, lost, lostStats));
            EXPECT_EQ(lostStats.CachedCascades, 3u);
            ASSERT_NE(lostStats.MovingLostMask, 0u) << "the fault lost no cached cascade's moving casters";

            // The next frame, the fault gone, on the cached arm's levers.
            Levers::SetCsmStaticCache(Levers::Tristate::Unset);
            Levers::SetCsmStaticCacheRebuildEveryFrame(false);
            Levers::SetFaultCsmStaticCacheNoInvalidation(false);
            Levers::SetFaultCsmStaticRebuildTargetLost(false);
            Levers::SetFaultCsmMovingTargetLost(false);
            RunEditorFrames(MakeCamera(), 1);
            const CascadeShadowCache::Stats next = Renderer3D::GetCascadeCacheStats();
            RestoreLevers();
            std::vector<u8> after;
            ASSERT_NO_FATAL_FAILURE(CaptureFrame(tag, "NextFrame", after));

            const FrameDiff lostDiff = Compare(lost, reference);
            const FrameDiff nextDiff = Compare(after, referenceNext);
            std::printf("[CachedShadowCascade] %s: lost mask 0x%x (lost frame %zu px off the reference), next frame "
                        "rebuilt mask 0x%x, %zu px differ (max %u)\n",
                        tag.c_str(), lostStats.MovingLostMask, lostDiff.Differing, next.RebuiltMask, nextDiff.Differing,
                        nextDiff.MaxDelta);
            EXPECT_EQ(next.MovingLostMask, 0u);
            EXPECT_EQ(next.RebuiltMask & lostStats.MovingLostMask, lostStats.MovingLostMask)
                << "a cascade whose moving casters were lost was kept, not rebuilt";
            EXPECT_EQ(nextDiff.Differing, 0u) << "the frame after the loss does not match the reference";
        }
        Time::ClearMockTime();
    }
} // namespace OloEngine::Tests
