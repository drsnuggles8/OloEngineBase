#include "OloEnginePCH.h"

// OLO_TEST_LAYER: integration
// =============================================================================
// GroomWorldReleaseTest -- issue #2108, what a furred world leaves behind.
//
// The groom pass lives as long as the renderer, and before #2108 the scene
// reset kept almost everything it had built from the world it drew: the strand
// cache, the shared rest streams and coat bakes, the rest walks (each holding
// its groom asset by Ref), the body bakes and the scratch the largest coat
// grew. Their own releases are timed in groom frames, so once no later frame
// drew fur, nothing released them. A coat test kept 1-1.4 GB after its
// teardown, and a full single-process sweep crossed the 6 GB ceiling.
//
// The case draws a large coat, releases its world the way every
// RendererAttachedTest teardown and every host's scene switch does (the scene
// and its asset go, then Renderer3D::ResetSceneState), and checks, before any
// further frame, that the pass holds nothing and that nothing in the renderer
// keeps the groom asset alive: a frame would recycle the last frame's groom
// requests and retire the ray-traced proxies, and so hide what a world that
// is followed by no frame keeps. Then, after a few empty frames (deferred GPU
// deletes wait for them), that the renderer's memory tracker counts the GPU
// memory it counted before the coat was built. A small coat drawn and released
// first takes the one-time costs (the groom shaders, their pipelines, each
// pass's first frame) out of the measurement.
//
// A second case does the same for the ray-traced half of the world (#2130):
// the acceleration structures and the deformed vertex streams. A third covers
// the by-address tables filled from the world's materials and emitters.
//
// The process's resident set is printed, not checked: the coat's buffers live
// in device memory, so it grew the process by 110-260 MiB of the 580 MiB the
// pass held, and the reset as on master kept the pass's 584 MiB while the
// process kept 59 MiB on GL and 8 MiB on Vulkan (GPU cell M1, #2108). The
// tracker sees the pass's buffers on both backends.
// =============================================================================

#include "../../MemoryCeiling.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestTempDir.h"

#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomBuilder.h"
#include "OloEngine/Groom/GroomCooker.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Passes/GpuPathTracerPass.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/RayTracing/DeformedSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/RayTracingScene.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 640;
        constexpr u32 kHeight = 360;
        constexpr u64 kMiB = 1024ull * 1024ull;

        // A hemisphere of strands over a unit sphere, grown as the strand
        // evidence test grows its coat, at `strands` strands of `points` points.
        Ref<GroomAsset> BuildHemisphereCoat(const char* name, u32 strands, u32 points)
        {
            GroomBuilder builder;
            std::string reason;
            u16 group = 0;
            EXPECT_TRUE(builder.AddGroup("coat", group, reason)) << reason;
            constexpr f32 kGoldenAngle = 2.39996323f;
            std::vector<glm::vec3> curve;
            std::vector<f32> widths;
            for (u32 s = 0; s < strands; ++s)
            {
                const f32 t = (static_cast<f32>(s) + 0.5f) / static_cast<f32>(strands);
                const f32 cosTheta = 1.0f - t;
                const f32 sinTheta = std::sqrt(std::max(0.0f, 1.0f - (cosTheta * cosTheta)));
                const f32 phi = kGoldenAngle * static_cast<f32>(s);
                const glm::vec3 normal(sinTheta * std::cos(phi), cosTheta, sinTheta * std::sin(phi));
                curve.clear();
                widths.clear();
                for (u32 p = 0; p < points; ++p)
                {
                    const f32 along = static_cast<f32>(p) / static_cast<f32>(points - 1u);
                    glm::vec3 point = normal * (1.0f + (0.4f * along));
                    point.y -= 0.3f * along * along;
                    curve.push_back(point);
                    widths.push_back(0.004f * (1.0f - (0.8f * along)));
                }
                GroomCurveInput input;
                input.Points = curve;
                input.Widths = widths;
                input.RootUV = { std::fmod(phi / (2.0f * 3.14159265f), 1.0f), t };
                input.GroupId = group;
                input.IsGuide = (s % 25u) == 0u;
                EXPECT_TRUE(builder.AddCurve(input, reason)) << reason;
            }
            builder.SetName(name);
            Ref<GroomAsset> groom = builder.Build(reason);
            EXPECT_TRUE(groom) << reason;
            if (groom)
            {
                EXPECT_TRUE(GroomCooker::Canonicalize(*groom, reason)) << reason;
            }
            return groom;
        }
    } // namespace

    class GroomWorldReleaseTest : public RendererAttachedTest
    {
      protected:
        // Nothing here reads a GL object: the case runs in the Vulkan process too.
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        // The coats are memory-only assets, so the case needs a project with an
        // asset manager; the project isolation listener puts back what was active.
        void BuildScene() override
        {
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                std::error_code ec;
                const std::filesystem::path projectDir = TempDir("project");
                std::filesystem::create_directories(projectDir / "Assets", ec);
                ASSERT_FALSE(ec) << "cannot create the temp project directory";
                {
                    std::ofstream proj(projectDir / "Release.oloproj");
                    proj << "Project:\n"
                            "  Name: GroomWorldRelease\n"
                            "  StartScene: \"\"\n"
                            "  AssetDirectory: \"Assets\"\n"
                            "  ScriptModulePath: \"\"\n";
                }
                ASSERT_TRUE(Project::Load(projectDir / "Release.oloproj"));
                auto assetManager = Ref<EditorAssetManager>::Create();
                assetManager->Initialize(false);
                Project::SetAssetManager(assetManager);
            }
            EnableRendering(kWidth, kHeight);
        }

        // A world of one body and one coat, drawn for `frames` frames. The coat's
        // asset is held by the asset manager, the scene and m_CoatAsset.
        void DrawCoat(const char* name, u32 strands, u32 points, u32 frames)
        {
            SetScene(Scene::Create());
            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();
            {
                Entity light = scene.CreateEntity("Sun");
                auto& dl = light.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(-0.35f, -0.7f, -0.6f));
                dl.m_Intensity = 3.0f;
            }
            {
                Entity body = scene.CreateEntity("Body");
                body.GetComponent<TransformComponent>().Scale = glm::vec3(0.98f);
                auto& mc = body.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Sphere;
                if (Ref<Mesh> mesh = MeshPrimitives::CreateSphere())
                    mc.m_MeshSource = mesh->GetMeshSource();
            }
            {
                Ref<GroomAsset> groom = BuildHemisphereCoat(name, strands, points);
                ASSERT_TRUE(groom);
                m_CoatAsset = groom;
                m_CoatHandle = AssetManager::AddMemoryOnlyAsset<GroomAsset>(groom);
                ASSERT_NE(static_cast<u64>(m_CoatHandle), 0u);
                Entity coat = scene.CreateEntity("Coat");
                auto& gc = coat.AddComponent<GroomComponent>();
                gc.m_Groom = m_CoatHandle;
                gc.m_ShowPreview = false;
                gc.m_RenderStrands = true;
                gc.m_MaxRenderStrands = strands;
            }
            RunEditorFrames(Camera(), frames);
        }

        // What a teardown and a host's scene switch do: the scene and its assets
        // go, and the renderer's scene reset runs. No frame follows.
        void ReleaseWorld()
        {
            SetScene(Scene::Create());
            if (m_CoatHandle != 0)
            {
                AssetManager::RemoveAsset(m_CoatHandle);
                m_CoatHandle = 0;
            }
            m_CoatAsset = nullptr;
            Renderer3D::ResetSceneState();
        }

        // A few frames of the empty world, as the next test or scene draws: a
        // buffer released between frames is deleted by the backend only once
        // the frames that may still read it have retired.
        void DrawEmptyWorld()
        {
            EnableRendering(kWidth, kHeight);
            RunEditorFrames(Camera(), 4u);
        }

        // A bent two-bone cube beside the coat: the ray-traced scene deforms it
        // into a vertex stream of its own and builds a refittable BLAS over it.
        void AddSkinnedMesh()
        {
            const Ref<Mesh> skinned = MeshPrimitives::CreateMultiBoneAnimatedCube();
            ASSERT_TRUE(skinned && skinned->GetMeshSource() && skinned->GetMeshSource()->GetSkeleton());
            const SkeletonData& source = *skinned->GetMeshSource()->GetSkeleton();
            Ref<Skeleton> skeleton = Ref<Skeleton>::Create(source.m_LocalTransforms.size());
            static_cast<SkeletonData&>(*skeleton) = source;
            Entity cube = GetScene().CreateEntity("SkinnedCube");
            cube.GetComponent<TransformComponent>().Translation = { 1.6f, 0.0f, 0.0f };
            cube.AddComponent<MeshComponent>().m_MeshSource = skinned->GetMeshSource();
            cube.AddComponent<SkeletonComponent>(skeleton);
        }

        [[nodiscard]] static EditorCamera Camera()
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 100.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(glm::vec3(0.0f, 0.6f, 4.0f), 0.0f, -0.12f);
            return camera;
        }

        AssetHandle m_CoatHandle = 0;
        Ref<GroomAsset> m_CoatAsset;
    };

    // #2108. Red before the fix: the pass kept the coat's strand cache and bake
    // scratch after the reset, and the process kept the coat's resident set.
    TEST_F(GroomWorldReleaseTest, ASceneResetGivesBackEverythingTheCoatBuilt)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);

        // The one-time costs, out of the measurement.
        ASSERT_NO_FATAL_FAILURE(DrawCoat("WarmUpCoat", 2000u, 8u, 4u));
        ReleaseWorld();
        DrawEmptyWorld();
        const RendererMemoryTracker& tracker = RendererMemoryTracker::GetInstance();
        const u64 before = CurrentResidentBytes();
        const u64 gpuBefore = tracker.GetGpuResidentBytes();

        ASSERT_NO_FATAL_FAILURE(DrawCoat("LargeCoat", 400000u, 16u, 8u));
        const WeakRef<GroomAsset> asset = m_CoatAsset;
        const u64 drawn = CurrentResidentBytes();
        const u64 gpuDrawn = tracker.GetGpuResidentBytes();
        const GroomRenderStats::MemoryBreakdown held = pass->GetStats().Memory;
        ASSERT_TRUE(pass->HoldsWorldCache()) << "the coat was not drawn: the pass built nothing to release";
        ASSERT_GT(held.CpuBytes() + held.GpuBytes(), 0u) << "the coat was not drawn: the pass accounts nothing";

        ReleaseWorld();
        // What the renderer holds once the world is gone, before a frame
        // recycles or retires anything.
        const GroomRenderStats::MemoryBreakdown left = pass->GetStats().Memory;
        EXPECT_FALSE(pass->HoldsWorldCache()) << "the groom pass kept something it built from the released world";
        EXPECT_EQ(left.CpuBytes(), 0u) << "the groom pass still accounts CPU memory for the released world";
        EXPECT_EQ(left.GpuBytes(), 0u) << "the groom pass still accounts GPU memory for the released world";
        EXPECT_EQ(pass->RetainedScratchBytes(), 0u) << "the groom pass kept the released coat's scratch";
        EXPECT_TRUE(Renderer3D::GetGroomStrandRequests().IsEmpty())
            << "the reset kept the released world's last groom submissions";
        EXPECT_FALSE(asset.IsValid()) << "something in the renderer still holds the released world's groom asset";

        DrawEmptyWorld();
        const u64 after = CurrentResidentBytes();
        const u64 gpuAfter = tracker.GetGpuResidentBytes();

        const auto mib = [](u64 bytes)
        { return static_cast<f64>(bytes) / static_cast<f64>(kMiB); };
        const auto growth = [](u64 from, u64 to)
        { return to > from ? to - from : 0u; };
        const u64 grown = growth(before, drawn);
        const u64 kept = growth(before, after);
        const u64 gpuGrown = growth(gpuBefore, gpuDrawn);
        const u64 gpuKept = growth(gpuBefore, gpuAfter);
        std::printf("[groom-release] tracked GPU %.0f MiB before the coat, %.0f MiB drawn (+%.0f), %.0f MiB after the "
                    "reset and four empty frames (kept %.0f); resident %.0f MiB before, +%.0f drawn, kept %.0f; the "
                    "pass held %.1f MiB CPU and %.1f MiB GPU, and holds %.1f and %.1f\n",
                    mib(gpuBefore), mib(gpuDrawn), mib(gpuGrown), mib(gpuAfter), mib(gpuKept), mib(before), mib(grown),
                    mib(kept), mib(held.CpuBytes()), mib(held.GpuBytes()), mib(left.CpuBytes()),
                    mib(left.GpuBytes()));
        std::fflush(stdout);

        // What the whole renderer says, not only the pass. The control first: the
        // coat must have grown the tracked GPU memory, or a small "kept" proves nothing.
        ASSERT_GT(gpuGrown, 128u * kMiB) << "the large coat grew the tracked GPU memory by only " << mib(gpuGrown)
                                         << " MiB: too little to measure a release against";
        EXPECT_LT(gpuKept, std::max<u64>(64u * kMiB, gpuGrown / 5u))
            << "the renderer kept " << mib(gpuKept) << " of the " << mib(gpuGrown)
            << " MiB of tracked GPU memory the coat grew it by";
    }

    // #2130: the ray-traced half of the same reset. The acceleration structures
    // and the deformed vertex streams were retired only when a next frame no
    // longer offered their geometry, so a world followed by no frame kept them,
    // with the TLAS, its instance buffers and the build scratch.
    TEST_F(GroomWorldReleaseTest, ASceneResetRetiresTheRayTracedWorldWithoutAFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RayTracing::RayTracingScene& rayTracing = Renderer3D::GetRayTracingScene();
        if (!rayTracing.IsAvailable())
            GTEST_SKIP() << "no ray-tracing device in this process: there is no acceleration structure to release";
        if (!HeapBinding::ShaderHeapIndexingSupported())
            GTEST_SKIP() << "this device cannot index the descriptor heap from a shader: ray-traced shadows trace nothing";
        const RayTracing::DeformedSurfaceCache& deformed = Renderer3D::GetDeformedSurfaceCache();

        // Something must trace the coat, or it stays out of the acceleration
        // structure: ray-traced shadows, on the one path that has them. The
        // shadow settings are process-wide.
        struct ShadowSettingsRestore
        {
            ShadowSettings Settings = Renderer3D::GetShadowMap().GetSettings();
            ~ShadowSettingsRestore()
            {
                Renderer3D::GetShadowMap().SetSettings(Settings);
            }
        } const restoreShadows;
        ShadowSettings traced = restoreShadows.Settings;
        traced.Enabled = true;
        traced.Technique = ShadowTechnique::RayTraced;
        Renderer3D::GetShadowMap().SetSettings(traced);
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        // The backend's own residency: what it allocated and has not retired.
        const auto liveBytes = []()
        {
            const auto entries = RendererMemoryTracker::GetInstance().GetOwnerEntries("RayTracing");
            u64 bytes = 0;
            if (entries)
                for (const auto& entry : entries->Live)
                    bytes += entry.m_Size;
            return bytes;
        };
        const auto drawWorld = [&]()
        {
            ASSERT_NO_FATAL_FAILURE(DrawCoat("TracedCoat", 2000u, 8u, 1u));
            ASSERT_NO_FATAL_FAILURE(AddSkinnedMesh());
            for (auto&& [entity, light] : GetScene().GetAllEntitiesWith<DirectionalLightComponent>().each())
                light.m_RayTracedShadows = true;
            RunEditorFrames(Camera(), 6u);
            const auto& blas = rayTracing.GetStats().Resident.BlasByClass;
            ASSERT_GT(blas[static_cast<sizet>(RayTracing::GeometryClass::Static)], 0u) << "the body has no BLAS";
            ASSERT_GT(deformed.GetStats().ResidentSurfaces, 0u) << "the skinned cube has no deformed stream";
            ASSERT_GT(Renderer3D::GetGroomSurfaceCache().GetStats().GroomsRepresented, 0u) << "the coat has no ray-traced proxy";
            ASSERT_NE(rayTracing.GetTlasDeviceAddress(), 0u);
            ASSERT_GT(liveBytes(), 0u);
        };
        ASSERT_NO_FATAL_FAILURE(drawWorld());
        const u64 drawn = liveBytes();

        ASSERT_TRUE(Renderer3D::GetRayTracingDemand().Any());

        ReleaseWorld();
        EXPECT_FALSE(Renderer3D::GetRayTracingDemand().Any()) << "the released world still counts as traced";
        EXPECT_EQ(liveBytes(), 0u) << "the ray-tracing backend kept part of the released world's " << drawn << " bytes";
        EXPECT_EQ(rayTracing.GetStats().Resident.AccelerationStructureBytes, 0u);
        EXPECT_EQ(rayTracing.GetTlasDeviceAddress(), 0u) << "a TLAS over retired structures is still published";
        EXPECT_EQ(rayTracing.GetShadowTlasDeviceAddress(), 0u);
        EXPECT_EQ(deformed.GetStats().ResidentSurfaces, 0u) << "the released world's deformed streams are resident";
        EXPECT_EQ(deformed.GetStats().ResidentBytes, 0u);
        EXPECT_TRUE(deformed.IsEnabled());

        // The next worlds trace again: an empty one, then this one rebuilt.
        {
            // No light asks for traced shadows in it, so it has no consumer of its
            // own and would build nothing (#2167).
            const Renderer3D::ScopedRayTracingRequest request;
            DrawEmptyWorld();
            EXPECT_NE(rayTracing.GetTlasDeviceAddress(), 0u) << "the released world withholds the next one's TLAS";
        }
        ASSERT_NO_FATAL_FAILURE(drawWorld());
        ReleaseWorld();
    }

    // The tables a frame fills from the world's materials and emissive meshes and
    // the shaders read by address: the deferred path's material maps and the path
    // tracer's two. A frame without the world rewrites or drops them, except the
    // emissive one, which an empty world leaves as it was.
    TEST_F(GroomWorldReleaseTest, ASceneResetReleasesTheMaterialTablesOfTheWorld)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!Renderer3D::GetRayTracingScene().IsAvailable())
            GTEST_SKIP() << "no ray-tracing device in this process: nothing fills the path tracer's tables";
        if (!HeapBinding::ShaderHeapIndexingSupported())
            GTEST_SKIP() << "this device cannot index the descriptor heap from a shader: nothing fills the texture tables";
        const GpuPathTracerPass* tracer = Renderer3D::GetGpuPathTracerPass();
        ASSERT_NE(tracer, nullptr);

        const std::vector<std::string> tables{ "PathTracerEmissive", "PathTracerMaterialTextures", "RasterMaterialTextures" };
        const auto held = [&tables]()
        {
            std::vector<std::string> names = Renderer3D::DebugLiveGpuOwningStatics();
            std::erase_if(names, [&tables](const std::string& name)
                          { return std::ranges::find(tables, name) == tables.end(); });
            return names;
        };
        const auto drawWorld = [&]()
        {
            SetScene(Scene::Create());
            EnableRendering(kWidth, kHeight);
            Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
            Renderer3D::ApplyRendererSettings();
            auto& settings = Renderer3D::GetPostProcessSettings().GpuPathTracer;
            settings.Enabled = true;
            settings.SampleTextures = true;
            const Ref<Mesh> sphere = MeshPrimitives::CreateSphere();
            ASSERT_TRUE(sphere);
            Entity lamp = GetScene().CreateEntity("Lamp");
            lamp.AddComponent<MeshComponent>().m_MeshSource = sphere->GetMeshSource();
            lamp.AddComponent<MaterialComponent>().m_Material.SetEmissiveFactor(glm::vec4(4.0f, 3.0f, 2.0f, 0.0f));
            RunEditorFrames(Camera(), 4u);
            ASSERT_TRUE(tracer->IsShaderLoaded());
            ASSERT_EQ(held(), tables) << "the world filled only some of the tables";
        };
        ASSERT_NO_FATAL_FAILURE(drawWorld());
        ReleaseWorld();
        EXPECT_EQ(held(), std::vector<std::string>{}) << "the reset kept tables filled from the released world";

        // The next world fills them again.
        ASSERT_NO_FATAL_FAILURE(drawWorld());
        ReleaseWorld();
    }

    // A world's dropped GPU objects wait to be deleted: the OpenGL ones in
    // FrameResourceManager's queue until a pipeline frame, the Vulkan ones in the
    // deferred reclaim until two more frames finish on the GPU. A test that drives a
    // subsystem without such frames (the forest contract re-bakes its canopy
    // straight through FoliageRenderer) handed every later test its retiring
    // textures, +4.3 GB of tracked GPU memory per run on OpenGL (#2108, GPU cell
    // M3). RendererAttachedTest's teardown drains both; the check runs after it.
    class TestWorldGpuDrain : public RendererAttachedTest
    {
      protected:
        static constexpr std::string_view kOwner = "TestWorldGpuDrain probe";

        // The owner's live GPU backing bytes (retiring ones are counted apart).
        [[nodiscard]] static u64 LiveGpuBytes()
        {
            const auto entries = RendererMemoryTracker::GetInstance().GetOwnerEntries(kOwner);
            u64 bytes = 0;
            if (entries)
                for (const auto& entry : entries->Live)
                    if (entry.m_IsGPU && !entry.IsAlias())
                        bytes += entry.m_Size;
            return bytes;
        }

        // Reads no GL object: runs in the Vulkan process too.
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override {}

        // The check is on the fixture's real teardown: a drain the test called
        // itself would stay green with the teardown's removed.
        void TearDown() override
        {
            RendererAttachedTest::TearDown();
            if (!m_ProbeDropped)
                return;
            EXPECT_EQ(RendererMemoryTracker::GetInstance().GetOwnerGpuRetiringBytes(kOwner), 0u)
                << "the teardown left the dropped texture's GPU memory retiring";
            EXPECT_EQ(LiveGpuBytes(), 0u) << "the probe texture's GPU memory is still tracked";
        }

        bool m_ProbeDropped = false;
    };

    TEST_F(TestWorldGpuDrain, TheTeardownFreesWhatATestDroppedOutsideAFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RendererMemoryTracker& tracker = RendererMemoryTracker::GetInstance();

        Ref<Texture2D> texture;
        RunInFrame(
            [&texture]()
            {
                RendererMemoryOwnerScope owner(kOwner, MemoryLifetime::Asset);
                TextureSpecification spec;
                spec.Width = 512;
                spec.Height = 512;
                spec.GenerateMips = false;
                texture = Texture2D::Create(spec);
            });
        ASSERT_TRUE(texture) << "the probe texture was not created";
        ASSERT_GT(LiveGpuBytes(), 0u) << "the tracker did not book the probe texture to its owner";

        // Dropped outside a frame, as a test's world is: the delete is queued, and no
        // frame comes to run it. The control: without the drain it stays retiring.
        texture.Reset();
        ASSERT_GT(tracker.GetOwnerGpuRetiringBytes(kOwner), 0u)
            << "the dropped texture was freed at once: there is nothing for the teardown to drain, and this proves "
               "nothing";
        m_ProbeDropped = true;
    }
} // namespace OloEngine::Tests
