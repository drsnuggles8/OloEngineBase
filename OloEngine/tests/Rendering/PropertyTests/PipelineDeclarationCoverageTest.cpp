#include "OloEnginePCH.h"

// OLO_TEST_LAYER: integration
// =============================================================================
// PipelineDeclarationCoverageTest: pipelines requested from pass declarations
// (issue #1669) and the skip-while-compiling gate built on them (issue #1651).
//
// A render pass declares, in its Setup(), every pipeline it draws with, and the
// Vulkan precache requests those keys from the declaration alone. These cases
// are the acceptance numbers, each on a real frame of the real pipeline:
//
//   * ColdStart: a first session with NO manifest (RestartColdForTesting with
//     an empty one, which also drops every created pipeline) draws nothing
//     nobody requested and nothing no pass declared, on Forward, Forward+ and
//     Deferred, under CSM and VSM. Before #1669 the same render created every
//     pipeline at its first draw.
//   * ConfigurationChange: from a cold baseline, each change of configuration
//     (MSAA, the path, upscaling, OIT, VSM, a quality tier) is drawn with no
//     never-requested pipeline in its FIRST frame.
//   * NewContent: a material whose shader did not exist when the session
//     started (a compiled shader graph, assigned the way a custom shader is)
//     is requested when its draw is submitted.
//   * The negative control: with the scene pass's declarations suppressed, the
//     same new material IS an undeclared draw, and it is named by pass and
//     shader. PipelineDeclarationCheck fails any other test that does this.
//   * SkipWhileCompiling: under the packaged runtime's policy a mesh component
//     whose pipeline is still compiling is absent WHOLE (both of its
//     submeshes, and its shadow) and nothing is created on the draw thread;
//     once the pipeline exists it appears, and every skipped frame was
//     counted. Under the editor's policy the same component is drawn in its
//     first frame, by a counted synchronous creation. PNG evidence of each
//     stage goes to assets/tests/visual/.
//   * SceneOpenedAhead (#1886): the routes NoteScenePipelineContent notes for
//     a scene being opened are the keys its terrain, water and foliage draws
//     use. Noted and created ahead, the frames that first draw them create
//     nothing; not noted (the negative control), the same frames create their
//     pipelines on the draw thread. This is what lets the packaged runtime's
//     scene pipeline gate hold the loading screen for exactly those pipelines.
//
// Vulkan only: OpenGL has no pipeline objects. Every case skips in the GL
// process, saying so. The cases that restart the session cold run on a
// HARDWARE device only (ctest OloEngine-Tests_VulkanPipelineDeclarations): a
// software ICD compiles each pipeline at its first draw, and a cold restart
// makes every later suite in the process pay that again. The negative control
// and the skip gate restart nothing and run on lavapipe too.
// =============================================================================

#include "PipelineDeclarationCheck.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"
#include "OloEngine/Renderer/PipelineManifest.h"
#include "OloEngine/Renderer/PipelineReadiness.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderGraph/ShaderGraph.h"
#include "OloEngine/Renderer/ShaderGraph/ShaderGraphAsset.h"
#include "OloEngine/Renderer/ShaderGraph/ShaderGraphCompiler.h"
#include "OloEngine/Renderer/ShaderGraph/ShaderGraphNode.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ScenePipelineContent.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"
#include "Platform/Vulkan/VulkanPipelinePrecache.h"
#endif

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 256;
        constexpr u32 kSettleFrames = 4;

        // The camera looks straight down from kCameraHeight with a 60 degree
        // field of view; +X is to the right of the frame and every probe sits
        // on the frame's horizontal midline (world z = 0). The sun travels
        // along (1, -1, 0), so a unit box standing on the ground drops its
        // shadow on the unit of ground to its +X side.
        constexpr f32 kCameraHeight = 10.0f;
        constexpr f32 kBoxSize = 1.0f;

        // The newcomer is ONE mesh component with two submeshes: a box drawn
        // with the engine's standard material (its pipeline exists long before
        // the newcomer does) and a box drawn with a shader that is new.
        constexpr f32 kStandardPartX = -3.0f;
        constexpr f32 kNewPartX = -0.5f;
        // A separate entity that is there from the start: its presence in
        // every capture is what says the rest of the frame was drawn.
        constexpr f32 kResidentX = 3.0f;

        [[nodiscard]] const char* PathName(const RenderingPath path)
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

        // Where a point (x, kBoxSize, 0) on a box's top face lands on the
        // ground plane as the camera sees it.
        [[nodiscard]] f32 TopFaceX(const f32 worldX)
        {
            return worldX * kCameraHeight / (kCameraHeight - kBoxSize);
        }

        struct Rgb
        {
            f32 R = 0.0f;
            f32 G = 0.0f;
            f32 B = 0.0f;
        };

        // Mean 8-bit colour of a square on the frame's horizontal midline,
        // centred on the ground point (groundX, 0, 0).
        [[nodiscard]] Rgb ProbeAt(const std::vector<u8>& rgba, const f32 groundX)
        {
            const f32 halfWidth = kCameraHeight * std::tan(glm::radians(30.0f));
            const auto cx = static_cast<u32>((0.5f + 0.5f * groundX / halfWidth) * static_cast<f32>(kSize));
            const u32 cy = kSize / 2u;
            constexpr u32 kHalfExtent = 5; // 0.23 world units either side at the ground
            f64 sum[3] = { 0.0, 0.0, 0.0 };
            u32 count = 0;
            for (u32 y = cy - kHalfExtent; y < cy + kHalfExtent; ++y)
            {
                for (u32 x = cx - kHalfExtent; x < cx + kHalfExtent; ++x)
                {
                    const sizet at = (static_cast<sizet>(y) * kSize + x) * 4u;
                    sum[0] += rgba[at];
                    sum[1] += rgba[at + 1];
                    sum[2] += rgba[at + 2];
                    ++count;
                }
            }
            return { static_cast<f32>(sum[0] / count), static_cast<f32>(sum[1] / count),
                     static_cast<f32>(sum[2] / count) };
        }

        // Largest per-channel difference between two probes, in 8-bit levels.
        [[nodiscard]] f32 Distance(const Rgb& a, const Rgb& b)
        {
            return std::max({ std::abs(a.R - b.R), std::abs(a.G - b.G), std::abs(a.B - b.B) });
        }

        [[nodiscard]] f32 Level(const Rgb& c)
        {
            return (c.R + c.G + c.B) / 3.0f;
        }

        // "Not there": the probe is what the frame without the newcomer showed.
        // "There": it is clearly something else. Between the two is a failure
        // either way; the gap leaves room for temporal noise, not for a mesh.
        constexpr f32 kUnchangedLevels = 6.0f;
        constexpr f32 kChangedLevels = 30.0f;

        void WriteEvidence(const std::string& feature, const std::vector<u8>& rgba)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file = (dir / (TestRenderBackend::EvidenceName(feature) + ".png")).string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(rgba.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(rgba.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes,
                            topDown.data() + static_cast<sizet>(y) * rowBytes);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }

        // A unit box standing on the ground, centred on (centreX, 0.5, 0),
        // appended to a vertex / index list as one submesh's worth of geometry.
        void AppendBox(TArray<Vertex>& vertices, TArray<u32>& indices, const f32 centreX)
        {
            const Ref<Mesh> cube = MeshPrimitives::CreateCube();
            const Ref<MeshSource> source = cube->GetMeshSource();
            const u32 base = static_cast<u32>(vertices.Num());
            // The primitive's extent, so the box is a unit whatever size the
            // primitive is authored at.
            glm::vec3 lo(1e9f);
            glm::vec3 hi(-1e9f);
            for (const Vertex& v : source->GetVertices())
            {
                lo = glm::min(lo, v.Position);
                hi = glm::max(hi, v.Position);
            }
            const glm::vec3 scale = glm::vec3(kBoxSize) / glm::max(hi - lo, glm::vec3(1e-6f));
            const glm::vec3 centre = 0.5f * (lo + hi);
            for (Vertex v : source->GetVertices())
            {
                v.Position = (v.Position - centre) * scale + glm::vec3(centreX, 0.5f * kBoxSize, 0.0f);
                vertices.Add(v);
            }
            for (const u32 index : source->GetIndices())
                indices.Add(base + index);
        }

        // The newcomer's mesh: two boxes, two submeshes, two material slots.
        [[nodiscard]] Ref<MeshSource> MakeTwoPartSource(const Ref<Material>& standardPart, const Ref<Material>& newPart)
        {
            TArray<Vertex> vertices;
            TArray<u32> indices;
            AppendBox(vertices, indices, kStandardPartX);
            const u32 firstVertices = static_cast<u32>(vertices.Num());
            const u32 firstIndices = static_cast<u32>(indices.Num());
            AppendBox(vertices, indices, kNewPartX);
            const u32 allVertices = static_cast<u32>(vertices.Num());
            const u32 allIndices = static_cast<u32>(indices.Num());

            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            Submesh first;
            first.m_BaseVertex = 0;
            first.m_BaseIndex = 0;
            first.m_VertexCount = firstVertices;
            first.m_IndexCount = firstIndices;
            first.m_MaterialIndex = 0;
            first.m_BoundingBox = BoundingBox(glm::vec3(kStandardPartX - 0.5f, 0.0f, -0.5f),
                                              glm::vec3(kStandardPartX + 0.5f, kBoxSize, 0.5f));
            source->AddSubmesh(first);
            Submesh second;
            // Indices were rebased onto the whole vertex list above.
            second.m_BaseVertex = 0;
            second.m_BaseIndex = firstIndices;
            second.m_VertexCount = allVertices;
            second.m_IndexCount = allIndices - firstIndices;
            second.m_MaterialIndex = 1;
            second.m_BoundingBox =
                BoundingBox(glm::vec3(kNewPartX - 0.5f, 0.0f, -0.5f), glm::vec3(kNewPartX + 0.5f, kBoxSize, 0.5f));
            source->AddSubmesh(second);
            source->SetImportedMaterials(TArray<Ref<Material>>{ standardPart, newPart });
            source->Build();
            return source;
        }

        // A shader no session has seen: a shader graph whose only content is a
        // PBR output with this emissive colour. Graph defaults are written into
        // the GLSL as constants, so a different colour is a different shader
        // and a different pipeline key, which is what "new to the project" is.
        [[nodiscard]] Ref<Shader> CompileNewShader(const std::string& name, const glm::vec3& emissive)
        {
            auto asset = Ref<ShaderGraphAsset>::Create();
            auto output = CreateShaderGraphNode(ShaderGraphNodeTypes::PBROutput);
            if (ShaderGraphPin* pin = output->FindPinByName("Emissive", ShaderGraphPinDirection::Input))
                pin->DefaultValue = emissive;
            if (ShaderGraphPin* pin = output->FindPinByName("Albedo", ShaderGraphPinDirection::Input))
                pin->DefaultValue = glm::vec3(0.0f);
            asset->GetMutableGraph().AddNode(std::move(output));
            return asset->CompileToShader(name);
        }

        // A colour unique to this process run of this call site: every case
        // (and every parameter of one) needs a shader nobody compiled yet.
        [[nodiscard]] glm::vec3 NextNewEmissive()
        {
            static u32 s_Serial = 0;
            ++s_Serial;
            // Green dominant, so the new part reads green whatever the serial.
            return { 0.05f * static_cast<f32>(s_Serial % 7u), 2.0f + 0.01f * static_cast<f32>(s_Serial), 0.0f };
        }

        constexpr const char* kNotVulkan =
            "OpenGL has no pipeline objects to request or to wait for; this runs in the --olo-rhi=vulkan process";
        constexpr const char* kSoftwareDeviceSkip =
            "a software Vulkan device compiles every pipeline at its first draw, and a cold restart makes every later "
            "suite in the process pay that again. This case runs on a hardware device (ctest "
            "OloEngine-Tests_VulkanPipelineDeclarations)";
    } // namespace

    class PipelineDeclarationCoverage : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void SetUp() override
        {
            m_PreviousPolicy = Renderer3D::GetDefaultPipelineNotReadyPolicy();
            m_PreviousLever = Levers::PsoSkipWhileCompiling();
            RendererAttachedTest::SetUp();
        }

        void TearDown() override
        {
#if OLO_WITH_VULKAN
            if (TestRenderBackend::IsVulkanProcess() && VulkanDevice::Get() != nullptr)
                VulkanPipelinePrecache::Get().HoldWorkersForTesting(false);
#endif
            RGBuilder::SuppressDrawDeclarationsOfPassForTesting({});
            if (RenderPropertyFixture::IsGpuAvailable())
                Renderer3D::RequestRenderGraphRebuild();
            Renderer3D::SetDefaultPipelineNotReadyPolicy(m_PreviousPolicy);
            Levers::SetPsoSkipWhileCompiling(m_PreviousLever);
            Renderer3D::ResetPipelineSkipStats();
            m_Newcomer = {};
            RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            if (!RenderPropertyFixture::IsGpuAvailable())
                return;
            EnableRendering(kSize, kSize);

            auto& rs = Renderer3D::GetRendererSettings();
            rs.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;

            Entity camera = GetScene().CreateEntity("Camera");
            auto& cameraTransform = camera.GetComponent<TransformComponent>();
            cameraTransform.Translation = { 0.0f, kCameraHeight, 0.0f };
            cameraTransform.SetRotationEuler({ glm::radians(-90.0f), 0.0f, 0.0f });
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(60.0f), 0.05f, 100.0f);
            cam.Camera.SetViewportSize(kSize, kSize);

            Entity sun = GetScene().CreateEntity("Sun");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.m_Direction = glm::normalize(glm::vec3(1.0f, -1.0f, 0.0f));
            dl.m_Color = glm::vec3(1.0f);
            dl.m_Intensity = 1.0f;
            dl.m_CastShadows = true;

            m_GroundMaterial = Material::CreatePBR("CoverageGround", glm::vec3(0.75f), 0.0f, 0.9f);
            m_ResidentMaterial = Material::CreatePBR("CoverageResident", glm::vec3(0.1f, 0.2f, 0.9f), 0.0f, 0.6f);
            m_StandardPartMaterial = Material::CreatePBR("CoverageStandardPart", glm::vec3(0.9f, 0.1f, 0.1f), 0.0f, 0.6f);

            AddBox("Ground", { 0.0f, -0.1f, 0.0f }, { 24.0f, 0.2f, 24.0f }, m_GroundMaterial);
            AddBox("Resident", { kResidentX, 0.5f * kBoxSize, 0.0f }, glm::vec3(kBoxSize), m_ResidentMaterial);
        }

        Entity AddBox(const char* name, const glm::vec3& centre, const glm::vec3& scale, const Ref<Material>& material)
        {
            Entity box = GetScene().CreateEntity(name);
            auto& transform = box.GetComponent<TransformComponent>();
            transform.Translation = centre;
            transform.Scale = scale;
            if (const Ref<Mesh> cube = MeshPrimitives::CreateCube())
                box.AddComponent<MeshComponent>(cube->GetMeshSource());
            box.AddComponent<MaterialComponent>(*material);
            return box;
        }

        // The two-part newcomer; `newShader` shades its second submesh.
        void AddNewcomer(const Ref<Shader>& newShader)
        {
            m_NewPartMaterial = Material::CreatePBR("CoverageNewPart", glm::vec3(0.0f), 0.0f, 0.6f);
            m_NewPartMaterial->SetShader(newShader);
            m_Newcomer = GetScene().CreateEntity("Newcomer");
            m_Newcomer.AddComponent<MeshComponent>(MakeTwoPartSource(m_StandardPartMaterial, m_NewPartMaterial));
        }

        [[nodiscard]] i32 NewcomerId() const
        {
            return static_cast<i32>(static_cast<u32>(m_Newcomer));
        }

        void Configure(const RenderingPath path, const bool vsm)
        {
            Renderer3D::GetRendererSettings().Path = path;
            ShadowSettings shadow = Renderer3D::GetShadowMap().GetSettings();
            shadow.VSM.Enabled = vsm;
            Renderer3D::GetShadowMap().SetSettings(shadow);
            Renderer3D::ApplyRendererSettings();
        }

        void Capture(std::vector<u8>& out)
        {
            u32 w = 0;
            u32 h = 0;
            ASSERT_TRUE(ReadbackComposite(out, w, h)) << "no composited frame to read back";
            ASSERT_EQ(w, kSize);
            ASSERT_EQ(h, kSize);
        }

#if OLO_WITH_VULKAN
        [[nodiscard]] static bool OnASoftwareDevice()
        {
            const VulkanDevice* device = VulkanDevice::Get();
            return device != nullptr && VulkanCapabilities::Evaluate(device->GetPhysicalDevice()).IsSoftware;
        }

        [[nodiscard]] static PipelineRequestCounters Counters()
        {
            return VulkanPipelineBuilder::Get().GetRequestStats().Counters;
        }

        // First uses of a pipeline by a draw, however they went.
        [[nodiscard]] static u64 FirstUses(const PipelineRequestCounters& c)
        {
            return c.PreparedFirstUses + c.NeverRequested + c.TooLateQueued + c.TooLateInFlight + c.RetriedAfterFailure;
        }

        // A first session in this process, with no manifest at all: every
        // created pipeline and every request is dropped and the counters are
        // zeroed. What is requested from here on is requested from pass
        // declarations and submitted content, or not at all.
        void RestartColdWithNoManifest()
        {
            (void)VulkanPipelinePrecache::Get().RestartColdForTesting(PipelineManifest{});
        }

        // Create everything requested so far, on this thread, and wait out
        // whatever a worker had already started.
        void CreateEverythingRequested()
        {
            auto& precache = VulkanPipelinePrecache::Get();
            for (u32 attempt = 0; attempt < 2000; ++attempt)
            {
                (void)precache.PrepareQueued(4096);
                const auto stats = VulkanPipelineBuilder::Get().GetRequestStats();
                if (stats.Queued == 0 && stats.InFlight == 0)
                    return;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            ADD_FAILURE() << "pipeline requests were still pending after 10 s";
        }

        static void PrintCounters(const std::string& what, const PipelineRequestCounters& c)
        {
            std::printf("[pipeline-declarations] %s: declared requests %llu, first uses %llu (prepared %llu, too-late "
                        "queued %llu, too-late in flight %llu), never-requested %llu, undeclared draws %llu, blocking "
                        "%.1f ms (max %.1f ms)\n",
                        what.c_str(), static_cast<unsigned long long>(c.DeclaredRequests),
                        static_cast<unsigned long long>(FirstUses(c)),
                        static_cast<unsigned long long>(c.PreparedFirstUses),
                        static_cast<unsigned long long>(c.TooLateQueued),
                        static_cast<unsigned long long>(c.TooLateInFlight),
                        static_cast<unsigned long long>(c.NeverRequested),
                        static_cast<unsigned long long>(c.UndeclaredDraws), c.BlockingCreateMs, c.BlockingCreateMaxMs);
            std::fflush(stdout);
        }

        // THE acceptance check of #1669 for whatever was drawn since the
        // counters were last zeroed.
        static void ExpectEverythingWasRequested(const std::string& what)
        {
            const PipelineRequestCounters c = Counters();
            PrintCounters(what, c);
            EXPECT_EQ(c.NeverRequested, 0u)
                << what << ": " << c.NeverRequested
                << " draw(s) created a pipeline nobody requested. The [Vulkan/PSO] lines in the log name each key.";
            EXPECT_EQ(c.UndeclaredDraws, 0u)
                << what << ": a pass drew a pipeline it did not declare:\n"
                << PipelineDeclarationCheck::Describe(PipelineDeclarationCheck::UndeclaredDraws());
        }
#endif

        Entity m_Newcomer;
        Ref<Material> m_GroundMaterial;
        Ref<Material> m_ResidentMaterial;
        Ref<Material> m_StandardPartMaterial;
        Ref<Material> m_NewPartMaterial;

      private:
        PipelineNotReadyPolicy m_PreviousPolicy = PipelineNotReadyPolicy::CreateSynchronously;
        Levers::Tristate m_PreviousLever = Levers::Tristate::Unset;
    };

#define OLO_VULKAN_PIPELINES_OR_SKIP()             \
    do                                             \
    {                                              \
        OLO_ENSURE_GPU_OR_SKIP();                  \
        if (!TestRenderBackend::IsVulkanProcess()) \
            GTEST_SKIP() << kNotVulkan;            \
    } while (false)

    // -------------------------------------------------------------------------
    // #1669, acceptance 1: a first session with no manifest
    // -------------------------------------------------------------------------

    struct PathCell
    {
        RenderingPath Path;
        bool VirtualPages;
    };

    [[nodiscard]] static std::string CellName(const PathCell& cell)
    {
        return std::string(PathName(cell.Path)) + (cell.VirtualPages ? "_VSM" : "_CSM");
    }

    constexpr PathCell kPathCells[] = {
        { RenderingPath::Forward, false },
        { RenderingPath::Forward, true },
        { RenderingPath::ForwardPlus, false },
        { RenderingPath::ForwardPlus, true },
        { RenderingPath::Deferred, false },
        { RenderingPath::Deferred, true },
    };

    class PipelineDeclarationColdStart : public PipelineDeclarationCoverage,
                                         public ::testing::WithParamInterface<PathCell>
    {
    };

    TEST_P(PipelineDeclarationColdStart, AFirstSessionWithNoManifestDrawsNothingNobodyRequested)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        if (OnASoftwareDevice())
            GTEST_SKIP() << kSoftwareDeviceSkip;
        const std::string name = CellName(GetParam());
        Configure(GetParam().Path, GetParam().VirtualPages);
        if (GetParam().VirtualPages && !Renderer3D::GetShadowMap().IsVirtualShadowMapActive())
        {
            // Asked through the shadow map itself after one frame below would
            // be too late for a cold first frame; the request above is what a
            // session makes, and a backend that refuses VSM draws CSM instead.
            std::printf("[pipeline-declarations] %s: the virtual shadow map is not active yet at configure time\n",
                        name.c_str());
        }

        RestartColdWithNoManifest();
        RunFrames(1);
        const PipelineRequestCounters first = Counters();
        EXPECT_GT(FirstUses(first), 0u) << name << ": nothing was drawn, so the zero below would mean nothing";
        EXPECT_GT(first.DeclaredRequests, 0u) << name << ": no pass declaration requested anything";
        ExpectEverythingWasRequested(name + " first frame");

        RunFrames(kSettleFrames);
        ExpectEverythingWasRequested(name + " settled");
        if (GetParam().VirtualPages)
        {
            EXPECT_TRUE(Renderer3D::GetShadowMap().IsVirtualShadowMapActive())
                << name << ": the virtual shadow map did not come up, so this cell drew cascades";
        }

        std::vector<u8> frame;
        ASSERT_NO_FATAL_FAILURE(Capture(frame));
        WriteEvidence("PipelineDeclarations_ColdStart_" + name, frame);
        // The frame is a frame: the resident box is not the ground's colour.
        EXPECT_GT(Distance(ProbeAt(frame, TopFaceX(kResidentX)), ProbeAt(frame, -5.0f)), kChangedLevels)
            << name << ": the resident box is not in the cold session's frame";
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, PipelineDeclarationColdStart, ::testing::ValuesIn(kPathCells),
                             [](const ::testing::TestParamInfo<PathCell>& info)
                             { return CellName(info.param); });

    // -------------------------------------------------------------------------
    // #1669, acceptance 1: a configuration change
    // -------------------------------------------------------------------------

    enum class ConfigurationChange : u8
    {
        ForwardToDeferred,
        ForwardToForwardPlus,
        DeferredToForward,
        MsaaOn,
        MsaaOff,
        SpatialUpscaleOn,
        TemporalUpscaleOn,
        OitOn,
        VirtualShadowMapOn,
        TierLow,
        TierMedium,
        TierHigh,
        TierUltra,
    };

    struct ChangeSpec
    {
        ConfigurationChange Change;
        const char* Name;
        RenderingPath Baseline;
        // The shadow technique the baseline AND the changed configuration run
        // under: a path is switched into under each (the caster programs and
        // their targets differ).
        bool VirtualPages;
        // A change that cannot be drawn without pipelines the baseline never
        // created: the case then also checks that it drew some, so its zero is
        // not the zero of a change that changed nothing.
        bool MustDrawNewPipelines;
    };

    constexpr ChangeSpec kChanges[] = {
        { ConfigurationChange::ForwardToDeferred, "ForwardToDeferred", RenderingPath::Forward, false, true },
        { ConfigurationChange::ForwardToForwardPlus, "ForwardToForwardPlus", RenderingPath::Forward, false, false },
        { ConfigurationChange::DeferredToForward, "DeferredToForward", RenderingPath::Deferred, false, true },
        { ConfigurationChange::ForwardToDeferred, "ForwardToDeferred_VSM", RenderingPath::Forward, true, true },
        { ConfigurationChange::ForwardToForwardPlus, "ForwardToForwardPlus_VSM", RenderingPath::Forward, true, false },
        { ConfigurationChange::DeferredToForward, "DeferredToForward_VSM", RenderingPath::Deferred, true, true },
        { ConfigurationChange::MsaaOn, "MsaaOn", RenderingPath::Deferred, false, true },
        { ConfigurationChange::MsaaOff, "MsaaOff", RenderingPath::Deferred, false, true },
        { ConfigurationChange::SpatialUpscaleOn, "SpatialUpscaleOn", RenderingPath::Forward, false, true },
        { ConfigurationChange::TemporalUpscaleOn, "TemporalUpscaleOn", RenderingPath::Forward, false, false },
        { ConfigurationChange::OitOn, "OitOn", RenderingPath::Forward, false, false },
        { ConfigurationChange::VirtualShadowMapOn, "VirtualShadowMapOn", RenderingPath::Forward, false, false },
        { ConfigurationChange::TierLow, "TierLow", RenderingPath::Forward, false, false },
        { ConfigurationChange::TierMedium, "TierMedium", RenderingPath::Forward, false, false },
        { ConfigurationChange::TierHigh, "TierHigh", RenderingPath::Forward, false, false },
        { ConfigurationChange::TierUltra, "TierUltra", RenderingPath::Forward, false, false },
    };

    class PipelineDeclarationConfigurationChange : public PipelineDeclarationCoverage,
                                                   public ::testing::WithParamInterface<ChangeSpec>
    {
      protected:
        static void ApplyTier(const QualityPreset preset)
        {
            const QualityTieringSettings tier = GetPresetSettings(preset);
            ShadowSettings shadow = Renderer3D::GetShadowMap().GetSettings();
            ApplyTieringToSettings(tier, Renderer3D::GetPostProcessSettings(), shadow);
            Renderer3D::GetShadowMap().SetSettings(shadow);
            ApplyTieringToRendererSettings(tier, Renderer3D::GetRendererSettings());
        }

        // What the baseline needs before the change (MsaaOff starts from MSAA).
        static void PrepareBaseline(const ConfigurationChange change)
        {
            if (change == ConfigurationChange::MsaaOff)
                Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 4;
        }

        static void Apply(const ConfigurationChange change)
        {
            auto& rs = Renderer3D::GetRendererSettings();
            auto& pp = Renderer3D::GetPostProcessSettings();
            switch (change)
            {
                case ConfigurationChange::ForwardToDeferred:
                    rs.Path = RenderingPath::Deferred;
                    break;
                case ConfigurationChange::ForwardToForwardPlus:
                    rs.Path = RenderingPath::ForwardPlus;
                    break;
                case ConfigurationChange::DeferredToForward:
                    rs.Path = RenderingPath::Forward;
                    break;
                case ConfigurationChange::MsaaOn:
                    rs.Deferred.MSAASampleCount = 4;
                    break;
                case ConfigurationChange::MsaaOff:
                    rs.Deferred.MSAASampleCount = 1;
                    break;
                case ConfigurationChange::SpatialUpscaleOn:
                    pp.Upscale = UpscaleMode::Quality;
                    pp.Technique = UpscalerTechnique::Spatial;
                    break;
                case ConfigurationChange::TemporalUpscaleOn:
                    pp.Upscale = UpscaleMode::Quality;
                    pp.Technique = UpscalerTechnique::Temporal;
                    break;
                case ConfigurationChange::OitOn:
                    rs.OITEnabled = true;
                    break;
                case ConfigurationChange::VirtualShadowMapOn:
                {
                    ShadowSettings shadow = Renderer3D::GetShadowMap().GetSettings();
                    shadow.VSM.Enabled = true;
                    Renderer3D::GetShadowMap().SetSettings(shadow);
                    break;
                }
                case ConfigurationChange::TierLow:
                    ApplyTier(QualityPreset::Low);
                    break;
                case ConfigurationChange::TierMedium:
                    ApplyTier(QualityPreset::Medium);
                    break;
                case ConfigurationChange::TierHigh:
                    ApplyTier(QualityPreset::High);
                    break;
                case ConfigurationChange::TierUltra:
                    ApplyTier(QualityPreset::Ultra);
                    break;
            }
            // The call every settings writer makes (the editor panel, a scene
            // load, the MCP setters): it is also where the new configuration's
            // declarations are published, ahead of the frame drawn under it.
            Renderer3D::ApplyRendererSettings();
        }
    };

    TEST_P(PipelineDeclarationConfigurationChange, TheFirstFrameAfterTheChangeDrawsNothingNobodyRequested)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        if (OnASoftwareDevice())
            GTEST_SKIP() << kSoftwareDeviceSkip;
        const ChangeSpec& spec = GetParam();
        if (spec.Change == ConfigurationChange::TemporalUpscaleOn && !TemporalUpscalerUsable())
            GTEST_SKIP() << "the temporal upscaler (FSR2) is not usable in this process, so asking for it changes "
                            "nothing that is drawn";

        // The baseline, in a session that has never drawn the changed
        // configuration: cold, no manifest, and settled.
        PrepareBaseline(spec.Change);
        Configure(spec.Baseline, spec.VirtualPages);
        RestartColdWithNoManifest();
        RunFrames(kSettleFrames);
        ExpectEverythingWasRequested(std::string(spec.Name) + " baseline");

        VulkanPipelinePrecache::Get().ResetCounters();
        Apply(spec.Change);
        RunFrames(1);
        const PipelineRequestCounters first = Counters();
        ExpectEverythingWasRequested(std::string(spec.Name) + " first frame after the change");
        if (spec.MustDrawNewPipelines)
        {
            EXPECT_GT(FirstUses(first), 0u)
                << spec.Name << " drew no pipeline the baseline had not drawn: the change did not take effect, and "
                << "the zero above is the zero of an unchanged frame";
        }
        RunFrames(kSettleFrames);
        ExpectEverythingWasRequested(std::string(spec.Name) + " settled");

        std::vector<u8> frame;
        ASSERT_NO_FATAL_FAILURE(Capture(frame));
        WriteEvidence(std::string("PipelineDeclarations_Change_") + spec.Name, frame);
        EXPECT_GT(Distance(ProbeAt(frame, TopFaceX(kResidentX)), ProbeAt(frame, -5.0f)), kChangedLevels)
            << spec.Name << ": the resident box is not in the frame drawn after the change";
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllChanges, PipelineDeclarationConfigurationChange, ::testing::ValuesIn(kChanges),
                             [](const ::testing::TestParamInfo<ChangeSpec>& info)
                             { return std::string(info.param.Name); });

    // -------------------------------------------------------------------------
    // #1669, acceptance 1: a material new to the project enters the scene
    // -------------------------------------------------------------------------

    class PipelineDeclarationNewContent : public PipelineDeclarationCoverage,
                                          public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        // A custom shader as an AUTHOR supplies one: a .glsl file on disk,
        // loaded by path (Shader::Create(path)), assigned to a material. The
        // stages are the ones the graph compiler emits for this emissive
        // colour, so the file is a shader nobody has compiled and it draws.
        [[nodiscard]] static Ref<Shader> LoadNewShaderFile(const std::string& name, const glm::vec3& emissive)
        {
            ShaderGraph graph;
            auto output = CreateShaderGraphNode(ShaderGraphNodeTypes::PBROutput);
            if (ShaderGraphPin* pin = output->FindPinByName("Emissive", ShaderGraphPinDirection::Input))
                pin->DefaultValue = emissive;
            graph.AddNode(std::move(output));
            const ShaderGraphCompileResult compiled = ShaderGraphCompiler{}.Compile(graph);
            if (!compiled.Success)
                return nullptr;
            const std::filesystem::path file = TempDir("pipeline-declarations") / (name + ".glsl");
            {
                std::ofstream out(file, std::ios::binary | std::ios::trunc);
                out << compiled.ShaderSource;
                if (!out)
                    return nullptr;
            }
            return Shader::Create(file.string());
        }
    };

    TEST_P(PipelineDeclarationNewContent, AMaterialWithANewShaderIsRequestedWhenItsDrawIsSubmitted)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        const std::string name = PathName(GetParam());
        Configure(GetParam(), /*vsm=*/false);
        RunFrames(kSettleFrames);
        CreateEverythingRequested();
        std::vector<u8> before;
        ASSERT_NO_FATAL_FAILURE(Capture(before));

        const Ref<Shader> shader = CompileNewShader("ShaderGraph_CoverageNewContent_" + name, NextNewEmissive());
        ASSERT_TRUE(shader) << "the shader graph did not compile to a shader";
        VulkanPipelinePrecache::Get().ResetCounters();
        AddNewcomer(shader);
        RunFrames(1);
        const PipelineRequestCounters first = Counters();
        ExpectEverythingWasRequested(name + " first frame with the new material");
        EXPECT_GT(FirstUses(first), 0u)
            << name << ": the new material's pipeline was never used, so it was not drawn (or its key is one an "
            << "earlier case already created, and this case measured nothing)";
        EXPECT_GT(first.DeclaredRequests, 0u) << name << ": submitting the new material requested nothing";

        RunFrames(kSettleFrames);
        ExpectEverythingWasRequested(name + " settled with the new material");
        std::vector<u8> after;
        ASSERT_NO_FATAL_FAILURE(Capture(after));
        WriteEvidence("PipelineDeclarations_NewContent_" + name, after);
        EXPECT_GT(Distance(ProbeAt(after, TopFaceX(kNewPartX)), ProbeAt(before, TopFaceX(kNewPartX))), kChangedLevels)
            << name << ": the submesh shaded by the new shader is not in the frame";
        EXPECT_GT(Distance(ProbeAt(after, TopFaceX(kStandardPartX)), ProbeAt(before, TopFaceX(kStandardPartX))),
                  kChangedLevels)
            << name << ": the submesh shaded by the standard material is not in the frame";
#endif
    }

    // The same for a custom shader loaded from a file, the other way a
    // material gets a shader of its own (a scene file's `Shader:` path, a
    // script's SetShader). Its own cell: it reaches the backend through the
    // file constructor and its cache, not the source-string one.
    TEST_P(PipelineDeclarationNewContent, AMaterialWithACustomShaderFileIsRequestedWhenItsDrawIsSubmitted)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        const std::string name = PathName(GetParam());
        Configure(GetParam(), /*vsm=*/false);
        RunFrames(kSettleFrames);
        CreateEverythingRequested();
        std::vector<u8> before;
        ASSERT_NO_FATAL_FAILURE(Capture(before));

        const Ref<Shader> shader = LoadNewShaderFile("CoverageCustomShader_" + name, NextNewEmissive());
        ASSERT_TRUE(shader) << "the custom shader file did not load";
        VulkanPipelinePrecache::Get().ResetCounters();
        AddNewcomer(shader);
        RunFrames(1);
        const PipelineRequestCounters first = Counters();
        ExpectEverythingWasRequested(name + " first frame with the custom shader file");
        EXPECT_GT(FirstUses(first), 0u) << name << ": the custom shader's pipeline was never used";
        EXPECT_GT(first.DeclaredRequests, 0u) << name << ": submitting the custom shader requested nothing";

        RunFrames(kSettleFrames);
        ExpectEverythingWasRequested(name + " settled with the custom shader file");
        std::vector<u8> after;
        ASSERT_NO_FATAL_FAILURE(Capture(after));
        WriteEvidence("PipelineDeclarations_CustomShaderFile_" + name, after);
        EXPECT_GT(Distance(ProbeAt(after, TopFaceX(kNewPartX)), ProbeAt(before, TopFaceX(kNewPartX))), kChangedLevels)
            << name << ": the submesh shaded by the custom shader file is not in the frame";
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, PipelineDeclarationNewContent,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus,
                                               RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });

    // The content the cases above and below add, drawn on BOTH backends: a
    // mesh component whose second submesh is shaded by a compiled shader graph.
    // The other cases measure pipelines, which only Vulkan has; this one says
    // the material they measure is a material that renders.
    TEST_P(PipelineDeclarationNewContent, AShaderGraphMaterialIsDrawnOnEveryBackend)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string name = PathName(GetParam());
        Configure(GetParam(), /*vsm=*/false);
        RunFrames(kSettleFrames);
        std::vector<u8> before;
        ASSERT_NO_FATAL_FAILURE(Capture(before));

        const Ref<Shader> shader = CompileNewShader("ShaderGraph_CoverageDrawn_" + name, NextNewEmissive());
        ASSERT_TRUE(shader) << "the shader graph did not compile to a shader";
        AddNewcomer(shader);
        RunFrames(kSettleFrames);
        std::vector<u8> after;
        ASSERT_NO_FATAL_FAILURE(Capture(after));
        WriteEvidence("ShaderGraphMaterial_" + name, after);
        const Rgb newPart = ProbeAt(after, TopFaceX(kNewPartX));
        std::printf("[pipeline-declarations] %s shader-graph submesh: rgb %.0f %.0f %.0f (was %.0f %.0f %.0f)\n",
                    name.c_str(),
                    newPart.R, newPart.G, newPart.B, ProbeAt(before, TopFaceX(kNewPartX)).R,
                    ProbeAt(before, TopFaceX(kNewPartX)).G, ProbeAt(before, TopFaceX(kNewPartX)).B);
        EXPECT_GT(Distance(newPart, ProbeAt(before, TopFaceX(kNewPartX))), kChangedLevels)
            << name << ": the submesh shaded by the shader graph is not in the frame";
        EXPECT_GT(Distance(ProbeAt(after, TopFaceX(kStandardPartX)), ProbeAt(before, TopFaceX(kStandardPartX))),
                  kChangedLevels)
            << name << ": the submesh shaded by the standard material is not in the frame";
    }

    // -------------------------------------------------------------------------
    // #1669, acceptance 2: a pass that draws without declaring fails a test
    // -------------------------------------------------------------------------

    // The negative control of PipelineDeclarationCheck, and its positive twin.
    // With the scene pass's declarations suppressed, a material with a new
    // shader is drawn by a pipeline no declaration requested: the backend
    // counts it and names the pass and the shader, which is exactly what the
    // listener turns into a failure for every test that does not hold a
    // ScopedExpectUndeclaredDraws. With the declarations back, the same kind of
    // material is drawn declared.
    TEST_F(PipelineDeclarationCoverage, APassThatDrawsWithoutDeclaringIsCountedAndNamed)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        const PipelineDeclarationCheck::ScopedExpectUndeclaredDraws expected;
        Configure(RenderingPath::Forward, /*vsm=*/false);
        RunFrames(kSettleFrames);
        const u64 undeclaredBefore = PipelineDeclarationCheck::UndeclaredDrawCount();

        // Every pass that declares the Geometry stream into targets of the
        // scene target's formats: the scene pass and its prepass node (one
        // bucket, one target) and the planar reflection (its own target, the
        // same attachment formats, so the same pipeline key).
        RGBuilder::SuppressDrawDeclarationsOfPassForTesting("SceneP;PlanarReflection");
        Renderer3D::RequestRenderGraphRebuild();
        // A frame under the fault before the content arrives: a submission is
        // requested against the declarations published by the frame BEFORE
        // it, so the forgetful graph has to be the published one.
        RunFrames(2);
        const std::string undeclaredName = "ShaderGraph_CoverageUndeclared";
        const Ref<Shader> undeclared = CompileNewShader(undeclaredName, NextNewEmissive());
        ASSERT_TRUE(undeclared) << "the shader graph did not compile to a shader";
        AddNewcomer(undeclared);
        RunFrames(kSettleFrames);

        const u64 undeclaredDuring = PipelineDeclarationCheck::UndeclaredDrawCount();
        EXPECT_GT(undeclaredDuring, undeclaredBefore)
            << "the scene pass declared nothing and drew a shader nobody had seen, and no undeclared draw was counted: "
               "the enforcement is inert";
        const TArray<PipelineUndeclaredDraw> named = PipelineDeclarationCheck::UndeclaredDraws();
        const bool namesIt = named.ContainsByPredicate(
            [&](const PipelineUndeclaredDraw& draw)
            { return draw.Pass.ToView().starts_with("SceneP") && draw.Shader.ToView() == undeclaredName; });
        EXPECT_TRUE(namesIt) << "the undeclared draw was not named by pass and shader:\n"
                             << PipelineDeclarationCheck::Describe(named);
        std::printf("[pipeline-declarations] negative control: %llu undeclared draw(s)\n%s",
                    static_cast<unsigned long long>(undeclaredDuring - undeclaredBefore),
                    PipelineDeclarationCheck::Describe(named).c_str());

        // The declarations back: another shader nobody has seen, drawn declared.
        GetScene().DestroyEntity(m_Newcomer);
        m_Newcomer = {};
        RGBuilder::SuppressDrawDeclarationsOfPassForTesting({});
        Renderer3D::RequestRenderGraphRebuild();
        RunFrames(1);
        const u64 undeclaredRestored = PipelineDeclarationCheck::UndeclaredDrawCount();
        const Ref<Shader> declared = CompileNewShader("ShaderGraph_CoverageDeclared", NextNewEmissive());
        ASSERT_TRUE(declared);
        AddNewcomer(declared);
        RunFrames(kSettleFrames);
        EXPECT_EQ(PipelineDeclarationCheck::UndeclaredDrawCount(), undeclaredRestored)
            << "with the scene pass declaring again, a new material was still drawn undeclared:\n"
            << PipelineDeclarationCheck::Describe(PipelineDeclarationCheck::UndeclaredDraws());
#endif
    }

    // -------------------------------------------------------------------------
    // #1651: skip a mesh component while its pipeline compiles
    // -------------------------------------------------------------------------

    class PipelineSkipWhileCompiling : public PipelineDeclarationCoverage,
                                       public ::testing::WithParamInterface<PathCell>
    {
      protected:
#if OLO_WITH_VULKAN
        struct Stage
        {
            std::vector<u8> Frame;
            Rgb StandardPart;
            Rgb NewPart;
            Rgb StandardShadow;
            Rgb NewShadow;
            Rgb Resident;
        };

        void CaptureStage(const std::string& evidence, Stage& stage)
        {
            ASSERT_NO_FATAL_FAILURE(Capture(stage.Frame));
            WriteEvidence(evidence, stage.Frame);
            stage.StandardPart = ProbeAt(stage.Frame, TopFaceX(kStandardPartX));
            stage.NewPart = ProbeAt(stage.Frame, TopFaceX(kNewPartX));
            // Each box's shadow falls on the unit of ground to its +X side.
            stage.StandardShadow = ProbeAt(stage.Frame, kStandardPartX + 0.5f * kBoxSize + 0.5f);
            stage.NewShadow = ProbeAt(stage.Frame, kNewPartX + 0.5f * kBoxSize + 0.5f);
            stage.Resident = ProbeAt(stage.Frame, TopFaceX(kResidentX));
        }

        // The settled scene without the newcomer, with every pipeline it needs
        // created, and the workers held: from here a new request stays queued
        // until the test (or a draw) creates it, on any machine.
        void SettleAndHold(Stage& before, const std::string& evidence)
        {
            Configure(GetParam().Path, GetParam().VirtualPages);
            RunFrames(kSettleFrames);
            CreateEverythingRequested();
            RunFrames(kSettleFrames);
            CreateEverythingRequested();
            ASSERT_NO_FATAL_FAILURE(CaptureStage(evidence, before));
            ASSERT_GT(Distance(before.Resident, ProbeAt(before.Frame, -5.0f)), kChangedLevels)
                << "the resident box is not in the frame before the newcomer arrives";
            VulkanPipelinePrecache::Get().HoldWorkersForTesting(true);
            VulkanPipelinePrecache::Get().ResetCounters();
            Renderer3D::ResetPipelineSkipStats();
        }
#endif
    };

    // The packaged runtime's policy. While the new shader's pipeline is only
    // requested, the WHOLE component is absent: the submesh with the standard
    // material (whose pipeline has existed all along) and both shadows too.
    TEST_P(PipelineSkipWhileCompiling, TheWholeComponentWaitsAndNothingIsCreatedOnTheDrawThread)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        const std::string name = CellName(GetParam());
        Levers::SetPsoSkipWhileCompiling(Levers::Tristate::Unset);
        Renderer3D::SetDefaultPipelineNotReadyPolicy(PipelineNotReadyPolicy::SkipComponent);
        ASSERT_EQ(Renderer3D::GetPipelineNotReadyPolicy(), PipelineNotReadyPolicy::SkipComponent);

        Stage before;
        ASSERT_NO_FATAL_FAILURE(SettleAndHold(before, "PipelineSkip_" + name + "_0_Before"));

        const Ref<Shader> shader = CompileNewShader("ShaderGraph_CoverageSkip_" + name, NextNewEmissive());
        ASSERT_TRUE(shader) << "the shader graph did not compile to a shader";
        AddNewcomer(shader);

        constexpr u32 kWaitingFrames = 3;
        RunFrames(kWaitingFrames);
        Stage waiting;
        ASSERT_NO_FATAL_FAILURE(CaptureStage("PipelineSkip_" + name + "_1_Compiling", waiting));
        EXPECT_LT(Distance(waiting.NewPart, before.NewPart), kUnchangedLevels)
            << name << ": the submesh whose pipeline is compiling was drawn";
        EXPECT_LT(Distance(waiting.StandardPart, before.StandardPart), kUnchangedLevels)
            << name << ": the component appeared with a submesh missing: its standard-material submesh was drawn "
            << "while its other submesh waits";
        EXPECT_LT(Distance(waiting.NewShadow, before.NewShadow), kUnchangedLevels)
            << name << ": a shadow without a body: the waiting component's shadow caster was drawn";
        EXPECT_LT(Distance(waiting.StandardShadow, before.StandardShadow), kUnchangedLevels)
            << name << ": a shadow without a body: the waiting component's shadow caster was drawn";
        EXPECT_LT(Distance(waiting.Resident, before.Resident), kUnchangedLevels)
            << name << ": a component that waits for nothing changed while another one waited";

        const PipelineRequestCounters whileWaiting = Counters();
        PrintCounters(name + " while compiling", whileWaiting);
        EXPECT_EQ(whileWaiting.BlockingCreations, 0u)
            << name << ": a draw created a pipeline on the draw thread although the policy is to skip";
        EXPECT_EQ(whileWaiting.NeverRequested, 0u);
        EXPECT_GT(whileWaiting.DeclaredRequests, 0u) << name << ": the waiting component's pipeline was never requested";

        const PipelineSkipStats skipped = Renderer3D::GetPipelineSkipStats();
        EXPECT_TRUE(skipped.SkipWhileCompiling);
        EXPECT_EQ(skipped.MeshesWaitingNow, 1u) << name << ": exactly the newcomer waits";
        EXPECT_EQ(skipped.MeshesSkipped, 1u);
        EXPECT_EQ(skipped.MeshFramesSkipped, kWaitingFrames) << name << ": every skipped frame is counted, once";
        EXPECT_EQ(skipped.MaxFramesSkipped, kWaitingFrames);
        ASSERT_EQ(skipped.LongestWaits.Num(), 1);
        EXPECT_EQ(skipped.LongestWaits[0].EntityID, NewcomerId());
        EXPECT_EQ(skipped.LongestWaits[0].FramesSkipped, kWaitingFrames);

        // The pipeline is created (what a worker does, done here so the frame
        // it lands in is this one): the component is drawn whole.
        CreateEverythingRequested();
        RunFrames(kSettleFrames);
        Stage ready;
        ASSERT_NO_FATAL_FAILURE(CaptureStage("PipelineSkip_" + name + "_2_Ready", ready));
        EXPECT_GT(Distance(ready.NewPart, before.NewPart), kChangedLevels)
            << name << ": the submesh with the new shader never appeared";
        EXPECT_GT(Distance(ready.StandardPart, before.StandardPart), kChangedLevels)
            << name << ": the submesh with the standard material never appeared";
        EXPECT_LT(Level(ready.NewShadow), 0.8f * Level(before.NewShadow))
            << name << ": the component casts no shadow once it is drawn";
        EXPECT_LT(Level(ready.StandardShadow), 0.8f * Level(before.StandardShadow))
            << name << ": the component casts no shadow once it is drawn";

        const PipelineSkipStats after = Renderer3D::GetPipelineSkipStats();
        EXPECT_EQ(after.MeshesWaitingNow, 0u) << name << ": nothing waits once its pipelines exist";
        EXPECT_EQ(after.MeshFramesSkipped, kWaitingFrames) << name << ": a drawn component is not counted as skipped";
        const PipelineRequestCounters afterCounters = Counters();
        PrintCounters(name + " once ready", afterCounters);
        EXPECT_EQ(afterCounters.BlockingCreations, 0u)
            << name << ": the component's first draw still created a pipeline on the draw thread";
        EXPECT_EQ(afterCounters.UndeclaredDraws, 0u)
            << PipelineDeclarationCheck::Describe(PipelineDeclarationCheck::UndeclaredDraws());
#endif
    }

    // The editor's policy, and the lever in that direction: the same component
    // is in its first frame, whole, and the pipeline it needed was created by
    // its draw (counted as requested too late, never as skipped).
    TEST_P(PipelineSkipWhileCompiling, WithTheSynchronousPolicyTheComponentIsDrawnInItsFirstFrame)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        const std::string name = CellName(GetParam());
        // The application asks to skip; the lever overrides it (the A/B switch
        // a packaged runtime is run with).
        Renderer3D::SetDefaultPipelineNotReadyPolicy(PipelineNotReadyPolicy::SkipComponent);
        Levers::SetPsoSkipWhileCompiling(Levers::Tristate::Off);
        ASSERT_EQ(Renderer3D::GetPipelineNotReadyPolicy(), PipelineNotReadyPolicy::CreateSynchronously);

        Stage before;
        ASSERT_NO_FATAL_FAILURE(SettleAndHold(before, "PipelineSkip_" + name + "_Sync_0_Before"));

        const Ref<Shader> shader = CompileNewShader("ShaderGraph_CoverageSync_" + name, NextNewEmissive());
        ASSERT_TRUE(shader) << "the shader graph did not compile to a shader";
        AddNewcomer(shader);
        RunFrames(1);
        Stage first;
        ASSERT_NO_FATAL_FAILURE(CaptureStage("PipelineSkip_" + name + "_Sync_1_FirstFrame", first));
        EXPECT_GT(Distance(first.NewPart, before.NewPart), kChangedLevels)
            << name << ": the submesh with the new shader is not in the component's first frame";
        EXPECT_GT(Distance(first.StandardPart, before.StandardPart), kChangedLevels)
            << name << ": the submesh with the standard material is not in the component's first frame";

        const PipelineRequestCounters counters = Counters();
        PrintCounters(name + " synchronous first frame", counters);
        EXPECT_GT(counters.BlockingCreations, 0u)
            << name << ": the workers are held, so the pipeline can only have been created by the draw";
        EXPECT_EQ(counters.NeverRequested, 0u)
            << name << ": the pipeline was requested when the draw was submitted; its creation is too late, not "
            << "never requested";
        const PipelineSkipStats skipped = Renderer3D::GetPipelineSkipStats();
        EXPECT_FALSE(skipped.SkipWhileCompiling);
        EXPECT_EQ(skipped.MeshFramesSkipped, 0u) << name << ": nothing is skipped under the synchronous policy";
#endif
    }

    // The lever in the other direction: an application that never asked to skip
    // (the editor) skips when the lever says so.
    TEST_F(PipelineDeclarationCoverage, TheLeverTurnsSkippingOnForAnApplicationThatDidNotAskForIt)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        Renderer3D::SetDefaultPipelineNotReadyPolicy(PipelineNotReadyPolicy::CreateSynchronously);
        Levers::SetPsoSkipWhileCompiling(Levers::Tristate::On);
        ASSERT_EQ(Renderer3D::GetPipelineNotReadyPolicy(), PipelineNotReadyPolicy::SkipComponent);

        Configure(RenderingPath::Forward, /*vsm=*/false);
        RunFrames(kSettleFrames);
        CreateEverythingRequested();
        RunFrames(kSettleFrames);
        CreateEverythingRequested();
        VulkanPipelinePrecache::Get().HoldWorkersForTesting(true);
        VulkanPipelinePrecache::Get().ResetCounters();
        Renderer3D::ResetPipelineSkipStats();

        const Ref<Shader> shader = CompileNewShader("ShaderGraph_CoverageLeverOn", NextNewEmissive());
        ASSERT_TRUE(shader) << "the shader graph did not compile to a shader";
        AddNewcomer(shader);
        RunFrames(2);
        const PipelineSkipStats skipped = Renderer3D::GetPipelineSkipStats();
        EXPECT_TRUE(skipped.SkipWhileCompiling);
        EXPECT_EQ(skipped.MeshFramesSkipped, 2u);
        EXPECT_EQ(Counters().BlockingCreations, 0u);
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, PipelineSkipWhileCompiling, ::testing::ValuesIn(kPathCells),
                             [](const ::testing::TestParamInfo<PathCell>& info)
                             { return CellName(info.param); });

    // -------------------------------------------------------------------------
    // #1886: a scene's terrain, water and foliage pipelines, requested when the
    // scene is opened
    // -------------------------------------------------------------------------

    class PipelineSceneOpenedAhead : public PipelineDeclarationCoverage,
                                     public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
#if OLO_WITH_VULKAN
        // The content a scene being opened brings: a flat meadow of card grass
        // on the left half of the frame, a water surface on the right.
        void AddTerrainWaterAndFoliage()
        {
            constexpr f32 kMeadowSize = 24.0f;
            m_Meadow = GetScene().CreateEntity("Meadow");
            m_Meadow.GetComponent<TransformComponent>().Translation = glm::vec3(-kMeadowSize, 0.02f, -0.5f * kMeadowSize);
            auto& terrain = m_Meadow.AddComponent<TerrainComponent>();
            terrain.m_WorldSizeX = kMeadowSize;
            terrain.m_WorldSizeZ = kMeadowSize;
            terrain.m_ProceduralEnabled = false; // with no heightmap: flat, at the entity's height
            terrain.m_HeightScale = 1.0f;
            terrain.m_CollisionEnabled = false;
            terrain.m_Material = Ref<TerrainMaterial>::Create();
            TerrainLayer turf;
            turf.Name = "Turf";
            turf.BaseColor = glm::vec3(0.32f, 0.3f, 0.26f);
            turf.Roughness = 0.95f;
            terrain.m_Material->AddLayer(turf);
            terrain.m_AutoMaterial = true;
            TerrainLayerRule everywhere;
            everywhere.LayerIndex = 0;
            everywhere.HeightBlend = 0.0f;
            terrain.m_LayerRules.Add(everywhere);

            auto& foliage = m_Meadow.AddComponent<FoliageComponent>();
            foliage.m_Enabled = true;
            FoliageLayer grass;
            grass.Name = "Meadow";
            grass.AlbedoPath = "assets/textures/grass.png";
            grass.Density = 4.0f;
            grass.SplatmapChannel = -1;
            grass.MinSlopeAngle = 0.0f;
            grass.MaxSlopeAngle = 70.0f;
            grass.MinHeight = 0.5f;
            grass.MaxHeight = 0.9f;
            grass.ViewDistance = 30.0f;
            grass.FadeStartDistance = 18.0f;
            grass.UseAuthoredMesh = false;
            grass.UseImpostor = false;
            grass.BaseColor = glm::vec3(0.18f, 0.48f, 0.14f);
            foliage.m_Layers.Add(grass);
            foliage.m_NeedsRebuild = true;

            Entity sea = GetScene().CreateEntity("Sea");
            sea.GetComponent<TransformComponent>().Translation = glm::vec3(0.5f * kMeadowSize, -0.05f, 0.0f);
            auto& water = sea.AddComponent<WaterComponent>();
            water.m_WorldSizeX = kMeadowSize;
            water.m_WorldSizeZ = kMeadowSize;
            water.m_GridResolutionX = 32;
            water.m_GridResolutionZ = 32;
        }

        // Frames until the meadow has published plants, and two more: every
        // kind of content has then been drawn at least once.
        void RunUntilEverythingIsDrawn()
        {
            constexpr u32 kMaxFrames = 240u;
            for (u32 i = 0; i < kMaxFrames; ++i)
            {
                RunFrames(1);
                const auto& foliage = m_Meadow.GetComponent<FoliageComponent>();
                if (foliage.m_Renderer && !foliage.m_NeedsRebuild && !foliage.m_Renderer->IsRebuilding() &&
                    foliage.m_Renderer->GetTotalInstanceCount() > 0u)
                {
                    RunFrames(2);
                    return;
                }
            }
            FAIL() << "the meadow published no plants in " << kMaxFrames << " frames";
        }

        // A cold session on `path` whose declarations are published (one
        // frame of the scene without its terrain, water and foliage) and whose
        // every request so far is created. The workers are then held: from
        // here a request stays queued until something creates it.
        void ColdSessionWithoutTheContent(const RenderingPath path)
        {
            Configure(path, /*vsm=*/false);
            RestartColdWithNoManifest();
            RunFrames(1);
            CreateEverythingRequested();
            VulkanPipelinePrecache::Get().HoldWorkersForTesting(true);
        }

        [[nodiscard]] static u64 CreatedByADraw(const PipelineRequestCounters& c)
        {
            return c.NeverRequested + c.TooLateQueued + c.TooLateInFlight;
        }
#endif
        Entity m_Meadow;
    };

    TEST_P(PipelineSceneOpenedAhead, NotedWhenTheSceneIsOpenedItsFirstFramesCreateNothing)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        if (OnASoftwareDevice())
            GTEST_SKIP() << kSoftwareDeviceSkip;
        const std::string name = PathName(GetParam());
        ColdSessionWithoutTheContent(GetParam());

        AddTerrainWaterAndFoliage();
        const TArray<Ref<Shader>> programs = NoteScenePipelineContent(GetScene());
        ASSERT_GE(programs.Num(), 3) << name << ": terrain, foliage and water each route to a program";
        for (const Ref<Shader>& program : programs)
        {
            EXPECT_EQ(RenderCommand::GetContentPipelineState(program->GetRHIHandle()), PipelineContentState::Compiling)
                << name << ": " << program->GetName() << " was noted but nothing was requested for it";
        }
        CreateEverythingRequested();
        for (const Ref<Shader>& program : programs)
        {
            EXPECT_EQ(RenderCommand::GetContentPipelineState(program->GetRHIHandle()), PipelineContentState::Ready)
                << name << ": " << program->GetName();
        }

        const PipelineRequestCounters before = Counters();
        ASSERT_NO_FATAL_FAILURE(RunUntilEverythingIsDrawn());
        const PipelineRequestCounters after = Counters();
        PrintCounters(name + " scene opened ahead", after);
        EXPECT_GT(FirstUses(after), FirstUses(before)) << name << ": the content drew nothing new";
        EXPECT_EQ(CreatedByADraw(after), CreatedByADraw(before))
            << name << ": a terrain, water or foliage draw created its pipeline on the draw thread, so the route "
            << "noted ahead was not the key the draw used. The [Vulkan/PSO] lines in the log name the shader";
#endif
    }

    // The negative control: the same scene, the same frames, nothing noted
    // ahead. Its draws are what requests their pipelines, too late.
    TEST_P(PipelineSceneOpenedAhead, NotNotedItsFirstFramesCreateOnTheDrawThread)
    {
        OLO_VULKAN_PIPELINES_OR_SKIP();
#if OLO_WITH_VULKAN
        if (OnASoftwareDevice())
            GTEST_SKIP() << kSoftwareDeviceSkip;
        const std::string name = PathName(GetParam());
        ColdSessionWithoutTheContent(GetParam());

        AddTerrainWaterAndFoliage();
        const PipelineRequestCounters before = Counters();
        ASSERT_NO_FATAL_FAILURE(RunUntilEverythingIsDrawn());
        const PipelineRequestCounters after = Counters();
        PrintCounters(name + " scene not opened ahead", after);
        // Terrain, foliage and water each draw at least one pipeline that
        // nothing requested before its frame.
        EXPECT_GE(CreatedByADraw(after) - CreatedByADraw(before), 3u) << name;
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, PipelineSceneOpenedAhead,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus,
                                               RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
