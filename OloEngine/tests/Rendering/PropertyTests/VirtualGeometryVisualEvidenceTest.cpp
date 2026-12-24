// OLO_TEST_LAYER: integration
//
// Visual evidence for the virtualized-geometry hardware raster path
// (issue #629): a VirtualMeshComponent icosphere rendered through
// the FULL Deferred pipeline — Scene loop -> Renderer3D::SubmitVirtualMesh ->
// VirtualGeometryPass (DAG-cut cull compute + glMultiDrawElementsIndirectCount
// into the borrowed G-Buffer) -> DeferredLightingPass -> composite.
//
// Writes multi-angle, multi-threshold PNGs to assets/tests/visual/ and then
// asserts driver-independent contracts on the readback:
//   1. The sphere is visible (a red-dominant pixel region exists) at the
//      fine threshold, from every camera angle. Catches "pass silently draws
//      nothing" — broken cull, broken MDI plumbing, broken vertex pulling.
//   2. A very coarse error threshold still renders the sphere (the coarsest
//      DAG cut is drawn, never a hole) — the terminal-group contract on the
//      real GPU path.
// The PNGs are written before any assertion so the frames are always
// available for review. SKIPs cleanly with no GL 4.6 context (suite gate).

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/Debug/RenderGraphResourceIdentity.h"
#include "RenderPropertyTest.h"
#include "RendererAttachedTest.h"
#include "GPUSceneMotionEvidence.h"

#define GLFW_INCLUDE_NONE
#include <glad/gl.h>

#include <gtest/gtest.h>
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Debug/RenderTargetCopyLedger.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneTypes.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/Shadow/VirtualShadowMap.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualGeometryShadow.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 640;
        constexpr u32 kHeight = 360;

        // Icosphere with shared vertices (closed manifold) — same generator as
        // VirtualMeshBuilderTest, kept local per the self-contained-test rule.
        Ref<MeshSource> MakeIcosphereMeshSource(u32 subdivisions)
        {
            const f32 t = (1.0f + std::sqrt(5.0f)) / 2.0f;
            std::vector<glm::vec3> positions = {
                { -1.0f, t, 0.0f },
                { 1.0f, t, 0.0f },
                { -1.0f, -t, 0.0f },
                { 1.0f, -t, 0.0f },
                { 0.0f, -1.0f, t },
                { 0.0f, 1.0f, t },
                { 0.0f, -1.0f, -t },
                { 0.0f, 1.0f, -t },
                { t, 0.0f, -1.0f },
                { t, 0.0f, 1.0f },
                { -t, 0.0f, -1.0f },
                { -t, 0.0f, 1.0f },
            };
            for (auto& p : positions)
            {
                p = glm::normalize(p);
            }
            std::vector<u32> indices = {
                0,
                11,
                5,
                0,
                5,
                1,
                0,
                1,
                7,
                0,
                7,
                10,
                0,
                10,
                11,
                1,
                5,
                9,
                5,
                11,
                4,
                11,
                10,
                2,
                10,
                7,
                6,
                7,
                1,
                8,
                3,
                9,
                4,
                3,
                4,
                2,
                3,
                2,
                6,
                3,
                6,
                8,
                3,
                8,
                9,
                4,
                9,
                5,
                2,
                4,
                11,
                6,
                2,
                10,
                8,
                6,
                7,
                9,
                8,
                1,
            };
            for (u32 s = 0; s < subdivisions; ++s)
            {
                std::map<std::pair<u32, u32>, u32> midpointCache;
                auto midpoint = [&](u32 a, u32 b) -> u32
                {
                    std::pair<u32, u32> const key = std::minmax(a, b);
                    if (auto it = midpointCache.find(key); it != midpointCache.end())
                    {
                        return it->second;
                    }
                    auto index = static_cast<u32>(positions.size());
                    positions.push_back(glm::normalize((positions[a] + positions[b]) * 0.5f));
                    midpointCache.emplace(key, index);
                    return index;
                };
                std::vector<u32> next;
                next.reserve(indices.size() * 4);
                for (sizet i = 0; i + 2 < indices.size(); i += 3)
                {
                    u32 const a = indices[i];
                    u32 const b = indices[i + 1];
                    u32 const c = indices[i + 2];
                    u32 const ab = midpoint(a, b);
                    u32 const bc = midpoint(b, c);
                    u32 const ca = midpoint(c, a);
                    for (u32 idx : { a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca })
                    {
                        next.push_back(idx);
                    }
                }
                indices = std::move(next);
            }

            TArray<Vertex> vertices;
            vertices.Reserve(static_cast<i32>(positions.size()));
            constexpr f32 kPi = 3.14159265358979323846f;
            for (const glm::vec3& p : positions)
            {
                glm::vec2 const uv{ std::atan2(p.z, p.x) / (2.0f * kPi) + 0.5f,
                                    std::asin(std::clamp(p.y, -1.0f, 1.0f)) / kPi + 0.5f };
                vertices.Add(Vertex(p, p, uv));
            }
            TArray<u32> meshIndices;
            meshIndices.Reserve(static_cast<i32>(indices.size()));
            for (u32 const index : indices)
            {
                meshIndices.Add(index);
            }
            return Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(meshIndices));
        }

        void WriteEvidencePng(const std::string& name, std::vector<u8> rgba, u32 width, u32 height)
        {
            // GL readback is bottom-up; flip for PNG
            std::vector<u8> flipped(rgba.size());
            sizet const rowBytes = static_cast<sizet>(width) * 4;
            for (u32 y = 0; y < height; ++y)
            {
                std::memcpy(flipped.data() + static_cast<sizet>(y) * rowBytes,
                            rgba.data() + static_cast<sizet>(height - 1 - y) * rowBytes, rowBytes);
            }

            namespace fs = std::filesystem;
            fs::create_directories("assets/tests/visual");
            std::string const path = "assets/tests/visual/" + name;
            int const wrote = ::stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height),
                                               4, flipped.data(), static_cast<int>(rowBytes));
            EXPECT_NE(wrote, 0) << "failed to write evidence PNG " << path;
        }

        // Count pixels that read as the sphere's red material under directional
        // lighting: red channel clearly dominant over blue (the sky/background
        // in this scene is dark blue-grey, the ground is neutral grey).
        u32 CountRedDominantPixels(const std::vector<u8>& rgba)
        {
            u32 count = 0;
            for (sizet i = 0; i + 3 < rgba.size(); i += 4)
            {
                u32 const r = rgba[i];
                u32 const g = rgba[i + 1];
                u32 const b = rgba[i + 2];
                if (r > 60 && r > g + 25 && r > b + 25)
                {
                    ++count;
                }
            }
            return count;
        }
        // ── Skinned virtual geometry (issue #1150) ──────────────────────────
        //
        // The icosphere above, rigged to a vertical chain of bones: each vertex
        // is blended between the two bones its height falls between, so a bent
        // pose moves the top half and leaves the bottom in place. That shape is
        // what makes the evidence READABLE — a uniform deformation would move
        // every pixel and be indistinguishable from a camera change.
        constexpr u32 kSkinnedBoneCount = 6;

        Ref<MeshSource> MakeSkinnedIcosphereMeshSource(u32 subdivisions)
        {
            Ref<MeshSource> source = MakeIcosphereMeshSource(subdivisions);
            TArray<BoneInfluence>& influences = source->GetBoneInfluences();
            influences.SetNum(source->GetVertices().Num());
            const auto& vertices = source->GetVertices();
            for (i32 v = 0; v < vertices.Num(); ++v)
            {
                f32 const height = std::clamp(vertices[v].Position.y * 0.5f + 0.5f, 0.0f, 1.0f);
                f32 const scaled = height * static_cast<f32>(kSkinnedBoneCount - 1);
                auto const lower = static_cast<u32>(std::floor(scaled));
                u32 const upper = std::min(lower + 1u, kSkinnedBoneCount - 1u);
                f32 const t = scaled - static_cast<f32>(lower);

                BoneInfluence influence;
                influence.SetBoneData(0, lower, 1.0f - t);
                influence.SetBoneData(1, upper, t);
                influences[v] = influence;
            }
            TArray<BoneInfo>& boneInfo = source->GetBoneInfo();
            boneInfo.Empty();
            for (u32 b = 0; b < kSkinnedBoneCount; ++b)
            {
                boneInfo.Add(BoneInfo(glm::mat4(1.0f), b));
            }
            return source;
        }

        // Bone 0 is the root and stays put; later bones lean progressively
        // further about Z. `amount` 0 is the rest pose.
        //
        // EVERY BONE PIVOTS AT THE BOTTOM OF THE SPHERE, not at the model origin,
        // and that is a requirement of this test rather than a nicety. A rotation
        // about the ORIGIN maps a centred unit sphere exactly onto itself: every
        // vertex moves, |p| is unchanged, and the SILHOUETTE is identical. The
        // geometry would be deforming correctly and every pixel assertion below
        // would still see a static image — a test that cannot fail and cannot
        // pass for the right reason. Pivoting at (0, -1, 0) is also what a real
        // bone chain does: a joint, not the model centre.
        // Writes this frame's pose and NOTHING else. In particular it does not
        // advance the previous-pose history: SkeletalDeformationSystem::
        // AdvanceHistory is the engine's single caller for that (issue #1226's
        // rule 2), Scene::OnUpdateEditor runs it once per frame over every
        // entity carrying a SkeletonComponent — not merely the animated ones —
        // and RunEditorFrames below goes through exactly that path. A second
        // advance here would be a test hand-rolling a frame-boundary the engine
        // owns, and would hide a regression in it rather than exercise it.
        void PoseSkeleton(Skeleton& skeleton, f32 amount)
        {
            const glm::vec3 pivot(0.0f, -1.0f, 0.0f);
            for (u32 b = 0; b < kSkinnedBoneCount; ++b)
            {
                f32 const angle = amount * static_cast<f32>(b) / static_cast<f32>(kSkinnedBoneCount - 1);
                skeleton.m_FinalBoneMatrices[b] = glm::translate(glm::mat4(1.0f), pivot) *
                                                  glm::rotate(glm::mat4(1.0f), angle, glm::vec3(0.0f, 0.0f, 1.0f)) *
                                                  glm::translate(glm::mat4(1.0f), -pivot);
            }
        }

        // Column of the image mass of the red-dominant pixels, in [0, 1] across
        // the frame, or -1 when nothing red was found.
        //
        // A COUNT cannot see a bend: the silhouette of a leaning sphere covers
        // roughly the same area as an upright one, so a pixel count is the one
        // measurement that would pass whether or not the vertices moved. Where
        // the mass sits does see it, and it is the quantity the PNG shows.
        f32 RedCentroidX(const std::vector<u8>& rgba, u32 width)
        {
            f64 weightedSum = 0.0;
            u64 count = 0;
            for (sizet i = 0; i + 3 < rgba.size(); i += 4)
            {
                u32 const r = rgba[i];
                u32 const g = rgba[i + 1];
                u32 const b = rgba[i + 2];
                if (r > 60 && r > g + 25 && r > b + 25)
                {
                    weightedSum += static_cast<f64>((i / 4) % width);
                    ++count;
                }
            }
            if (count == 0)
            {
                return -1.0f;
            }
            return static_cast<f32>(weightedSum / static_cast<f64>(count) / static_cast<f64>(width));
        }
    } // namespace

    class VirtualGeometryVisualEvidence : public RendererAttachedTest
    {
      public:
        void BuildScene() override
        {
            // AssetManager::AddMemoryOnlyAsset / GetAsset need an active project
            // + asset manager. Mount a throwaway temp project, mirroring
            // FunctionalTest::EnableAssetManager (incl. its "leave the manager
            // installed at teardown" rationale — SetAssetManager asserts non-null).
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                namespace fs = std::filesystem;
                std::error_code ec;
                fs::path const projectDir = OloEngine::Tests::TempDir("project");
                fs::create_directories(projectDir / "Assets", ec);
                ASSERT_FALSE(ec) << "failed to create temp project dir";
                {
                    std::ofstream proj(projectDir / "Evidence.oloproj");
                    proj << "Project:\n"
                            "  Name: VirtualGeometryEvidence\n"
                            "  StartScene: \"\"\n"
                            "  AssetDirectory: \"Assets\"\n"
                            "  ScriptModulePath: \"\"\n";
                }
                ASSERT_TRUE(Project::Load(projectDir / "Evidence.oloproj"));
                auto assetManager = Ref<EditorAssetManager>::Create();
                assetManager->Initialize(false); // no file watcher in tests
                Project::SetAssetManager(assetManager);
            }

            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();

            // Sun — near-vertical so the upper hemisphere every camera sees is
            // directly lit (per docs/agent-rules/single-mesh-visual-test-lighting.md),
            // with a slight +X/+Z tilt so cast shadows land on the CAMERA side
            // of each object instead of hiding behind it (the cameras sit at
            // +X/+Z; light travelling toward +X/+Z displaces shadows that way).
            {
                m_SunEntity = scene.CreateEntity("Sun");
                auto& dl = m_SunEntity.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(0.2f, -0.95f, 0.25f));
                dl.m_Color = glm::vec3(1.0f, 0.98f, 0.95f);
                dl.m_Intensity = 3.0f;
            }

            // Static ground plane so the subject doesn't float in a void
            {
                Entity ground = scene.CreateEntity("Ground");
                auto& tc = ground.GetComponent<TransformComponent>();
                tc.Translation = { 0.0f, -1.2f, 0.0f };
                tc.Scale = { 20.0f, 0.1f, 20.0f };
                auto& mc = ground.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Cube;
                Ref<Mesh> cube = MeshPrimitives::CreateCube();
                if (cube)
                {
                    mc.m_MeshSource = cube->GetMeshSource();
                }
                auto& mat = ground.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.45f, 0.45f, 0.45f, 1.0f));
            }

            // Classic-mesh reference cube: proves classic and virtual geometry
            // coexist in the same G-Buffer, and acts as the control for shadow
            // casting (both it and the virtual sphere must shadow the ground).
            {
                Entity cube = scene.CreateEntity("ReferenceCube");
                auto& tc = cube.GetComponent<TransformComponent>();
                tc.Translation = { 2.2f, 0.2f, 0.0f };
                tc.Scale = { 0.8f, 0.8f, 0.8f };
                auto& mc = cube.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Cube;
                Ref<Mesh> cubeMesh = MeshPrimitives::CreateCube();
                if (cubeMesh)
                {
                    mc.m_MeshSource = cubeMesh->GetMeshSource();
                }
                auto& mat = cube.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.2f, 0.4f, 0.85f, 1.0f));
            }

            // Blocker slab for the shadow-RECEIVE check: parked far above the
            // scene (its shadow lands off the 20x20 ground there); the receive
            // test teleports it between the sun and the sphere so its shadow
            // bands across the sphere's lit top.
            {
                Entity blocker = scene.CreateEntity("ReceiveBlocker");
                auto& tc = blocker.GetComponent<TransformComponent>();
                tc.Translation = { -0.5f, 100.0f, -0.63f };
                tc.Scale = { 2.4f, 0.15f, 1.0f };
                auto& mc = blocker.AddComponent<MeshComponent>();
                mc.m_Primitive = MeshPrimitive::Cube;
                Ref<Mesh> blockerMesh = MeshPrimitives::CreateCube();
                if (blockerMesh)
                {
                    mc.m_MeshSource = blockerMesh->GetMeshSource();
                }
                auto& mat = blocker.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.35f, 0.35f, 0.35f, 1.0f));
                m_BlockerEntity = blocker;
            }

            // The virtual mesh: a 20k-triangle icosphere, bright red
            {
                auto meshSource = MakeIcosphereMeshSource(5); // 20480 triangles
                AssetHandle const handle = AssetManager::AddMemoryOnlyAsset(meshSource);
                m_MeshHandle = handle;

                Entity sphere = scene.CreateEntity("VirtualSphere");
                auto& vm = sphere.AddComponent<VirtualMeshComponent>();
                vm.m_MeshSource = handle;
                vm.m_ErrorThresholdPixels = 1.0f;
                auto& mat = sphere.AddComponent<MaterialComponent>();
                mat.m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.05f, 0.05f, 1.0f));
                mat.m_Material.SetRoughnessFactor(0.6f);
                m_SphereEntity = sphere;
            }
        }

        Entity m_SphereEntity;
        Entity m_SunEntity;
        Entity m_BlockerEntity;
        AssetHandle m_MeshHandle = 0;

        // Renders one pose and returns the composite pixels (also writes the
        // evidence PNG). Bottom-up GL row order — fine for counting.
        // `settleFrames` is 3 for every classic-path capture and higher for the
        // Virtual Shadow Map: VSM consumes pages the PREVIOUS frame's marking
        // pass requested (marking needs the scene depth buffer, which does not
        // exist when the shadow pass runs), so a three-frame capture photographs
        // a page table that is still filling.
        std::vector<u8> CaptureFrame(const char* name, const glm::vec3& position, f32 yaw, f32 pitch,
                                     f32 thresholdPixels, u32 settleFrames = 3)
        {
            m_SphereEntity.GetComponent<VirtualMeshComponent>().m_ErrorThresholdPixels = thresholdPixels;

            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(position, yaw, pitch);
            RunEditorFrames(camera, settleFrames);

            std::vector<u8> rgba;
            u32 w = 0;
            u32 h = 0;
            if (!ReadbackComposite(rgba, w, h))
            {
                ADD_FAILURE() << "composite readback unavailable for " << name;
                return {};
            }
            WriteEvidencePng(std::string("VirtualGeometry_") + name + ".png", rgba, w, h);
            return rgba;
        }

        u32 CaptureAngle(const char* name, const glm::vec3& position, f32 yaw, f32 pitch, f32 thresholdPixels)
        {
            return CountRedDominantPixels(CaptureFrame(name, position, yaw, pitch, thresholdPixels));
        }
    };

    class VirtualPartMotionEvidence : public VirtualGeometryVisualEvidence
    {
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }
    };

    class VirtualGeometryTeardown : public VirtualGeometryVisualEvidence
    {
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }
    };

    // #2028 took a stack inside VirtualGeometryShadow::RenderCascade for shadow
    // work that outlived destroyed entities. RenderCascade runs only when
    // PrepareViews accepts the frame, so that gate and the lists behind it are the
    // whole question: one frame after the last virtual mesh is destroyed, all of
    // them are empty.
    TEST_F(VirtualGeometryTeardown, DestroyedVirtualMeshesLeaveNoShadowWork)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings();
        settings.Enabled = true;
        Renderer3D::GetShadowMap().SetSettings(settings);

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 7.0f, 6.5f, 7.0f }, glm::radians(-45.0f), glm::radians(26.0f));

        Scene& scene = GetScene();
        scene.DestroyEntity(m_SphereEntity);
        const auto& registry = VirtualMeshRegistry::Get();
        TArray64<VirtualGeometryShadow::ShadowCasterBounds> casters;
        constexpr u32 kRounds = 4;
        constexpr u32 kMeshes = 8;
        for (u32 round = 0; round < kRounds; ++round)
        {
            SCOPED_TRACE("round " + std::to_string(round));
            std::vector<Entity> meshes;
            for (u32 i = 0; i < kMeshes; ++i)
            {
                Entity mesh = scene.CreateEntity("Virtual" + std::to_string(i));
                mesh.GetComponent<TransformComponent>().Translation = { static_cast<f32>(i) - 4.0f, 1.0f, 0.0f };
                mesh.AddComponent<VirtualMeshComponent>().m_MeshSource = m_MeshHandle;
                meshes.push_back(mesh);
            }
            RunEditorFrames(camera, 3);
            ASSERT_EQ(registry.GetSubmissions().size(), static_cast<sizet>(kMeshes));
            ASSERT_EQ(registry.GetFrameInstances().size(), static_cast<sizet>(kMeshes))
                << "the shadow pass prepared no virtual geometry, so its absence below would prove nothing";
            casters.Reset();
            (void)VirtualGeometryShadow::CollectShadowCasterBounds(casters);
            ASSERT_EQ(casters.Num(), static_cast<i64>(kMeshes));
            {
                VirtualGeometryShadow::ViewResources live;
                ASSERT_TRUE(VirtualGeometryShadow::PrepareViews(std::span(&live, 1)))
                    << "the gate refuses live casters too, so its refusal below would prove nothing";
            }

            for (const Entity mesh : meshes)
                scene.DestroyEntity(mesh);
            RunEditorFrames(camera, 1);
            EXPECT_TRUE(registry.GetSubmissions().empty());
            EXPECT_TRUE(registry.GetFrameInstances().empty());
            casters.Reset();
            (void)VirtualGeometryShadow::CollectShadowCasterBounds(casters);
            EXPECT_TRUE(casters.IsEmpty());
            VirtualGeometryShadow::ViewResources view;
            EXPECT_FALSE(VirtualGeometryShadow::PrepareViews(std::span(&view, 1)))
                << "a cascade would still be recorded for destroyed virtual meshes";
        }
    }

    TEST_F(VirtualPartMotionEvidence, MovingAndHeldPartReachTemporalResolve)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 1;
        Renderer3D::GetPostProcessSettings().TAAEnabled = true;
        Renderer3D::GetPostProcessSettings().Upscale = UpscaleMode::Off;
        Renderer3D::ApplyRendererSettings();
        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / kHeight, 0.1f, 500.0f);
        camera.SetViewportSize(kWidth, kHeight);
        for (const f32 yaw : { 0.0f, -0.5f })
        {
            auto& position = m_SphereEntity.GetComponent<TransformComponent>().Translation;
            position.x = 0.0f;
            camera.SetPose({ -5.0f * std::sin(yaw), 0.5f, 5.0f * std::cos(yaw) }, yaw, 0.05f);
            RunEditorFrames(camera, 4);
            const auto cell = TestRenderBackend::EvidenceName("VirtualPartMotion") +
                              (yaw < 0.0f ? "Deferred_Side" : "Deferred_Front");
            for (const bool moved : { true, false })
            {
                position.x = 0.25f;
                RunEditorFrames(camera, 1);
                const auto& registry = VirtualMeshRegistry::Get();
                const auto instances = registry.GetFrameInstances();
                ASSERT_FALSE(instances.empty());
                const auto& gpu = instances.front().Gpu;
                EXPECT_FLOAT_EQ(gpu.Transform[3].x - gpu.PrevTransform[3].x, moved ? 0.25f : 0.0f);
                const auto submissions = registry.GetSubmissions();
                ASSERT_EQ(submissions.size(), 1u);
                ASSERT_FALSE(submissions.front().PartDrawLinks.IsEmpty());
                const auto* link = Renderer3D::GetGPUSceneDrawLink(submissions.front().PartDrawLinks[0]);
                ASSERT_TRUE(link && link->m_Resolved);
                EXPECT_EQ(link->m_InstanceKey.m_Geometry.m_Kind, GPUSceneGeometryKind::VirtualTriangles);
                const auto stem = cell + (moved ? "_Moved" : "_Held");
                ASSERT_NO_FATAL_FAILURE(CheckGPUSceneMotion(stem, moved));
                std::vector<u8> pixels;
                u32 width = 0, height = 0;
                ASSERT_TRUE(ReadbackComposite(pixels, width, height));
                EXPECT_GE(CountRedDominantPixels(pixels), 800u);
                WriteEvidencePng(stem + ".png", pixels, width, height);
            }
        }
    }

    TEST_F(VirtualGeometryVisualEvidence, HardwarePathRendersTheDagCutFromMultipleAngles)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // The virtualized-geometry pass integrates through the G-Buffer:
        // Deferred path only. ApplyRendererSettings rebuilds the graph topology
        // (the fixture snapshots + restores the settings in TearDown).
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        // Fine cut, three angles. The sphere (radius 1 at origin) should cover
        // a substantial pixel area from every viewpoint.
        struct AngleCase
        {
            const char* Name;
            glm::vec3 Position;
            f32 Yaw;
            f32 Pitch;
        };
        // SetPose yaw/pitch: yaw 0 looks toward -Z; camera positions chosen so
        // the origin-centred sphere is in frame.
        const AngleCase angles[] = {
            { "Front", { 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f },
            { "ThreeQuarter", { 3.5f, 1.8f, 3.5f }, glm::radians(-45.0f), glm::radians(20.0f) },
            { "Above", { 0.0f, 5.5f, 0.6f }, 0.0f, glm::radians(80.0f) },
        };

        constexpr u32 kMinSpherePixels = 800; // ~0.35% of the frame — far below the real coverage, well above noise

        for (const AngleCase& angle : angles)
        {
            u32 const redPixels = CaptureAngle(angle.Name, angle.Position, angle.Yaw, angle.Pitch, 1.0f);
            EXPECT_GE(redPixels, kMinSpherePixels)
                << "virtual-geometry sphere not visible from angle '" << angle.Name
                << "' — the GPU cull/MDI/vertex-pulling path drew nothing (or the wrong thing)";
        }

        // Very coarse threshold: the DAG cut collapses toward the root
        // clusters, but terminal groups guarantee SOMETHING always renders.
        u32 const coarsePixels = CaptureAngle("CoarseCut", { 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f, 64.0f);
        EXPECT_GE(coarsePixels, kMinSpherePixels)
            << "coarse LOD cut rendered nothing — terminal-group selection broken on the GPU path";
    }

    // Issue #1150: a SKINNED virtual mesh must deform on screen, from several
    // angles, IN MOTION.
    //
    // Three separate things can go wrong here and only the third is visible in a
    // static frame: the mesh can fail to build (the lifted rejection), it can
    // build and render in its rest pose (the palette never reached the shader),
    // or it can deform while the cull still bounds it from the rest pose — which
    // drops clusters that are on screen and shows up as the character coming
    // apart at some angles and not others. So this captures a rest pose and two
    // bends, from three viewpoints, and asserts on WHERE the geometry is rather
    // than only on whether some of it is there.
    //
    // The containment maths behind the third failure is pinned CPU-side, pose by
    // pose and vertex by vertex, in VirtualSkinnedBoundsTest — this is the half
    // that needs a GPU and a picture.
    TEST_F(VirtualGeometryVisualEvidence, ASkinnedVirtualMeshDeformsOnScreenFromEveryAngle)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        Scene& scene = GetScene();

        // The rigid sphere is parked out of frame: this test's assertions are
        // about where the RED mass sits, and two red spheres would average.
        m_SphereEntity.GetComponent<TransformComponent>().Translation = { 0.0f, 500.0f, 0.0f };

        Ref<MeshSource> const skinnedSource = MakeSkinnedIcosphereMeshSource(4);
        AssetHandle const skinnedHandle = AssetManager::AddMemoryOnlyAsset(skinnedSource);

        Ref<Skeleton> skeleton = Ref<Skeleton>::Create(static_cast<sizet>(kSkinnedBoneCount));

        Entity character = scene.CreateEntity("SkinnedVirtualSphere");
        {
            auto& vm = character.AddComponent<VirtualMeshComponent>();
            vm.m_MeshSource = skinnedHandle;
            vm.m_ErrorThresholdPixels = 1.0f;
            character.AddComponent<SkeletonComponent>(skeleton);
            auto& mat = character.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.05f, 0.05f, 1.0f));
            mat.m_Material.SetRoughnessFactor(0.6f);
        }

        auto& registry = VirtualMeshRegistry::Get();

        // ── Localize the failure before measuring pixels ──────────────────────
        //
        // "The character rendered in its rest pose" has four possible causes and
        // a picture distinguishes none of them: the cook carries no skinning, the
        // instance is not flagged as deforming, the arena has no skin tail, or
        // the palette is empty. Each is a single value, so each gets an assertion
        // — a pixel comparison that fails without these leaves the next person
        // bisecting the whole chain.
        {
            EditorCamera probe(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            probe.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            probe.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);
            PoseSkeleton(*skeleton, 1.1f);
            RunEditorFrames(probe, 3);

            ASSERT_TRUE(registry.MeshIsSkinned(skinnedHandle))
                << "the cooked DAG carries no skinning payload — nothing below can deform";
            EXPECT_GT(registry.GetSkinningBaseElement(), 0u)
                << "the vertex arena has no packed skin-binding tail, so every shader reads 'rigid'";

            const auto& frameInstances = registry.GetFrameInstances();
            // The same id Scene's submission loop stamps onto the record: the raw
            // entt handle, not the UUID.
            i32 const characterId = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(character)));
            bool foundCharacter = false;
            for (const auto& frameInstance : frameInstances)
            {
                if (frameInstance.Gpu.EntityID != characterId)
                {
                    continue;
                }
                foundCharacter = true;
                EXPECT_NE(frameInstance.Gpu.Flags & VirtualInstanceGpuRecord::kFlagSkinned, 0u)
                    << "the instance is not flagged as deforming, so the cull and the vertex stage both "
                       "take the rigid path";
                EXPECT_EQ(frameInstance.Gpu.SkinBoneCount, kSkinnedBoneCount)
                    << "the bone palette did not reach the instance record";
                EXPECT_GT(frameInstance.Gpu.SkinClusterBoneBase, 0u)
                    << "no per-cluster bone sets, so every cluster falls back to the instance-wide bound";
                EXPECT_GT(frameInstance.Gpu.SkinBoundsPadding, 0.0f)
                    << "a bent pose must produce a non-zero conservative displacement bound";
            }
            EXPECT_TRUE(foundCharacter) << "the skinned entity never reached a frame instance at all";

            // A skeleton reset in place (swapped, re-bound) has no previous
            // pose: the shadow caches must count it as moved even though the
            // palette did not change, or a cached CSM cascade or VSM page keeps
            // the silhouette from before the reset (#2091).
            skeleton->ResetBoneHistory();
            RunEditorFrames(probe, 1);
            ASSERT_FALSE(skeleton->HasBoneHistory()) << "the reset did not reach the submitted frame";
            bool resetSeen = false;
            for (const auto& frameInstance : registry.GetFrameInstances())
            {
                if (frameInstance.Gpu.EntityID != characterId)
                    continue;
                resetSeen = true;
                EXPECT_TRUE(frameInstance.PoseMoved)
                    << "a skinned instance with no bone history read as a pose that did not move";
            }
            EXPECT_TRUE(resetSeen) << "the skinned entity left the frame instances after its reset";
        }

        struct AngleCase
        {
            const char* Name;
            glm::vec3 Position;
            f32 Yaw;
            f32 Pitch;
        };
        const AngleCase angles[] = {
            { "Front", { 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f },
            { "ThreeQuarter", { 3.5f, 1.8f, 3.5f }, glm::radians(-45.0f), glm::radians(20.0f) },
            // From -X, not +X: the fixture's reference cube sits at x = +2.2 and
            // stands directly between a +X camera and the subject, which is a
            // measurement of the cube rather than of the character.
            { "Side", { -5.0f, 0.6f, 0.2f }, glm::radians(88.0f), 0.05f },
        };
        // Same floor the rigid multi-angle test uses: far below the real
        // coverage, far above noise.
        constexpr u32 kMinPixels = 800;

        for (const AngleCase& angle : angles)
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(angle.Position, angle.Yaw, angle.Pitch);

            // Three poses, captured in sequence so the bone history is real
            // motion rather than three independent first frames — the previous
            // pose is what the velocity buffer reads.
            f32 centroids[3] = { -1.0f, -1.0f, -1.0f };
            u32 pixelCounts[3] = { 0, 0, 0 };
            // Big enough to be unmistakable in the PNG, small enough that the
            // subject stays wholly in frame — a bend that swings half the mesh
            // off-screen makes a pixel-count assertion measure the frustum.
            f32 const amounts[3] = { 0.0f, 0.35f, 0.7f };
            for (u32 step = 0; step < 3; ++step)
            {
                PoseSkeleton(*skeleton, amounts[step]);
                RunEditorFrames(camera, 3);

                std::vector<u8> rgba;
                u32 w = 0;
                u32 h = 0;
                ASSERT_TRUE(ReadbackComposite(rgba, w, h))
                    << "composite readback unavailable for skinned angle " << angle.Name;
                WriteEvidencePng(std::string("VirtualGeometry_Skinned_") + angle.Name + "_Pose" +
                                     std::to_string(step) + ".png",
                                 rgba, w, h);
                pixelCounts[step] = CountRedDominantPixels(rgba);
                centroids[step] = RedCentroidX(rgba, w);
            }

            // (1) The mesh built and drew, in every pose. A skinned source used
            // to produce no DAG at all, so this is the lifted rejection.
            for (u32 step = 0; step < 3; ++step)
            {
                EXPECT_GE(pixelCounts[step], kMinPixels)
                    << "skinned virtual mesh not visible from angle '" << angle.Name << "' in pose " << step;
                ASSERT_GT(centroids[step], 0.0f);
            }

            // (2) It actually DEFORMED, and monotonically with the pose. A mesh
            // rendering in its rest pose passes (1) perfectly.
            //
            // The Side camera looks down the bend's own axis, so the lean moves
            // the silhouette toward the viewer rather than across the frame —
            // its centroid legitimately barely shifts, and asserting otherwise
            // would be asserting that a correct frame is wrong.
            if (std::string_view(angle.Name) != "Side")
            {
                EXPECT_GT(std::abs(centroids[2] - centroids[0]), 0.01f)
                    << "the skinned mesh did not move between the rest pose and a full bend from angle '"
                    << angle.Name << "' — the bone palette never reached the vertex stage";
                EXPECT_GT(std::abs(centroids[2] - centroids[0]), std::abs(centroids[1] - centroids[0]))
                    << "a larger bend must displace the geometry further, from angle '" << angle.Name << "'";
            }

            // (3) is NOT a pixel-count ratio against the rest pose. A bend
            // legitimately changes the silhouette area, so "lost N% of its
            // pixels" cannot separate a correct deformation from a cull that is
            // eating clusters — the check below does it properly instead, by
            // comparing against the same pose drawn by a different renderer.
        }

        // (3) The cull did not eat the deformed geometry.
        //
        // Measured on the CULL ITSELF rather than on pixels, because pixels
        // cannot answer it: a bend legitimately changes the silhouette area, so
        // "the bent frame has fewer red pixels" is equally consistent with a
        // correct deformation and with clusters being rejected against rest-pose
        // bounds they have left.
        //
        // CutSelected is what the DAG cut chose; DrawnClusters is what survived
        // the frustum, cone and Hi-Z tests — exactly the tests that read the
        // bounds this issue had to make conservative. Their RATIO is therefore
        // the direct measurement, and it is pose-independent for a subject that
        // stays wholly in frame: if the deformed bounds stopped containing their
        // clusters, the bent pose's survivors would collapse while its cut did
        // not.
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);

            PoseSkeleton(*skeleton, 0.0f);
            RunEditorFrames(camera, 3);
            VirtualCullStats const rest = registry.ReadFrameCullStats();

            PoseSkeleton(*skeleton, 0.7f);
            RunEditorFrames(camera, 3);
            VirtualCullStats const bent = registry.ReadFrameCullStats();

            ASSERT_GT(rest.CutSelected, 0u) << "no cluster passed the DAG cut even in the rest pose";
            ASSERT_GT(bent.CutSelected, 0u)
                << "the bent pose selected NO clusters — the group LOD spheres or their errors stopped being "
                   "usable under deformation, which is the cut breaking rather than the culling";

            f32 const restSurvival = static_cast<f32>(rest.DrawnClusters()) / static_cast<f32>(rest.CutSelected);
            f32 const bentSurvival = static_cast<f32>(bent.DrawnClusters()) / static_cast<f32>(bent.CutSelected);
            EXPECT_GT(restSurvival, 0.5f) << "the rest-pose control already loses half its selected clusters — "
                                             "the comparison below would be measuring something else";
            EXPECT_GT(bentSurvival, restSurvival * 0.9f)
                << "the bent pose drew " << bent.DrawnClusters() << " of " << bent.CutSelected
                << " selected clusters where the rest pose drew " << rest.DrawnClusters() << " of "
                << rest.CutSelected
                << " — the cull is rejecting clusters the deformation moved out of their rest-pose bounds";
        }

        // The registry agrees it is skinned, which is what routes it away from
        // the software rasterizer (ADR 0024) and what makes the bounds above the
        // deformed ones rather than the cooked ones.
        EXPECT_TRUE(registry.MeshIsSkinned(skinnedHandle))
            << "the cook carries no skinning payload — the frames above are a rest-pose mesh that happens to draw";
        EXPECT_EQ(registry.GetSubmissionDiagnostics().RegistrationFailures, 0u);
    }

    // Issue #1144: the virtual mesh must now also be present in the CANONICAL
    // GPU Scene, as a ray-tracing proxy, or it is invisible to every ray-traced
    // effect in the engine.
    //
    // This is the seam a GL runner can honestly hold, and it is the one that
    // was missing: whether the Scene submission loop stages the proxy's
    // geometry + instance records at all. What it deliberately cannot cover is
    // the TLAS itself — the RT scene is Vulkan-only and GL reports no buffer
    // device addresses, so GeometryIsTraceable would reject these records here.
    // The classification and build policy for a proxy-shaped record are pinned
    // device-free in RayTracingSceneTest; the whole chain is verified live on
    // Vulkan through olo_rt_scene_stats.
    TEST_F(VirtualGeometryVisualEvidence, VirtualMeshReachesGPUSceneAsARayTracingProxy)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        // Only rays read a proxy, so something has to trace (#2167).
        std::optional<Renderer3D::ScopedRayTracingRequest> traced(std::in_place);

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);
        RunEditorFrames(camera, 3);

        auto& registry = VirtualMeshRegistry::Get();
        const VirtualMeshRegistry::MeshParts parts = registry.FindParts(m_MeshHandle);
        ASSERT_TRUE(parts.Valid) << "the virtual mesh did not register — the rest of this test would be vacuous";
        ASSERT_GT(parts.Count, 0u);

        // Coverage first: the diagnostics must SAY every part is proxied. A
        // scene that traced nothing and said nothing is precisely the state
        // #1144 exists to end.
        const auto& diagnostics = registry.GetSubmissionDiagnostics();
        EXPECT_GT(diagnostics.ProxyParts, 0u) << "no virtual-mesh part was staged as a ray-tracing proxy";
        EXPECT_EQ(diagnostics.ProxylessParts, 0u)
            << diagnostics.ProxylessParts << " part(s) reported NO ray-tracing proxy";

        // ...and the records must actually be there, found by the same key the
        // renderer staged them under. Reading the diagnostics alone would pass
        // on a counter that increments without extracting anything.
        const GPUScene& gpuScene = Renderer3D::GetGPUScene();
        const u64 stableEntityId = static_cast<u64>(m_SphereEntity.GetUUID());
        u32 foundParts = 0;
        for (u32 partIndex = 0; partIndex < parts.Count; ++partIndex)
        {
            const auto& entry = registry.GetEntry(parts.FirstEntry + partIndex);
            ASSERT_TRUE(entry.ProxyVertexBuffer && entry.ProxyIndexBuffer)
                << "part " << partIndex << " has no proxy buffers";
            ASSERT_TRUE(entry.Proxy.IsValid());

            const GPUSceneGeometryKey geometryKey{
                .m_VertexBuffer = RHI::HashKey(entry.ProxyVertexBuffer->GetRHIHandle()),
                .m_IndexBuffer = RHI::HashKey(entry.ProxyIndexBuffer->GetRHIHandle()),
                .m_SubmeshIndex = partIndex,
            };
            const GPUSceneHandle geometryHandle = gpuScene.FindGeometry(geometryKey);
            ASSERT_TRUE(geometryHandle.IsValid()) << "part " << partIndex << ": no GPU Scene geometry record";
            const GPUSceneGeometry* geometry = gpuScene.GetGeometryRecord(geometryHandle);
            ASSERT_NE(geometry, nullptr);
            EXPECT_EQ(geometry->IndexCount, static_cast<u32>(static_cast<sizet>(entry.Proxy.Indices.Num())));
            EXPECT_EQ(geometry->VertexCount, static_cast<u32>(static_cast<sizet>(entry.Proxy.Vertices.Num())));
            EXPECT_EQ(geometry->FirstIndex, 0u) << "a proxy covers its whole dedicated buffer pair";

            const GPUSceneInstanceKey instanceKey{
                .m_EntityId = stableEntityId,
                .m_Geometry = geometryKey,
                .m_InstanceId = 0,
            };
            const GPUSceneHandle instanceHandle = gpuScene.FindInstance(instanceKey);
            ASSERT_TRUE(instanceHandle.IsValid()) << "part " << partIndex << ": no GPU Scene instance record";
            const GPUSceneInstance* instance = gpuScene.GetInstanceRecord(instanceHandle);
            ASSERT_NE(instance, nullptr);
            // The material record the ray would shade with must exist too — an
            // instance whose material slot is dead is rejected by
            // RayTracingScene::Classify, so a proxy with no material is a proxy
            // that never reaches the TLAS.
            EXPECT_NE(gpuScene.GetLiveMaterialRecordBySlot(instance->MaterialIndex, instance->MaterialGeneration),
                      nullptr)
                << "part " << partIndex << ": the proxy's material record is not live";

            // The proxy is a COARSE cut. If it ever became the full mesh, the
            // BLAS cost argument for approach 1 evaporates silently.
            EXPECT_LT(entry.Proxy.TriangleCount(), entry.SourceTriangleCount)
                << "part " << partIndex << ": the proxy is not coarser than its source";
            ++foundParts;
        }
        EXPECT_EQ(foundParts, parts.Count);
        EXPECT_EQ(diagnostics.ProxyParts, parts.Count);

        // And without a consumer the parts are neither staged nor reported as
        // missing: no proxy is the right answer then, not a fault.
        traced.reset();
        const u32 unsupported = Renderer3D::GetGPUSceneStats().m_UnsupportedTotal;
        RunEditorFrames(camera, 1);
        if (!Renderer3D::GetRayTracingDemand().Any())
        {
            EXPECT_EQ(registry.GetSubmissionDiagnostics().ProxyParts, 0u);
            EXPECT_EQ(registry.GetSubmissionDiagnostics().ProxylessParts, 0u);
            EXPECT_EQ(Renderer3D::GetGPUSceneStats().m_UnsupportedTotal, unsupported);
        }
    }

    // A part the virtual RASTER path refuses must not be traced either (#1144).
    //
    // VirtualMeshRegistry::PrepareFrame skips AlphaMode::Blend — the deferred
    // G-Buffer has nowhere to put a blended fragment, so drawing it opaque is
    // worse than not drawing it. Staging a ray-tracing proxy for it anyway
    // would put geometry in the TLAS that is on no screen: an occluder casting
    // a shadow with no visible caster, which is the exact failure the Scene
    // loop's Forward/Forward+ gate already exists to prevent.
    TEST_F(VirtualGeometryVisualEvidence, ABlendPartTheRasterPathRefusesIsNotTracedEither)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const Renderer3D::ScopedRayTracingRequest traced; // only rays read a proxy (#2167)

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);

        auto& registry = VirtualMeshRegistry::Get();

        // Opaque first, so the failure direction is pinned too: a test that
        // only ever sees "no proxy" would pass with proxies switched off
        // entirely.
        RunEditorFrames(camera, 3);
        ASSERT_GT(registry.GetSubmissionDiagnostics().ProxyParts, 0u)
            << "the opaque control staged no proxy — the Blend assertion below would be vacuous";

        // Same entity, same mesh, only the alpha mode changes.
        m_SphereEntity.GetComponent<MaterialComponent>().m_Material.SetAlphaMode(AlphaMode::Blend);
        RunEditorFrames(camera, 3);

        const auto& diagnostics = registry.GetSubmissionDiagnostics();
        EXPECT_EQ(diagnostics.ProxyParts, 0u) << "a Blend part was staged as a ray-tracing proxy";
        EXPECT_GT(diagnostics.ProxylessParts, 0u)
            << "the refused Blend part was dropped SILENTLY instead of being counted";

        // ...and no record reached GPU Scene under the proxy's key, which is
        // the thing the counter is a proxy for.
        const VirtualMeshRegistry::MeshParts parts = registry.FindParts(m_MeshHandle);
        ASSERT_TRUE(parts.Valid);
        const GPUScene& gpuScene = Renderer3D::GetGPUScene();
        for (u32 partIndex = 0; partIndex < parts.Count; ++partIndex)
        {
            const auto& entry = registry.GetEntry(parts.FirstEntry + partIndex);
            if (!entry.ProxyVertexBuffer || !entry.ProxyIndexBuffer)
            {
                continue;
            }
            const GPUSceneInstanceKey instanceKey{
                .m_EntityId = static_cast<u64>(m_SphereEntity.GetUUID()),
                .m_Geometry = { .m_VertexBuffer = RHI::HashKey(entry.ProxyVertexBuffer->GetRHIHandle()),
                                .m_IndexBuffer = RHI::HashKey(entry.ProxyIndexBuffer->GetRHIHandle()),
                                .m_SubmeshIndex = partIndex },
                .m_InstanceId = 0,
            };
            EXPECT_FALSE(gpuScene.FindInstance(instanceKey).IsValid())
                << "part " << partIndex << ": a Blend part still holds a live GPU Scene instance";
        }

        m_SphereEntity.GetComponent<MaterialComponent>().m_Material.SetAlphaMode(AlphaMode::Opaque);
    }

    // SoftwareRasterizerMatchesHardwareRaster USED TO LIVE HERE — deleted (issue #629).
    //
    // It advertised SW-vs-HW parity but rendered an UNTEXTURED red icosphere and compared
    // RED-PIXEL COVERAGE at a 10% tolerance. That metric cannot see a shading difference at
    // all: it would have sailed straight through the inverted normal map that actually
    // shipped in VirtualVisibilityResolve.glsl (a blue-channel tangent z + a flipped
    // bitangent), because an inverted normal moves the colour, not the silhouette. A test
    // that cannot fail on the bug it claims to guard is worse than no test — it is a green
    // light.
    //
    // Its ONE unique contribution was coverage of the portable two-pass 2x32 software
    // rasterizer (SetForcePortableSwRaster). That is now folded into
    // VirtualGeometryRasterParity.SoftwareRasterShadesNormalMappedSurfaceLikeHardware, which
    // measures a PER-CHANNEL RGB diff on a normal-mapped, textured, two-sided subject — and
    // runs BOTH rasterizers through it.

    // The cluster / LOD / overdraw debug capture targets (issue #629): setting a
    // debug mode makes both raster paths populate the "VirtualGeometryDebug"
    // colour target, which is read back here and (for cluster id) must show many
    // distinct colours across the sphere.
    TEST_F(VirtualGeometryVisualEvidence, DebugCaptureTargetsRenderClusterLodAndOverdraw)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();

        auto renderAndReadDebug = [&](VirtualDebugMode mode, const char* pngName) -> std::vector<u8>
        {
            registry.SetDebugMode(mode);
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);
            RunEditorFrames(camera, 3);

            std::vector<u8> rgba;
            u32 const texID = Debug::NativeTextureIdForDiagnostics(registry.GetDebugColorTexture());
            u32 const w = registry.GetDebugWidth();
            u32 const h = registry.GetDebugHeight();
            if (texID == 0 || w == 0 || h == 0)
                return rgba;
            rgba.resize(static_cast<sizet>(w) * h * 4);
            glGetTextureImage(texID, 0, GL_RGBA, GL_UNSIGNED_BYTE, static_cast<GLsizei>(rgba.size()), rgba.data());
            if (pngName != nullptr)
                WriteEvidencePng(std::string("VirtualGeometry_") + pngName + ".png", rgba, w, h);
            return rgba;
        };

        // Returns { non-black pixel count, distinct non-black colour count }.
        auto analyze = [](const std::vector<u8>& rgba) -> std::pair<u32, u32>
        {
            std::set<u32> colors;
            u32 nonBlack = 0;
            for (sizet i = 0; i + 3 < rgba.size(); i += 4)
            {
                if ((rgba[i] | rgba[i + 1] | rgba[i + 2]) != 0u)
                {
                    ++nonBlack;
                    colors.insert(static_cast<u32>(rgba[i]) | (static_cast<u32>(rgba[i + 1]) << 8) |
                                  (static_cast<u32>(rgba[i + 2]) << 16));
                }
            }
            return { nonBlack, static_cast<u32>(colors.size()) };
        };

        auto const [clusterNonBlack, clusterColors] =
            analyze(renderAndReadDebug(VirtualDebugMode::ClusterId, "Debug_ClusterId"));
        EXPECT_GT(clusterNonBlack, 800u) << "cluster-id debug target is empty";
        EXPECT_GT(clusterColors, 4u) << "cluster-id debug target shows too few distinct clusters (" << clusterColors << ")";

        auto const [lodNonBlack, lodColors] = analyze(renderAndReadDebug(VirtualDebugMode::Lod, "Debug_Lod"));
        EXPECT_GT(lodNonBlack, 800u) << "LOD debug target is empty";
        EXPECT_GE(lodColors, 1u);

        auto const [odNonBlack, odColors] = analyze(renderAndReadDebug(VirtualDebugMode::Overdraw, "Debug_Overdraw"));
        EXPECT_GT(odNonBlack, 800u) << "overdraw debug target is empty";
        EXPECT_GE(odColors, 1u);

        registry.SetDebugMode(VirtualDebugMode::Off); // don't leak the mode
    }

    // AC5 extension: virtual geometry renders through a MULTISAMPLE deferred
    // G-Buffer (it previously skipped MSAA and vanished). Both the non-per-sample
    // (resolved-target) and per-sample (multisample-target + resolve) modes must
    // put the sphere on screen.
    TEST_F(VirtualGeometryVisualEvidence, RendersUnderDeferredMSAA)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct ScopedLedger
        {
            bool Previous = Levers::RenderGraphCopyLedger();
            ScopedLedger()
            {
                Levers::SetRenderGraphCopyLedger(true);
            }
            ~ScopedLedger()
            {
                Levers::SetRenderGraphCopyLedger(Previous);
            }
        } ledger;

        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = RenderingPath::Deferred;
        u32 const msaaWas = settings.Deferred.MSAASampleCount;
        bool const perSampleWas = settings.Deferred.PerSampleLighting;

        auto renderMsaa = [&](u32 samples, bool perSample, const char* name, bool twoPhase = false) -> u32
        {
            settings.Deferred.MSAASampleCount = samples;
            settings.Deferred.PerSampleLighting = perSample;
            Renderer3D::ApplyRendererSettings();
            // Applying settings restores its stored HZB flag. Toggle afterwards
            // so the requested two-phase cells actually exercise phase 2.
            Renderer3D::EnableHZBOcclusionCulling(twoPhase);
            const u32 red = CaptureAngle(name, { 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f, 1.0f);
            u32 colors = 0u;
            u32 depths = 0u;
            for (const auto& copy : RenderTargetCopyLedger::GetLastFrame().Copies)
            {
                if (!copy.IsBlit || !copy.Source.ToView().starts_with("GBufferMS["))
                    continue;
                if (copy.Source.ToView().ends_with("[depth]"))
                    ++depths;
                else
                    ++colors;
                EXPECT_TRUE(copy.DestinationDeclared);
            }
            // Five colour blits: the entity ID and the base depth are resolved
            // together by GBufferDepthEntityResolve from sample zero (940aae9b6),
            // so the only depth BLIT left is phase 2's depth-only resolve.
            EXPECT_EQ(colors, 5u) << name;
            EXPECT_EQ(depths, perSample && twoPhase ? 1u : 0u) << name;
            return red;
        };

        u32 const redResolved = renderMsaa(4, false, "MSAA_Resolved");
        u32 const redPerSample = renderMsaa(4, true, "MSAA_PerSample");

        // Both MSAA modes again with the two-phase occlusion cull ACTIVE (issue
        // #682). MSAA forces every cluster onto the hardware MDI path, and under
        // PER-SAMPLE lighting the clusters land in the multisample G-Buffer. The
        // phase-2 pyramid must receive a depth-only resolve after phase 1, while
        // the graph's final resolve publishes colors after phase 2 (#1553).
        u32 const occludedResolved = renderMsaa(4, false, "MSAA_Resolved_TwoPhase", true);
        u32 const occludedPerSample = renderMsaa(4, true, "MSAA_PerSample_TwoPhase", true);
        Renderer3D::EnableHZBOcclusionCulling(false); // don't leak the toggle

        settings.Deferred.MSAASampleCount = msaaWas;
        settings.Deferred.PerSampleLighting = perSampleWas;
        Renderer3D::ApplyRendererSettings();

        EXPECT_GE(redResolved, 800u)
            << "virtual sphere did not render under deferred 4x MSAA (non-per-sample) — the pass skipped the MS G-Buffer";
        EXPECT_GE(redPerSample, 800u)
            << "virtual sphere did not render under deferred 4x MSAA per-sample — MS draw/resolve/re-export broken";
        EXPECT_GE(occludedResolved, static_cast<u32>(static_cast<f64>(redResolved) * 0.95))
            << "two-phase occlusion ate sphere pixels under 4x MSAA (non-per-sample): " << occludedResolved
            << " vs " << redResolved;
        EXPECT_GE(occludedPerSample, static_cast<u32>(static_cast<f64>(redPerSample) * 0.95))
            << "two-phase occlusion ate sphere pixels under 4x MSAA per-sample: " << occludedPerSample
            << " vs " << redPerSample;
    }

    // The per-frame cull-stats readback (VirtualCullStats) that drives the editor
    // stats overlay must reflect the real cull result and honour the counting
    // invariant tested >= cut-selected >= drawn.
    TEST_F(VirtualGeometryVisualEvidence, FrameCullStatsReflectTheDrawnClusters)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        Renderer3D::EnableHZBOcclusionCulling(false); // isolate stats from occlusion culling

        u32 const redPixels = CaptureAngle("StatsFront", { 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f, 1.0f);
        ASSERT_GE(redPixels, 800u) << "sphere not rendered — stats would be meaningless";

        VirtualCullStats const stats = registry.ReadFrameCullStats();
        EXPECT_EQ(stats.InstanceCount, 1u) << "expected exactly one virtual-mesh instance";
        EXPECT_GT(stats.DrawnClusters(), 0u) << "cull stats report no drawn clusters despite a visible sphere";
        // tested >= cut-selected >= drawn (each stage is a subset of the prior).
        EXPECT_GE(stats.TestedClusters, stats.CutSelected);
        EXPECT_GE(stats.CutSelected, stats.DrawnClusters());
    }

    // Hi-Z cluster occlusion (issue #629): clusters hidden behind already-drawn
    // opaque geometry are culled before the MDI/SW-raster draw, and the cull is
    // conservative — it must NEVER remove a visible cluster.
    TEST_F(VirtualGeometryVisualEvidence, HiZOcclusionCullsHiddenClustersWithoutRemovingVisibleOnes)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        registry.SetSwRasterMode(VirtualSwRasterMode::Disabled); // isolate the cull from SW routing

        // Total drawn clusters (hardware MDI + software raster) across every
        // instance, read back from the per-instance cull args after a frame.
        // BOTH two-phase regions (issue #682): [0, n) is phase 1, [n, 2n) is the
        // phase-2 recovery — reading only the first half would under-report every
        // disoccluded cluster.
        auto drawnClusters = [&registry]() -> u32
        {
            const auto& instances = registry.GetFrameInstances();
            if (instances.empty() || !registry.GetArgsBuffer())
                return 0;
            std::vector<VirtualDrawArgs> args(instances.size() * 2);
            glGetNamedBufferSubData(registry.GetArgsBuffer()->GetRendererID(), 0,
                                    static_cast<GLsizeiptr>(args.size() * sizeof(VirtualDrawArgs)), args.data());
            u32 drawn = 0;
            for (const VirtualDrawArgs& a : args)
                drawn += a.DrawCount + a.SwCount;
            return drawn;
        };

        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_ErrorThresholdPixels = 1.0f;
        auto renderFront = [this](const char* pngName) -> std::vector<u8>
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f); // Front: looks toward -Z at the origin sphere
            RunEditorFrames(camera, 3);
            std::vector<u8> rgba;
            u32 w = 0;
            u32 h = 0;
            if (ReadbackComposite(rgba, w, h) && pngName != nullptr)
                WriteEvidencePng(std::string("VirtualGeometry_") + pngName + ".png", rgba, w, h);
            return rgba;
        };

        // ── Baseline: no occluder, HZB occlusion OFF ──
        Renderer3D::EnableHZBOcclusionCulling(false);
        std::vector<u8> const baseFrame = renderFront("HiZ_OcclusionOff");
        u32 const baseDrawn = drawnClusters();
        u32 const baseRed = CountRedDominantPixels(baseFrame);
        ASSERT_GE(baseRed, 800u) << "baseline sphere not visible";
        ASSERT_GT(baseDrawn, 0u) << "baseline drew no clusters";

        // ── Conservatism: no occluder, HZB occlusion ON. The visible sphere must
        // look the SAME — the Hi-Z test must never cull a visible cluster (no
        // holes/cracks). The PIXELS are the contract here, not the cluster count:
        // since issue #682 the pyramid phase 1 tests is the previous frame's FINAL
        // depth, which contains the sphere itself, so the sphere's own far-side
        // clusters are now legitimately self-occluded and the count is expected to
        // drop. A total collapse would still mean over-culling, hence the floor. ──
        Renderer3D::EnableHZBOcclusionCulling(true);
        std::vector<u8> const visibleFrame = renderFront("HiZ_OcclusionOn");
        u32 const visibleDrawn = drawnClusters();
        u32 const visibleRed = CountRedDominantPixels(visibleFrame);

        EXPECT_GE(visibleRed, static_cast<u32>(static_cast<f64>(baseRed) * 0.95))
            << "HZB occlusion removed visible sphere pixels (" << visibleRed << " vs " << baseRed
            << ") — a false cull punched a hole";
        EXPECT_GT(visibleDrawn, 0u)
            << "HZB occlusion culled EVERY cluster of a fully visible sphere (" << visibleDrawn << " vs "
            << baseDrawn << ") — phase 2 is not recovering the phase-1 rejects";

        // ── Effectiveness: park a large opaque wall between the camera and the
        // sphere (the classic-mesh blocker → it lands in the scene depth the HZB
        // reads), HZB occlusion ON. The now-hidden sphere clusters must be culled
        // before drawing, so the drawn-cluster count collapses. ──
        {
            auto& tc = m_BlockerEntity.GetComponent<TransformComponent>();
            tc.Translation = { 0.0f, 0.5f, 2.5f }; // between camera (z=5) and sphere (z=0)
            tc.Scale = { 3.0f, 3.0f, 0.2f };       // fully covers the radius-1 sphere in screen space
        }
        std::vector<u8> const occludedFrame = renderFront("HiZ_BehindWall");
        u32 const occludedDrawn = drawnClusters();
        (void)occludedFrame;

        EXPECT_LT(occludedDrawn, static_cast<u32>(static_cast<f64>(baseDrawn) * 0.5))
            << "HZB occlusion did not cull the hidden sphere: " << occludedDrawn << " clusters drawn vs a "
            << baseDrawn << "-cluster baseline (the wall should hide most of them)";

        Renderer3D::EnableHZBOcclusionCulling(false); // don't leak the toggle
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto);
    }

    // TWO-PHASE OCCLUSION: VIRTUAL GEOMETRY MUST OCCLUDE VIRTUAL GEOMETRY (issue #682).
    //
    // The acceptance scene from the issue: a row of virtual-geometry statues with the
    // camera behind the first one. Every statue after the first is hidden by a statue,
    // not by any classic mesh — which the single-phase cull could not see at all, because
    // the pyramid it tested was built mid-frame from ScenePass's depth and ScenePass draws
    // no virtual geometry. So raster/shading cost scaled with the SELECTED cluster count
    // rather than the VISIBLE one.
    //
    // Two-phase fixes that by testing phase 1 against the PREVIOUS frame's FINAL depth
    // pyramid (which does contain virtual geometry) and re-testing only the rejects
    // against a pyramid rebuilt from this frame's depth.
    //
    // Every assertion is a DIFFERENTIAL between captures that differ in exactly one
    // flag — same geometry, same camera — so nothing here depends on the driver or on a
    // committed golden. Counter evidence AND pixel evidence are both required: the
    // counters prove the cull is doing work, the pixels prove it is not punching holes.
    TEST_F(VirtualGeometryVisualEvidence, TwoPhaseOcclusionCullsVirtualGeometryBehindVirtualGeometry)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto); // exercise BOTH counters (HW MDI + SW raster)

        Scene& scene = GetScene();
        ASSERT_NE(m_MeshHandle, AssetHandle(0)) << "fixture did not register the virtual mesh";

        // The row: the fixture sphere is statue 0 at the origin; five more recede
        // along -Z. Equal radii on the view axis means the nearest statue subtends
        // the largest angle and hides every one behind it.
        constexpr u32 kRowStatues = 5;
        std::vector<Entity> rowStatues;
        for (u32 i = 0; i < kRowStatues; ++i)
        {
            Entity statue = scene.CreateEntity("RowStatue");
            auto& tc = statue.GetComponent<TransformComponent>();
            tc.Translation = { 0.0f, 0.0f, -3.0f * static_cast<f32>(i + 1) };
            auto& vm = statue.AddComponent<VirtualMeshComponent>();
            vm.m_MeshSource = m_MeshHandle;
            vm.m_ErrorThresholdPixels = 1.0f;
            auto& mat = statue.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.05f, 0.05f, 1.0f));
            mat.m_Material.SetRoughnessFactor(0.6f);
            rowStatues.push_back(statue);
        }
        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_ErrorThresholdPixels = 1.0f;

        // Straight down the row from just in front of statue 0.
        auto renderRow = [this](const char* pngName, u32 frames = 4) -> std::vector<u8>
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose({ 0.0f, 0.0f, 4.0f }, 0.0f, 0.0f);
            RunEditorFrames(camera, frames); // >= 2 frames so a retained pyramid exists for phase 1
            std::vector<u8> rgba;
            u32 w = 0;
            u32 h = 0;
            if (ReadbackComposite(rgba, w, h) && pngName != nullptr)
                WriteEvidencePng(std::string("VirtualGeometry_") + pngName + ".png", rgba, w, h);
            return rgba;
        };

        // ── Baseline: occlusion off. Every selected cluster of all six statues is
        // rasterized, including the five that are completely hidden. ──
        Renderer3D::EnableHZBOcclusionCulling(false);
        std::vector<u8> const singlePhaseFrame = renderRow("TwoPhase_OcclusionOff");
        VirtualCullStats const off = registry.ReadFrameCullStats();
        u32 const offRed = CountRedDominantPixels(singlePhaseFrame);
        ASSERT_EQ(off.InstanceCount, kRowStatues + 1u) << "the row did not submit as six virtual-mesh instances";
        ASSERT_GT(off.DrawnClusters(), 0u) << "baseline drew no clusters";
        ASSERT_GE(offRed, 800u) << "the front statue is not visible — the measurement would be meaningless";

        // ── Two-phase on. ──
        Renderer3D::EnableHZBOcclusionCulling(true);
        std::vector<u8> const twoPhaseFrame = renderRow("TwoPhase_OcclusionOn");
        VirtualCullStats const on = registry.ReadFrameCullStats();
        u32 const onRed = CountRedDominantPixels(twoPhaseFrame);

        // The DAG cut is unchanged — two-phase culls after selection, it does not
        // change which LOD level is chosen. Anything else means the cut drifted.
        EXPECT_EQ(on.CutSelected, off.CutSelected)
            << "the two-phase cull changed the DAG cut (" << on.CutSelected << " vs " << off.CutSelected
            << ") — occlusion must run after selection, not alter it";

        // AC1: the drawn-cluster and SW-raster counters drop by roughly the
        // occluded fraction. Five of six statues are fully hidden, plus the far
        // side of the front statue is now self-occluded (the previous frame's
        // pyramid contains virtual geometry, so a VG surface occludes VG behind
        // it — including its own). A conservative test can always keep more than
        // the ideal, so this asserts a substantial drop, not an exact fraction.
        EXPECT_LT(on.DrawnClusters(), static_cast<u32>(static_cast<f64>(off.DrawnClusters()) * 0.6))
            << "two-phase occlusion did not cull the hidden statues: " << on.DrawnClusters()
            << " clusters drawn vs a " << off.DrawnClusters()
            << "-cluster baseline. Five of six statues are completely hidden BY OTHER VIRTUAL GEOMETRY, "
               "which is exactly the case the single-phase cull could not see.";
        // Only meaningful when the baseline actually routed clusters to the SW
        // rasterizer. Whether it does depends on the projected-radius threshold
        // against this scene's cluster sizes, so a zero baseline is a legitimate
        // configuration — and `0 < 0` would fail spuriously. The drawn-cluster
        // assertion above already covers the total either way.
        if (off.SoftwareRasterized > 0)
        {
            EXPECT_LT(on.SoftwareRasterized, static_cast<u32>(static_cast<f64>(off.SoftwareRasterized) * 0.6))
                << "the software-raster invocation count did not drop (" << on.SoftwareRasterized << " vs "
                << off.SoftwareRasterized << ") — hidden clusters are still being routed to the SW rasterizer";
        }

        // AC2: no visual difference. The front statue's silhouette is unchanged;
        // a false cull would eat red pixels out of it.
        EXPECT_GE(onRed, static_cast<u32>(static_cast<f64>(offRed) * 0.95))
            << "two-phase occlusion removed visible statue pixels (" << onRed << " vs " << offRed
            << ") — a false cull punched a hole in the front statue";
        EXPECT_LE(onRed, static_cast<u32>(static_cast<f64>(offRed) * 1.05))
            << "the two-phase frame gained red pixels (" << onRed << " vs " << offRed
            << ") — the two captures should be pixel-equivalent, so something else changed";

        // A static camera in a settled scene must CONVERGE: phase 1's reprojected
        // verdict already matches this frame's, so phase 2 should recover little or
        // nothing. A large recovery here would mean the two phases disagree every
        // frame — clusters ping-ponging between them, i.e. wasted work, not a bug
        // the pixels can show.
        EXPECT_LT(on.Phase2Recovered, static_cast<u32>(static_cast<f64>(on.DrawnClusters()) * 0.5) + 8u)
            << "phase 2 recovered " << on.Phase2Recovered << " of " << on.DrawnClusters()
            << " drawn clusters with a stationary camera — the two pyramids should agree in steady state";

        GTEST_LOG_(INFO) << "[vg-two-phase] row of " << (kRowStatues + 1) << " statues, camera behind the first: "
                         << "cut-selected " << on.CutSelected << ", drawn " << off.DrawnClusters()
                         << " -> " << on.DrawnClusters() << " (HW " << off.HardwareDraws << " -> "
                         << on.HardwareDraws << ", SW " << off.SoftwareRasterized << " -> "
                         << on.SoftwareRasterized << "), phase-2 recovered " << on.Phase2Recovered
                         << "; red pixels " << offRed << " -> " << onRed;

        // ── Disocclusion, on the very frame it happens: pull the front statue out
        // of frame. On the NEXT frame the retained pyramid still contains it, so
        // phase 1 rejects every statue behind it — and phase 2, testing the pyramid
        // rebuilt from this frame's depth, has to put them all back. If phase-1
        // rejects were dropped instead of re-tested this is where the hole appears,
        // as a one-frame pop. The reference is the SAME single frame with occlusion
        // off: same geometry, same camera, only the cull flag differs.
        //
        // (A raw before/after pixel comparison would be meaningless here — the
        // statue being removed is the NEAREST one, so it owns most of the red
        // pixels and the count drops no matter how correct the cull is.) ──
        {
            auto& tc = m_SphereEntity.GetComponent<TransformComponent>();
            tc.Translation = { 6.0f, 0.0f, 4.0f }; // off to the side, out of frame
        }
        std::vector<u8> const popFrame = renderRow("TwoPhase_OccluderRemoved", 1);
        VirtualCullStats const revealed = registry.ReadFrameCullStats();
        u32 const revealedRed = CountRedDominantPixels(popFrame);

        Renderer3D::EnableHZBOcclusionCulling(false); // don't leak the toggle
        std::vector<u8> const popReference = renderRow("TwoPhase_OccluderRemovedReference", 1);
        u32 const referenceRed = CountRedDominantPixels(popReference);

        EXPECT_GT(revealed.DrawnClusters(), on.DrawnClusters())
            << "removing the occluder drew no extra clusters (" << revealed.DrawnClusters() << " vs "
            << on.DrawnClusters() << ") — the statues behind it stayed culled, which is a hole";
        ASSERT_GE(referenceRed, 800u) << "the reference frame shows no statues — the comparison is meaningless";
        EXPECT_GE(revealedRed, static_cast<u32>(static_cast<f64>(referenceRed) * 0.95))
            << "the frame right after the occluder moved away is missing statue pixels (" << revealedRed
            << " vs an occlusion-off reference of " << referenceRed
            << ") — a one-frame disocclusion pop, i.e. phase 2 did not recover the phase-1 rejects";
    }

    // The two-phase cull's one real hazard is over-culling while the camera MOVES:
    // phase 1 tests a pyramid from a viewpoint that no longer exists, so its
    // verdicts are systematically wrong on a moving camera, and every one of those
    // mistakes has to be caught by phase 2. A stationary-camera test cannot see
    // this at all — the two pyramids agree there.
    //
    // So: sweep the camera through a set of poses ONE FRAME AT A TIME (every frame
    // is a fresh disocclusion) and compare each pose against the identical sweep
    // with occlusion off. Same geometry, same camera history, only the cull flag
    // differs — any per-pose pixel deficit is a hole the two-phase scheme opened.
    // PNGs are written for both sweeps so the frames can be eyeballed.
    TEST_F(VirtualGeometryVisualEvidence, TwoPhaseOcclusionMatchesTheUnculledFrameWhileTheCameraMoves)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto);

        Scene& scene = GetScene();
        ASSERT_NE(m_MeshHandle, AssetHandle(0)) << "fixture did not register the virtual mesh";

        // A cluster of statues at different depths, so most poses have some of them
        // occluding others and the sweep keeps disoccluding things.
        const glm::vec3 extraStatues[] = {
            { 0.0f, 0.0f, -2.6f },
            { 1.6f, 0.0f, -5.0f },
            { -1.7f, 0.0f, -4.2f },
        };
        for (const glm::vec3& position : extraStatues)
        {
            Entity statue = scene.CreateEntity("SweepStatue");
            statue.GetComponent<TransformComponent>().Translation = position;
            auto& vm = statue.AddComponent<VirtualMeshComponent>();
            vm.m_MeshSource = m_MeshHandle;
            vm.m_ErrorThresholdPixels = 1.0f;
            auto& mat = statue.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.05f, 0.05f, 1.0f));
            mat.m_Material.SetRoughnessFactor(0.6f);
        }

        struct Pose
        {
            const char* Name;
            glm::vec3 Position;
            f32 Yaw;
            f32 Pitch;
        };
        const Pose sweep[] = {
            { "Front", { 0.0f, 0.6f, 6.0f }, 0.0f, 0.05f },
            { "RightHigh", { 4.5f, 3.0f, 4.5f }, glm::radians(-45.0f), glm::radians(25.0f) },
            { "Left", { -5.0f, 0.8f, 3.0f }, glm::radians(52.0f), glm::radians(6.0f) },
            { "Above", { 0.0f, 6.5f, 2.2f }, 0.0f, glm::radians(72.0f) },
            { "Behind", { 0.0f, 0.9f, -9.0f }, glm::radians(180.0f), glm::radians(4.0f) },
        };

        // Walks the whole sweep, one frame per pose, returning the per-pose
        // red-dominant pixel counts. Every pose therefore renders with a retained
        // pyramid built from the PREVIOUS pose — the reprojection stress case.
        auto runSweep = [this](const Pose* poses, sizet count, const char* tag) -> std::vector<u32>
        {
            std::vector<u32> reds;
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            for (sizet i = 0; i < count; ++i)
            {
                camera.SetPose(poses[i].Position, poses[i].Yaw, poses[i].Pitch);
                RunEditorFrames(camera, 1);
                std::vector<u8> rgba;
                u32 w = 0;
                u32 h = 0;
                if (!ReadbackComposite(rgba, w, h))
                {
                    ADD_FAILURE() << "composite readback unavailable for " << tag << '/' << poses[i].Name;
                    reds.push_back(0);
                    continue;
                }
                WriteEvidencePng(std::string("VirtualGeometry_Sweep_") + tag + "_" + poses[i].Name + ".png",
                                 rgba, w, h);
                reds.push_back(CountRedDominantPixels(rgba));
            }
            return reds;
        };

        constexpr sizet kPoseCount = sizeof(sweep) / sizeof(sweep[0]);

        // Warm up so the first measured sweep is not the graph-rebuild frame.
        {
            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(sweep[0].Position, sweep[0].Yaw, sweep[0].Pitch);
            Renderer3D::EnableHZBOcclusionCulling(false);
            RunEditorFrames(camera, 3);
        }

        Renderer3D::EnableHZBOcclusionCulling(false);
        const std::vector<u32> unculled = runSweep(sweep, kPoseCount, "OcclusionOff");

        Renderer3D::EnableHZBOcclusionCulling(true);
        const std::vector<u32> twoPhase = runSweep(sweep, kPoseCount, "TwoPhase");

        Renderer3D::EnableHZBOcclusionCulling(false); // don't leak the toggle

        ASSERT_EQ(unculled.size(), kPoseCount);
        ASSERT_EQ(twoPhase.size(), kPoseCount);
        for (sizet i = 0; i < kPoseCount; ++i)
        {
            ASSERT_GE(unculled[i], 800u)
                << "pose '" << sweep[i].Name << "' shows no statues even unculled — the pose is a bad probe";
            EXPECT_GE(twoPhase[i], static_cast<u32>(static_cast<f64>(unculled[i]) * 0.95))
                << "pose '" << sweep[i].Name << "' lost statue pixels under two-phase occlusion ("
                << twoPhase[i] << " vs " << unculled[i]
                << ") — phase 1 rejected geometry on a moving camera that phase 2 failed to recover";
            EXPECT_LE(twoPhase[i], static_cast<u32>(static_cast<f64>(unculled[i]) * 1.05))
                << "pose '" << sweep[i].Name << "' GAINED pixels under occlusion culling (" << twoPhase[i]
                << " vs " << unculled[i] << ") — the two sweeps are not rendering the same thing";
        }
    }

    TEST_F(VirtualGeometryVisualEvidence, StreamingResidencyConvergesUnderTightBudget)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        registry.SetSwRasterMode(VirtualSwRasterMode::Disabled); // isolate residency from raster routing
        registry.SetPageBudgetSlots(4);                          // clamped up to pinned+2 internally if needed

        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_ErrorThresholdPixels = 1.0f;
        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);

        // Two warmup ticks let ApplyRendererSettings rebuild the graph (the
        // first tick after a path switch renders nothing — same as the other
        // tests' warmup). The tight budget keeps streaming pressure on
        // regardless of how many pages get requested during warmup.
        RunEditorFrames(camera, 2);

        std::vector<u8> frame;
        u32 w = 0;
        u32 h = 0;
        RunEditorFrames(camera, 1);
        ASSERT_TRUE(ReadbackComposite(frame, w, h));
        u32 const coarseBaseline = CountRedDominantPixels(frame);
        EXPECT_GE(coarseBaseline, 800u)
            << "the mesh must render under a tight page budget (resident-ancestor fallback)";

        {
            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            EXPECT_GT(stats.TotalPages, stats.BudgetSlots)
                << "test setup: the budget must be tighter than the page count to exercise streaming";
            EXPECT_LE(stats.ResidentPages, stats.BudgetSlots);
        }

        // Stream: each frame the cull requests the missing finer pages and the
        // residency manager uploads/evicts under the budget. The mesh must stay
        // visible (no holes) and the budget must never be exceeded.
        //
        // Issue #719: ProcessResidency no longer does a synchronous GetData off
        // SSBO_VIRTUAL_GROUP_STATES — it captures into a 3-slot fenced ring and
        // polls (never waits), so a request is decided against a snapshot that
        // is a few frames old rather than blocking the frame that wants it.
        // firstUploadFrame pins the acceptance criterion ("newly visible
        // geometry appears within one or two frames") as a latency bound rather
        // than just "eventually converges over 20 frames" — a regression to
        // e.g. always re-applying a stale snapshot (never advancing the ring)
        // would still converge here, just far slower, and this catches that.
        u32 minRed = coarseBaseline;
        int firstUploadFrame = -1;
        int saturatedFrames = 0;
        u64 const pinnedPages = registry.GetResidencyStats().PinnedPages;
        for (int frameIndex = 0; frameIndex < 20; ++frameIndex)
        {
            RunEditorFrames(camera, 1);
            ASSERT_TRUE(ReadbackComposite(frame, w, h));
            minRed = std::min(minRed, CountRedDominantPixels(frame));

            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            EXPECT_LE(stats.ResidentPages, stats.BudgetSlots)
                << "streaming exceeded the fixed page budget at frame " << frameIndex;
            // RequestReadbackSlotsInFlight is structurally <= the ring's 3
            // slots (PollResidencyReadback counts it inside a 3-iteration
            // loop), so a bare upper bound on it can never fail — including on
            // a wedged ring. What's worth catching is PERMANENT saturation
            // (nothing ever retires), tracked below and asserted after the loop.
            if (stats.RequestReadbackSlotsInFlight >= 3u)
            {
                ++saturatedFrames;
            }
            if (firstUploadFrame < 0 && stats.PageUploads > pinnedPages)
            {
                firstUploadFrame = frameIndex;
            }
        }
        EXPECT_LT(saturatedFrames, 20)
            << "the readback ring reported every slot in flight on all 20 frames — no slot ever retired, "
               "so the ring is wedged and residency requests are never applied";

        {
            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            EXPECT_GT(stats.PageUploads, static_cast<u64>(stats.PinnedPages))
                << "no pages streamed in beyond the pinned set — request path broken";
            EXPECT_GT(stats.PageEvictions, 0ull)
                << "a fine cut over a tight budget must evict pages (LRU) — none happened";
            EXPECT_GE(firstUploadFrame, 0) << "no requested page ever streamed in";
            // A generous margin over the ring's 3-slot depth, not a tight
            // latency bound: this is real GPU fence-completion timing, which
            // can lag further than usual on a loaded box (this machine also
            // runs concurrent gh-runners) without the ring itself being
            // broken. The property under test is "does not drift
            // indefinitely" (a stuck ring — e.g. always re-applying the same
            // stale snapshot — would never converge inside the whole 20-frame
            // loop below), not a precise frame count.
            EXPECT_LE(firstUploadFrame, 15)
                << "the first streamed-in page took " << firstUploadFrame
                << " frames — the non-stalling readback ring (issue #719) should resolve within a bounded "
                   "number of frames, not drift indefinitely";
        }
        EXPECT_GE(minRed, coarseBaseline / 2)
            << "the sphere dropped out (hole) during streaming — the residency-clamped cut must "
               "always fall back to a resident ancestor";

        // Restore the defaults for later tests in this process
        registry.SetPageBudgetSlots(0);
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto);
    }

    // The same tight-budget sweep, but with the page payloads on DISK instead of in RAM
    // (issue #1151). Everything above this test streams from an in-memory copy of the whole
    // cooked payload; this is the first one where a page fault is a real file read.
    //
    // The property that matters is that NOTHING ELSE CHANGES. Asynchronous IO under a
    // residency cache has exactly one interesting failure mode, and it is quiet: a page whose
    // bytes have not arrived gets treated as an empty page, the cut holds at an ancestor that
    // was itself evicted, and the mesh thins out or holes over — while every CPU-side
    // assertion in the suite still passes because the residency bookkeeping is self-
    // consistent. So the assertions here are deliberately about the PICTURE (the sphere keeps
    // its pixels) and about the store's own counters (faults were really issued, none failed,
    // and staging RAM stayed bounded), not about the residency counters the memory-backed
    // test already covers.
    TEST_F(VirtualGeometryVisualEvidence, StreamingFromDiskKeepsTheGeometryAndBoundsItsMemory)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& registry = VirtualMeshRegistry::Get();
        registry.SetSwRasterMode(VirtualSwRasterMode::Disabled);

        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_ErrorThresholdPixels = 1.0f;
        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);

        // ---- Arm A: the in-memory backing, which is the control ------------------------
        registry.SetPageBacking(VirtualPageBacking::Memory);
        registry.SetPageBudgetSlots(4);
        RunEditorFrames(camera, 3);

        std::vector<u8> frame;
        u32 w = 0;
        u32 h = 0;
        u32 memoryRed = 0;
        for (int frameIndex = 0; frameIndex < 12; ++frameIndex)
        {
            RunEditorFrames(camera, 1);
            ASSERT_TRUE(ReadbackComposite(frame, w, h));
            memoryRed = std::max(memoryRed, CountRedDominantPixels(frame));
        }
        WriteEvidencePng("VirtualGeometry_Streaming_MemoryBacked.png", frame, w, h);
        ASSERT_GE(memoryRed, 800u)
            << "the control arm drew no sphere — this probe measures nothing, so the disk arm below "
               "would pass vacuously";
        EXPECT_EQ(registry.GetResidencyStats().PageFaultsIssued, 0ull)
            << "the in-memory backing issued a disk read — the backing switch is not actually gating the "
               "store";

        // ---- Arm B: the same scene, faulting its pages in from the store ----------------
        registry.SetPageBacking(VirtualPageBacking::Disk);
        // The backing change marks the pools dirty; the rebuild (and therefore the spill plus
        // the synchronous pinned-page loads) happens on the next PrepareFrame.
        RunEditorFrames(camera, 3);

        {
            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            EXPECT_TRUE(stats.StreamingFromDisk) << "the page store never opened — nothing was spilled";
            EXPECT_GT(stats.PageBytesSpilled, 0ull)
                << "no payload reached the store, so the RAM ceiling did not move";
            EXPECT_GT(stats.TotalPages, stats.BudgetSlots)
                << "test setup: the budget must be tighter than the page count to force fault-ins";
        }

        u32 minRed = std::numeric_limits<u32>::max();
        u32 maxRed = 0;
        u64 peakStaging = 0;
        for (int frameIndex = 0; frameIndex < 20; ++frameIndex)
        {
            RunEditorFrames(camera, 1);
            ASSERT_TRUE(ReadbackComposite(frame, w, h));
            u32 const red = CountRedDominantPixels(frame);
            minRed = std::min(minRed, red);
            maxRed = std::max(maxRed, red);

            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            peakStaging = std::max(peakStaging, stats.PageStagingPeakBytes);
            EXPECT_LE(stats.ResidentPages, stats.BudgetSlots)
                << "disk-backed streaming exceeded the fixed page budget at frame " << frameIndex;
        }
        WriteEvidencePng("VirtualGeometry_Streaming_DiskBacked.png", frame, w, h);

        {
            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            EXPECT_GT(stats.PageFaultsIssued, 0ull)
                << "not one page faulted in from disk over 20 frames — the request path never reached the "
                   "store, so this test is measuring the in-memory path under a different name";
            // The load-bearing one. A failed read is real geometry loss, and the only reason
            // the frame still looks reasonable is the resident-ancestor fallback.
            EXPECT_EQ(stats.PageReadFailures, 0ull)
                << stats.PageReadFailures << " page read(s) failed against the backing store";
            EXPECT_EQ(stats.FailedPages, 0u)
                << stats.FailedPages << " page(s) are permanently unavailable — their clusters are stuck at "
                                        "a coarser DAG cut";
            EXPECT_GT(stats.PageBytesRead, 0ull) << "pages were requested but no bytes were ever read back";
            // Staging RAM is the streaming path's own footprint, and the thing that would
            // make "stream from disk" pointless if it grew with the scene.
            //
            // Only the "it is non-zero" half is asserted here, on purpose. This fixture's
            // sphere has far fewer pages than the registry's 128-page staged cap, so NO upper
            // bound expressible at this scale can tell a working cap from a removed one — a
            // bound against the whole spilled payload would pass either way, which is worse
            // than no assertion because it reads like coverage. The cap itself is pinned
            // where it can actually be discriminated, by
            // VirtualGeometryPageStoreTest.StagedPayloadsNobodyConsumesAreCappedAndCounted,
            // which sets a cap of 4 against 48 pages and asserts the exact byte bound.
            EXPECT_GT(peakStaging, 0ull) << "nothing was ever staged, so no page came off disk";
            // What this scale CAN discriminate: pages read and then thrown away unused. A
            // non-zero count here means the request loop is outrunning what the frame absorbs
            // (issue #1151) — the defect that had 413,042 of 413,158 reads discarded.
            EXPECT_EQ(stats.PageStagedDiscards, 0ull)
                << stats.PageStagedDiscards
                << " staged page(s) were discarded before anyone uploaded them — reads are being issued "
                   "faster than the frame consumes them";
        }

        // The picture, which is what the CPU counters cannot tell you: the sphere never
        // thinned out while pages were in flight. Compared against the in-memory arm rather
        // than an absolute, so this tracks the control if the scene or the camera changes.
        EXPECT_GE(minRed, memoryRed / 2)
            << "the sphere lost more than half its pixels (" << minRed << " vs " << memoryRed
            << ") while pages were faulting in from disk — an outstanding read is being treated as an "
               "empty page instead of holding the cut at a resident ancestor";
        EXPECT_GE(maxRed, static_cast<u32>(static_cast<f64>(memoryRed) * 0.9))
            << "disk-backed streaming never converged to the in-memory arm's coverage (" << maxRed << " vs "
            << memoryRed << ") — pages are arriving but not becoming resident";

        // Restore the defaults for later tests in this process. Memory backing cannot
        // un-spill what is already on disk (by design), so the rebuild below is what puts the
        // pools back to eager residency.
        registry.SetPageBacking(VirtualPageBacking::Memory);
        registry.SetPageBudgetSlots(0);
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto);
        RunEditorFrames(camera, 2);
    }

    // Skinning x on-disk page streaming (issues #1150 x #1151), which are two features that
    // never met until they were merged onto the same branch.
    //
    // The spill releases Packed.Vertices, and VirtualMeshGpuData::IsSkinned() is
    // `Skinning.size() == Vertices.size()`. Read after a spill it answers false for a mesh
    // that is very much still skinned, and everything downstream agrees with it: the arena
    // allocates no skin tail, the per-cluster bone sets are never uploaded, and the instance
    // is not flagged as deforming. The character is then drawn in its rest pose while the
    // cull keeps expanding its bounds by the deformation padding, with no error anywhere --
    // exactly the silent degrade both features were written to avoid.
    //
    // So the assertions here are deliberately on the registry values that fail FIRST, and
    // only then on pixels. That order is not a preference: reverting the fix and running
    // this test made every counter below fail (kFlagSkinned 0, SkinBoneCount 0 against 6,
    // SkinClusterBoneBase 0, SkinBoundsPadding 0) while the red centroid stayed INSIDE its
    // tolerance -- at this camera a rest-pose icosphere and a bent one put their red mass in
    // nearly the same column. The picture is kept as corroboration and as evidence on disk;
    // the counters are what actually discriminate.
    TEST_F(VirtualGeometryVisualEvidence, ASkinnedVirtualMeshStillDeformsWhenItsPagesSpillToDisk)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        Scene& scene = GetScene();

        // Same reason as the multi-angle skinned test: two red subjects average into a
        // centroid that measures neither of them.
        m_SphereEntity.GetComponent<TransformComponent>().Translation = { 0.0f, 500.0f, 0.0f };

        Ref<MeshSource> const skinnedSource = MakeSkinnedIcosphereMeshSource(4);
        AssetHandle const skinnedHandle = AssetManager::AddMemoryOnlyAsset(skinnedSource);
        Ref<Skeleton> skeleton = Ref<Skeleton>::Create(static_cast<sizet>(kSkinnedBoneCount));

        Entity character = scene.CreateEntity("SpilledSkinnedVirtualSphere");
        {
            auto& vm = character.AddComponent<VirtualMeshComponent>();
            vm.m_MeshSource = skinnedHandle;
            vm.m_ErrorThresholdPixels = 1.0f;
            character.AddComponent<SkeletonComponent>(skeleton);
            auto& mat = character.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.05f, 0.05f, 1.0f));
            mat.m_Material.SetRoughnessFactor(0.6f);
        }

        auto& registry = VirtualMeshRegistry::Get();
        registry.SetSwRasterMode(VirtualSwRasterMode::Disabled);

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.5f, 5.0f }, 0.0f, 0.05f);

        // The one pose both arms are measured in. Bent hard enough that rest and posed are
        // unmistakably different pictures -- the same 0.7 the multi-angle test's last step uses.
        constexpr f32 kBentPose = 0.7f;

        // The id Scene's submission loop stamps onto the record: the raw entt handle.
        i32 const characterId = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(character)));

        auto findCharacterInstance = [&](VirtualInstanceGpuRecord& out) -> bool
        {
            for (const auto& frameInstance : registry.GetFrameInstances())
            {
                if (frameInstance.Gpu.EntityID == characterId)
                {
                    out = frameInstance.Gpu;
                    return true;
                }
            }
            return false;
        };

        // ---- Arm A: in-memory backing, the control -------------------------------------
        registry.SetPageBacking(VirtualPageBacking::Memory);
        registry.SetPageBudgetSlots(0);
        PoseSkeleton(*skeleton, kBentPose);
        RunEditorFrames(camera, 4);

        std::vector<u8> frame;
        u32 w = 0;
        u32 h = 0;
        ASSERT_TRUE(ReadbackComposite(frame, w, h));
        u32 const memoryPixels = CountRedDominantPixels(frame);
        f32 const memoryCentroid = RedCentroidX(frame, w);

        ASSERT_GE(memoryPixels, 800u)
            << "the control arm drew no character, so the disk arm below would pass vacuously";
        ASSERT_TRUE(registry.MeshIsSkinned(skinnedHandle))
            << "the cooked DAG carries no skinning even in memory -- this test measures nothing";
        ASSERT_GT(registry.GetSkinningBaseElement(), 0u) << "no skin tail in the control arm";

        VirtualInstanceGpuRecord memoryInstance{};
        ASSERT_TRUE(findCharacterInstance(memoryInstance))
            << "the skinned entity never reached a frame instance in the control arm";

        // ---- Arm B: the same mesh, the same pose, faulted in from the store -------------
        registry.SetPageBacking(VirtualPageBacking::Disk);
        // The backing change marks the pools dirty; the spill happens in the rebuild that the
        // next PrepareFrame runs.
        RunEditorFrames(camera, 4);

        {
            const VirtualResidencyStats& stats = registry.GetResidencyStats();
            ASSERT_TRUE(stats.StreamingFromDisk) << "the page store never opened -- nothing was spilled";
            ASSERT_GT(stats.PageBytesSpilled, 0ull)
                << "no payload reached the store, so this arm is still the in-memory path and cannot "
                   "detect the defect it exists for";
            EXPECT_EQ(stats.PageReadFailures, 0ull)
                << stats.PageReadFailures << " page read(s) failed -- a coarser cut would confound the "
                                             "pixel comparison below";
        }

        // The values that go wrong FIRST, in the order the rest-pose failure propagates.
        EXPECT_TRUE(registry.MeshIsSkinned(skinnedHandle))
            << "a spilled skinned mesh reads as rigid -- MeshEntry::IsSkinned is being re-derived from "
               "Packed, whose Vertices the spill released";
        EXPECT_GT(registry.GetSkinningBaseElement(), 0u)
            << "the vertex arena allocated no skin-binding tail after the spill, so every shader reads "
               "'rigid' regardless of the palette";

        VirtualInstanceGpuRecord diskInstance{};
        ASSERT_TRUE(findCharacterInstance(diskInstance))
            << "the skinned entity stopped reaching a frame instance once its pages spilled";
        EXPECT_NE(diskInstance.Flags & VirtualInstanceGpuRecord::kFlagSkinned, 0u)
            << "the spilled instance is not flagged as deforming, so the cull and the vertex stage both "
               "take the rigid path";
        EXPECT_EQ(diskInstance.SkinBoneCount, memoryInstance.SkinBoneCount)
            << "the bone palette stopped reaching the instance record after the spill";
        EXPECT_GT(diskInstance.SkinClusterBoneBase, 0u)
            << "no per-cluster bone sets after the spill -- the cull falls back to the instance-wide "
               "bound, which is where clusters start popping";
        EXPECT_GT(diskInstance.SkinBoundsPadding, 0.0f)
            << "the conservative displacement bound collapsed to zero, so a bent pose is culled against "
               "its rest-pose extent";

        ASSERT_TRUE(ReadbackComposite(frame, w, h));
        WriteEvidencePng("VirtualGeometry_Skinned_DiskBacked.png", frame, w, h);
        u32 const diskPixels = CountRedDominantPixels(frame);
        f32 const diskCentroid = RedCentroidX(frame, w);

        ASSERT_GE(diskPixels, 800u) << "the character vanished entirely once its pages came off disk";

        // The picture the counters cannot give you. Both arms hold the SAME bent pose, so the
        // red mass must sit in the same place; a rest-pose regression moves it by far more
        // than this. Compared against the control rather than an absolute so the bound
        // survives a change of camera or of subject.
        EXPECT_NEAR(diskCentroid, memoryCentroid, 6.0f)
            << "the disk-backed character's red mass sits at x=" << diskCentroid << " against the "
            << "in-memory arm's x=" << memoryCentroid
            << " for the SAME pose -- the spilled mesh is being drawn in a different shape, which is "
               "what a silently rigid skinned mesh looks like";

        // Restore the defaults for whatever runs next in this process.
        registry.SetPageBacking(VirtualPageBacking::Memory);
        registry.SetPageBudgetSlots(0);
        registry.SetSwRasterMode(VirtualSwRasterMode::Auto);
        scene.DestroyEntity(character);
        RunEditorFrames(camera, 2);
    }

    // Slice-6 acceptance: virtual meshes rasterize into the CSM shadow map
    // (CAST) and their shaded G-Buffer pixels darken under another caster's
    // shadow (RECEIVE). Every contract is a pixel DIFFERENTIAL between two
    // captures that differ in exactly one flag — same geometry, same camera —
    // so the checks are driver-independent and need no committed goldens.
    TEST_F(VirtualGeometryVisualEvidence, VirtualMeshCastsAndReceivesShadows)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        // Defensive: another test in this process may have toggled the global.
        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings();
        settings.Enabled = true;
        Renderer3D::GetShadowMap().SetSettings(settings);

        // The CSM depth range is the camera sub-frustum extended by a fixed
        // ±200-unit caster padding (ShadowMap::ComputeCSMCascades, zPadding),
        // so the 0.005 depth bias equals ~2 WORLD units along the light: any
        // caster closer than that to its receiver is cancelled by its own
        // bias. Like ShadowEarlyOutVisualEvidenceTest's floating casters, the
        // sphere therefore FLOATS well above the ground for this test, and the
        // receive blocker sits several units above the sphere.
        auto& sphereTc = m_SphereEntity.GetComponent<TransformComponent>();
        glm::vec3 const sphereHome = sphereTc.Translation;
        sphereTc.Translation = { 0.0f, 4.0f, 0.0f };

        // Camera raised with the sphere and pulled back far enough that BOTH
        // the sphere's apex (where the receive blocker's shadow lands) and its
        // ground shadow fit in one frame; the near-vertical sun tilts toward
        // +X/+Z so that ground shadow lands on the camera side, not hidden
        // behind the sphere.
        const glm::vec3 pos{ 7.0f, 6.5f, 7.0f };
        f32 const yaw = glm::radians(-45.0f);
        f32 const pitch = glm::radians(26.0f);

        const auto luma = [](const u8* p) -> f64
        { return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]; };
        constexpr f64 kDarkenDelta = 25.0;
        constexpr f64 kLitLuma = 60.0;

        // Pixels lit in `lit` that turn meaningfully darker in `shadowed`.
        const auto darkened = [&](const std::vector<u8>& lit, const std::vector<u8>& shadowed) -> sizet
        {
            sizet count = 0;
            sizet const n = std::min(lit.size(), shadowed.size());
            for (sizet i = 0; i + 3 < n; i += 4)
            {
                f64 const lLit = luma(lit.data() + i);
                if (lLit > kLitLuma && luma(shadowed.data() + i) < lLit - kDarkenDelta)
                {
                    ++count;
                }
            }
            return count;
        };

        // ── CAST ──────────────────────────────────────────────────────────
        std::vector<u8> const shadowsOn = CaptureFrame("ShadowCastOn", pos, yaw, pitch, 1.0f);
        ASSERT_FALSE(shadowsOn.empty());

        auto& sun = m_SunEntity.GetComponent<DirectionalLightComponent>();
        sun.m_CastShadows = false;
        std::vector<u8> const shadowsOff = CaptureFrame("ShadowCastOff", pos, yaw, pitch, 1.0f);
        sun.m_CastShadows = true;
        ASSERT_FALSE(shadowsOff.empty());

        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows = false;
        std::vector<u8> const vgCastOff = CaptureFrame("ShadowVgCastOff", pos, yaw, pitch, 1.0f);
        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows = true;
        ASSERT_FALSE(vgCastOff.empty());

        sizet const sunDarkens = darkened(shadowsOff, shadowsOn);
        sizet const spurious = darkened(shadowsOn, shadowsOff);
        // The virtual sphere's own contribution: pixels shadowed with the VG
        // caster on that are lit with ONLY the VG caster's cast flag off.
        sizet const vgDarkens = darkened(vgCastOff, shadowsOn);

        EXPECT_GT(sunDarkens, static_cast<sizet>(500))
            << "enabling the sun's shadows darkened almost nothing — CSM broken in the deferred path";
        EXPECT_LT(spurious, sunDarkens / 10 + 10)
            << "the no-shadow frame has dark patches the shadowed frame lacks (stale shadow state)";
        EXPECT_GT(vgDarkens, static_cast<sizet>(200))
            << "toggling VirtualMeshComponent::m_CastShadows changed no ground pixels — the "
               "virtualized-geometry shadow replay is not reaching the CSM map";

        // ── RECEIVE ───────────────────────────────────────────────────────
        // Teleport the blocker slab between the sun and the sphere. The two
        // captures differ only in the sun's cast flag, so blocker-covered
        // pixels are identical geometry in both; the sphere pixels that
        // darken are receiving the blocker's shadow through the deferred
        // lighting's shadow factor.
        // Six units up the light ray from the floating sphere's centre, so the
        // slab's shadow lands back on the sphere's lit apex with ~5 units of
        // caster-receiver separation — comfortably past the world-space bias.
        auto& blockerTc = m_BlockerEntity.GetComponent<TransformComponent>();
        glm::vec3 const parked = blockerTc.Translation;
        blockerTc.Translation = { -1.2f, 9.7f, -1.5f };

        std::vector<u8> const receiveOn = CaptureFrame("ShadowReceiveOn", pos, yaw, pitch, 1.0f);
        sun.m_CastShadows = false;
        std::vector<u8> const receiveOff = CaptureFrame("ShadowReceiveOff", pos, yaw, pitch, 1.0f);
        sun.m_CastShadows = true;
        blockerTc.Translation = parked;
        sphereTc.Translation = sphereHome;
        ASSERT_FALSE(receiveOn.empty());
        ASSERT_FALSE(receiveOff.empty());

        // Restrict the diff to pixels that read as the RED sphere in the lit
        // capture — ground darkening doesn't count as the sphere receiving.
        sizet vgReceives = 0;
        sizet const n = std::min(receiveOn.size(), receiveOff.size());
        for (sizet i = 0; i + 3 < n; i += 4)
        {
            const u8* lit = receiveOff.data() + i;
            bool const redDominant = lit[0] > 60 && lit[0] > lit[1] + 25 && lit[0] > lit[2] + 25;
            if (redDominant && luma(receiveOn.data() + i) < luma(lit) - kDarkenDelta)
            {
                ++vgReceives;
            }
        }
        EXPECT_GT(vgReceives, static_cast<sizet>(200))
            << "no red sphere pixels darkened under the blocker's shadow — virtual-mesh G-Buffer "
               "pixels are not receiving CSM shadows in the deferred resolve";
    }

    // A VIRTUAL MESH MUST CAST A SHADOW EVEN WHEN IT IS THE ONLY CASTER IN THE SCENE.
    //
    // This is the regression test for a bug that the shadow test above CANNOT catch, because
    // its fixture contains a ground plane and a reference cube — two classic MeshComponents —
    // and it was those, not the virtual sphere, that were keeping the shadow cascade alive.
    //
    // ShadowRenderPass skips a cascade outright when no caster is present, and its presence
    // check enumerated terrain / foliage / voxel / mesh / skinned casters — every caster kind
    // EXCEPT virtual geometry. So a scene whose only shadow casters were VirtualMeshComponents
    // rendered no shadow map at all: `continue` fired, RenderCascadeOrFace never ran, and
    // VirtualGeometryShadow::RenderCascade — which is called from inside it — never executed.
    // Every existing virtual-geometry shadow test passed anyway, because every one of them
    // happened to have a classic mesh in frame holding the cascade open on the virtual mesh's
    // behalf.
    //
    // Found in the editor, not by the suite: deleting the ground plane from the Nanite stress
    // scene made the shadow pass vanish (89 ms -> 0 ms), which is not what deleting a
    // 12-triangle cube should do.
    //
    // So: destroy every classic mesh, leave ONLY the virtual sphere, and assert the shadow map
    // actually contains caster depth. Asserting on the CSM texture rather than on darkened
    // pixels is deliberate — a shadow needs a receiver, and once the classic geometry is gone
    // there is nothing left to receive one. The question here is strictly "did the cascade
    // render the caster at all", and the depth buffer answers exactly that.
    TEST_F(VirtualGeometryVisualEvidence, VirtualMeshCastsWhenItIsTheOnlyCasterInTheScene)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings();
        settings.Enabled = true;
        Renderer3D::GetShadowMap().SetSettings(settings);

        // Strip the scene down to: sun + virtual sphere. Nothing classic left to hold the
        // cascade open — which is the entire point.
        Scene& scene = GetScene();
        std::vector<entt::entity> classicMeshes;
        for (auto e : scene.GetAllEntitiesWith<MeshComponent>())
        {
            classicMeshes.push_back(e);
        }
        ASSERT_FALSE(classicMeshes.empty()) << "fixture has no classic meshes — this test would be vacuous";
        for (entt::entity e : classicMeshes)
        {
            scene.DestroyEntity(Entity{ e, &scene });
        }
        ASSERT_TRUE(m_SphereEntity.HasComponent<VirtualMeshComponent>());
        ASSERT_TRUE(m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows);

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 1.0f, 5.0f }, 0.0f, 0.0f);

        // Run one frame first so the shadow map exists, then WIPE IT BY HAND to the 1.0 clear
        // value before the frames we actually measure.
        //
        // This scrub is what makes the test non-vacuous, and leaving it out made the first
        // version pass against the very bug it exists to catch. ShadowRenderPass clears a
        // cascade's depth AFTER the caster-presence check — so when the check wrongly skips the
        // cascade, the clear is skipped with it and the texture keeps whatever some EARLIER TEST
        // in this process rendered into it. Reading it then finds plenty of sub-1.0 texels and
        // reports a shadow that this frame never drew. (Verified: with the fix reverted the test
        // still passed until this scrub was added, and fails correctly with it.)
        RunEditorFrames(camera, 1);

        const Ref<Texture2DArray>& csm = Renderer3D::GetShadowMap().GetCSMTextureArray();
        ASSERT_TRUE(csm) << "no CSM texture array";

        const u32 w = csm->GetWidth();
        const u32 h = csm->GetHeight();
        ASSERT_GT(w, 0u);

        {
            const f32 one = 1.0f;
            ::glClearTexImage(csm->GetRendererID(), 0, GL_DEPTH_COMPONENT, GL_FLOAT, &one);
        }

        RunEditorFrames(camera, 3);

        // Scan every cascade: the sphere only needs to land in one of them.
        sizet casterTexels = 0;
        std::vector<f32> depth(static_cast<sizet>(w) * h);
        for (u32 layer = 0; layer < ShadowMap::MAX_CSM_CASCADES; ++layer)
        {
            ::glGetTextureSubImage(csm->GetRendererID(), 0, 0, 0, static_cast<GLint>(layer),
                                   static_cast<GLsizei>(w), static_cast<GLsizei>(h), 1,
                                   GL_DEPTH_COMPONENT, GL_FLOAT,
                                   static_cast<GLsizei>(depth.size() * sizeof(f32)), depth.data());
            for (f32 d : depth)
            {
                if (d < 0.999f)
                {
                    ++casterTexels;
                }
            }
        }

        EXPECT_GT(casterTexels, static_cast<sizet>(100))
            << "the shadow map is EMPTY (every texel still at the 1.0 clear value) even though a "
               "shadow-casting VirtualMeshComponent is the only thing in the scene.\n\n"
               "ShadowRenderPass skipped the cascade because its caster-presence check does not "
               "count virtual geometry — so Nanite meshes cast shadows only by the accident of some "
               "classic MeshComponent being in frame to hold the cascade open. Add virtual geometry "
               "to the `hasUnbounded` set in ShadowRenderPass::Execute "
               "(ShadowRenderPass::AnyVirtualShadowCaster).";
    }

    // An error-threshold edit picks another cut for a caster that did not move.
    // The shadow caches (a cached CSM cascade's static layer, a VSM page) see
    // a virtual caster only through CollectShadowCasterBounds, so the edit
    // must reach its CutRevision, with Moved still false (#2091).
    TEST_F(VirtualGeometryVisualEvidence, AnErrorThresholdEditChangesTheShadowCasterCutRevision)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings();
        settings.Enabled = true;
        Renderer3D::GetShadowMap().SetSettings(settings);

        auto& registry = VirtualMeshRegistry::Get();
        i32 const sphereId = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(m_SphereEntity)));
        const auto sphereCaster = [&]() -> std::optional<VirtualGeometryShadow::ShadowCasterBounds>
        {
            u64 key = 0;
            bool found = false;
            for (const auto& instance : registry.GetFrameInstances())
            {
                if (instance.Gpu.EntityID == sphereId)
                {
                    key = instance.CasterKey;
                    found = true;
                    break;
                }
            }
            if (!found)
                return std::nullopt;
            TArray64<VirtualGeometryShadow::ShadowCasterBounds> casters;
            (void)VirtualGeometryShadow::CollectShadowCasterBounds(casters);
            for (const auto& caster : casters)
            {
                if (caster.Key == key)
                    return caster;
            }
            return std::nullopt;
        };

        EditorCamera camera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 7.0f, 6.5f, 7.0f }, glm::radians(-45.0f), glm::radians(26.0f));
        auto& vm = m_SphereEntity.GetComponent<VirtualMeshComponent>();
        vm.m_ErrorThresholdPixels = 1.0f;
        RunEditorFrames(camera, 3);
        const auto before = sphereCaster();
        ASSERT_TRUE(before.has_value()) << "the sphere is not among the shadow-casting virtual instances";
        EXPECT_FALSE(before->Moved) << "a sphere at rest read as moved";

        RunEditorFrames(camera, 1);
        const auto still = sphereCaster();
        ASSERT_TRUE(still.has_value());
        EXPECT_EQ(still->CutRevision, before->CutRevision) << "an unchanged instance changed its cut revision";

        vm.m_ErrorThresholdPixels = 16.0f;
        RunEditorFrames(camera, 1);
        const auto edited = sphereCaster();
        ASSERT_TRUE(edited.has_value());
        EXPECT_FALSE(edited->Moved) << "the edit moved nothing; Moved must stay false";
        EXPECT_NE(edited->CutRevision, before->CutRevision)
            << "the threshold edit never reached the cut revision: a cached cascade or VSM page keeps the old cut";
    }

    // AC6 extension: virtual meshes also cast into the local-light shadow ATLAS
    // (spot / point perspective tiles), not just the CSM cascades. A spot light
    // straight above the sphere casts its shadow onto the ground; toggling the
    // virtual mesh's cast flag must change the ground darkening — proving the
    // cluster cull + depth replay reach the atlas tile (perspective VP).
    TEST_F(VirtualGeometryVisualEvidence, VirtualMeshCastsIntoTheLocalLightShadowAtlas)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        ShadowSettings settings = Renderer3D::GetShadowMap().GetSettings();
        settings.Enabled = true;
        Renderer3D::GetShadowMap().SetSettings(settings);

        // Isolate the atlas (spot) contribution: silence the directional sun
        // entirely (its fill would wash out the spot's shadow of the sphere) so
        // only the spot lights the scene and its shadow reads as a clear delta.
        auto& sun = m_SunEntity.GetComponent<DirectionalLightComponent>();
        bool const sunCastWas = sun.m_CastShadows;
        f32 const sunIntensityWas = sun.m_Intensity;
        sun.m_CastShadows = false;
        sun.m_Intensity = 0.0f;

        // Geometry mirrors ShadowAtlasVisualEvidenceTest (a proven atlas setup):
        // the sphere floats at y=3 with a spot straight down at y=8, and a
        // top-down camera so the ground shadow directly below the sphere is not
        // hidden behind the sphere itself.
        auto& sphereTc = m_SphereEntity.GetComponent<TransformComponent>();
        glm::vec3 const sphereHome = sphereTc.Translation;
        sphereTc.Translation = { 0.0f, 3.0f, 0.0f };

        Entity spot = GetScene().CreateEntity("AtlasSpot");
        {
            auto& stc = spot.GetComponent<TransformComponent>();
            stc.Translation = { 0.0f, 8.0f, 0.0f };
            auto& sl = spot.AddComponent<SpotLightComponent>();
            sl.m_Direction = { 0.0f, -1.0f, 0.0f };
            sl.m_Color = { 1.0f, 1.0f, 1.0f };
            sl.m_Intensity = 60.0f;
            sl.m_Range = 16.0f;
            sl.m_InnerCutoff = 25.0f;
            sl.m_OuterCutoff = 34.0f;
            sl.m_CastShadows = true;
        }

        const glm::vec3 pos{ 0.0f, 22.0f, 18.0f };
        f32 const yaw = 0.0f;
        f32 const pitch = 0.84f; // radians, tilts down (matches ShadowAtlasVisualEvidenceTest)

        std::vector<u8> const castOn = CaptureFrame("AtlasShadowVgOn", pos, yaw, pitch, 1.0f);
        // The spot must have secured an atlas tile, or there is nothing to cast into.
        ASSERT_GT(Renderer3D::GetShadowMap().GetAtlasEntryCount(), 0u)
            << "the spot light did not get a shadow-atlas entry — test setup, not the VG path";
        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows = false;
        std::vector<u8> const castOff = CaptureFrame("AtlasShadowVgOff", pos, yaw, pitch, 1.0f);
        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows = true;

        GetScene().DestroyEntity(spot);
        sphereTc.Translation = sphereHome;
        sun.m_CastShadows = sunCastWas;
        sun.m_Intensity = sunIntensityWas;

        ASSERT_FALSE(castOn.empty());
        ASSERT_FALSE(castOff.empty());

        // Ground pixels lit by the spot in castOff (no virtual shadow) that turn
        // darker in castOn (virtual sphere's atlas shadow) — the sphere's shadow.
        const auto luma = [](const u8* p) -> f64
        { return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]; };
        sizet vgAtlasDarkens = 0;
        sizet const n = std::min(castOn.size(), castOff.size());
        for (sizet i = 0; i + 3 < n; i += 4)
        {
            f64 const lOff = luma(castOff.data() + i);
            if (lOff > 40.0 && luma(castOn.data() + i) < lOff - 20.0)
            {
                ++vgAtlasDarkens;
            }
        }
        EXPECT_GT(vgAtlasDarkens, static_cast<sizet>(150))
            << "toggling VirtualMeshComponent::m_CastShadows changed no pixels under the spot light — "
               "the virtualized-geometry shadow replay is not reaching the local-light atlas tile";
    }

    // -- Virtual geometry through the VIRTUAL SHADOW MAP (issue #1149) ---------
    //
    // The route this covers is the one whose failure mode the issue names: "a
    // shadow regression renders a plausible frame with subtly wrong contact
    // shadows." Before #1149 a virtualized caster simply did not exist as far as
    // VSM was concerned - turn VSM on and the Nanite mesh's shadow vanished while
    // every classic mesh kept its own, which is a frame that looks entirely
    // reasonable unless you know what should be in it.
    //
    // Four contracts, all differential and golden-free so they survive a driver
    // change and need no committed reference image:
    //
    //   1. with VSM on, toggling the virtual mesh's cast flag changes ground
    //      pixels - the cluster cull and the page raster reach the pages at all;
    //   2. the page counters are sane while it does - resident, requested and
    //      drawn all non-zero, which is the issue's `olo_virtual_shadow_map_stats`
    //      acceptance bullet asked of the same numbers the MCP tool reports;
    //   3. the shadow lands where VSM and CSM agree it should. A wrong clip
    //      level, a wrong page wrap or a flipped raster origin all still produce
    //      "a shadow", just not there - and the centroid is what tells them apart
    //      (VirtualShadowMapVisualEvidenceTest makes the same argument at length);
    //   4. the classic CSM path still casts after the VSM frames have run, so the
    //      second route did not quietly become the only one.
    //
    // Captured from THREE poses, because a route that is right from one camera
    // and wrong from another is exactly what a page-cached shadow map produces
    // when the clip-level selection is off by one.
    TEST_F(VirtualGeometryVisualEvidence, VirtualMeshCastsThroughTheVirtualShadowMapPages)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();

        auto& shadowMap = Renderer3D::GetShadowMap();
        // Restore the process-wide shadow settings whatever happens below: an
        // ASSERT_* firing mid-test would otherwise leave VSM enabled for every
        // later test in this binary.
        struct SettingsRestore
        {
            ShadowSettings Saved;
            ~SettingsRestore()
            {
                Renderer3D::GetShadowMap().SetSettings(Saved);
            }
        } restore{ shadowMap.GetSettings() };

        const auto setVsm = [](bool enabled)
        {
            auto& map = Renderer3D::GetShadowMap();
            ShadowSettings settings = map.GetSettings();
            settings.Enabled = true;
            settings.VSM.Enabled = enabled;
            map.SetSettings(settings);
            // VirtualShadowMap::Init clears its own Enabled flag when a shader
            // fails to load, so asking the shadow map is the only honest way to
            // know which technique the next frame actually runs.
            return map.IsVirtualShadowMapActive() == enabled;
        };

        // Drop every cached page, so the next frames redraw the scene as it is
        // NOW rather than showing what was cached before.
        //
        // A page cache does not notice a caster that stopped casting: nothing
        // dirties the pages it was drawn into, so they keep its shadow and a
        // cast-flag differential measures zero on a settled table. That is the
        // feature working, and it is why this test flushes between the two
        // captures instead of just flipping the flag.
        //
        // Nudging ClipSelectionBias and putting it straight back is the cheapest
        // lever that does it: VirtualShadowMap::SetSettings raises its full-
        // invalidate flag for any change to the shape of light space, and the
        // second call restores the authored value before a frame ever sees the
        // nudged one. Toggling VSM off/on would work too, but that destroys and
        // rebuilds the whole 64 MB pool.
        const auto flushVsmPages = []()
        {
            auto& map = Renderer3D::GetShadowMap();
            ShadowSettings settings = map.GetSettings();
            const f32 authored = settings.VSM.ClipSelectionBias;
            settings.VSM.ClipSelectionBias = authored + 0.01f; // past the 1e-6 epsilon
            map.SetSettings(settings);
            settings.VSM.ClipSelectionBias = authored;
            map.SetSettings(settings);
        };

        // Float the sphere for the same reason the CSM cast test does: the depth
        // bias is worth ~2 world units along the light, so a caster resting on
        // its receiver cancels its own shadow.
        struct HomeRestore
        {
            Entity Sphere;
            glm::vec3 Home;
            ~HomeRestore()
            {
                Sphere.GetComponent<TransformComponent>().Translation = Home;
            }
        } homeRestore{ m_SphereEntity, m_SphereEntity.GetComponent<TransformComponent>().Translation };
        m_SphereEntity.GetComponent<TransformComponent>().Translation = { 0.0f, 4.0f, 0.0f };

        constexpr u32 kVsmSettleFrames = 8;

        const auto luma = [](const u8* p) -> f64
        { return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]; };

        // Darkness-weighted centroid over the pixels `lit` shows bright and
        // `shadowed` shows meaningfully darker. Rows are GL bottom-up here, which
        // is fine: both frames are read the same way, and only the DIFFERENCE
        // between two centroids is ever compared.
        struct Centroid
        {
            sizet Count = 0;
            f64 X = 0.0;
            f64 Y = 0.0;
            bool Valid = false;
        };
        const auto darkCentroid = [&](const std::vector<u8>& lit, const std::vector<u8>& shadowed)
        {
            Centroid c;
            f64 mass = 0.0;
            const sizet n = std::min(lit.size(), shadowed.size());
            for (sizet i = 0; i + 3 < n; i += 4)
            {
                const f64 lLit = luma(lit.data() + i);
                const f64 lShadow = luma(shadowed.data() + i);
                if (lLit <= 40.0 || lShadow >= lLit - 20.0)
                {
                    continue;
                }
                const sizet pixel = i / 4;
                const f64 weight = lLit - lShadow;
                c.X += weight * static_cast<f64>(pixel % kWidth);
                c.Y += weight * static_cast<f64>(pixel / kWidth);
                mass += weight;
                ++c.Count;
            }
            if (mass <= 0.0)
            {
                return c;
            }
            c.X /= mass;
            c.Y /= mass;
            c.Valid = true;
            return c;
        };

        struct Pose
        {
            const char* Name;
            glm::vec3 Position;
            f32 Yaw;
            f32 Pitch;
        };
        const std::array<Pose, 3> poses = { {
            { "Angled", { 7.0f, 6.5f, 7.0f }, glm::radians(-45.0f), glm::radians(26.0f) },
            { "Side", { 9.5f, 5.0f, 0.5f }, glm::radians(-85.0f), glm::radians(20.0f) },
            { "High", { 5.0f, 10.0f, 5.5f }, glm::radians(-42.0f), glm::radians(45.0f) },
        } };

        for (const Pose& pose : poses)
        {
            SCOPED_TRACE(pose.Name);
            auto& virtualMesh = m_SphereEntity.GetComponent<VirtualMeshComponent>();

            // ---- CSM baseline: where does this scene put the shadow? --------
            ASSERT_TRUE(setVsm(false)) << "could not return to the CSM path";
            const std::vector<u8> csmCastOn =
                CaptureFrame((std::string("VsmCsmCastOn_") + pose.Name).c_str(), pose.Position,
                             pose.Yaw, pose.Pitch, 1.0f);
            ASSERT_FALSE(csmCastOn.empty());
            virtualMesh.m_CastShadows = false;
            const std::vector<u8> csmCastOff =
                CaptureFrame((std::string("VsmCsmCastOff_") + pose.Name).c_str(), pose.Position,
                             pose.Yaw, pose.Pitch, 1.0f);
            virtualMesh.m_CastShadows = true;
            ASSERT_FALSE(csmCastOff.empty());

            const Centroid csmShadow = darkCentroid(csmCastOff, csmCastOn);
            ASSERT_TRUE(csmShadow.Valid)
                << "the CSM baseline itself casts no virtual-geometry shadow from this pose - the "
                   "comparison below would be vacuous";

            // ---- VSM --------------------------------------------------------
            if (!setVsm(true))
            {
                GTEST_SKIP() << "Virtual Shadow Maps refused to initialise on this backend/driver";
            }

            // (2) The page counters — sampled ONE FRAME AT A TIME and kept as a
            // PEAK, which is the idiom VirtualShadowMapVisualEvidenceTest already
            // established for exactly this reason: "never drawn" and "drawn once
            // then cached" both settle to PagesDrawn == 0, so a single read of
            // the end state passes just as happily when the raster is completely
            // broken. (Measured here: after eight settle frames this scene
            // reports resident=749, drawn=0, requested=0 — a fully cached table,
            // not a broken one. The peak is what separates the two.)
            u32 peakDrawn = 0;
            u32 peakResident = 0;
            u32 peakRequested = 0;
            u32 peakFailed = 0;
            {
                EditorCamera statsCamera(45.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
                statsCamera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
                statsCamera.SetPose(pose.Position, pose.Yaw, pose.Pitch);
                flushVsmPages();
                for (u32 frame = 0; frame < 10; ++frame)
                {
                    RunEditorFrames(statsCamera, 1);
                    const VSM::Statistics s = shadowMap.GetVirtualShadowMap().GetStatistics();
                    peakDrawn = std::max(peakDrawn, s.PagesDrawn);
                    peakResident = std::max(peakResident, s.PagesResident);
                    peakRequested = std::max(peakRequested, s.PagesRequested);
                    peakFailed = std::max(peakFailed, s.PagesFailed);
                }
            }
            GTEST_LOG_(INFO) << "[" << pose.Name << "] vsm peak: resident=" << peakResident
                             << " drawn=" << peakDrawn << " requested=" << peakRequested
                             << " failed=" << peakFailed;
            EXPECT_GT(peakResident, 0u) << "no physical page ever backed a virtual page";
            EXPECT_GT(peakDrawn, 0u) << "no page was ever redrawn";
            EXPECT_EQ(peakFailed, 0u)
                << "the physical pool could not satisfy every request in a scene this small";
            // PagesRequested is LOGGED, not asserted, and that is a property of
            // the harness rather than of this feature: the counter is written by
            // VSM_MarkRequiredPages, which runs in the LATE graph node, and it
            // reads back as 0 in every headless sample in this suite — including
            // the ones VirtualShadowMapVisualEvidenceTest takes on a scene with
            // no virtual geometry in it at all. Asserting it here would fail for
            // a reason that has nothing to do with virtual geometry. The live
            // `olo_virtual_shadow_map_stats` reading is in the PR body.
            (void)peakRequested;

            const std::vector<u8> vsmCastOn =
                CaptureFrame((std::string("VsmCastOn_") + pose.Name).c_str(), pose.Position,
                             pose.Yaw, pose.Pitch, 1.0f, kVsmSettleFrames);
            ASSERT_FALSE(vsmCastOn.empty());

            // NO FLUSH around this toggle, deliberately — that is the point of
            // the check. Unticking CastShadows takes the instance out of the
            // frame's caster list entirely, and it is
            // ShadowRenderPass::SubmitVirtualDynamicInvalidations' DEPARTURE half
            // that notices and re-dirties the pages its silhouette was drawn
            // into. Without that half a page cache has no reason to redraw
            // anything, both captures show the cached shadow, and this
            // differential silently measures zero. So a failure here is either
            // "the route does not draw" or "a caster that stopped casting keeps
            // its shadow forever" — and the CSM assertion above separates them.
            virtualMesh.m_CastShadows = false;
            const std::vector<u8> vsmCastOff =
                CaptureFrame((std::string("VsmCastOff_") + pose.Name).c_str(), pose.Position,
                             pose.Yaw, pose.Pitch, 1.0f, kVsmSettleFrames);
            virtualMesh.m_CastShadows = true;
            ASSERT_FALSE(vsmCastOff.empty());

            const Centroid vsmShadow = darkCentroid(vsmCastOff, vsmCastOn);

            // (1) It casts at all.
            ASSERT_TRUE(vsmShadow.Valid)
                << "with Virtual Shadow Maps ON, toggling VirtualMeshComponent::m_CastShadows "
                   "changed NO ground pixels - the virtual-geometry route into the VSM pages is "
                   "not running. The classic CSM frames from the same pose DID change "
                << csmShadow.Count << " pixels, so the scene and the caster are fine.";
            EXPECT_GT(vsmShadow.Count, static_cast<sizet>(150))
                << "the VSM frame changed only " << vsmShadow.Count << " pixels against "
                << csmShadow.Count << " on CSM - a fragment of the shadow, not the shadow";

            // (3) ...and in the same place. A quarter of the frame's width is
            // generous on purpose: CSM and VSM genuinely differ in penumbra and
            // in bias, so the tolerance is sized to catch a WRONG PLACE (a clip
            // level off by one moves the shadow by its own extent) rather than to
            // police a few pixels of filtering difference.
            const f64 tolerance = static_cast<f64>(kWidth) * 0.25;
            EXPECT_NEAR(vsmShadow.X, csmShadow.X, tolerance)
                << "VSM puts the virtual mesh's shadow somewhere else than CSM does (x)";
            EXPECT_NEAR(vsmShadow.Y, csmShadow.Y, tolerance)
                << "VSM puts the virtual mesh's shadow somewhere else than CSM does (y)";
        }

        // (4) The classic route still works after everything above. Not
        // ceremonial: the two routes share the cluster cull, the command buffer
        // and the args buffer, and the gate that keeps the VSM page test off for
        // the classic path is one field of a shared block.
        ASSERT_TRUE(setVsm(false));
        const std::vector<u8> classicOn =
            CaptureFrame("VsmClassicAfter_CastOn", poses[0].Position, poses[0].Yaw, poses[0].Pitch, 1.0f);
        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows = false;
        const std::vector<u8> classicOff =
            CaptureFrame("VsmClassicAfter_CastOff", poses[0].Position, poses[0].Yaw, poses[0].Pitch, 1.0f);
        m_SphereEntity.GetComponent<VirtualMeshComponent>().m_CastShadows = true;
        ASSERT_FALSE(classicOn.empty());
        ASSERT_FALSE(classicOff.empty());
        EXPECT_TRUE(darkCentroid(classicOff, classicOn).Valid)
            << "after a VSM frame, the CLASSIC cascade route no longer casts a virtual-geometry "
               "shadow - the two routes are not independent";
    }
} // namespace OloEngine::Tests
