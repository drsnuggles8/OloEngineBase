// OLO_TEST_LAYER: L8
// =============================================================================
// AutoMeshLODVisualEvidenceTest.cpp  (#711)
//
// Full-pipeline evidence for automatic mesh LOD generation + pixel-error LOD
// selection, driving the REAL Scene pipeline (`Scene::OnUpdateRuntime` ->
// Renderer3D render graph) over a dense field of generated LOD groups.
//
// The three acceptance criteria this file covers are all OBSERVATIONS of the
// running renderer, which is why they live here and not in the CPU tests:
//
//   1. LOD DOES NOT SWITCH WHEN THE CAMERA ROTATES IN PLACE.
//      `LODOrbitDoesNotSwitchLevels` orbits the camera around a static subject
//      and asserts the per-level object histogram is byte-identical at every
//      azimuth. This is the sharpest test of whether the projection plane is
//      right: a camera-plane projection passes every value test in LODTest and
//      fails HERE, because the subject's screen position changes as it swings.
//
//   2. 1080p AND 4K SELECT DIFFERENT LEVELS WITH NO THRESHOLD RETUNING.
//      `HigherResolutionRendersMoreTriangles` renders the identical scene at
//      1920x1080 and 3840x2160 with the same pixel-error threshold and compares
//      the histograms. Numbers only — the two frames are supposed to look the
//      same, so an image proves nothing here.
//
//   3. TRIANGLE COUNT DROPS AT VISUALLY EQUAL OUTPUT.
//      `PixelErrorLODSavesTrianglesAtVisuallyEqualOutput` renders the same
//      scene with LOD disabled and enabled, counts the submitted triangles on
//      both sides, and diffs the two composited frames.
//
// Scene lighting follows docs/agent-rules/single-mesh-visual-test-lighting.md:
// a ground plane plus a key light, or the subjects render near-black and every
// image assertion becomes vacuous.
//
// Evidence written: AutoMeshLOD_Off.png / AutoMeshLOD_On.png — the full-detail
// and LOD-selected frames of criterion 3, the pair a human has to compare.
// MultiSubmeshLOD_<Backend>_<Path>_L<n>.png (#1927) — every level of a
// two-material subject from one close camera, for cracks and material swaps.
// ShadowCasterLOD_<Backend>_<Path>_{Full,Levels,NoShadow}.png (#2196) — the same
// shadows cast by the closest level everywhere and by one level per cascade.
// InstancedLOD_<Backend>_<Path>_{Full,Levels,NoShadow}.png (#2354) — the copies of two
// batches at the closest level and at a level each.
// ShadowCasterLODCached_<Backend>_<Path>_{Levels,Rebuild,Full,NoShadow,Step,
// StepRebuild}.png (#2196) — the same with the cascade cache on (the default).
//
// Classification: L8 / integration (full GL pipeline through the real Scene
// render path, RGBA8 readback + PNG). SKIPs cleanly without a GL 4.6 context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/Interchange/MeshImporter.h"
#include "OloEngine/Asset/Interchange/MeshImporterRegistry.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Debug/RenderGraphDebugRuntime.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth1080p = 1920;
        constexpr u32 kHeight1080p = 1080;
        constexpr u32 kWidth4K = 3840;
        constexpr u32 kHeight4K = 2160;

        // Triangles actually submitted this frame, derived from the per-level
        // object histogram and the per-level triangle counts of the one shared
        // LOD group every subject uses.
        u64 SubmittedTriangles(const std::vector<u32>& objectsPerLevel, const LODGroup& group)
        {
            u64 total = 0;
            for (sizet level = 0; level < objectsPerLevel.size() && level < group.Levels.Num(); ++level)
            {
                total += static_cast<u64>(objectsPerLevel[level]) * group.Levels[level].TriangleCount;
            }
            return total;
        }

        std::string HistogramString(const std::vector<u32>& objectsPerLevel)
        {
            std::string s = "[";
            for (sizet i = 0; i < objectsPerLevel.size(); ++i)
            {
                if (i != 0)
                    s += ", ";
                s += std::to_string(objectsPerLevel[i]);
            }
            return s + "]";
        }

        // Fraction of pixels whose per-channel delta exceeds `threshold`.
        f32 FractionChanged(const std::vector<u8>& a, const std::vector<u8>& b, u8 threshold)
        {
            const std::size_t n = std::min(a.size(), b.size());
            if (n == 0 || a.size() != b.size())
                return 1.0f;
            std::size_t changed = 0;
            std::size_t pixels = 0;
            for (std::size_t i = 0; i + 3 < n; i += 4)
            {
                const int dr = std::abs(static_cast<int>(a[i + 0]) - static_cast<int>(b[i + 0]));
                const int dg = std::abs(static_cast<int>(a[i + 1]) - static_cast<int>(b[i + 1]));
                const int db = std::abs(static_cast<int>(a[i + 2]) - static_cast<int>(b[i + 2]));
                if (dr > threshold || dg > threshold || db > threshold)
                    ++changed;
                ++pixels;
            }
            return pixels ? static_cast<f32>(changed) / static_cast<f32>(pixels) : 1.0f;
        }

        f32 LuminanceSpread(const std::vector<u8>& px)
        {
            f32 mn = 1.0f;
            f32 mx = 0.0f;
            for (std::size_t i = 0; i + 3 < px.size(); i += 4)
            {
                const f32 l = (0.2126f * px[i] + 0.7152f * px[i + 1] + 0.0722f * px[i + 2]) / 255.0f;
                mn = std::min(mn, l);
                mx = std::max(mx, l);
            }
            return mx - mn;
        }

        void WriteEvidence(const std::string& name, const std::vector<u8>& rgba, u32 w, u32 h)
        {
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            const fs::path out = dir / (name + ".png");
            const int wrote = ::stbi_write_png(out.string().c_str(), static_cast<int>(w), static_cast<int>(h),
                                               4, rgba.data(), static_cast<int>(w) * 4);
            EXPECT_NE(wrote, 0) << "failed to write visual evidence PNG to " << out.string();
        }
    } // namespace

    // -------------------------------------------------------------------------
    // AutoMeshLODScene — a field of identical spheres, each carrying the SAME
    // generated LOD chain, spread over a wide depth range so the field spans
    // several levels at once.
    // -------------------------------------------------------------------------
    class AutoMeshLODScene : public RendererAttachedTest
    {
      protected:
        // A throwaway project so AssetManager::AddMemoryOnlyAsset has somewhere to
        // put the generated LOD meshes. RendererAttachedTest brings up the
        // renderer, not the asset system.
        void SetUpAssetManager()
        {
            m_TempDir = OloEngine::Tests::TempDir("automeshlod");
            std::error_code ec;
            fs::remove_all(m_TempDir, ec);
            fs::create_directories(m_TempDir / "Assets", ec);
            ASSERT_FALSE(ec) << "failed to create temp project dir: " << ec.message();

            const fs::path projectFile = m_TempDir / "AutoMeshLOD.oloproj";
            {
                std::ofstream proj(projectFile);
                proj << "Project:\n"
                        "  Name: AutoMeshLOD\n"
                        "  StartScene: \"\"\n"
                        "  AssetDirectory: \"Assets\"\n"
                        "  ScriptModulePath: \"\"\n";
            }
            m_PreviousProject = Project::GetActive();
            m_PreviousManager = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ASSERT_TRUE(Project::Load(projectFile)) << "Project::Load failed for " << m_TempDir.string();
            m_ReplacedProject = true;

            m_AssetManager = Ref<EditorAssetManager>::Create();
            m_AssetManager->Initialize(/*startFileWatcher=*/false);
            Project::SetAssetManager(m_AssetManager);
        }

        void TearDown() override
        {
            RendererAttachedTest::TearDown();
            m_AssetManager.Reset();
            // Project owns the last reference. Shutdown writes the registry,
            // so release it while the temporary project and directory exist.
            if (m_ReplacedProject)
                Project::RestoreActive(m_PreviousProject, m_PreviousManager);
            std::error_code ec;
            fs::remove_all(m_TempDir, ec);
        }

        void BuildScene() override
        {
            SetUpAssetManager();

            // Camera at the origin looking down -Z (OloEngine convention).
            Entity camera = GetScene().CreateEntity("Camera");
            camera.GetComponent<TransformComponent>().Translation = { 0.0f, 2.0f, 0.0f };
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
            cam.Camera.SetPerspectiveFarClip(2000.0f);

            // Ground plane + key light: a sparse scene renders the subjects
            // near-black otherwise (single-mesh-visual-test-lighting.md).
            Entity ground = GetScene().CreateEntity("Ground");
            ground.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource());
            auto& gt = ground.GetComponent<TransformComponent>();
            gt.Translation = { 0.0f, -3.0f, -200.0f };
            gt.Scale = { 400.0f, 0.5f, 400.0f };

            Entity light = GetScene().CreateEntity("KeyLight");
            light.GetComponent<TransformComponent>().Translation = { 0.0f, 40.0f, 0.0f };
            auto& dl = light.AddComponent<DirectionalLightComponent>();
            dl.m_Color = { 1.0f, 0.97f, 0.92f };
            dl.m_Intensity = 3.0f;
            dl.m_Direction = glm::normalize(glm::vec3(0.3f, -1.0f, -0.4f));

            // The subject: one dense icosphere shared by every instance, with one
            // generated LOD chain shared by every instance too. Sharing keeps the
            // cook to a single call and makes the histogram directly comparable
            // across configurations.
            Ref<Mesh> sphere = MeshPrimitives::CreateIcosphere(1.0f, 4); // 5120 triangles
            m_SubjectMeshSource = sphere->GetMeshSource();
            ASSERT_TRUE(m_SubjectMeshSource);

            AssetHandle const baseHandle = AssetManager::AddMemoryOnlyAsset(sphere);
            ASSERT_NE(static_cast<u64>(baseHandle), 0ULL);

            m_SharedGroup = MeshOptimization::GenerateAutoLODGroup(*m_SubjectMeshSource, baseHandle);
            ASSERT_GE(m_SharedGroup.Levels.Num(), 3u)
                << "the subject mesh produced no usable LOD chain — every assertion below would be vacuous";
            ASSERT_TRUE(m_SharedGroup.HasErrorData());

            // A field receding into the distance so several levels are live at once.
            constexpr i32 kColumns = 7;
            constexpr i32 kRows = 12;
            for (i32 row = 0; row < kRows; ++row)
            {
                const f32 z = -20.0f - static_cast<f32>(row) * 28.0f;
                for (i32 col = 0; col < kColumns; ++col)
                {
                    const f32 x = (static_cast<f32>(col) - static_cast<f32>(kColumns - 1) * 0.5f) * 6.0f;
                    Entity subject = GetScene().CreateEntity("Subject");
                    subject.AddComponent<MeshComponent>(m_SubjectMeshSource);
                    subject.GetComponent<TransformComponent>().Translation = { x, 0.0f, z };

                    auto& lod = subject.AddComponent<LODGroupComponent>();
                    lod.m_LODGroup = m_SharedGroup;
                    ++m_SubjectCount;
                }
            }

            EnableRendering(kWidth1080p, kHeight1080p);
        }

        // Ticks a few frames and returns this frame's per-level object histogram,
        // with the ground plane's LOD-less draw excluded (it has no LOD group, so
        // it never appears in the histogram at all).
        std::vector<u32> CaptureHistogram(u32 frames = 3)
        {
            RunFrames(frames);
            const auto& histogram = Renderer3D::GetStats().ObjectsPerLODLevel;
            return std::vector<u32>(histogram.begin(), histogram.end());
        }

        void SetAllGroupsEnabled(bool enabled)
        {
            for (auto e : GetScene().GetAllEntitiesWith<LODGroupComponent>())
            {
                Entity{ e, &GetScene() }.GetComponent<LODGroupComponent>().m_Enabled = enabled;
            }
        }

        // Places the camera on a circle around the field's centre at a fixed
        // radius, looking inward. Only the POSITION and the yaw change — the
        // distance to every subject is what a correct implementation must ignore
        // changes in orientation for, so the radius is held exactly.
        void PlaceCameraOnOrbit(f32 azimuthRadians, f32 radius)
        {
            for (auto e : GetScene().GetAllEntitiesWith<CameraComponent>())
            {
                Entity cameraEntity{ e, &GetScene() };
                auto& transform = cameraEntity.GetComponent<TransformComponent>();
                transform.Translation = m_OrbitCentre + glm::vec3(radius * std::sin(azimuthRadians), 2.0f,
                                                                  radius * std::cos(azimuthRadians));
                // Yaw to face the centre. Selection must not react to this at all.
                transform.SetRotationEuler(glm::vec3(0.0f, azimuthRadians, 0.0f));
            }
        }

        Ref<EditorAssetManager> m_AssetManager;
        Ref<Project> m_PreviousProject;
        Ref<AssetManagerBase> m_PreviousManager;
        bool m_ReplacedProject = false;
        fs::path m_TempDir;
        Ref<MeshSource> m_SubjectMeshSource;
        LODGroup m_SharedGroup;
        u32 m_SubjectCount = 0;
        glm::vec3 m_OrbitCentre{ 0.0f, 0.0f, -180.0f };
    };

    // Acceptance criterion: LOD does not switch when the camera rotates in place.
    //
    // The camera is moved around a circle of FIXED radius about the field centre
    // and yawed to face it, so every subject's DISTANCE from the camera changes
    // by nothing that a rotation could explain — only the direction it is seen
    // from does. A projection onto the camera's own image plane would move the
    // subjects across the screen (and off it) and shift the histogram; the
    // mesh-facing plane cannot see the difference.
    TEST_F(AutoMeshLODScene, LODOrbitDoesNotSwitchLevels)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // Disable every field subject's group so exactly ONE object appears in the
        // histogram. The field cannot be used for this: a fixed-radius orbit about
        // the field centre genuinely changes the distance to each individual member,
        // so a correct implementation would move their levels too. The subjects keep
        // drawing (at LOD 0) as scene background; a disabled group is simply not
        // handed to the selector, so it contributes nothing to the histogram.
        SetAllGroupsEnabled(false);

        Entity subject = GetScene().CreateEntity("OrbitSubject");
        subject.AddComponent<MeshComponent>(m_SubjectMeshSource);
        subject.GetComponent<TransformComponent>().Translation = m_OrbitCentre;
        auto& subjectLOD = subject.AddComponent<LODGroupComponent>();
        subjectLOD.m_LODGroup = m_SharedGroup;

        // Find a radius that puts the subject in the MIDDLE of the chain. Pinned at
        // LOD 0 or at the coarsest level it would hold its histogram no matter how
        // wrong the projection is, and the whole test would be vacuous.
        const auto lastLevel = static_cast<sizet>(m_SharedGroup.Levels.Num() - 1);
        f32 orbitRadius = 0.0f;
        std::vector<u32> reference;
        sizet referenceLevel = 0;
        for (const f32 candidate : { 25.0f, 40.0f, 60.0f, 90.0f, 130.0f, 190.0f, 280.0f, 400.0f })
        {
            PlaceCameraOnOrbit(0.0f, candidate);
            std::vector<u32> histogram = CaptureHistogram();
            if (std::accumulate(histogram.begin(), histogram.end(), 0u) != 1u)
                continue;
            const auto level = static_cast<sizet>(
                std::distance(histogram.begin(), std::ranges::find_if(histogram, [](u32 n)
                                                                      { return n > 0; })));
            if (level > 0 && level < lastLevel)
            {
                orbitRadius = candidate;
                reference = std::move(histogram);
                referenceLevel = level;
                break;
            }
        }
        std::cout << "[ LOD orbit ] radius " << orbitRadius << ", level " << referenceLevel << " of "
                  << lastLevel << ", histogram " << HistogramString(reference) << "\n";

        ASSERT_GT(orbitRadius, 0.0f)
            << "no orbit radius put the subject mid-chain (" << (lastLevel + 1)
            << " levels) — the orbit assertion below would be vacuous at either end of the chain";

        for (i32 step = 1; step < 16; ++step)
        {
            const f32 azimuth = glm::radians(static_cast<f32>(step) * 22.5f);
            PlaceCameraOnOrbit(azimuth, orbitRadius);
            const std::vector<u32> histogram = CaptureHistogram();
            EXPECT_EQ(histogram, reference)
                << "LOD selection changed at azimuth " << (static_cast<f32>(step) * 22.5f) << " deg: "
                << HistogramString(histogram) << " vs " << HistogramString(reference)
                << " (reference level " << referenceLevel << ", radius " << orbitRadius
                << ") — selection is reacting to camera orientation, which is exactly the popping "
                   "pixel-error selection exists to remove";
        }
    }

    // Acceptance criterion: the same scene at 1080p and 4K selects appropriately
    // different LODs with NO threshold retuning.
    TEST_F(AutoMeshLODScene, HigherResolutionRendersMoreTriangles)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        ResizeRenderTarget(kWidth1080p, kHeight1080p);
        const std::vector<u32> at1080p = CaptureHistogram();
        const u64 triangles1080p = SubmittedTriangles(at1080p, m_SharedGroup);

        // Both resolutions are read back — a render that silently produced nothing
        // at 4K would otherwise pass on the histogram alone — but neither frame is
        // written out. This criterion's evidence is the LEVEL DISTRIBUTION, not the
        // pixels: the two frames are supposed to look the same, so the images say
        // nothing a human can act on, and a 3840x2160 PNG is 1.2 MB of binary that
        // every suite run would re-churn. The image half of the story is the
        // LOD-off / LOD-on pair the next test writes.
        std::vector<u8> frame1080p;
        u32 w = 0;
        u32 h = 0;
        ASSERT_TRUE(ReadbackComposite(frame1080p, w, h));
        EXPECT_EQ(w, kWidth1080p);
        EXPECT_GT(LuminanceSpread(frame1080p), 0.05f) << "the 1080p frame is nearly flat — nothing drew";

        ResizeRenderTarget(kWidth4K, kHeight4K);
        const std::vector<u32> at4K = CaptureHistogram();
        const u64 triangles4K = SubmittedTriangles(at4K, m_SharedGroup);

        std::vector<u8> frame4K;
        ASSERT_TRUE(ReadbackComposite(frame4K, w, h));
        EXPECT_EQ(w, kWidth4K);
        EXPECT_GT(LuminanceSpread(frame4K), 0.05f) << "the 4K frame is nearly flat — nothing drew";

        // Report unconditionally: these are the acceptance-criterion measurements,
        // and a number only printed on failure is a number nobody can quote.
        std::cout << "[ LOD 1080p ] " << HistogramString(at1080p) << " = " << triangles1080p << " triangles\n"
                  << "[ LOD   4K  ] " << HistogramString(at4K) << " = " << triangles4K << " triangles\n";

        ASSERT_GT(triangles1080p, 0u) << "nothing was LOD-selected at 1080p";
        EXPECT_NE(at4K, at1080p)
            << "4K selected the identical level distribution as 1080p — the pixel estimate is "
               "not scaling with render height, so one threshold cannot serve both";
        EXPECT_GT(triangles4K, triangles1080p)
            << "4K " << HistogramString(at4K) << " = " << triangles4K << " tris; "
            << "1080p " << HistogramString(at1080p) << " = " << triangles1080p << " tris";
    }

    // Acceptance criterion: triangle count in a dense scene drops measurably at
    // visually equal output.
    TEST_F(AutoMeshLODScene, PixelErrorLODSavesTrianglesAtVisuallyEqualOutput)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // LOD off: every subject draws LOD 0.
        SetAllGroupsEnabled(false);
        RunFrames(3);
        std::vector<u8> fullDetail;
        u32 w = 0;
        u32 h = 0;
        ASSERT_TRUE(ReadbackComposite(fullDetail, w, h));
        WriteEvidence("AutoMeshLOD_Off", fullDetail, w, h);

        const u64 trianglesOff = static_cast<u64>(m_SubjectCount) * m_SharedGroup.Levels[0].TriangleCount;
        ASSERT_GT(trianglesOff, 0u);
        EXPECT_GT(LuminanceSpread(fullDetail), 0.05f)
            << "the LOD-off frame is nearly flat — the subjects may not have drawn, which would "
               "make the image comparison below vacuous";

        // LOD on at the default 1 px budget.
        SetAllGroupsEnabled(true);
        const std::vector<u32> histogram = CaptureHistogram();
        const u64 trianglesOn = SubmittedTriangles(histogram, m_SharedGroup);

        std::vector<u8> loddedFrame;
        ASSERT_TRUE(ReadbackComposite(loddedFrame, w, h));
        WriteEvidence("AutoMeshLOD_On", loddedFrame, w, h);

        std::cout << "[ LOD  off  ] " << m_SubjectCount << " subjects x "
                  << m_SharedGroup.Levels[0].TriangleCount << " tris = " << trianglesOff << " triangles\n"
                  << "[ LOD  on   ] " << HistogramString(histogram) << " = " << trianglesOn << " triangles ("
                  << (100.0 - 100.0 * static_cast<f64>(trianglesOn) / static_cast<f64>(trianglesOff))
                  << "% fewer)\n";

        EXPECT_LT(trianglesOn, trianglesOff)
            << "LOD on submitted " << trianglesOn << " triangles vs " << trianglesOff
            << " off — histogram " << HistogramString(histogram);

        // "Visually equal": at a 1 px error budget the two frames must differ on
        // only a small fraction of pixels, and only at silhouettes. The slack is
        // deliberately generous — a sphere silhouette is a long thin region and
        // TAA jitter moves it — but a wholesale detail collapse would blow past it.
        const f32 changed = FractionChanged(loddedFrame, fullDetail, /*threshold*/ 48u);
        EXPECT_LT(changed, 0.05f)
            << "LOD changed " << (changed * 100.0f)
            << "% of pixels against the full-detail frame at a 1 px error budget";
    }
    // A generated chain is unpersistable however the intent flag reads, so the
    // serializer has to decide from the LEVEL HANDLES. This is the case a hand-edit
    // in the inspector used to produce: the flag said "authored" while the levels
    // were still memory-only, and the save wrote references nothing could resolve —
    // the archetype in cache-stored-unresolvable-reference.md, whose failure only
    // shows on the SECOND load.
    //
    // It lives here rather than in ComponentRoundTripTest because it needs a real
    // AssetManager and a real generated chain; a hand-built group cannot exercise
    // AssetManager::IsMemoryAsset.
    TEST_F(AutoMeshLODScene, GeneratedLevelsAreNeverWrittenToTheSceneFile)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        ASSERT_GE(m_SharedGroup.Levels.Num(), 3u);

        // Every generated level past LOD 0 must really be a memory-only asset, or
        // the assertion below is vacuous.
        for (sizet i = 1; i < m_SharedGroup.Levels.Num(); ++i)
        {
            ASSERT_TRUE(AssetManager::IsMemoryAsset(m_SharedGroup.Levels[i].MeshHandle))
                << "level " << i << " is not a memory-only asset — this test is not measuring anything";
        }

        // Claim the group is authored. The serializer must not believe it.
        for (auto e : GetScene().GetAllEntitiesWith<LODGroupComponent>())
        {
            Entity{ e, &GetScene() }.GetComponent<LODGroupComponent>().m_AutoGenerated = false;
        }

        const std::string yaml = SceneSerializer(GetSceneRef()).SerializeToYAML();
        ASSERT_FALSE(yaml.empty());

        for (sizet i = 1; i < m_SharedGroup.Levels.Num(); ++i)
        {
            const std::string handle = std::to_string(static_cast<u64>(m_SharedGroup.Levels[i].MeshHandle));
            EXPECT_EQ(yaml.find(handle), std::string::npos)
                << "memory-only handle for level " << i << " reached the scene file — the serializer "
                                                           "trusted m_AutoGenerated instead of checking the handle";
        }
        EXPECT_NE(yaml.find("AutoGenerated: true"), std::string::npos)
            << "the group must be demoted to derived data so the loader regenerates it";
    }

    // -------------------------------------------------------------------------
    // MultiSubmeshLODScene (#1927) — one two-material subject, the shape of an
    // imported multi-material building: a dense icosphere whose top cap is a
    // SECOND submesh with its own material and its own (duplicated) vertices.
    // The sphere is closed, so a crack between the submeshes shows the scene
    // behind it, and the two materials are far apart in hue, so a triangle that
    // changed submesh shows as a colour swap.
    // -------------------------------------------------------------------------
    namespace
    {
        constexpr u32 kSubmeshShotWidth = 1280;
        constexpr u32 kSubmeshShotHeight = 720;
        const glm::vec3 kSubjectPosition{ 0.0f, 0.0f, -3.2f };

        // Triangles whose centroid is above this height form the cap.
        constexpr f32 kCapHeight = 0.55f;

        Ref<MeshSource> MakeCappedSphere()
        {
            Ref<Mesh> sphere = MeshPrimitives::CreateIcosphere(1.0f, 5); // 20480 triangles
            const MeshSource& src = *sphere->GetMeshSource();
            const auto& srcVertices = src.GetVertices();
            const auto& srcIndices = src.GetIndices();

            TArray<Vertex> vertices;
            TArray<u32> indices;
            TArray<Submesh> submeshes;
            for (u32 s = 0; s < 2; ++s)
            {
                std::vector<u32> local(static_cast<sizet>(srcVertices.Num()), ~0u);
                auto const baseVertex = static_cast<u32>(vertices.Num());
                auto const baseIndex = static_cast<u32>(indices.Num());
                for (i32 t = 0; t + 2 < srcIndices.Num(); t += 3)
                {
                    f32 const centroidY = (srcVertices[static_cast<i32>(srcIndices[t])].Position.y +
                                           srcVertices[static_cast<i32>(srcIndices[t + 1])].Position.y +
                                           srcVertices[static_cast<i32>(srcIndices[t + 2])].Position.y) /
                                          3.0f;
                    if ((centroidY > kCapHeight) != (s == 1))
                        continue;
                    for (i32 c = 0; c < 3; ++c)
                    {
                        u32 const v = srcIndices[t + c];
                        if (local[v] == ~0u)
                        {
                            local[v] = static_cast<u32>(vertices.Num());
                            vertices.Add(srcVertices[static_cast<i32>(v)]);
                        }
                        indices.Add(local[v]);
                    }
                }
                Submesh sub;
                sub.m_BaseVertex = baseVertex;
                sub.m_VertexCount = static_cast<u32>(vertices.Num()) - baseVertex;
                sub.m_BaseIndex = baseIndex;
                sub.m_IndexCount = static_cast<u32>(indices.Num()) - baseIndex;
                sub.m_MaterialIndex = s;
                submeshes.Add(sub);
            }

            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            for (const Submesh& sub : submeshes)
                source->AddSubmesh(sub);
            source->SetImportedMaterials(TArray<Ref<Material>>{
                Material::CreatePBR("WallRed", glm::vec3(0.8f, 0.12f, 0.08f), 0.0f, 0.6f),
                Material::CreatePBR("RoofBlue", glm::vec3(0.08f, 0.25f, 0.85f), 0.0f, 0.6f) });
            source->Build();
            return source;
        }

        enum class PixelClass : u8
        {
            Other,
            Wall,
            Roof
        };

        PixelClass Classify(const std::vector<u8>& px, std::size_t i)
        {
            const int r = px[i + 0];
            const int g = px[i + 1];
            const int b = px[i + 2];
            if (r > 30 && r * 10 > b * 14 && r * 10 > g * 14)
                return PixelClass::Wall;
            if (b > 30 && b * 10 > r * 13 && b > g)
                return PixelClass::Roof;
            return PixelClass::Other;
        }

        // The scene behind the subject: the grey ground and sky. Shading never
        // turns the saturated wall or roof grey, however dark it gets.
        bool IsBackground(const std::vector<u8>& px, std::size_t i)
        {
            const int r = px[i + 0];
            const int g = px[i + 1];
            const int b = px[i + 2];
            return std::abs(r - g) < 12 && std::abs(g - b) < 12;
        }

        struct LevelComparison
        {
            std::size_t ReferenceSubject = 0; // wall + roof pixels at LOD 0
            std::size_t Uncovered = 0;        // subject at LOD 0, background at this level (outline + cracks)
            std::size_t Cracks = 0;           // ...of those, background ENCLOSED by the subject
            std::size_t Swaps = 0;            // wall at LOD 0 and roof here, or the reverse
            std::size_t Wall = 0;
            std::size_t Roof = 0;
        };

        // A coarser level legitimately shrinks the outline, so "subject became
        // background" alone cannot tell a crack from a simplified silhouette. A
        // crack is background with subject on BOTH sides along its row and along
        // its column; a pixel the outline uncovered has background on at least one
        // side, because the subject's projection is convex.
        LevelComparison CompareToReference(const std::vector<u8>& reference, const std::vector<u8>& level, u32 w, u32 h)
        {
            LevelComparison result;
            if (reference.size() != level.size() || reference.size() < static_cast<std::size_t>(w) * h * 4)
                return result;

            // Per row and per column: the first and last subject pixel at this level.
            std::vector<i32> rowMin(h, static_cast<i32>(w));
            std::vector<i32> rowMax(h, -1);
            std::vector<i32> colMin(w, static_cast<i32>(h));
            std::vector<i32> colMax(w, -1);
            for (u32 y = 0; y < h; ++y)
            {
                for (u32 x = 0; x < w; ++x)
                {
                    if (IsBackground(level, (static_cast<std::size_t>(y) * w + x) * 4))
                        continue;
                    rowMin[y] = std::min(rowMin[y], static_cast<i32>(x));
                    rowMax[y] = std::max(rowMax[y], static_cast<i32>(x));
                    colMin[x] = std::min(colMin[x], static_cast<i32>(y));
                    colMax[x] = std::max(colMax[x], static_cast<i32>(y));
                }
            }

            for (u32 y = 0; y < h; ++y)
            {
                for (u32 x = 0; x < w; ++x)
                {
                    std::size_t const i = (static_cast<std::size_t>(y) * w + x) * 4;
                    PixelClass const before = Classify(reference, i);
                    PixelClass const after = Classify(level, i);
                    result.Wall += (after == PixelClass::Wall) ? 1u : 0u;
                    result.Roof += (after == PixelClass::Roof) ? 1u : 0u;
                    if (before == PixelClass::Other)
                        continue;
                    ++result.ReferenceSubject;
                    if (IsBackground(level, i))
                    {
                        ++result.Uncovered;
                        auto const xi = static_cast<i32>(x);
                        auto const yi = static_cast<i32>(y);
                        if (rowMin[y] < xi && xi < rowMax[y] && colMin[x] < yi && yi < colMax[x])
                            ++result.Cracks;
                    }
                    else if (after != PixelClass::Other && after != before)
                    {
                        ++result.Swaps;
                    }
                }
            }
            return result;
        }
    } // namespace

    class MultiSubmeshLODScene : public AutoMeshLODScene
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            SetUpAssetManager();

            Entity camera = GetScene().CreateEntity("Camera");
            auto& ct = camera.GetComponent<TransformComponent>();
            ct.Translation = { 0.0f, 1.1f, 0.0f };
            ct.SetRotationEuler(glm::vec3(-0.33f, 0.0f, 0.0f)); // look down onto the cap border
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);

            Entity ground = GetScene().CreateEntity("Ground");
            ground.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource());
            auto& gt = ground.GetComponent<TransformComponent>();
            gt.Translation = { 0.0f, -1.5f, -3.2f };
            gt.Scale = { 40.0f, 0.5f, 40.0f };

            Entity light = GetScene().CreateEntity("KeyLight");
            light.GetComponent<TransformComponent>().Translation = { 0.0f, 40.0f, 0.0f };
            auto& dl = light.AddComponent<DirectionalLightComponent>();
            dl.m_Color = { 1.0f, 0.97f, 0.92f };
            dl.m_Intensity = 3.0f;
            dl.m_Direction = glm::normalize(glm::vec3(0.3f, -1.0f, -0.4f));

            m_SubjectSource = MakeCappedSphere();
            ASSERT_EQ(m_SubjectSource->GetSubmeshes().Num(), 2);

            AssetHandle const baseHandle = AssetManager::AddMemoryOnlyAsset(Ref<Mesh>::Create(m_SubjectSource, 0));
            m_Group = MeshOptimization::GenerateAutoLODGroup(*m_SubjectSource, baseHandle);
            ASSERT_GE(m_Group.Levels.Num(), 4u)
                << "the two-material subject got no real LOD chain — multi-submesh generation is not running";
            ASSERT_TRUE(m_Group.HasErrorData());

            m_Subject = GetScene().CreateEntity("TwoMaterialSubject");
            m_Subject.AddComponent<MeshComponent>(m_SubjectSource);
            m_Subject.GetComponent<TransformComponent>().Translation = kSubjectPosition;
            m_Subject.AddComponent<LODGroupComponent>().m_LODGroup = m_Group;

            EnableRendering(kSubmeshShotWidth, kSubmeshShotHeight);
        }

        // An authored proxy: a level-3 icosphere moved by `offset`, its index buffer
        // cut into `submeshCount` consecutive ranges (one material slot each).
        static Ref<Mesh> MakeProxy(glm::vec3 offset, u32 submeshCount)
        {
            Ref<Mesh> const sphere = MeshPrimitives::CreateIcosphere(1.0f, 3);
            TArray<Vertex> vertices = sphere->GetMeshSource()->GetVertices();
            TArray<u32> indices = sphere->GetMeshSource()->GetIndices();
            for (Vertex& v : vertices)
            {
                v.Position += offset;
            }
            auto const vertexCount = static_cast<u32>(vertices.Num());
            auto const triangles = static_cast<u32>(indices.Num()) / 3;
            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            for (u32 s = 0; s < submeshCount; ++s)
            {
                Submesh sub;
                sub.m_BaseIndex = (triangles * s / submeshCount) * 3;
                sub.m_IndexCount = (triangles * (s + 1) / submeshCount) * 3 - sub.m_BaseIndex;
                sub.m_VertexCount = vertexCount;
                sub.m_MaterialIndex = s;
                source->AddSubmesh(sub);
            }
            source->Build();
            return Ref<Mesh>::Create(source, 0);
        }

        // Pins the subject to `level` through the real selection path: a one-level
        // distance group whose only level is that generated level, so the draw
        // still goes LOD group -> SelectLODMesh -> the level's submesh N.
        void ForceLevel(sizet level)
        {
            LODGroup forced;
            forced.Levels.Emplace(m_Group.Levels[level].MeshHandle, 1.0e6f, m_Group.Levels[level].TriangleCount);
            m_Subject.GetComponent<LODGroupComponent>().m_LODGroup = forced;
        }

        Ref<MeshSource> m_SubjectSource;
        LODGroup m_Group;
        Entity m_Subject;
    };

    // ShadowCasterLODScene (#2196): four of the two-material subjects standing on the ground, from
    // 8 to 110 m away, so their shadows lie in every cascade. The camera sees subject and shadow meet.
    class ShadowCasterLODScene : public MultiSubmeshLODScene
    {
      protected:
        void BuildScene() override
        {
            ASSERT_NO_FATAL_FAILURE(MultiSubmeshLODScene::BuildScene());
            for (auto e : GetScene().GetAllEntitiesWith<CameraComponent>())
            {
                Entity camera{ e, &GetScene() };
                auto& transform = camera.GetComponent<TransformComponent>();
                transform.Translation = { 0.0f, 9.0f, 0.0f };
                transform.SetRotationEuler(glm::vec3(-0.22f, 0.0f, 0.0f));
                camera.GetComponent<CameraComponent>().Camera.SetPerspectiveFarClip(400.0f);
            }
            for (auto e : GetScene().GetAllEntitiesWith<DirectionalLightComponent>())
            {
                auto& light = Entity{ e, &GetScene() }.GetComponent<DirectionalLightComponent>();
                light.m_Direction = glm::normalize(glm::vec3(0.8f, -0.6f, -0.1f)); // long shadows to the right
                light.m_CastShadows = true;
                light.m_MaxShadowDistance = 160.0f;
            }
            if (Entity ground = GetScene().FindEntityByName("Ground"))
            {
                auto& transform = ground.GetComponent<TransformComponent>();
                transform.Translation = { 0.0f, -0.25f, -100.0f };
                transform.Scale = { 400.0f, 0.5f, 400.0f };
            }
            m_Subject.GetComponent<TransformComponent>().Translation = { -2.0f, 1.0f, -14.0f };
            for (const auto& [x, z, scale] : { std::array{ -5.0f, -32.0f, 2.0f }, std::array{ -11.0f, -65.0f, 4.0f },
                                               std::array{ -18.0f, -110.0f, 6.0f } })
            {
                Entity subject = GetScene().CreateEntity("FarSubject");
                subject.AddComponent<MeshComponent>(m_SubjectSource);
                auto& transform = subject.GetComponent<TransformComponent>();
                transform.Translation = { x, scale, z };
                transform.Scale = glm::vec3(scale);
                subject.AddComponent<LODGroupComponent>().m_LODGroup = m_Group;
            }
        }

        void SetSunCastsShadows(bool casts)
        {
            for (auto e : GetScene().GetAllEntitiesWith<DirectionalLightComponent>())
            {
                Entity{ e, &GetScene() }.GetComponent<DirectionalLightComponent>().m_CastShadows = casts;
            }
        }

        void SetFirstCascade(f32 metres)
        {
            for (auto e : GetScene().GetAllEntitiesWith<DirectionalLightComponent>())
            {
                Entity{ e, &GetScene() }.GetComponent<DirectionalLightComponent>().m_FirstCascadeDistance = metres;
            }
        }

        // The triangle count of the level each subject casts with into each CACHED cascade of the last
        // frame, subject by subject; 0 for the mesh itself.
        std::vector<u32> CachedCascadeLevels()
        {
            const ShadowMap& shadowMap = Renderer3D::GetShadowMap();
            std::array<f32, ShadowMap::MAX_CSM_CASCADES> texels{};
            for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
            {
                texels[cascade] = shadowMap.GetCascadeTexelWorldSize(cascade);
            }
            u32 const cachedMask = shadowMap.GetCachedCascadeMask();
            std::vector<u32> result;
            for (auto e : GetScene().GetAllEntitiesWith<LODGroupComponent>())
            {
                Entity subject{ e, &GetScene() };
                const ShadowCasterLevels levels =
                    SelectShadowCasterLevels(m_SubjectSource, subject.GetComponent<TransformComponent>().GetTransform(),
                                             &subject.GetComponent<LODGroupComponent>().m_LODGroup, texels, cachedMask);
                for (u32 cascade = 0; cascade < ShadowMap::MAX_CSM_CASCADES; ++cascade)
                {
                    u32 const bit = 1u << cascade;
                    if ((cachedMask & bit) == 0u)
                    {
                        continue;
                    }
                    u32 triangles = 0;
                    for (u32 entry = 1; entry < levels.Count; ++entry)
                    {
                        if ((levels.Entries[entry].CascadeMask & bit) != 0u)
                        {
                            triangles = static_cast<u32>(levels.Entries[entry].Level->GetMeshSource()->GetIndices().Num() / 3);
                        }
                    }
                    result.push_back(triangles);
                }
            }
            return result;
        }

        // The mesh casters the static layers hold when every one of them rests: the ground, and each
        // subject's submeshes once per level its `cachedCascades` take (`levels`, of CachedCascadeLevels).
        // The renderer submits more, which rest in no layer: the mesh itself, for the local lights, and
        // the level of an uncached cascade.
        u32 RestingCasters(const std::vector<u32>& levels, u32 cachedCascades) const
        {
            u32 distinct = 0;
            for (sizet i = 0; i < levels.size(); ++i)
            {
                auto const subject = levels.begin() + static_cast<std::ptrdiff_t>(i - i % cachedCascades);
                auto const here = levels.begin() + static_cast<std::ptrdiff_t>(i);
                distinct += std::find(subject, here, levels[i]) == here ? 1u : 0u;
            }
            return 1u + distinct * static_cast<u32>(m_SubjectSource->GetSubmeshes().Num());
        }

        // Triangles of the mesh casters drawn into the directional cascades in the last frame.
        static u64 CascadeTriangles()
        {
            u64 triangles = 0;
            for (const auto& record : RendererProfiler::GetInstance().GetInstancedDrawRecords())
            {
                if (record.m_Source.ToView().starts_with("Shadow CSM"))
                {
                    triangles += static_cast<u64>(record.m_IndexCount / 3) * record.m_InstanceCount;
                }
            }
            return triangles;
        }
    };

    // InstancedLODScene (#2354): the same two-material subject drawn as KESTREL draws its lifts, one
    // InstancedMeshComponent per material, with six copies from 14 to 150 m away in each.
    class InstancedLODScene : public ShadowCasterLODScene
    {
      protected:
        static constexpr std::array<f32, 6> kCopies{ -14.0f, -20.0f, -32.0f, -65.0f, -110.0f, -150.0f };

        void BuildScene() override
        {
            ASSERT_NO_FATAL_FAILURE(ShadowCasterLODScene::BuildScene());
            std::vector<Entity> singles;
            for (auto e : GetScene().GetAllEntitiesWith<LODGroupComponent>())
            {
                singles.emplace_back(e, &GetScene());
            }
            for (Entity const& single : singles)
            {
                GetScene().DestroyEntity(single);
            }
            m_Subject = Entity{};

            std::array<Ref<MeshSource>, 2> parts;
            for (i32 s = 0; s < 2; ++s)
            {
                parts[static_cast<sizet>(s)] = PartOf(*m_SubjectSource, s);
            }
            m_PartGroups = MeshOptimization::GeneratePartLODGroups(parts);
            ASSERT_EQ(m_PartGroups.Num(), 2);
            for (i32 s = 0; s < 2; ++s)
            {
                ASSERT_GE(m_PartGroups[s].Levels.Num(), 3) << "part " << s << " got no chain";
                Entity part = GetScene().CreateEntity("InstancedPart");
                auto& batch = part.AddComponent<InstancedMeshComponent>();
                batch.MeshSource = parts[static_cast<sizet>(s)];
                batch.OverrideMaterial = m_SubjectSource->GetImportedMaterials()[s];
                batch.CastShadows = true;
                for (sizet i = 0; i < kCopies.size(); ++i)
                {
                    InstanceData copy;
                    copy.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(-2.0f - 3.0f * static_cast<f32>(i), 1.0f, kCopies[i]));
                    copy.StableID = i + 1;
                    copy.Color = i % 2 == 0 ? glm::vec4(1.0f) : glm::vec4(0.5f, 1.0f, 0.5f, 1.0f);
                    batch.Instances.Add(copy);
                }
                part.AddComponent<LODGroupComponent>().m_LODGroup = m_PartGroups[s];
            }
        }

        // One submesh of `source` as a mesh of its own.
        static Ref<MeshSource> PartOf(const MeshSource& source, i32 index)
        {
            const Submesh& from = source.GetSubmeshes()[index];
            TArray<Vertex> vertices;
            TArray<u32> indices;
            for (u32 v = 0; v < from.m_VertexCount; ++v)
            {
                vertices.Add(source.GetVertices()[static_cast<i32>(from.m_BaseVertex + v)]);
            }
            for (u32 k = 0; k < from.m_IndexCount; ++k)
            {
                indices.Add(source.GetIndices()[static_cast<i32>(from.m_BaseIndex + k)] - from.m_BaseVertex);
            }
            Submesh whole;
            whole.m_VertexCount = from.m_VertexCount;
            whole.m_IndexCount = from.m_IndexCount;
            auto part = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            part->AddSubmesh(whole);
            part->Build();
            return part;
        }

        struct Drawn
        {
            u64 Triangles = 0;
            u32 Instances = 0;
            u32 Draws = 0;
        };

        // What the last frame's scene draws of the batches held.
        static Drawn SceneDraws()
        {
            Drawn drawn;
            for (const auto& record : RendererProfiler::GetInstance().GetInstancedDrawRecords())
            {
                if (record.m_Source.ToView().starts_with("Scene"))
                {
                    drawn.Triangles += static_cast<u64>(record.m_IndexCount / 3) * record.m_InstanceCount;
                    drawn.Instances += record.m_InstanceCount;
                    ++drawn.Draws;
                }
            }
            return drawn;
        }

        TArray<LODGroup> m_PartGroups;
    };

    // Distinct meshes prevent ordinary instancing. At the far cut their two
    // materials should need two draws, still with three distinct picking IDs.
    class FarFieldLODScene : public AutoMeshLODScene
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            SetUpAssetManager();
            m_Camera = GetScene().CreateEntity("Camera");
            auto& camera = m_Camera.AddComponent<CameraComponent>();
            camera.Primary = true;
            camera.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
            camera.Camera.SetPerspectiveVerticalFOV(glm::radians(60.0f));
            camera.Camera.SetPerspectiveFarClip(4000.0f);

            Entity sun = GetScene().CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(0.3f, -1.0f, -0.5f));
            light.m_Intensity = 3.0f;
            for (i32 i = 0; i < 3; ++i)
            {
                Ref<MeshSource> source = MakeCappedSphere();
                // Opaque keys distinguish texture sets. Give the roofs a
                // distinct key so each material forms a consecutive run.
                auto roof = source->GetImportedMaterials()[1];
                roof->SetAlbedoMap(Renderer3D::GetWhiteTexture());
                AssetHandle const base = AssetManager::AddMemoryOnlyAsset(Ref<Mesh>::Create(source, 0));
                Entity part = GetScene().CreateEntity("Section");
                part.AddComponent<MeshComponent>(source);
                auto& group = part.AddComponent<LODGroupComponent>().m_LODGroup;
                group = MeshOptimization::GenerateAutoLODGroup(*source, base);
                ASSERT_GE(group.Levels.Num(), 2);
                auto& transform = part.GetComponent<TransformComponent>();
                transform.Translation.x = 80.0f * static_cast<f32>(i - 1);
                transform.Scale = { 12.0f + 2.0f * static_cast<f32>(i), 16.0f, 14.0f };
                m_Parts[i] = part;
            }
            EnableRendering(768, 512);
        }

        void CheckCut(RenderingPath path, bool withAO = false)
        {
            SCOPED_TRACE(ToToken(path));
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            auto* scene = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
            ASSERT_TRUE(scene);
            auto& bucket = scene->GetCommandBucket();
            const auto saved = bucket.GetConfig();
            auto config = saved;

            auto& camera = m_Camera.GetComponent<TransformComponent>();
            camera.Translation.z = 440.0f;
            RunFrames(3);
            EXPECT_EQ(bucket.GetCommandCount(), 6u);
            // The colour pass writes attachment 2 again. Snapshot it between
            // the two passes and read the copy after submission on both APIs.
            Ref<Framebuffer> snapshot;
            bool copied = false;
            struct RemoveHook
            {
                Ref<RenderGraph> Graph;
                ~RemoveHook()
                {
                    if (Graph)
                        Graph->RemovePostPassHook("FarFieldNormals");
                }
            } hook;
            if (withAO)
            {
                FramebufferSpecification spec;
                spec.Width = 768;
                spec.Height = 512;
                spec.Attachments = { FramebufferTextureFormat::RG16F };
                snapshot = Framebuffer::Create(spec);
                ASSERT_TRUE(snapshot);
                hook.Graph = RenderGraphDebugRuntime::GetActiveGraph();
                ASSERT_TRUE(hook.Graph);
                const auto saveNormals = [&, width = spec.Width, height = spec.Height](std::string_view pass, RenderGraph&)
                {
                    if (pass != "ScenePrepassPass")
                        return;
                    const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                    ASSERT_TRUE(target);
                    constexpr auto texture = RendererAPI::TextureTargetType::Texture2D;
                    RenderCommand::CopyImageSubData(target->GetColorAttachmentHandle(2), texture,
                                                    snapshot->GetColorAttachmentHandle(0), texture, width, height);
                    copied = true;
                };
                hook.Graph->AddPostPassHook("FarFieldNormals", saveNormals);
            }
            camera.Translation.z = 560.0f;
            config.EnableFarFieldHLOD = false;
            bucket.SetConfig(config);
            RunFrames(5);
            u32 w = 0, h = 0;
            std::vector<u8> before, after;
            const bool readControl = ReadbackComposite(before, w, h);
            bucket.SetConfig(saved);
            ASSERT_TRUE(readControl);
            std::vector<u16> normals;
            if (withAO)
            {
                ASSERT_TRUE(scene->IsForwardScreenSpaceAOProduced());
                ASSERT_TRUE(copied);
                ASSERT_NO_FATAL_FAILURE(ReadNormals(*snapshot, normals, w, h));
                copied = false;
            }
            RunFrames(5);
            EXPECT_EQ(bucket.GetCommandCount(), 2u);
            ASSERT_TRUE(ReadbackComposite(after, w, h));
            ASSERT_EQ(before.size(), after.size());
            const auto cell = std::string(ToToken(path)) + (withAO ? "_AO" : "");
            WriteEvidence(TestRenderBackend::EvidenceName("FarFieldLODOff") + cell, before, w, h);
            WriteEvidence(TestRenderBackend::EvidenceName("FarFieldLOD") + cell, after, w, h);
            EXPECT_TRUE(before == after) << "merging must preserve the rendered frame";
            if (withAO)
            {
                ASSERT_TRUE(scene->IsForwardScreenSpaceAOProduced());
                ASSERT_TRUE(copied);
                std::vector<u16> merged;
                ASSERT_NO_FATAL_FAILURE(ReadNormals(*snapshot, merged, w, h));
                EXPECT_TRUE(normals == merged);
            }

            const bool deferred = path == RenderingPath::Deferred;
            if (deferred)
            {
                ASSERT_TRUE(scene->GetGBuffer());
            }
            auto target = deferred ? scene->GetGBuffer()->GetSamplingFramebuffer()
                                   : Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(target);
            const f32 focal = 0.5f * static_cast<f32>(h) / std::tan(glm::radians(30.0f));
            for (const auto& part : m_Parts)
            {
                const f32 x = 0.5f * static_cast<f32>(w) + focal * part.GetWorldTransform()[3].x / 560.0f;
                const auto id = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(part)));
                EXPECT_EQ(target->ReadPixel(deferred ? std::to_underlying(GBuffer::EntityID) : 1u,
                                            static_cast<int>(x), static_cast<int>(h / 2)),
                          id);
            }
            camera.Translation.z = 440.0f;
            RunFrames(2);
            EXPECT_EQ(bucket.GetCommandCount(), 6u);
        }

        static void ReadNormals(const Framebuffer& target, std::vector<u16>& normals, u32 width, u32 height)
        {
            // RG16Float returns the two raw half-floats per pixel.
            normals.resize(static_cast<sizet>(width) * height * 2);
            ASSERT_TRUE(RenderCommand::ReadTextureImage(target.GetColorAttachmentHandle(0), 0, RHI::Format::RG16Float,
                                                        normals.size() * sizeof(u16), normals.data()));
            // The background holds -2, the prepass clear sentinel. The
            // central sphere instead writes an octahedral normal in [-1,1].
            constexpr u16 clear = 0xc000;
            EXPECT_EQ(normals.front(), clear);
            EXPECT_NE(normals[(static_cast<sizet>(height / 2) * width + width / 2) * 2], clear);
        }

        Entity m_Camera;
        std::array<Entity, 3> m_Parts;
    };

    TEST_F(FarFieldLODScene, MergesByMaterialWithoutChangingCoverageOrPicking)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto previous = Renderer3D::GetRendererSettings().Path;
        for (const auto path : kRenderingPaths)
            CheckCut(path);
        Renderer3D::GetRendererSettings().Path = previous;
        Renderer3D::ApplyRendererSettings();
    }

    TEST_F(FarFieldLODScene, ForwardDepthNormalPassKeepsTheSameViewNormals)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto previous = Renderer3D::GetRendererSettings().Path;
        auto& post = Renderer3D::GetPostProcessSettings();
        const auto saved = post;
        post.ActiveAOTechnique = AOTechnique::SSAO;
        post.SSAOEnabled = true;
        post.GTAOEnabled = false;
        CheckCut(RenderingPath::Forward, true);
        CheckCut(RenderingPath::ForwardPlus, true);
        post = saved;
        Renderer3D::GetRendererSettings().Path = previous;
        Renderer3D::ApplyRendererSettings();
    }

    TEST_F(FarFieldLODScene, OpaqueDepthTiesKeepTheOrdinaryPickingOrder)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        // The three cubes coincide exactly, but have different model origins.
        // Turning the camera around reverses their opaque sort keys without
        // reversing submission. The centre pixel exposes which face won.
        const auto cube = MeshPrimitives::CreateCube()->GetMeshSource();
        for (i32 i = 0; i < 3; ++i)
        {
            const f32 z = 64.0f * static_cast<f32>(i - 1);
            TArray<Vertex> vertices = cube->GetVertices();
            for (auto& vertex : vertices)
                vertex.Position.z -= z;
            TArray<u32> indices = cube->GetIndices();
            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            source->AddSubmesh(cube->GetSubmeshes()[0]);
            source->Build();
            auto& part = m_Parts[i];
            part.GetComponent<MeshComponent>().m_MeshSource = source;
            const AssetHandle handle = AssetManager::AddMemoryOnlyAsset(Ref<Mesh>::Create(source, 0));
            auto& group = part.GetComponent<LODGroupComponent>().m_LODGroup;
            group.Levels.Empty();
            group.Levels.Emplace(handle, 1000.0f, 12u);
            group.Levels.Emplace(handle, 4000.0f, 12u, 1.0f);
            auto& transform = part.GetComponent<TransformComponent>();
            transform.Translation = { 0.0f, 0.0f, z };
            transform.Scale = { 64.0f, 64.0f, 1.0f };
        }

        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        auto* pass = Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry);
        ASSERT_TRUE(pass);
        auto& bucket = pass->GetCommandBucket();
        struct Restore
        {
            CommandBucket& Bucket;
            CommandBucketConfig Config;
            bool DepthPrepass;
            ~Restore()
            {
                Bucket.SetConfig(Config);
                Renderer3D::EnableDepthPrepass(DepthPrepass);
            }
        } restore{ bucket, bucket.GetConfig(), Renderer3D::IsDepthPrepassEnabled() };
        Renderer3D::EnableDepthPrepass(false);
        auto config = restore.Config;
        i32 previous = -1;
        for (const f32 side : { 1.0f, -1.0f })
        {
            auto& camera = m_Camera.GetComponent<TransformComponent>();
            camera.Translation.z = 600.0f * side;
            camera.SetRotation(glm::quatLookAt(glm::vec3(0, 0, -side), glm::vec3(0, 1, 0)));
            config.EnableFarFieldHLOD = false;
            bucket.SetConfig(config);
            RunFrames(3);
            ASSERT_EQ(bucket.GetCommandCount(), 3u);
            auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(target);
            const i32 control = target->ReadPixel(1, 384, 256);
            ASSERT_NE(control, -1);
            EXPECT_NE(control, previous);
            previous = control;
            config.EnableFarFieldHLOD = true;
            bucket.SetConfig(config);
            RunFrames(4);
            EXPECT_EQ(bucket.GetCommandCount(), 1u);
            target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(target);
            EXPECT_EQ(target->ReadPixel(1, 384, 256), control);
        }

        // A non-candidate between the outer keys must remain between them.
        m_Parts[1].RemoveComponent<LODGroupComponent>();
        RunFrames(4);
        EXPECT_EQ(bucket.GetCommandCount(), 3u);
    }

    TEST_F(FarFieldLODScene, OverlappingSectionsWithoutDepthTestingKeepTheirDrawOrder)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        m_Camera.GetComponent<TransformComponent>().Translation.z = 600.0f;
        f32 z = -50.0f;
        for (auto& part : m_Parts)
        {
            part.GetComponent<TransformComponent>().Translation = { 0.0f, 0.0f, z };
            part.AddComponent<MaterialComponent>().m_Material.SetFlag(MaterialFlag::DepthTest, false);
            z += 50.0f;
        }
        RunFrames(4);
        const auto* pass = Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry);
        ASSERT_TRUE(pass);
        EXPECT_EQ(pass->GetCommandBucket().GetCommandCount(), 6u);
    }

    // Acceptance criterion: SelectLODByPixelError switches all submeshes together.
    // Each submesh is drawn on its own and calls SelectLODMesh on its own; the
    // roof cap is a fraction of the sphere's size, so measured on its OWN bounds it
    // reaches a coarser level at a shorter distance than the walls.
    TEST_F(MultiSubmeshLODScene, EverySubmeshSelectsTheSameLevel)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        const auto& submeshes = m_SubjectSource->GetSubmeshes();
        bool sawCoarserLevel = false;
        for (f32 distance = 2.0f; distance < 2000.0f; distance *= 1.15f)
        {
            glm::mat4 const model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -distance));
            LODViewParams view;

            i32 firstLevel = -2;
            for (i32 s = 0; s < submeshes.Num(); ++s)
            {
                Ref<Mesh> const submesh = Ref<Mesh>::Create(m_SubjectSource, static_cast<u32>(s));
                Ref<Mesh> drawn;
                LODSelectionResult const result = SelectLODMesh(submesh, model, view, &m_Group, drawn);
                ASSERT_GE(result.SelectedLODIndex, 0) << "distance " << distance;
                if (s == 0)
                    firstLevel = result.SelectedLODIndex;
                EXPECT_EQ(result.SelectedLODIndex, firstLevel)
                    << "at distance " << distance << " submesh " << s << " picked level " << result.SelectedLODIndex
                    << " and submesh 0 picked " << firstLevel << " — the submeshes must switch together";

                ASSERT_TRUE(drawn);
                EXPECT_EQ(drawn->GetSubmeshIndex(), static_cast<u32>(s))
                    << "submesh " << s << " must draw the level's submesh " << s << ", with its own material";
                auto const expected = AssetManager::GetAsset<Mesh>(m_Group.Levels[result.SelectedLODIndex].MeshHandle);
                ASSERT_TRUE(expected);
                EXPECT_EQ(drawn->GetMeshSource(), expected->GetMeshSource()) << "distance " << distance;
                if (result.SelectedLODIndex > 0)
                {
                    // The generated level carries its submesh views prebuilt: the
                    // same view comes back every frame, never a fresh allocation.
                    Ref<Mesh> again;
                    (void)SelectLODMesh(submesh, model, view, &m_Group, again);
                    EXPECT_EQ(again.Raw(), drawn.Raw()) << "submesh " << s << " got a new Mesh per draw";
                }
            }
            sawCoarserLevel = sawCoarserLevel || firstLevel > 0;
        }
        EXPECT_TRUE(sawCoarserLevel) << "no distance selected past LOD 0 — the comparison above was vacuous";
    }

    // Acceptance criterion: no cracks or material swaps at submesh borders, at any
    // level. Every level is drawn through the real selection path from the same
    // close camera and compared with LOD 0 pixel by pixel.
    TEST_F(MultiSubmeshLODScene, LevelsShowNoCracksOrMaterialSwaps)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // Leave the renderer as we found it, even when an ASSERT returns early
        // (cross-test-renderer-state.md).
        struct ScopedRenderingPath
        {
            RenderingPath m_Previous = Renderer3D::GetRendererSettings().Path;
            ScopedRenderingPath() = default;
            ScopedRenderingPath(const ScopedRenderingPath&) = delete;
            ScopedRenderingPath& operator=(const ScopedRenderingPath&) = delete;
            ~ScopedRenderingPath()
            {
                Renderer3D::GetRendererSettings().Path = m_Previous;
                Renderer3D::ApplyRendererSettings();
            }
        } const restorePath;
        for (const auto& [path, pathName] : { std::pair{ RenderingPath::Forward, "Forward" },
                                              std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" },
                                              std::pair{ RenderingPath::Deferred, "Deferred" } })
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();

            std::vector<u8> reference;
            std::size_t referenceWall = 0;
            u32 w = 0;
            u32 h = 0;
            for (sizet level = 0; level < m_Group.Levels.Num(); ++level)
            {
                ForceLevel(level);
                RunFrames(4);
                std::vector<u8> frame;
                ASSERT_TRUE(ReadbackComposite(frame, w, h));
                const std::string name = TestRenderBackend::EvidenceName("MultiSubmeshLOD") + pathName + "_L" +
                                         std::to_string(level);
                WriteEvidence(name, frame, w, h);

                if (level == 0)
                {
                    reference = std::move(frame);
                    const LevelComparison self = CompareToReference(reference, reference, w, h);
                    std::cout << "[ submesh LOD ] " << pathName << " L0: wall " << self.Wall << " px, roof "
                              << self.Roof << " px\n";
                    ASSERT_GT(self.Wall, 5000u) << "the wall submesh did not draw — every comparison is vacuous";
                    ASSERT_GT(self.Roof, 5000u) << "the roof submesh did not draw — every comparison is vacuous";
                    referenceWall = self.Wall;
                    continue;
                }

                const LevelComparison c = CompareToReference(reference, frame, w, h);
                ASSERT_GT(c.ReferenceSubject, 0u);
                f32 const outline = static_cast<f32>(c.Uncovered) / static_cast<f32>(c.ReferenceSubject);
                f32 const swaps = static_cast<f32>(c.Swaps) / static_cast<f32>(c.ReferenceSubject);
                std::cout << "[ submesh LOD ] " << pathName << " L" << level << " (" << m_Group.Levels[level].TriangleCount
                          << " tris, error " << m_Group.Levels[level].Error << "): wall " << c.Wall << " px, roof "
                          << c.Roof << " px, outline " << (outline * 100.0f) << "%, cracks " << c.Cracks
                          << " px, swaps " << (swaps * 100.0f) << "%\n";

                // A crack shows the scene through the subject; a submesh drawn with
                // the other's material trades wall and roof pixels wholesale. The
                // border line itself moves a few pixels at coarse levels.
                EXPECT_EQ(c.Cracks, 0u) << pathName << " level " << level << ": " << c.Cracks
                                        << " background pixels inside the subject — a crack";
                EXPECT_LT(swaps, 0.03f) << pathName << " level " << level
                                        << ": wall and roof pixels traded places — a material swap";
                EXPECT_GT(c.Roof, 5000u) << pathName << " level " << level << ": the roof submesh vanished";
                // The coarsest level keeps ~90 % of the wall (the silhouette
                // shrinks); a level that lost the wall submesh keeps none.
                EXPECT_GT(c.Wall * 10, referenceWall * 8)
                    << pathName << " level " << level << ": " << c.Wall << " wall px against " << referenceWall
                    << " at LOD 0 — the wall submesh went missing";
            }
        }
    }

    // #2196: a caster draws into each cascade with a level whose error is under half a texel of it.
    // The picture must stay the one the closest level casts, on every path, with fewer triangles.
    // The cached cascades are off: a cached layer would keep the shadows of the arm before.
    TEST_F(ShadowCasterLODScene, OneLevelPerCascadeCastsTheClosestLevelsShadow)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& profiler = RendererProfiler::GetInstance();
        struct Restore
        {
            RenderingPath Path = Renderer3D::GetRendererSettings().Path;
            bool FullDetail = Levers::ShadowCasterFullDetail();
            Levers::Tristate Cache = Levers::CsmStaticCache();
            bool Recording = RendererProfiler::GetInstance().IsRecordingInstancedDraws();
            Restore() = default;
            Restore(const Restore&) = delete;
            Restore& operator=(const Restore&) = delete;
            ~Restore()
            {
                Levers::SetShadowCasterFullDetail(FullDetail);
                Levers::SetCsmStaticCache(Cache);
                RendererProfiler::GetInstance().SetRecordInstancedDraws(Recording);
                Renderer3D::GetRendererSettings().Path = Path;
                Renderer3D::ApplyRendererSettings();
            }
        } const restore;
        Levers::SetCsmStaticCache(Levers::Tristate::Off);
        profiler.SetRecordInstancedDraws(true);

        for (const auto& [path, pathName] : { std::pair{ RenderingPath::Forward, "Forward" },
                                              std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" },
                                              std::pair{ RenderingPath::Deferred, "Deferred" } })
        {
            SCOPED_TRACE(pathName);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();

            u32 w = 0;
            u32 h = 0;
            auto capture = [&](const char* arm, std::vector<u8>& frame)
            {
                RunFrames(4);
                ASSERT_TRUE(ReadbackComposite(frame, w, h));
                WriteEvidence(TestRenderBackend::EvidenceName("ShadowCasterLOD") + pathName + "_" + arm, frame, w, h);
            };
            std::vector<u8> full;
            Levers::SetShadowCasterFullDetail(true);
            ASSERT_NO_FATAL_FAILURE(capture("Full", full));
            u64 const fullTriangles = CascadeTriangles();

            std::vector<u8> levels;
            Levers::SetShadowCasterFullDetail(false);
            ASSERT_NO_FATAL_FAILURE(capture("Levels", levels));
            u64 const levelTriangles = CascadeTriangles();

            std::vector<u8> unshadowed;
            SetSunCastsShadows(false);
            ASSERT_NO_FATAL_FAILURE(capture("NoShadow", unshadowed));
            SetSunCastsShadows(true);

            f32 const shadowed = FractionChanged(full, unshadowed, 24);
            f32 const changed = FractionChanged(full, levels, 24);
            std::cout << "[ shadow LOD ] " << pathName << ": " << fullTriangles << " cascade triangles at the closest level, "
                      << levelTriangles << " with a level per cascade; " << (shadowed * 100.0f) << "% of the frame in shadow, "
                      << (changed * 100.0f) << "% changed\n";
            ASSERT_GT(shadowed, 0.01f) << "no shadow in the frame, so the comparison is vacuous";
            ASSERT_GT(fullTriangles, 0u) << "the shadow pass's draws were not recorded";
            EXPECT_LT(levelTriangles * 2, fullTriangles) << "the coarse cascades still draw the closest level";
            // A shadow edge may move by half a texel. A hole, a detached shadow or a missing caster moves
            // whole parts of the shadow.
            EXPECT_LT(changed, shadowed * 0.03f) << "the level's shadow is not the closest level's";
        }
    }

    // #2196 with the cascade cache on, which is the default. The levels' casters rest in the static layers:
    // a steady frame redraws none, and is the frame that redraws every layer, byte for byte. Then the
    // first cascade grows, as it does with the camera's height over the terrain (#2215). Casters take other
    // levels, in the frame that redraws the layers anyway, and the next frame redraws nothing again.
    TEST_F(ShadowCasterLODScene, TheCachedCascadesHoldTheLevelsAndRedrawOnceWhenACascadeGrows)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct Restore
        {
            RenderingPath Path = Renderer3D::GetRendererSettings().Path;
            bool FullDetail = Levers::ShadowCasterFullDetail();
            Levers::Tristate Cache = Levers::CsmStaticCache();
            bool Rebuild = Levers::CsmStaticCacheRebuildEveryFrame();
            Restore() = default;
            Restore(const Restore&) = delete;
            Restore& operator=(const Restore&) = delete;
            ~Restore()
            {
                Levers::SetShadowCasterFullDetail(FullDetail);
                Levers::SetCsmStaticCache(Cache);
                Levers::SetCsmStaticCacheRebuildEveryFrame(Rebuild);
                Time::ClearMockTime();
                Renderer3D::GetRendererSettings().Path = Path;
                Renderer3D::ApplyRendererSettings();
            }
        } const restore;
        Time::SetMockTime(5.0f);
        constexpr u32 kStaticAfter = 3;
        constexpr f32 kNearCascade = 5.0f;
        constexpr f32 kGrownCascade = 40.0f;
        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings(); // the fixture restores them
        settings.CascadeCache = CascadeCacheSettings{};
        settings.CascadeCache.StaticAfterFrames = kStaticAfter;
        Renderer3D::GetShadowMap().SetSettings(settings);

        for (const auto& [path, pathName] : { std::pair{ RenderingPath::Forward, "Forward" },
                                              std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" },
                                              std::pair{ RenderingPath::Deferred, "Deferred" } })
        {
            SCOPED_TRACE(pathName);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();

            u32 w = 0;
            u32 h = 0;
            auto capture = [&](const char* name, std::vector<u8>& frame)
            {
                ASSERT_TRUE(ReadbackComposite(frame, w, h));
                WriteEvidence(TestRenderBackend::EvidenceName("ShadowCasterLODCached") + pathName + "_" + name, frame, w, h);
            };
            // One uncached frame, so the static layers are drawn by this arm, then until all casters rest.
            auto rest = [&](bool fullDetail, bool rebuildEveryFrame)
            {
                SetFirstCascade(kNearCascade);
                Levers::SetShadowCasterFullDetail(fullDetail);
                Levers::SetCsmStaticCacheRebuildEveryFrame(rebuildEveryFrame);
                Levers::SetCsmStaticCache(Levers::Tristate::Off);
                RunFrames(1);
                Levers::SetCsmStaticCache(Levers::Tristate::On);
                Renderer3D::ResetFrameSequences();
                RunFrames(kStaticAfter + 4);
            };

            std::vector<u8> unshadowed;
            SetSunCastsShadows(false);
            rest(false, false);
            ASSERT_NO_FATAL_FAILURE(capture("NoShadow", unshadowed));
            SetSunCastsShadows(true);
            std::vector<u8> full;
            rest(true, false);
            ASSERT_NO_FATAL_FAILURE(capture("Full", full));

            // The reference: every layer redrawn every frame, through the same frames.
            std::vector<u8> rebuilt;
            std::vector<u8> grownRebuilt;
            rest(false, true);
            ASSERT_NO_FATAL_FAILURE(capture("Rebuild", rebuilt));
            SetFirstCascade(kGrownCascade);
            RunFrames(1);
            ASSERT_NO_FATAL_FAILURE(capture("StepRebuild", grownRebuilt));

            std::vector<u8> levels;
            rest(false, false);
            const CascadeShadowCache::Stats steady = Renderer3D::GetCascadeCacheStats();
            std::vector<u32> const steadyLevels = CachedCascadeLevels();
            ASSERT_NO_FATAL_FAILURE(capture("Levels", levels));
            std::vector<u8> grown;
            SetFirstCascade(kGrownCascade);
            RunFrames(1);
            const CascadeShadowCache::Stats change = Renderer3D::GetCascadeCacheStats();
            std::vector<u32> const grownLevels = CachedCascadeLevels();
            ASSERT_NO_FATAL_FAILURE(capture("Step", grown));
            RunFrames(1);
            const CascadeShadowCache::Stats after = Renderer3D::GetCascadeCacheStats();

            f32 const shadowed = FractionChanged(full, unshadowed, 24);
            f32 const changed = FractionChanged(full, levels, 24);
            std::cout << "[ shadow LOD ] " << pathName << " cached: " << (shadowed * 100.0f) << "% of the frame in shadow, "
                      << (changed * 100.0f) << "% changed by the levels; levels per cached cascade " << HistogramString(steadyLevels)
                      << " -> " << HistogramString(grownLevels) << "; casters in the static layers " << steady.StaticMeshCasters << " -> "
                      << change.StaticMeshCasters << ", others " << steady.DynamicMeshCasters << " -> " << change.DynamicMeshCasters
                      << "; layers redrawn " << steady.Rebuilt << ", " << change.Rebuilt << ", " << after.Rebuilt << "\n";
            ASSERT_GT(shadowed, 0.01f) << "no shadow in the frame, so the comparison is vacuous";
            ASSERT_TRUE(std::ranges::any_of(steadyLevels, [](u32 triangles)
                                            { return triangles != 0u; }))
                << "no cached cascade holds a coarser level";
            ASSERT_NE(steadyLevels, grownLevels) << "the grown cascade changed no level";

            ASSERT_EQ(steady.CachedCascades, 3u);
            ASSERT_EQ(change.CachedCascades, 3u);
            EXPECT_EQ(steady.StaticMeshCasters, RestingCasters(steadyLevels, steady.CachedCascades));
            EXPECT_EQ(steady.Rebuilt, 0u);
            EXPECT_EQ(levels, rebuilt) << "the cached layers do not hold what the casters draw";
            EXPECT_LT(changed, shadowed * 0.03f) << "the level's shadow is not the closest level's";

            EXPECT_GE(change.Rebuilt, 1u);
            EXPECT_EQ(change.StaticMeshCasters, RestingCasters(grownLevels, change.CachedCascades))
                << "a caster that changed its level lost its place in the static layers";
            EXPECT_EQ(grown, grownRebuilt);
            EXPECT_EQ(after.StaticMeshCasters, change.StaticMeshCasters);
            EXPECT_EQ(after.Rebuilt, 0u) << "the layers were redrawn a second time for one change";
        }
    }

    // #2354: each copy in a batch takes its own level, on screen and in each cascade, and the frame is
    // the one the closest level draws. OLO_INSTANCED_FULL_DETAIL is the control.
    TEST_F(InstancedLODScene, EveryCopyTakesItsOwnLevelAndTheFrameStaysTheSame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& profiler = RendererProfiler::GetInstance();
        struct Restore
        {
            RenderingPath Path = Renderer3D::GetRendererSettings().Path;
            bool FullDetail = Levers::InstancedFullDetail();
            Levers::Tristate Cache = Levers::CsmStaticCache();
            bool Recording = RendererProfiler::GetInstance().IsRecordingInstancedDraws();
            Restore() = default;
            Restore(const Restore&) = delete;
            Restore& operator=(const Restore&) = delete;
            ~Restore()
            {
                Levers::SetInstancedFullDetail(FullDetail);
                Levers::SetCsmStaticCache(Cache);
                RendererProfiler::GetInstance().SetRecordInstancedDraws(Recording);
                Renderer3D::GetRendererSettings().Path = Path;
                Renderer3D::ApplyRendererSettings();
            }
        } const restore;
        Levers::SetCsmStaticCache(Levers::Tristate::Off);
        profiler.SetRecordInstancedDraws(true);

        for (const auto& [path, pathName] : { std::pair{ RenderingPath::Forward, "Forward" },
                                              std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" },
                                              std::pair{ RenderingPath::Deferred, "Deferred" } })
        {
            SCOPED_TRACE(pathName);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();

            u32 w = 0;
            u32 h = 0;
            auto capture = [&](const char* arm, std::vector<u8>& frame)
            {
                RunFrames(4);
                ASSERT_TRUE(ReadbackComposite(frame, w, h));
                WriteEvidence(TestRenderBackend::EvidenceName("InstancedLOD") + pathName + "_" + arm, frame, w, h);
            };
            std::vector<u8> full;
            Levers::SetInstancedFullDetail(true);
            ASSERT_NO_FATAL_FAILURE(capture("Full", full));
            const Drawn fullDraws = SceneDraws();
            u64 const fullShadow = CascadeTriangles();

            std::vector<u8> levels;
            Levers::SetInstancedFullDetail(false);
            ASSERT_NO_FATAL_FAILURE(capture("Levels", levels));
            const Drawn levelDraws = SceneDraws();
            u64 const levelShadow = CascadeTriangles();

            std::vector<u8> unshadowed;
            SetSunCastsShadows(false);
            ASSERT_NO_FATAL_FAILURE(capture("NoShadow", unshadowed));
            SetSunCastsShadows(true);

            f32 const shadowed = FractionChanged(full, unshadowed, 24);
            f32 const changed = FractionChanged(full, levels, 24);
            std::cout << "[ instanced LOD ] " << pathName << ": scene " << fullDraws.Triangles << " -> " << levelDraws.Triangles
                      << " triangles in " << fullDraws.Draws << " -> " << levelDraws.Draws << " draws, cascades " << fullShadow << " -> "
                      << levelShadow << "; " << (shadowed * 100.0f) << "% of the frame in shadow, " << (changed * 100.0f) << "% changed\n";
            ASSERT_GT(shadowed, 0.005f) << "no shadow in the frame, so the comparison is vacuous";
            ASSERT_GT(fullDraws.Instances, 0u) << "the scene's instanced draws were not recorded";
            ASSERT_GT(fullShadow, 0u) << "the shadow pass's draws were not recorded";
            EXPECT_EQ(levelDraws.Instances, fullDraws.Instances) << "a copy was lost or drawn twice";
            EXPECT_GT(levelDraws.Draws, fullDraws.Draws) << "all copies took one level";
            EXPECT_LT(levelDraws.Triangles * 2, fullDraws.Triangles);
            EXPECT_LT(levelShadow * 2, fullShadow);
            EXPECT_LT(changed, 0.002f) << "the levels' frame is not the closest level's";
        }
    }

    // #2354 with the cascade cache on: a grown first cascade moves casters to other levels, and the
    // layers hold what those draw, byte for byte what redrawing every layer every frame gives.
    TEST_F(InstancedLODScene, TheCachedCascadesFollowACopyThatChangesItsLevel)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct Restore
        {
            bool FullDetail = Levers::InstancedFullDetail();
            Levers::Tristate Cache = Levers::CsmStaticCache();
            bool Rebuild = Levers::CsmStaticCacheRebuildEveryFrame();
            Restore() = default;
            Restore(const Restore&) = delete;
            Restore& operator=(const Restore&) = delete;
            ~Restore()
            {
                Levers::SetInstancedFullDetail(FullDetail);
                Levers::SetCsmStaticCache(Cache);
                Levers::SetCsmStaticCacheRebuildEveryFrame(Rebuild);
                Time::ClearMockTime();
            }
        } const restore;
        Time::SetMockTime(5.0f);
        constexpr u32 kStaticAfter = 3;
        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings(); // the fixture restores them
        settings.CascadeCache = CascadeCacheSettings{};
        settings.CascadeCache.StaticAfterFrames = kStaticAfter;
        Renderer3D::GetShadowMap().SetSettings(settings);
        Levers::SetInstancedFullDetail(false);

        u32 w = 0;
        u32 h = 0;
        // At rest, in the frame the cascade grows, and in the one after.
        struct Arm
        {
            std::array<std::vector<u8>, 3> Frames;
            std::array<CascadeShadowCache::Stats, 3> Stats;
        };
        const auto run = [&](bool rebuildEveryFrame, Arm& arm)
        {
            SetFirstCascade(5.0f);
            Levers::SetCsmStaticCacheRebuildEveryFrame(rebuildEveryFrame);
            Levers::SetCsmStaticCache(Levers::Tristate::Off);
            RunFrames(1);
            Levers::SetCsmStaticCache(Levers::Tristate::On);
            Renderer3D::ResetFrameSequences();
            RunFrames(kStaticAfter + 4);
            for (sizet i = 0; i < arm.Frames.size(); ++i)
            {
                if (i == 1)
                {
                    SetFirstCascade(40.0f);
                }
                if (i > 0)
                {
                    RunFrames(1);
                }
                arm.Stats[i] = Renderer3D::GetCascadeCacheStats();
                ASSERT_TRUE(ReadbackComposite(arm.Frames[i], w, h));
            }
        };
        Arm rebuilt;
        ASSERT_NO_FATAL_FAILURE(run(true, rebuilt));
        Arm cached;
        ASSERT_NO_FATAL_FAILURE(run(false, cached));

        ASSERT_GT(cached.Stats[0].StaticMeshCasters, 1u) << "no copy rests in a static layer";
        EXPECT_EQ(cached.Stats[0].Rebuilt, 0u);
        EXPECT_GE(cached.Stats[1].Rebuilt, 1u);
        EXPECT_EQ(cached.Stats[2].Rebuilt, 0u) << "the layers were redrawn a second time for one change";
        for (sizet i = 0; i < cached.Frames.size(); ++i)
        {
            EXPECT_EQ(cached.Frames[i], rebuilt.Frames[i]) << "frame " << i << " shows an old shadow";
        }
    }

    // #2354: the parts of a model are simplified together. Every vertex where the wall meets the roof is in
    // every level of both, and a part's error is the same length on the model as the whole chain's.
    TEST_F(InstancedLODScene, ThePartsOfAModelKeepTheirCommonBorderInEveryLevel)
    {
        const auto positions = [](const MeshSource& source)
        {
            std::set<std::array<f32, 3>> found;
            for (const u32 index : source.GetIndices())
            {
                const glm::vec3& p = source.GetVertices()[static_cast<i32>(index)].Position;
                found.insert(std::array<f32, 3>{ p.x, p.y, p.z });
            }
            return found;
        };
        const auto wall = positions(*PartOf(*m_SubjectSource, 0));
        const auto roof = positions(*PartOf(*m_SubjectSource, 1));
        std::vector<std::array<f32, 3>> border;
        std::ranges::set_intersection(wall, roof, std::back_inserter(border));
        ASSERT_GT(border.size(), 20u);
        for (const LODGroup& group : m_PartGroups)
        {
            EXPECT_EQ(static_cast<u64>(group.Levels[0].MeshHandle), 0u) << "level 0 is the part itself";
            for (i32 level = 1; level < group.Levels.Num(); ++level)
            {
                SCOPED_TRACE(level);
                EXPECT_LT(group.Levels[level].TriangleCount, group.Levels[level - 1].TriangleCount);
                EXPECT_GE(group.Levels[level].Error, group.Levels[level - 1].Error);
                const auto mesh = AssetManager::GetAsset<Mesh>(group.Levels[level].MeshHandle);
                ASSERT_TRUE(mesh);
                const auto kept = positions(*mesh->GetMeshSource());
                EXPECT_TRUE(std::ranges::all_of(border, [&](const auto& vertex)
                                                { return kept.contains(vertex); }))
                    << "a border vertex is gone: the parts gape";
            }
        }

        const std::array<Ref<MeshSource>, 2> missing{ PartOf(*m_SubjectSource, 0), Ref<MeshSource>() };
        for (const LODGroup& group : MeshOptimization::GeneratePartLODGroups(missing))
        {
            EXPECT_TRUE(group.Levels.IsEmpty());
        }
    }

    // #1933: an AUTHORED level whose mesh has another submesh count (here a plain
    // one-submesh sphere standing in for the two-material subject) is a proxy for
    // the whole entity. Submesh 0's draw draws it once, with submesh 0's material;
    // the roof submesh's draw draws nothing. Drawn once per submesh, the proxy
    // would z-fight with itself in both materials and roof pixels would show.
    TEST_F(MultiSubmeshLODScene, AnAuthoredProxyLevelIsDrawnOnceForTheWholeEntity)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Ref<Mesh> const proxy = MakeProxy(glm::vec3(0.0f), 1);
        LODGroup proxyGroup;
        proxyGroup.Levels.Emplace(AssetManager::AddMemoryOnlyAsset(proxy), 1.0e6f);

        // Selection: submesh 0 takes the proxy, submesh 1 is covered by it.
        glm::mat4 const model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -3.2f));
        LODViewParams view;
        view.ViewPosition = glm::vec3(0.0f);
        for (i32 s = 0; s < 2; ++s)
        {
            Ref<Mesh> drawn;
            LODSelectionResult const result =
                SelectLODMesh(Ref<Mesh>::Create(m_SubjectSource, static_cast<u32>(s)), model, view, &proxyGroup, drawn);
            ASSERT_EQ(result.SelectedLODIndex, 0);
            EXPECT_EQ(result.CoveredByProxy, s != 0) << "submesh " << s;
            EXPECT_EQ(drawn.Raw(), s == 0 ? proxy.Raw() : nullptr)
                << "submesh " << s << ": only submesh 0's draw may draw the proxy";
        }

        // The frame. Two coincident copies of the proxy would not z-fight (the
        // second fails the depth test), so the picture cannot show the bug; the
        // renderer's per-level object count does. The subject is the only
        // entity with a group: one object at the proxy level, not one per submesh.
        m_Subject.GetComponent<LODGroupComponent>().m_LODGroup = proxyGroup;
        RunFrames(4);
        const auto& histogram = Renderer3D::GetStats().ObjectsPerLODLevel;
        u32 objects = 0;
        for (u32 const count : histogram)
        {
            objects += count;
        }
        std::vector<u8> frame;
        u32 w = 0;
        u32 h = 0;
        ASSERT_TRUE(ReadbackComposite(frame, w, h));
        WriteEvidence(TestRenderBackend::EvidenceName("MultiSubmeshLODProxy"), frame, w, h);
        const LevelComparison c = CompareToReference(frame, frame, w, h);
        std::cout << "[ submesh LOD ] proxy: " << objects << " object(s) drawn at a level, wall " << c.Wall << " px, roof "
                  << c.Roof << " px\n";
        EXPECT_EQ(objects, 1u) << "the proxy was drawn once per submesh";
        EXPECT_GT(c.Wall, 50000u) << "the proxy was not drawn";
        EXPECT_LT(c.Roof, c.Wall / 100) << "the proxy took submesh 1's material";
    }
    // A proxy that reaches outside the base mesh's bounds is culled on its own
    // geometry, not on the base's. The subject stands 30 m to the right, out of
    // view; its proxy is modelled 30 m to the left of its origin, so it lands in
    // front of the camera. Culled on the base it would never draw.
    TEST_F(MultiSubmeshLODScene, AProxyOutsideTheBaseBoundsIsCulledOnItsOwnGeometry)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        LODGroup proxyGroup;
        proxyGroup.Levels.Emplace(AssetManager::AddMemoryOnlyAsset(MakeProxy(glm::vec3(-30.0f, 0.0f, 0.0f), 1)), 1.0e6f);
        m_Subject.GetComponent<TransformComponent>().Translation = kSubjectPosition + glm::vec3(30.0f, 0.0f, 0.0f);
        m_Subject.GetComponent<LODGroupComponent>().m_LODGroup = proxyGroup;
        RunFrames(4);

        std::vector<u8> frame;
        u32 w = 0;
        u32 h = 0;
        ASSERT_TRUE(ReadbackComposite(frame, w, h));
        WriteEvidence(TestRenderBackend::EvidenceName("MultiSubmeshLODProxyOffset"), frame, w, h);
        const LevelComparison c = CompareToReference(frame, frame, w, h);
        std::cout << "[ submesh LOD ] offset proxy: wall " << c.Wall << " px" << '\n';
        EXPECT_GT(c.Wall, 50000u) << "the proxy was culled on the base mesh's bounds, 30 m out of view";

        // The same for the occlusion query (#1934, #1935): a box on the base mesh's
        // bounds is off screen, passes no sample and would hide the proxy.
        Renderer3D::GetRendererSettings().OcclusionCullingEnabled = true;
        Renderer3D::ApplyRendererSettings();
        // Summed: the count is one frame's, and a GPU two frames behind answers a
        // visible object's query on every other frame.
        u32 answers = 0;
        for (u32 i = 0; i < 16u; ++i)
        {
            RunFrames(1);
            answers += OcclusionQueryPool::GetInstance().GetReadQueryCount();
        }
        EXPECT_GT(answers, 0u) << "no occlusion answer was read";
        std::vector<u8> tested;
        ASSERT_TRUE(ReadbackComposite(tested, w, h));
        EXPECT_GT(CompareToReference(tested, tested, w, h).Wall, 50000u)
            << "the proxy was hidden by a query on the base mesh's bounds";
        Renderer3D::GetRendererSettings().OcclusionCullingEnabled = false;
        Renderer3D::ApplyRendererSettings();
    }

    // Inside one parallel batch the game thread draws submeshes too. Had it loaded
    // the level part-way through, the entity's later submeshes would select the
    // level and its earlier ones the base. No thread loads inside a batch: every
    // submesh draws the base, and one load is queued for the next frame. A load
    // that fails is not queued again on the next frame.
    TEST_F(MultiSubmeshLODScene, ABatchNeverLoadsALevelAndRetriesAFailedLoadSparingly)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& threads = Tasks::FNamedThreadManager::Get();
        Tasks::ENamedThread const current = threads.GetCurrentThreadIfKnown();
        ASSERT_TRUE(current == Tasks::ENamedThread::Invalid || current == Tasks::ENamedThread::GameThread);
        bool const attached = current != Tasks::ENamedThread::GameThread;
        if (attached)
        {
            threads.AttachToThread(Tasks::ENamedThread::GameThread);
        }
        auto& gameQueue = threads.GetQueue(Tasks::ENamedThread::GameThread);
        gameQueue.ProcessAll(true);

        AssetHandle const notResident; // fresh per run: never loads
        LODGroup group;
        group.Levels.Emplace(notResident, 1.0e6f);
        glm::mat4 const model = glm::translate(glm::mat4(1.0f), kSubjectPosition);
        LODViewParams view;
        view.ViewPosition = glm::vec3(0.0f);
        Ref<Mesh> const base0 = Ref<Mesh>::Create(m_SubjectSource, 0u);
        Ref<Mesh> const base1 = Ref<Mesh>::Create(m_SubjectSource, 1u);

        BeginLODLevelResidencyBatch();
        Ref<Mesh> drawn0;
        LODSelectionResult const onGameThread = SelectLODMesh(base0, model, view, &group, drawn0);
        Ref<Mesh> drawn1;
        LODSelectionResult onWorker;
        std::thread worker([&]
                           { onWorker = SelectLODMesh(base1, model, view, &group, drawn1); });
        worker.join();
        EndLODLevelResidencyBatch();

        EXPECT_EQ(onGameThread.SelectedLODIndex, -1);
        EXPECT_EQ(drawn0.Raw(), base0.Raw()) << "the game thread loaded the level inside the batch";
        EXPECT_EQ(onWorker.SelectedLODIndex, -1);
        EXPECT_EQ(drawn1.Raw(), base1.Raw());
        EXPECT_TRUE(gameQueue.HasPendingTasks(true)) << "the level's load must be queued for the game thread";
        gameQueue.ProcessAll(true); // the load runs and fails: the handle names nothing

        BeginLODLevelResidencyBatch();
        Ref<Mesh> again;
        (void)SelectLODMesh(base0, model, view, &group, again);
        EndLODLevelResidencyBatch();
        EXPECT_EQ(again.Raw(), base0.Raw());
        EXPECT_FALSE(gameQueue.HasPendingTasks(true)) << "a failed load was queued again on the next frame";

        gameQueue.ProcessAll(true);
        if (attached)
        {
            threads.DetachFromThread(Tasks::ENamedThread::GameThread);
        }
    }

    // The load transition of an authored proxy that starts on disk, not resident.
    // Frame 1 (a parallel batch, one submesh on the game thread, one on a worker):
    // both draw the base and one load is queued. The queued load runs on the game
    // thread. Frame 2: submesh 0 draws the proxy and submesh 1 is covered by it, so
    // no frame draws the entity half base, half proxy, or both at once.
    TEST_F(MultiSubmeshLODScene, AnAuthoredLevelOnDiskSwitchesInWholeAfterItsQueuedLoad)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& threads = Tasks::FNamedThreadManager::Get();
        Tasks::ENamedThread const current = threads.GetCurrentThreadIfKnown();
        ASSERT_TRUE(current == Tasks::ENamedThread::Invalid || current == Tasks::ENamedThread::GameThread);
        bool const attached = current != Tasks::ENamedThread::GameThread;
        if (attached)
        {
            threads.AttachToThread(Tasks::ENamedThread::GameThread);
        }
        auto& gameQueue = threads.GetQueue(Tasks::ENamedThread::GameThread);
        gameQueue.ProcessAll(true);

        // The proxy's geometry is a memory MeshSource; the level is an .olomesh file
        // that names it, imported but not loaded.
        Ref<Mesh> const proxy = MakeProxy(glm::vec3(0.0f), 1);
        AssetHandle const sourceHandle = AssetManager::AddMemoryOnlyAsset(proxy->GetMeshSource());
        fs::path const levelFile = m_TempDir / "Assets" / "proxy-level.olomesh";
        {
            std::ofstream out(levelFile);
            out << "Mesh:\n  MeshSource: " << static_cast<u64>(sourceHandle) << "\n  SubmeshIndex: 0\n";
        }
        AssetHandle const levelHandle = m_AssetManager->ImportAsset(levelFile);
        ASSERT_NE(static_cast<u64>(levelHandle), 0u);
        ASSERT_FALSE(AssetManager::IsAssetLoaded(levelHandle)) << "the level must start on disk";
        LODGroup group;
        group.Levels.Emplace(levelHandle, 1.0e6f);

        glm::mat4 const model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -3.2f));
        LODViewParams view;
        view.ViewPosition = glm::vec3(0.0f);
        Ref<Mesh> const base0 = Ref<Mesh>::Create(m_SubjectSource, 0u);
        Ref<Mesh> const base1 = Ref<Mesh>::Create(m_SubjectSource, 1u);
        auto batch = [&](Ref<Mesh>& drawn0, LODSelectionResult& r0, Ref<Mesh>& drawn1, LODSelectionResult& r1)
        {
            BeginLODLevelResidencyBatch();
            r0 = SelectLODMesh(base0, model, view, &group, drawn0);
            std::thread worker([&]
                               { r1 = SelectLODMesh(base1, model, view, &group, drawn1); });
            worker.join();
            EndLODLevelResidencyBatch();
        };

        Ref<Mesh> drawn0;
        Ref<Mesh> drawn1;
        LODSelectionResult r0;
        LODSelectionResult r1;
        batch(drawn0, r0, drawn1, r1);
        EXPECT_EQ(drawn0.Raw(), base0.Raw()) << "frame 1: the game thread loaded the level inside the batch";
        EXPECT_EQ(drawn1.Raw(), base1.Raw()) << "frame 1";
        EXPECT_FALSE(r1.CoveredByProxy) << "frame 1: submesh 1 hidden while submesh 0 draws the base";
        ASSERT_TRUE(gameQueue.HasPendingTasks(true)) << "the level's load must be queued";
        gameQueue.ProcessAll(true);
        ASSERT_TRUE(AssetManager::IsAssetLoaded(levelHandle)) << "the queued load did not load the level";

        batch(drawn0, r0, drawn1, r1);
        EXPECT_EQ(r0.SelectedLODIndex, 0) << "frame 2";
        ASSERT_TRUE(drawn0) << "frame 2: submesh 0 must draw the proxy";
        EXPECT_EQ(drawn0->GetMeshSource().Raw(), proxy->GetMeshSource().Raw()) << "frame 2: submesh 0 must draw the proxy";
        EXPECT_EQ(r1.SelectedLODIndex, 0) << "frame 2";
        EXPECT_TRUE(r1.CoveredByProxy) << "frame 2: submesh 1 drew the base under the proxy";
        EXPECT_EQ(drawn1.Raw(), nullptr) << "frame 2";
        EXPECT_FALSE(gameQueue.HasPendingTasks(true)) << "a resident level was queued again";

        // The frame after the switch: one object at the proxy level, drawn.
        m_Subject.GetComponent<LODGroupComponent>().m_LODGroup = group;
        RunFrames(4);
        u32 objects = 0;
        for (u32 const count : Renderer3D::GetStats().ObjectsPerLODLevel)
        {
            objects += count;
        }
        std::vector<u8> frame;
        u32 w = 0;
        u32 h = 0;
        ASSERT_TRUE(ReadbackComposite(frame, w, h));
        WriteEvidence(TestRenderBackend::EvidenceName("MultiSubmeshLODProxyLoaded"), frame, w, h);
        const LevelComparison c = CompareToReference(frame, frame, w, h);
        std::cout << "[ submesh LOD ] loaded proxy: " << objects << " object(s) at a level, wall " << c.Wall
                  << " px, roof " << c.Roof << " px\n";
        EXPECT_EQ(objects, 1u);
        EXPECT_GT(c.Wall, 50000u) << "the loaded proxy was not drawn";
        EXPECT_LT(c.Roof, c.Wall / 100) << "base submesh 1 drew alongside the proxy";

        gameQueue.ProcessAll(true);
        if (attached)
        {
            threads.DetachFromThread(Tasks::ENamedThread::GameThread);
        }
    }

    // A texture-atlas model paints its windshield, headlights and trim as UV
    // islands of one texture on a flat body. Collapsing an island along its seam
    // costs almost no geometry, so a purely geometric error let Kenney's sedan lose
    // its windshield from LOD 3 at an error a few pixels hide (#1927 live check).
    // A level's stored error must cover the colour it loses: the mean width of every
    // UV island that is gone, in extent units, is at most the error the selector reads.
    TEST_F(MultiSubmeshLODScene, AnAtlasModelsLevelErrorCoversTheColourItLoses)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        fs::path const shipped = fs::path(OLO_TEST_EDITOR_ROOT) / "SandboxProject/Assets/Models/KenneyVehicles/sedan-sports.glb";
        ASSERT_TRUE(fs::exists(shipped)) << shipped.string();
        fs::path const copy = m_TempDir / "Assets" / "sedan-sports.glb"; // the importer's cache stays in the temp dir
        std::error_code ec;
        fs::copy_file(shipped, copy, fs::copy_options::overwrite_existing, ec);
        ASSERT_FALSE(ec) << ec.message();
        // The glTF names an external atlas relative to the model. A lone
        // copy still imports the geometry, but every material load fails.
        fs::path const atlas = "Textures/colormap-car.png";
        fs::create_directories((copy.parent_path() / atlas).parent_path(), ec);
        ASSERT_FALSE(ec) << ec.message();
        fs::copy_file(shipped.parent_path() / atlas, copy.parent_path() / atlas, fs::copy_options::overwrite_existing, ec);
        ASSERT_FALSE(ec) << ec.message();
        MeshImportResult const imported = MeshImporterRegistry::Get().Import(copy);
        ASSERT_TRUE(imported.Succeeded()) << imported.Error;
        const MeshSource& source = *imported.Source;
        ASSERT_GT(source.GetSubmeshes().Num(), 1) << "the sedan is a multi-submesh model";
        const auto materials = source.GetImportedMaterials();
        ASSERT_TRUE(std::ranges::any_of(materials, [](const Ref<Material>& material)
                                        { return material && material->GetAlbedoMap() && material->GetAlbedoMap()->IsLoaded(); }));

        // Islands of the source, keyed by exact (position, uv): a level's vertices are
        // copies of source vertices, so the key finds them again.
        const auto& srcVertices = source.GetVertices();
        auto keyOf = [](const Vertex& v)
        {
            std::array<u32, 5> key{};
            std::memcpy(key.data(), &v.Position, sizeof(glm::vec3));
            std::memcpy(key.data() + 3, &v.TexCoord, sizeof(glm::vec2));
            return key;
        };
        std::map<std::array<u32, 5>, i32> idOfKey;
        std::vector<i32> parent;
        auto idOf = [&](const Vertex& v)
        {
            auto [it, inserted] = idOfKey.try_emplace(keyOf(v), static_cast<i32>(parent.size()));
            if (inserted)
            {
                parent.push_back(it->second);
            }
            return it->second;
        };
        auto find = [&parent](i32 x)
        {
            while (parent[x] != x)
            {
                x = parent[x] = parent[parent[x]];
            }
            return x;
        };
        const auto& srcIndices = source.GetIndices();
        for (i32 t = 0; t + 2 < srcIndices.Num(); t += 3)
        {
            i32 const a = find(idOf(srcVertices[static_cast<i32>(srcIndices[t])]));
            for (i32 k = 1; k < 3; ++k)
            {
                if (i32 const b = find(idOf(srcVertices[static_cast<i32>(srcIndices[t + k])])); b != a)
                {
                    parent[b] = a;
                }
            }
        }
        auto islandAreas = [&](const MeshSource& mesh)
        {
            std::map<i32, f64> areas;
            const auto& v = mesh.GetVertices();
            const auto& idx = mesh.GetIndices();
            for (i32 t = 0; t + 2 < idx.Num(); t += 3)
            {
                auto const it = idOfKey.find(keyOf(v[static_cast<i32>(idx[t])]));
                EXPECT_NE(it, idOfKey.end()) << "a level vertex that is not a source vertex";
                if (it == idOfKey.end())
                {
                    continue;
                }
                glm::dvec3 const p0(v[static_cast<i32>(idx[t])].Position);
                glm::dvec3 const p1(v[static_cast<i32>(idx[t + 1])].Position);
                glm::dvec3 const p2(v[static_cast<i32>(idx[t + 2])].Position);
                areas[find(it->second)] += 0.5 * glm::length(glm::cross(p1 - p0, p2 - p0));
            }
            return areas;
        };
        auto total = [](const std::map<i32, f64>& areas)
        {
            f64 sum = 0.0;
            for (const auto& [island, area] : areas)
            {
                sum += area;
            }
            return sum;
        };
        std::map<i32, f64> const srcAreas = islandAreas(source);
        f64 const srcTotal = total(srcAreas);
        glm::vec3 lo(std::numeric_limits<f32>::max());
        glm::vec3 hi(-std::numeric_limits<f32>::max());
        for (const Vertex& v : srcVertices)
        {
            lo = glm::min(lo, v.Position);
            hi = glm::max(hi, v.Position);
        }
        glm::vec3 const size = hi - lo;
        f64 const extent = std::max({ size.x, size.y, size.z });
        ASSERT_GT(srcTotal, 0.0);
        ASSERT_GT(extent, 0.0);

        // An island's longest side: its area divided by that is its mean width.
        std::map<i32, std::pair<glm::vec3, glm::vec3>> boxes;
        for (i32 i = 0; i < srcIndices.Num(); ++i)
        {
            const Vertex& v = srcVertices[static_cast<i32>(srcIndices[i])];
            auto& [boxLow, boxHigh] = boxes.try_emplace(find(idOf(v)), v.Position, v.Position).first->second;
            boxLow = glm::min(boxLow, v.Position);
            boxHigh = glm::max(boxHigh, v.Position);
        }

        const auto chain = MeshOptimization::BuildAutoLODChain(source);
        ASSERT_GE(chain.Num(), 3) << "the sedan must get a chain";
        for (i32 level = 1; level < chain.Num(); ++level)
        {
            ASSERT_TRUE(chain[level].Source);
            std::map<i32, f64> levelAreas = islandAreas(*chain[level].Source);
            f64 const levelTotal = total(levelAreas);
            ASSERT_GT(levelTotal, 0.0) << "level " << level;
            f64 worstPatch = 0.0;
            for (const auto& [island, area] : srcAreas)
            {
                if (levelAreas[island] < area * 0.1)
                {
                    glm::vec3 const side = boxes.at(island).second - boxes.at(island).first;
                    worstPatch = std::max(worstPatch, area / static_cast<f64>(std::max({ side.x, side.y, side.z })) / extent);
                }
            }
            std::cout << "[ atlas LOD ] level " << level << ": " << chain[level].TriangleCount << " tris, error "
                      << chain[level].Error << ", widest lost colour patch " << worstPatch << '\n';
            // 0.7: a mean width against the width the level is charged (LODVisibleError), measured apart.
            EXPECT_GE(static_cast<f64>(chain[level].Error), worstPatch * 0.7)
                << "level " << level << " has lost a colour patch " << worstPatch
                << " of the extent wide, more than the error it stores";
        }
        // Charged as the side of a square of the area that changed, the first level stored 0.156: a panel
        // border that moved by a few millimetres counted as 40 cm (#2196).
        EXPECT_LT(chain[1].Error, 0.08f) << "a border that moved a little is charged as if a patch were lost";
    }

    // A proxy with several submeshes but not one per base submesh has no mapping
    // onto the base's per-submesh draws. It is refused (with a warning) and every
    // submesh draws the base mesh, rather than drawing part of the proxy.
    TEST_F(MultiSubmeshLODScene, AProxyWithAnotherSeveralSubmeshCountIsRefused)
    {
        OLO_ENSURE_GPU_OR_SKIP(); // the proxy builds GPU buffers
        LODGroup proxyGroup;
        proxyGroup.Levels.Emplace(AssetManager::AddMemoryOnlyAsset(MakeProxy(glm::vec3(0.0f), 3)), 1.0e6f);

        glm::mat4 const model = glm::translate(glm::mat4(1.0f), kSubjectPosition);
        LODViewParams view;
        view.ViewPosition = glm::vec3(0.0f);
        for (u32 s = 0; s < 2; ++s)
        {
            Ref<Mesh> const base = Ref<Mesh>::Create(m_SubjectSource, s);
            Ref<Mesh> drawn;
            LODSelectionResult const result = SelectLODMesh(base, model, view, &proxyGroup, drawn);
            EXPECT_EQ(result.SelectedLODIndex, -1) << "submesh " << s;
            EXPECT_FALSE(result.CoveredByProxy) << "submesh " << s;
            EXPECT_FALSE(result.Switched) << "submesh " << s;
            EXPECT_EQ(drawn.Raw(), base.Raw()) << "submesh " << s << " must draw the base, not part of a 3-submesh proxy";
        }
    }

    // SubmitMeshesParallel selects on render workers, before culling, so every
    // off-screen entity reaches the level lookup. A level that is not resident
    // must not be loaded there (a load builds GPU buffers, a game-thread job):
    // the worker draws the base and hands the load to the game thread.
    TEST_F(MultiSubmeshLODScene, AWorkerDoesNotLoadALevelThatIsNotResident)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& threads = Tasks::FNamedThreadManager::Get();
        Tasks::ENamedThread const current = threads.GetCurrentThreadIfKnown();
        ASSERT_TRUE(current == Tasks::ENamedThread::Invalid || current == Tasks::ENamedThread::GameThread);
        bool const attached = current != Tasks::ENamedThread::GameThread;
        if (attached)
        {
            threads.AttachToThread(Tasks::ENamedThread::GameThread);
        }
        auto& gameQueue = threads.GetQueue(Tasks::ENamedThread::GameThread);
        gameQueue.ProcessAll(true);

        // A fresh handle per run: not a memory asset and not loaded.
        AssetHandle const notResident;
        LODGroup group;
        group.Levels.Emplace(notResident, 1.0e6f);
        glm::mat4 const model = glm::translate(glm::mat4(1.0f), kSubjectPosition);
        LODViewParams view;
        view.ViewPosition = glm::vec3(0.0f);
        Ref<Mesh> const base = Ref<Mesh>::Create(m_SubjectSource, 0u);

        LODSelectionResult result;
        Ref<Mesh> drawn;
        std::thread worker([&]
                           { result = SelectLODMesh(base, model, view, &group, drawn); });
        worker.join();

        EXPECT_EQ(result.SelectedLODIndex, -1);
        EXPECT_EQ(drawn.Raw(), base.Raw()) << "the worker must draw the base while the level is not resident";
        EXPECT_TRUE(gameQueue.HasPendingTasks(true)) << "the worker must hand the level's load to the game thread";
        gameQueue.ProcessAll(true);
        EXPECT_FALSE(gameQueue.HasPendingTasks(true));
        if (attached)
        {
            threads.DetachFromThread(Tasks::ENamedThread::GameThread);
        }
    }
} // namespace OloEngine::Tests
