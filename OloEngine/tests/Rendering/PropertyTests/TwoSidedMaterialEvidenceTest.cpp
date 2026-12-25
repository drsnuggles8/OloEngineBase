// OLO_TEST_LAYER: L8
// =============================================================================
// TwoSidedMaterialEvidenceTest.cpp — a two-sided material shades the same from
// both sides (issue #2155), and a normal map leans the way its texels say.
//
// THE BUG. No PBR shader turned the normal round on a back face, so the back of a
// two-sided sheet was lit with a normal pointing away from the camera: Fresnel at
// its maximum, no diffuse, a mirror of the sky instead of the material's colour.
//
// THE SCENE. Pairs of flat sheets, one showing its front and one turned half round
// about the vertical axis so that it shows its back. The camera and the sun lie in
// the plane between the two columns, so the pair is lit and seen mirror-symmetrically
// and the two halves must read the same colour. One row per geometry path: static,
// instanced, skinned, mirrored by a negative scale, and virtual geometry (Deferred,
// hardware and software raster, and with 4x MSAA).
//
// The normal-map tests put a uniform tilt on the sheets. From behind, a bump is a
// dent, so the back of a sheet tilted up reads like the front of one tilted down.
// The second one checks the tilt itself against the light: a texel leaning towards
// the sun is brighter. It failed in green on OpenGL and in red on Vulkan before the
// tangent frame followed the UVs.
//
// The mirrored test takes a SINGLE-sided material: a negative scale must cull the inside
// of the sheet, not its outside (issue #2234).
//
// Evidence: OloEditor/assets/tests/visual/TwoSided_<Backend>_<Path>_<Case>.png.
// Runs in the --olo-rhi=vulkan process too.
//
// Classification: L8 (full pipeline through the real Scene render path, readback +
// PNG). The arithmetic is pinned at L2 by PbrNormalMapTest and PbrFacingTest.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"

#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 384;
        constexpr f32 kCameraDistance = 5.0f;
        constexpr f32 kFovY = 45.0f;
        constexpr f32 kColumnX = 0.7f;
        constexpr f32 kSheetHalf = 0.3f;
        constexpr u32 kQuadsPerSide = 16;

        enum class Kind
        {
            Static,
            Instanced,
            Skinned,
            Mirrored,
            Virtual
        };

        [[nodiscard]] const char* KindName(Kind kind)
        {
            switch (kind)
            {
                case Kind::Static:
                    return "static";
                case Kind::Instanced:
                    return "instanced";
                case Kind::Skinned:
                    return "skinned";
                case Kind::Mirrored:
                    return "mirrored by a negative scale";
                case Kind::Virtual:
                    return "virtual";
            }
            return "?";
        }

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

        // A sheet in the XY plane facing +Z, u to the right and v up. `rigged` binds
        // every vertex to one root bone at its bind pose, so the draw takes the
        // skinned programs and does not move.
        [[nodiscard]] Ref<MeshSource> MakeSheet(bool rigged)
        {
            TArray<Vertex> vertices;
            TArray<u32> indices;
            constexpr u32 kVerts = kQuadsPerSide + 1u;
            for (u32 y = 0; y < kVerts; ++y)
            {
                for (u32 x = 0; x < kVerts; ++x)
                {
                    const glm::vec2 uv(static_cast<f32>(x) / kQuadsPerSide, static_cast<f32>(y) / kQuadsPerSide);
                    vertices.Add(Vertex(glm::vec3((uv * 2.0f - 1.0f) * kSheetHalf, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f), uv));
                }
            }
            for (u32 y = 0; y < kQuadsPerSide; ++y)
            {
                for (u32 x = 0; x < kQuadsPerSide; ++x)
                {
                    const u32 i0 = y * kVerts + x;
                    // Counter-clockwise seen from +Z.
                    for (const u32 index : { i0, i0 + 1u, i0 + kVerts + 1u, i0, i0 + kVerts + 1u, i0 + kVerts })
                        indices.Add(index);
                }
            }
            const auto vertexCount = static_cast<u32>(vertices.Num());
            const auto indexCount = static_cast<u32>(indices.Num());
            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));

            if (rigged)
            {
                auto skeleton = Ref<Skeleton>::Create(1);
                skeleton->m_BoneNames = { "Root" };
                skeleton->m_ParentIndices = { -1 };
                skeleton->m_LocalTransforms = { glm::mat4(1.0f) };
                skeleton->m_BonePreTransforms = { glm::mat4(1.0f) };
                skeleton->m_GlobalTransforms[0] = glm::mat4(1.0f);
                skeleton->SetBindPose();
                skeleton->m_FinalBoneMatrices[0] = glm::mat4(1.0f);
                source->SetSkeleton(skeleton);
                BoneInfluence root;
                root.SetBoneData(0, 0, 1.0f);
                for (u32 i = 0; i < vertexCount; ++i)
                    source->SetVertexBoneData(i, root);
                source->GetBoneInfo().Add(BoneInfo(skeleton->m_InverseBindPoses[0], 0));
            }

            Submesh submesh;
            submesh.m_IndexCount = indexCount;
            submesh.m_VertexCount = vertexCount;
            submesh.m_IsRigged = rigged;
            submesh.m_NodeName = "Sheet";
            source->AddSubmesh(submesh);
            source->Build();
            return source;
        }

        // One texel value everywhere: the tilt is the only thing the map contributes.
        [[nodiscard]] Ref<Texture2D> MakeUniformNormalMap(u8 red, u8 green)
        {
            TextureSpecification spec;
            spec.Width = 4;
            spec.Height = 4;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = false;
            Ref<Texture2D> texture = Texture2D::Create(spec);
            std::array<u8, 4 * 4 * 4> pixels{};
            for (sizet i = 0; i < pixels.size(); i += 4)
            {
                pixels[i + 0] = red;
                pixels[i + 1] = green;
                pixels[i + 2] = 255;
                pixels[i + 3] = 255;
            }
            texture->SetData(pixels.data(), static_cast<u32>(pixels.size()));
            return texture;
        }

        [[nodiscard]] std::string Text(const glm::vec3& v)
        {
            return "(" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + ")";
        }
    } // namespace

    class TwoSidedMaterialEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            // Virtual geometry reads its mesh through the asset manager.
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                const std::filesystem::path projectDir = TempDir("project");
                std::error_code ec;
                std::filesystem::create_directories(projectDir / "Assets", ec);
                ASSERT_FALSE(ec) << "failed to create temp project dir";
                {
                    std::ofstream project(projectDir / "TwoSided.oloproj");
                    project << "Project:\n"
                               "  Name: TwoSidedMaterial\n"
                               "  StartScene: \"\"\n"
                               "  AssetDirectory: \"Assets\"\n"
                               "  ScriptModulePath: \"\"\n";
                }
                ASSERT_TRUE(Project::Load(projectDir / "TwoSided.oloproj"));
                auto assetManager = Ref<EditorAssetManager>::Create();
                assetManager->Initialize(false);
                Project::SetAssetManager(assetManager);
            }

            EnableRendering(kSize, kSize);

            auto& settings = Renderer3D::GetRendererSettings();
            settings.Path = GetParam();
            settings.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            Renderer3D::ApplyRendererSettings();

            Entity camera = GetScene().CreateEntity("Camera");
            camera.GetComponent<TransformComponent>().Translation = { 0.0f, 0.0f, kCameraDistance };
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(kFovY), 0.05f, 100.0f);
            cam.Camera.SetViewportSize(kSize, kSize);

            m_Sheet = MakeSheet(false);
            m_RiggedSheet = MakeSheet(true);
            m_VirtualSheet = AssetManager::AddMemoryOnlyAsset(MakeSheet(false));
        }

        void TearDown() override
        {
            VirtualMeshRegistry::Get().SetSwRasterMode(VirtualSwRasterMode::Auto);
            RendererAttachedTest::TearDown();
        }

        void AddSun(const glm::vec3& direction)
        {
            Entity sun = GetScene().CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(direction);
            light.m_Color = glm::vec3(1.0f);
            light.m_Intensity = 2.0f;
            light.m_CastShadows = false;
        }

        // The owner's case: a red, non-metallic, fairly smooth two-sided material.
        [[nodiscard]] static Material RedDielectric()
        {
            Material material;
            material.SetBaseColorFactor(glm::vec4(0.8f, 0.05f, 0.05f, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(0.35f);
            material.SetFlag(MaterialFlag::TwoSided, true);
            return material;
        }

        // One batch that holds a plain and a mirrored member.
        void AddMixedBatch(const glm::vec2& plainAt, const glm::vec2& mirroredAt, bool showBack, const Material& material)
        {
            Entity sheets = GetScene().CreateEntity("MixedBatch");
            sheets.AddComponent<MaterialComponent>().m_Material = material;
            auto& instanced = sheets.AddComponent<InstancedMeshComponent>();
            instanced.MeshSource = m_Sheet;
            instanced.CastShadows = false;
            for (const bool mirrored : { false, true })
            {
                InstanceData instance;
                instance.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(mirrored ? mirroredAt : plainAt, 0.0f));
                if (showBack)
                    instance.Transform = glm::rotate(instance.Transform, glm::pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f));
                if (mirrored)
                    instance.Transform = glm::scale(instance.Transform, glm::vec3(-1.0f, 1.0f, 1.0f));
                instance.PrevTransform = instance.Transform;
                instanced.Instances.Add(instance);
            }
        }

        void AddSheet(Kind kind, const glm::vec2& at, bool showBack, const Material& material, bool mirrored = false)
        {
            Entity sheet = GetScene().CreateEntity("Sheet");
            sheet.AddComponent<MaterialComponent>().m_Material = material;
            auto& transform = sheet.GetComponent<TransformComponent>();
            const glm::vec3 position(at, 0.0f);

            if (kind == Kind::Instanced)
            {
                auto& instanced = sheet.AddComponent<InstancedMeshComponent>();
                instanced.MeshSource = m_Sheet;
                instanced.CastShadows = false;
                InstanceData instance;
                instance.Transform = glm::translate(glm::mat4(1.0f), position);
                if (showBack)
                    instance.Transform = glm::rotate(instance.Transform, glm::pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f));
                instance.PrevTransform = instance.Transform;
                instanced.Instances.Add(instance);
                return;
            }

            transform.Translation = position;
            if (showBack)
                transform.SetRotationEuler(glm::vec3(0.0f, glm::pi<f32>(), 0.0f));
            if (mirrored || kind == Kind::Mirrored)
                transform.Scale = glm::vec3(-1.0f, 1.0f, 1.0f);

            if (kind == Kind::Virtual)
            {
                auto& mesh = sheet.AddComponent<VirtualMeshComponent>();
                mesh.m_MeshSource = m_VirtualSheet;
                mesh.m_CastShadows = false;
                return;
            }
            sheet.AddComponent<MeshComponent>().m_MeshSource = kind == Kind::Skinned ? m_RiggedSheet : m_Sheet;
            if (kind == Kind::Skinned)
                sheet.AddComponent<SkeletonComponent>(m_RiggedSheet->GetSkeletonRef());
        }

        // Rows arrive bottom-up, which is world y up.
        void Capture(const std::string& name, std::vector<u8>& out)
        {
            RunFrames(6);
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(out, width, height)) << "no composited frame to read back";
            ASSERT_EQ(width, kSize);
            ASSERT_EQ(height, kSize);

            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file =
                (dir / (TestRenderBackend::EvidenceName("TwoSided") + PathName(GetParam()) + "_" + name + ".png")).string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(out.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(out.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes,
                            topDown.data() + static_cast<sizet>(y) * rowBytes);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }

        // Mean 8-bit colour of the middle half of the sheet at `at`.
        [[nodiscard]] static glm::vec3 Read(const std::vector<u8>& rgba, const glm::vec2& at)
        {
            const f32 pixelsPerUnit =
                0.5f * static_cast<f32>(kSize) / (kCameraDistance * std::tan(glm::radians(0.5f * kFovY)));
            const glm::vec2 centre = 0.5f * static_cast<f32>(kSize) + at * pixelsPerUnit;
            const auto half = static_cast<i32>(0.5f * kSheetHalf * pixelsPerUnit);
            glm::dvec3 sum(0.0);
            u32 count = 0;
            for (i32 y = static_cast<i32>(centre.y) - half; y < static_cast<i32>(centre.y) + half; ++y)
            {
                for (i32 x = static_cast<i32>(centre.x) - half; x < static_cast<i32>(centre.x) + half; ++x)
                {
                    const sizet i = (static_cast<sizet>(y) * kSize + static_cast<sizet>(x)) * 4u;
                    sum += glm::dvec3(rgba[i], rgba[i + 1], rgba[i + 2]);
                    ++count;
                }
            }
            return glm::vec3(sum / static_cast<f64>(count));
        }

        static void ExpectSameColour(const glm::vec3& front, const glm::vec3& back, const std::string& what)
        {
            std::cout << "[two-sided] " << PathName(GetParam()) << " " << what << ": front " << Text(front) << " back "
                      << Text(back) << "\n";
            for (int channel = 0; channel < 3; ++channel)
                EXPECT_NEAR(front[channel], back[channel], 2.0f) << what << ", channel " << channel;
        }

        // The software raster and MSAA are Deferred-only variants of the same row, so a
        // run is a capture per raster there and one capture elsewhere.
        struct Raster
        {
            const char* Name;
            VirtualSwRasterMode Mode;
            u32 Samples = 1;
        };
        [[nodiscard]] static std::vector<Raster> Rasters()
        {
            if (GetParam() == RenderingPath::Deferred)
                return { { "HardwareRaster", VirtualSwRasterMode::Disabled },
                         { "SoftwareRaster", VirtualSwRasterMode::ForceSoftware },
                         { "HardwareRasterMSAA4", VirtualSwRasterMode::Disabled, 4u } };
            return { { "HardwareRaster", VirtualSwRasterMode::Disabled } };
        }
        static void Use(const Raster& raster)
        {
            VirtualMeshRegistry::Get().SetSwRasterMode(raster.Mode);
            auto& samples = Renderer3D::GetRendererSettings().Deferred.MSAASampleCount;
            if (samples == raster.Samples)
                return;
            ASSERT_LE(raster.Samples, Renderer3D::GetMaxMSAASamples());
            samples = raster.Samples;
            Renderer3D::ApplyRendererSettings();
        }
        [[nodiscard]] static std::vector<Kind> Kinds()
        {
            std::vector<Kind> kinds{ Kind::Static, Kind::Instanced, Kind::Skinned, Kind::Mirrored };
            if (GetParam() == RenderingPath::Deferred)
                kinds.push_back(Kind::Virtual);
            return kinds;
        }

        Ref<MeshSource> m_Sheet;
        Ref<MeshSource> m_RiggedSheet;
        AssetHandle m_VirtualSheet = 0;
    };

    TEST_P(TwoSidedMaterialEvidence, ARedDielectricLooksTheSameFromBothSides)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddSun(glm::vec3(0.0f, -0.6f, -1.0f));

        const std::vector<Kind> kinds = Kinds();
        const auto rowY = [&kinds](sizet row)
        { return (0.5f * static_cast<f32>(kinds.size() - 1u) - static_cast<f32>(row)) * 0.75f; };
        for (sizet row = 0; row < kinds.size(); ++row)
        {
            AddSheet(kinds[row], { -kColumnX, rowY(row) }, false, RedDielectric());
            AddSheet(kinds[row], { kColumnX, rowY(row) }, true, RedDielectric());
        }

        for (const Raster& raster : Rasters())
        {
            Use(raster);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(Capture(std::string("BothSides_") + raster.Name, frame));
            for (sizet row = 0; row < kinds.size(); ++row)
            {
                const glm::vec3 front = Read(frame, { -kColumnX, rowY(row) });
                const glm::vec3 back = Read(frame, { kColumnX, rowY(row) });
                const std::string what = std::string(KindName(kinds[row])) + ", " + raster.Name;
                // Lit and red, or two black squares would pass.
                EXPECT_GT(front.r, 80.0f) << what;
                EXPECT_GT(front.r, 1.5f * front.g) << what;
                ExpectSameColour(front, back, what);
            }
        }
    }

    // A negative scale turns the winding round. A single-sided sheet then showed its
    // inside: background from the front, red from behind (issue #2234). The inner pair
    // shows its front, the outer pair its back; plain on the left, mirrored on the right.
    TEST_P(TwoSidedMaterialEvidence, AMirroredSingleSidedSheetReadsLikeItsPlainTwin)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddSun(glm::vec3(0.0f, -0.6f, -1.0f));

        Material singleSided = RedDielectric();
        singleSided.SetFlag(MaterialFlag::TwoSided, false);

        std::vector<Kind> kinds{ Kind::Static, Kind::Instanced, Kind::Skinned };
        if (GetParam() == RenderingPath::Deferred)
            kinds.push_back(Kind::Virtual);
        constexpr f32 kFrontX = 0.45f;
        constexpr f32 kBehindX = 1.35f;
        const auto rowY = [&kinds](sizet row)
        { return (0.5f * static_cast<f32>(kinds.size() - 1u) - static_cast<f32>(row)) * 0.75f; };
        for (sizet row = 0; row < kinds.size(); ++row)
        {
            for (const bool behind : { false, true })
            {
                const f32 x = behind ? kBehindX : kFrontX;
                if (kinds[row] == Kind::Instanced)
                {
                    AddMixedBatch({ -x, rowY(row) }, { x, rowY(row) }, behind, singleSided);
                    continue;
                }
                AddSheet(kinds[row], { -x, rowY(row) }, behind, singleSided);
                AddSheet(kinds[row], { x, rowY(row) }, behind, singleSided, true);
            }
        }

        for (const Raster& raster : Rasters())
        {
            Use(raster);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(Capture(std::string("MirroredSingleSided_") + raster.Name, frame));
            for (sizet row = 0; row < kinds.size(); ++row)
            {
                const std::string what = std::string(KindName(kinds[row])) + ", single-sided, " + raster.Name;
                const glm::vec3 plain = Read(frame, { -kFrontX, rowY(row) });
                const glm::vec3 mirrored = Read(frame, { kFrontX, rowY(row) });
                EXPECT_GT(plain.r, 80.0f) << what;
                EXPECT_GT(plain.r, 1.5f * plain.g) << what;
                ExpectSameColour(plain, mirrored, what + ", from the front");

                const glm::vec3 plainBehind = Read(frame, { -kBehindX, rowY(row) });
                const glm::vec3 mirroredBehind = Read(frame, { kBehindX, rowY(row) });
                EXPECT_LT(plainBehind.r, 1.2f * plainBehind.g) << what << ": the plain sheet's back must be culled";
                ExpectSameColour(plainBehind, mirroredBehind, what + ", from behind");
            }
        }
    }

    TEST_P(TwoSidedMaterialEvidence, ABumpSeenFromBehindIsADent)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddSun(glm::vec3(0.0f, -1.0f, -1.0f));

        const auto tilted = [](u8 green)
        {
            Material material = RedDielectric();
            material.SetRoughnessFactor(0.8f);
            material.SetNormalMap(MakeUniformNormalMap(128, green));
            return material;
        };
        constexpr u8 kUp = 190;
        constexpr u8 kDown = 65;

        std::vector<Kind> kinds{ Kind::Static, Kind::Mirrored };
        if (GetParam() == RenderingPath::Deferred)
            kinds.push_back(Kind::Virtual);
        const auto upY = [](sizet row)
        { return 1.75f - static_cast<f32>(row) * 1.4f; };
        for (sizet row = 0; row < kinds.size(); ++row)
        {
            AddSheet(kinds[row], { -kColumnX, upY(row) }, false, tilted(kUp));
            AddSheet(kinds[row], { kColumnX, upY(row) }, true, tilted(kDown));
            AddSheet(kinds[row], { -kColumnX, upY(row) - 0.7f }, false, tilted(kDown));
            AddSheet(kinds[row], { kColumnX, upY(row) - 0.7f }, true, tilted(kUp));
        }

        for (const Raster& raster : Rasters())
        {
            Use(raster);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(Capture(std::string("BumpAndDent_") + raster.Name, frame));
            for (sizet row = 0; row < kinds.size(); ++row)
            {
                const std::string what = std::string(KindName(kinds[row])) + ", " + raster.Name;
                const glm::vec3 frontUp = Read(frame, { -kColumnX, upY(row) });
                const glm::vec3 backOfDown = Read(frame, { kColumnX, upY(row) });
                const glm::vec3 frontDown = Read(frame, { -kColumnX, upY(row) - 0.7f });
                const glm::vec3 backOfUp = Read(frame, { kColumnX, upY(row) - 0.7f });
                EXPECT_GT(frontUp.r, frontDown.r + 20.0f) << what << ": the tilt does not show, so the pairs prove nothing";
                ExpectSameColour(frontUp, backOfDown, what + ", leaning up");
                ExpectSameColour(frontDown, backOfUp, what + ", leaning down");
            }
        }
    }

    TEST_P(TwoSidedMaterialEvidence, ANormalMapLeansTheWayItsTexelsSay)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        // From the upper right and in front: +u and +v both lean towards it.
        AddSun(glm::vec3(-1.0f, -1.0f, -1.0f));

        const auto tilted = [](u8 red, u8 green)
        {
            Material material = RedDielectric();
            material.SetRoughnessFactor(0.8f);
            material.SetNormalMap(MakeUniformNormalMap(red, green));
            return material;
        };
        std::vector<Kind> kinds{ Kind::Static, Kind::Skinned };
        if (GetParam() == RenderingPath::Deferred)
            kinds.push_back(Kind::Virtual);
        const auto rowY = [](sizet row)
        { return 1.2f - static_cast<f32>(row) * 1.2f; };
        constexpr std::array<f32, 4> kColumns{ -1.35f, -0.45f, 0.45f, 1.35f };
        for (sizet row = 0; row < kinds.size(); ++row)
        {
            AddSheet(kinds[row], { kColumns[0], rowY(row) }, false, tilted(190, 128));
            AddSheet(kinds[row], { kColumns[1], rowY(row) }, false, tilted(65, 128));
            AddSheet(kinds[row], { kColumns[2], rowY(row) }, false, tilted(128, 190));
            AddSheet(kinds[row], { kColumns[3], rowY(row) }, false, tilted(128, 65));
        }

        for (const Raster& raster : Rasters())
        {
            Use(raster);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(Capture(std::string("NormalMapTilt_") + raster.Name, frame));
            for (sizet row = 0; row < kinds.size(); ++row)
            {
                const std::string what = std::string(KindName(kinds[row])) + ", " + raster.Name;
                std::array<glm::vec3, 4> seen{};
                for (sizet column = 0; column < kColumns.size(); ++column)
                    seen[column] = Read(frame, { kColumns[column], rowY(row) });
                std::cout << "[two-sided] " << PathName(GetParam()) << " " << what << ": +u " << Text(seen[0]) << " -u "
                          << Text(seen[1]) << " +v " << Text(seen[2]) << " -v " << Text(seen[3]) << "\n";
                EXPECT_GT(seen[0].r, seen[1].r + 20.0f) << what << ": red above 0.5 leans to +u, towards the sun";
                EXPECT_GT(seen[2].r, seen[3].r + 20.0f) << what << ": green above 0.5 leans to +v, towards the sun";
            }
        }
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, TwoSidedMaterialEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus,
                                               RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
