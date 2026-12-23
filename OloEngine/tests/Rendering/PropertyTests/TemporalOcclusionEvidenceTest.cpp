// OLO_TEST_LAYER: L8
// =============================================================================
// TemporalOcclusionEvidenceTest.cpp — RendererSettings::OcclusionCullingEnabled
// hides what is hidden and nothing else (issue #1935).
//
// THE BUG. An object got a query only while the previous frame had issued one,
// so the first query was never issued and the setting did nothing. Behind that
// sat five more, each of which this scene would show:
//   * the proxy boxes were tested ahead of the colour draws, against a cleared
//     depth buffer unless a depth prepass had run: everything passed;
//   * a frame in which an occluded object was not tested read as "visible", so
//     a hidden object was drawn every other frame;
//   * every submesh draw of an entity began the entity's query again;
//   * from inside its box an object's proxy is behind everything: hidden;
//   * an answer the GPU delivered later than the next frame was dropped.
//
// THE SCENE. A wall; six cubes and a multi-mesh ModelComponent behind it; a cube
// in front of it; and a two-sided room around everything, the camera included.
// Culling must remove exactly the hidden draws, every frame, without changing a
// pixel, and give them back when the wall goes.
//
// A second and a third test cover what a box cannot answer for: a draw without a
// depth test, vertices a morph moved out of the rest bounds, and two meshes of one
// entity with the camera between them. A fourth asks the same of the other
// occlusion culling, the Hi-Z pyramid, which had the first fault too. The last
// runs the scene in a multisampled G-Buffer, which the boxes are drawn into.
//
// Evidence: OloEditor/assets/tests/visual/TemporalOcclusion_<Backend>_<Path>_*.png
// Runs in the --olo-rhi=vulkan process too. The rule itself is CPU-tested in
// OcclusionStateTest.cpp. SKIPs cleanly without a GPU context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 256;
        // Occlusion answers arrive when the GPU gets to them, and an occluded
        // object is re-tested every kOcclusionRetestInterval frames. A bound for
        // "within a few frames", not a measurement.
        constexpr u32 kSettleFrames = 40;
        constexpr const char* kModelPath = "SandboxProject/Assets/Models/KenneyVehicles/ship-small-hull.glb";
        constexpr glm::vec3 kWallInFront{ 0.0f, 0.0f, 2.0f };
        constexpr glm::vec3 kWallBehind{ 0.0f, 0.0f, -25.0f };

        [[nodiscard]] const char* PathName(RenderingPath path)
        {
            switch (path)
            {
                case RenderingPath::Forward:
                    return "Forward";
                case RenderingPath::ForwardPlus:
                    return "ForwardPlus";
                case RenderingPath::Deferred:
                    return "Deferred";
                default:
                    return "Other";
            }
        }

        void WriteEvidence(const std::string& name, const std::vector<u8>& rgba)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file = (dir / (name + ".png")).string();
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, rgba.data(),
                                       static_cast<int>(kSize) * 4),
                      0)
                << "could not write " << file;
        }

        [[nodiscard]] u32 ChangedPixels(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            if (a.size() != b.size())
                return kSize * kSize;
            u32 changed = 0;
            for (sizet i = 0; i + 3u < a.size(); i += 4u)
            {
                int delta = 0;
                for (sizet channel = 0; channel < 3u; ++channel)
                    delta = std::max(delta, std::abs(static_cast<int>(a[i + channel]) - static_cast<int>(b[i + channel])));
                changed += delta > 2 ? 1u : 0u;
            }
            return changed;
        }
    } // namespace

    class TemporalOcclusionEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            Scene& scene = GetScene();
            m_Camera = scene.CreateEntity("Camera");
            Entity camera = m_Camera;
            camera.GetComponent<TransformComponent>().Translation = { 0.0f, 0.0f, 10.0f };
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);

            Entity sun = scene.CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-0.4f, -0.6f, -0.7f));
            light.m_Intensity = 2.5f;
            light.m_CastShadows = false; // the room would shut the sun out

            m_Cube = MeshPrimitives::CreateCube()->GetMeshSource();
            // Two-sided, and the camera is inside it: its proxy box is behind
            // every surface of the frame.
            Entity room = AddCube("Room", glm::vec3(0.0f), glm::vec3(70.0f), glm::vec3(0.3f, 0.45f, 0.6f));
            room.GetComponent<MaterialComponent>().m_Material.SetFlag(MaterialFlag::TwoSided, true);

            m_Wall = AddCube("Wall", kWallInFront, glm::vec3(5.0f, 5.0f, 0.5f), glm::vec3(0.6f, 0.6f, 0.55f));
            m_InFront = AddCube("InFront", glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.6f), glm::vec3(0.9f, 0.2f, 0.1f));
            for (i32 i = 0; i < 6; ++i)
            {
                AddCube("Hidden", glm::vec3(-1.5f + (1.5f * static_cast<f32>(i % 3)), i < 3 ? -0.9f : 0.9f, -6.0f),
                        glm::vec3(0.6f), glm::vec3(0.2f, 0.8f, 0.2f));
            }

            const Ref<Model> model = Ref<Model>::Create(std::string(kModelPath));
            ASSERT_TRUE(model && model->GetMeshCount() > 1)
                << "'" << kModelPath << "' did not load as a multi-mesh model; the test binary runs from the repo root";
            Entity ship = scene.CreateEntity("HiddenModel");
            auto& transform = ship.GetComponent<TransformComponent>();
            transform.Translation = { 0.0f, 0.0f, -10.0f };
            transform.Scale = glm::vec3(1.5f / std::max(model->GetBoundingSphere().Radius, 0.001f));
            ship.AddComponent<ModelComponent>(model, std::string(kModelPath));
            m_HiddenDraws = 6u + static_cast<u32>(model->GetMeshCount());

            auto& post = Renderer3D::GetPostProcessSettings();
            post.TAAEnabled = false; // two frames of one state must be one image
            EnableRendering(kSize, kSize);
        }

        Entity AddCube(const char* name, const glm::vec3& position, const glm::vec3& scale, const glm::vec3& colour)
        {
            Entity cube = GetScene().CreateEntity(name);
            auto& transform = cube.GetComponent<TransformComponent>();
            transform.Translation = position;
            transform.Scale = scale;
            auto& mesh = cube.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            mesh.m_MeshSource = m_Cube;
            cube.AddComponent<MaterialComponent>().m_Material.SetBaseColorFactor(glm::vec4(colour, 1.0f));
            return cube;
        }

        // A cube source of its own, scaled and then moved.
        [[nodiscard]] static Ref<MeshSource> CubeSource(f32 scale, const glm::vec3& offset)
        {
            const Ref<MeshSource> cube = MeshPrimitives::CreateCube()->GetMeshSource();
            TArray<Vertex> vertices = cube->GetVertices();
            TArray<u32> indices = cube->GetIndices();
            for (Vertex& vertex : vertices)
                vertex.Position = vertex.Position * scale + offset;
            Submesh whole;
            whole.m_IndexCount = static_cast<u32>(indices.Num());
            whole.m_VertexCount = static_cast<u32>(vertices.Num());
            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            source->AddSubmesh(whole);
            source->Build();
            return source;
        }

        // From a frame without culling: exactly the hidden draws go, for a dozen
        // frames, and the picture stays. Leaves culling off.
        void ExpectOnlyTheHiddenDrawsCulled(const std::string& evidence)
        {
            SetOcclusion(false);
            RunFrames(8);
            ASSERT_EQ(Renderer3D::GetStats().CulledMeshes, 0u) << "the premise: nothing else culls a draw of this scene";
            const std::vector<u8> off = Read();
            SetOcclusion(true);
            RunFrames(kSettleFrames);
            for (u32 frame = 0; frame < 12u; ++frame)
            {
                RunFrames(1);
                EXPECT_EQ(Renderer3D::GetStats().CulledMeshes, m_HiddenDraws)
                    << "frame " << frame << ": more means a draw its box could not answer for was culled";
            }
            const std::vector<u8> on = Read();
            WriteEvidence(evidence, on);
            EXPECT_EQ(ChangedPixels(off, on), 0u) << "culling changed the picture";
            SetOcclusion(false);
        }

        static void SetOcclusion(bool on)
        {
            Renderer3D::GetRendererSettings().OcclusionCullingEnabled = on;
            Renderer3D::ApplyRendererSettings();
        }

        // Frames rendered until exactly `wanted` draws are culled, or the bound.
        [[nodiscard]] u32 RunUntilCulled(u32 wanted)
        {
            for (u32 frame = 1; frame <= kSettleFrames; ++frame)
            {
                RunFrames(1);
                if (Renderer3D::GetStats().CulledMeshes == wanted)
                    return frame;
            }
            return kSettleFrames + 1u;
        }

        [[nodiscard]] std::vector<u8> Read()
        {
            std::vector<u8> pixels;
            u32 w = 0;
            u32 h = 0;
            EXPECT_TRUE(ReadbackComposite(pixels, w, h));
            EXPECT_EQ(w, kSize);
            return pixels;
        }

        Ref<MeshSource> m_Cube;
        Entity m_Camera;
        Entity m_Wall;
        Entity m_InFront;
        u32 m_HiddenDraws = 0;
    };

    TEST_P(TemporalOcclusionEvidence, HiddenDrawsAreCulledEveryFrameAndComeBackWhenTheWallGoes)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string cell = std::string(TestRenderBackend::EvidenceName("TemporalOcclusion")) + PathName(GetParam());
        Renderer3D::GetRendererSettings().Path = GetParam();
        SetOcclusion(false);

        RunFrames(8);
        ASSERT_EQ(Renderer3D::GetStats().CulledMeshes, 0u) << "the premise: every draw is inside the frustum";
        const std::vector<u8> wallOff = Read();
        RunFrames(1);
        ASSERT_EQ(ChangedPixels(wallOff, Read()), 0u) << "the control: two frames of one state differ";

        SetOcclusion(true);
        const u32 hiddenAfter = RunUntilCulled(m_HiddenDraws);
        ASSERT_LE(hiddenAfter, kSettleFrames)
            << "culled " << Renderer3D::GetStats().CulledMeshes << " draws, wanted the " << m_HiddenDraws
            << " behind the wall. 0 means no query was issued or every box passed; more means visible geometry was culled";

        // Every frame from here on, across several re-tests.
        for (u32 frame = 0; frame < 12u; ++frame)
        {
            RunFrames(1);
            ASSERT_EQ(Renderer3D::GetStats().CulledMeshes, m_HiddenDraws) << "frame " << frame << " after they were hidden";
        }
        const std::vector<u8> wallOn = Read();
        WriteEvidence(cell + "_Wall", wallOn);
        EXPECT_EQ(ChangedPixels(wallOff, wallOn), 0u) << "culling hidden draws changed the picture";

        m_Wall.GetComponent<TransformComponent>().Translation = kWallBehind;
        const u32 shownAfter = RunUntilCulled(0u);
        EXPECT_LE(shownAfter, kSettleFrames) << Renderer3D::GetStats().CulledMeshes << " draws stayed hidden with no wall";
        RunFrames(4);
        const std::vector<u8> openOn = Read();
        WriteEvidence(cell + "_Open", openOn);

        SetOcclusion(false);
        RunFrames(4);
        const std::vector<u8> openOff = Read();
        EXPECT_EQ(ChangedPixels(openOff, openOn), 0u) << "with the wall gone, culling still changes the picture";
        EXPECT_GT(ChangedPixels(openOff, wallOff), 500u) << "the hidden geometry never shows: the scene proves nothing";
        std::cout << "[ occlusion ] " << cell << ": hidden after " << hiddenAfter << " frame(s), back after " << shownAfter
                  << '\n';
    }

    TEST_P(TemporalOcclusionEvidence, DrawsTheirBoxCannotAnswerForStay)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string cell = std::string(TestRenderBackend::EvidenceName("TemporalOcclusion")) + PathName(GetParam());
        Renderer3D::GetRendererSettings().Path = GetParam();

        // Behind the wall, and drawn through it.
        Entity seeThrough = AddCube("SeeThrough", glm::vec3(1.2f, 0.0f, -3.0f), glm::vec3(0.8f), glm::vec3(0.9f, 0.1f, 0.8f));
        seeThrough.GetComponent<MaterialComponent>().m_Material.SetFlag(MaterialFlag::DepthTest, false);

        // At rest behind the wall; a morph write then stretches it to y = 8, past the
        // wall's edge. As Scene's morph pass does it: vertices, buffer, note.
        Entity stretched = AddCube("Stretched", glm::vec3(-1.0f, 0.0f, -2.0f), glm::vec3(1.0f), glm::vec3(0.95f, 0.7f, 0.1f));
        const Ref<MeshSource> source = CubeSource(1.0f, glm::vec3(0.0f));
        stretched.GetComponent<MeshComponent>().m_MeshSource = source;
        Ref<MeshSource> written = source;
        TArray<Vertex>& vertices = written->GetVertices();
        for (Vertex& vertex : vertices)
        {
            if (vertex.Position.y > 0.0f)
                vertex.Position.y = 8.0f;
        }
        Ref<VertexBuffer> buffer = written->GetVertexBuffer();
        buffer->SetData({ vertices.GetData(), static_cast<u32>(vertices.Num() * sizeof(Vertex)) });
        written->NoteMorphWrite();

        ExpectOnlyTheHiddenDrawsCulled(cell + "_NoAnswer");
    }

    // One entity, a mesh ahead of the camera and the others far behind it. Each box
    // is testable; their union holds the camera, and through a narrow field of view
    // the union's far face is all there is of it, behind the wall.
    TEST_P(TemporalOcclusionEvidence, MeshesOnBothSidesOfTheCameraStay)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string cell = std::string(TestRenderBackend::EvidenceName("TemporalOcclusion")) + PathName(GetParam());
        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = GetParam();
        const bool savedFrustumCulling = settings.FrustumCullingEnabled;
        settings.FrustumCullingEnabled = false; // it would drop the meshes behind, and the union with them

        GetScene().DestroyEntity(m_InFront);
        m_Camera.GetComponent<CameraComponent>().Camera.SetPerspectiveVerticalFOV(glm::radians(8.0f));
        const Ref<Model> around = Ref<Model>::Create(std::string(kModelPath));
        ASSERT_TRUE(around && around->GetMeshCount() > 1);
        const Ref<MeshSource> ahead = CubeSource(0.6f, glm::vec3(0.0f, 0.0f, 5.0f));
        const Ref<MeshSource> behind = CubeSource(0.6f, glm::vec3(0.0f, 0.0f, 75.0f));
        for (sizet i = 0; i < around->GetMeshes().size(); ++i)
        {
            Ref<Mesh> mesh = around->GetMeshes()[i];
            mesh->SetMeshSource(i == 0 ? ahead : behind);
        }
        GetScene().CreateEntity("Around").AddComponent<ModelComponent>(around, std::string(kModelPath));

        ExpectOnlyTheHiddenDrawsCulled(cell + "_Around");

        settings.FrustumCullingEnabled = savedFrustumCulling;
        Renderer3D::ApplyRendererSettings();
    }

    // More instances than the GPU cull's threshold, behind the wall and drawn
    // through it: the pyramid holds the wall, and would reject every one.
    TEST_P(TemporalOcclusionEvidence, AnInstancedBatchWithoutADepthTestIsNotCulledByThePyramid)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct HZBRestore
        {
            bool m_Saved = Renderer3D::IsHZBOcclusionCullingEnabled();
            ~HZBRestore()
            {
                Renderer3D::EnableHZBOcclusionCulling(m_Saved);
                Renderer3D::SetHZBOcclusionDepthBias(0.0f);
            }
        } const restore;
        const std::string cell = std::string(TestRenderBackend::EvidenceName("TemporalOcclusion")) + PathName(GetParam());
        Renderer3D::GetRendererSettings().Path = GetParam();
        SetOcclusion(false);
        Renderer3D::EnableHZBOcclusionCulling(false);
        RunFrames(8);
        const std::vector<u8> without = Read();

        constexpr u32 kSide = 36;
        static_assert(kSide * kSide > 1024u, "below the threshold the batch never reaches the GPU cull");
        Entity field = GetScene().CreateEntity("SeeThroughField");
        auto& instanced = field.AddComponent<InstancedMeshComponent>();
        instanced.MeshSource = m_Cube;
        instanced.CastShadows = false;
        for (u32 i = 0; i < kSide * kSide; ++i)
        {
            const glm::vec3 position(-1.75f + (0.1f * static_cast<f32>(i % kSide)), -1.75f + (0.1f * static_cast<f32>(i / kSide)), -3.0f);
            InstanceData instance;
            instance.Transform = glm::scale(glm::translate(glm::mat4(1.0f), position), glm::vec3(0.06f));
            instance.PrevTransform = instance.Transform;
            instanced.Instances.Add(instance);
        }
        auto& material = field.AddComponent<MaterialComponent>().m_Material;
        material.SetBaseColorFactor(glm::vec4(0.9f, 0.1f, 0.8f, 1.0f));
        material.SetFlag(MaterialFlag::DepthTest, false);

        RunFrames(8);
        const std::vector<u8> off = Read();
        ASSERT_GT(ChangedPixels(without, off), 500u) << "the premise: the batch shows through the wall";

        Renderer3D::EnableHZBOcclusionCulling(true);
        RunFrames(8);
        const std::vector<u8> on = Read();
        WriteEvidence(cell + "_Pyramid", on);
        EXPECT_EQ(ChangedPixels(off, on), 0u) << "the pyramid culled instances that show through what hides them";

        // The control: the pyramid does reach this batch. With a depth test, in
        // front of the wall and with a bias that calls everything hidden, it goes.
        // Without the occlusion kernel or a usable pyramid it would stay.
        material.SetFlag(MaterialFlag::DepthTest, true);
        for (InstanceData& instance : instanced.Instances)
        {
            instance.Transform[3].z = 3.5f;
            instance.PrevTransform = instance.Transform;
        }
        instanced.InvalidateMergedCache();
        RunFrames(8);
        const std::vector<u8> inFront = Read();
        ASSERT_GT(ChangedPixels(without, inFront), 500u) << "the premise: the batch is visible in front of the wall";
        Renderer3D::SetHZBOcclusionDepthBias(-1.0f);
        RunFrames(8);
        EXPECT_EQ(ChangedPixels(without, Read()), 0u) << "the pyramid never culled this batch, so the check above proves nothing";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, TemporalOcclusionEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus,
                                               RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });

    // Deferred is the only path with a multisampled target.
    class TemporalOcclusionMsaaEvidence : public TemporalOcclusionEvidence
    {
    };

    TEST_P(TemporalOcclusionMsaaEvidence, HiddenDrawsAreCulledInAMultisampledGBuffer)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (Renderer3D::GetMaxMSAASamples() < 4u)
            GTEST_SKIP() << "the device has no 4x targets";
        const std::string cell = std::string(TestRenderBackend::EvidenceName("TemporalOcclusion")) + PathName(GetParam());
        Renderer3D::GetRendererSettings().Path = GetParam();
        Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 4;

        ExpectOnlyTheHiddenDrawsCulled(cell + "_Msaa4");

        const auto* scene = static_cast<const SceneRenderPass*>(
            Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
        ASSERT_TRUE(scene && scene->GetGBuffer());
        EXPECT_EQ(scene->GetGBuffer()->GetSampleCount(), 4u) << "the scene was not rendered multisampled";
    }

    INSTANTIATE_TEST_SUITE_P(DeferredOnly, TemporalOcclusionMsaaEvidence, ::testing::Values(RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
