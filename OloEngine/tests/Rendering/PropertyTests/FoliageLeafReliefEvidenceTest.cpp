// OLO_TEST_LAYER: integration
// =============================================================================
// FoliageLeafReliefEvidenceTest.cpp — which way a leaf's normal map leans the
// light, on the real pipeline, every rendering path and both backends (#2171).
//
// A stand of upright leaves carries a normal map with ONE tilt, +v or -v, under a
// sun from above on the viewer's side. The leaf that leans up must be brighter
// than the unmapped one and the leaf that leans down darker, pixel by pixel:
//
//   Mesh      the near mesh from its front.
//   MeshBack  the same leaves from behind, the sun on that side too.
//   Closeup   the near mesh with less than a millimetre of leaf to the pixel.
//   Cutout    the near mesh with every fourth pixel or so at the edge of a hole.
//   MeshCard  the card a layer with a mesh draws beyond the hand-over.
//   SlopeCard that card on a hillside, seen from the foot of the slope. The leaf
//             leans back, so its card's normal points up and is turned round below
//             eye level while its front stays in view; the sun is low behind the
//             hill, on the side the turned normal faces.
//   FlatCard  the card of a layer without a mesh. Its shading normal is straight
//             up, so +v leans it AWAY from the viewer and the order is reversed;
//             the claim is that both backends agree and that no pixel disagrees.
//
// Evidence PNGs: LeafRelief_<Backend>_<Path>_<Shape><Up|None|Down>.png under
// OloEditor/assets/tests/visual/.
// =============================================================================
#include "OloEnginePCH.h"

#include "FoliageTestSupport.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestPaths.h"
#include "TestRenderBackend.h"
#include "../../TestTempDir.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 960;
        constexpr u32 kHeight = 540;
        constexpr f32 kSize = 64.0f;

        [[nodiscard]] const char* PathName(RenderingPath path)
        {
            return path == RenderingPath::Forward ? "Forward" : path == RenderingPath::ForwardPlus ? "ForwardPlus"
                                                                                                   : "Deferred";
        }

        [[nodiscard]] f64 Luma(const std::vector<u8>& image, sizet pixel)
        {
            return 0.2126 * image[pixel] + 0.7152 * image[pixel + 1] + 0.0722 * image[pixel + 2];
        }

        struct Shape
        {
            const char* Name;
            bool HasMesh;
            bool DrawsMesh;
            bool FromBehind;
            f32 FieldOfView;
            bool OnSlope = false;
            bool HasHoles = false;
        };
    } // namespace

    class FoliageLeafReliefEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp = PostProcessSettings{};
            pp.BloomEnabled = false;
            pp.AutoExposureEnabled = false;
            pp.TAAEnabled = false;
            pp.SSAOEnabled = false;
            pp.GTAOEnabled = false;
            auto& rs = Renderer3D::GetRendererSettings();
            rs.ShowGrid = false;
            rs.ShowWorldAxisHelper = false;
            rs.EditorDebugDrawsEnabled = false;

            m_Sun = GetScene().CreateEntity("Sun");
            auto& light = m_Sun.AddComponent<DirectionalLightComponent>();
            light.m_Intensity = 1.5f;
            light.m_CastShadows = false;

            m_Terrain = GetScene().CreateEntity("Ground");
            auto& terrain = m_Terrain.AddComponent<TerrainComponent>();
            terrain.m_WorldSizeX = kSize;
            terrain.m_WorldSizeZ = kSize;
            terrain.m_HeightScale = 1.0f;
            terrain.m_CollisionEnabled = false;
            // The ground is a plane in every shape, level or sloping, and no assertion reads it:
            // the default 8 pixels only cost a software rasteriser time (#1905).
            terrain.m_TargetTriangleSize = 32.0f;
            terrain.m_TerrainData = Ref<TerrainData>::Create();
            terrain.m_TerrainData->CreateFlat(65, 0.0f);
            terrain.m_Material = Ref<TerrainMaterial>::Create();
            m_Terrain.GetComponent<TransformComponent>().Translation = { -kSize * 0.5f, 0.0f, -kSize * 0.5f };
            m_Terrain.AddComponent<FoliageComponent>();
        }

        [[nodiscard]] static std::string WriteTexture(const char* name, std::array<u8, 4> texel)
        {
            std::vector<u8> pixels;
            for (u32 i = 0; i < 16; ++i)
                pixels.insert(pixels.end(), texel.begin(), texel.end());
            const std::string file = TempFile(name).generic_string();
            EXPECT_NE(stbi_write_png(file.c_str(), 4, 4, 4, pixels.data(), 16), 0);
            return file;
        }

        // White, with upright slits: four texels of leaf, four of hole.
        static void WriteHoles(const char* name)
        {
            constexpr int size = 64;
            std::vector<u8> pixels;
            for (int texel = 0; texel < size * size; ++texel)
                pixels.insert(pixels.end(), { 255, 255, 255, static_cast<u8>(texel % 8 < 4 ? 255 : 0) });
            EXPECT_NE(stbi_write_png(TempFile(name).string().c_str(), size, size, 4, pixels.data(), size * 4), 0);
        }

        // An upright leaf facing +Z, u to the viewer's right and v up. An OBJ's v runs
        // down in this engine (Model's import turns it), hence the vt values. The
        // material's map is what lets the layer's far card stand in for the mesh.
        // `leanBack` tilts it: the leaf's mean normal, which its far card is lit with,
        // then points up.
        [[nodiscard]] static std::string WriteLeaf(const std::string& name, f32 leanBack, const std::string& albedo = "White.png")
        {
            std::ofstream(TempFile(name + ".mtl")) << "newmtl Leaf\nKd 1 1 1\nmap_Kd " << albedo << "\n";
            const std::filesystem::path file = TempFile(name + ".obj");
            std::ofstream(file) << "mtllib " << name << ".mtl\no Leaf\n"
                                << "v -0.5 0 0\nv 0.5 0 0\nv 0.5 1 " << -leanBack << "\nv -0.5 1 " << -leanBack << "\n"
                                << "vt 0 1\nvt 1 1\nvt 1 0\nvt 0 0\n"
                                   "vn 0 0 1\nusemtl Leaf\n"
                                   "f 1/1/1 2/2/1 3/3/1\nf 1/1/1 3/3/1 4/4/1\n";
            return file.generic_string();
        }

        // The scene is still, with no TAA and no auto exposure, so it is final once the plants
        // stand (WaitForPlants). Two leaves a frame of margin; twelve took half an hour a path
        // on software Vulkan (lavapipe-scene-cost-is-cpu-geometry-and-settle-frames.md).
        static constexpr u32 kSettleFrames = 2u;

        [[nodiscard]] std::vector<u8> Capture(const EditorCamera& camera, const std::string& name)
        {
            RunEditorFrames(camera, kSettleFrames, 0.0f);
            std::vector<u8> pixels;
            u32 width = 0;
            u32 height = 0;
            EXPECT_TRUE(ReadbackComposite(pixels, width, height));
            if (width != kWidth || height != kHeight || pixels.size() != static_cast<sizet>(kWidth) * kHeight * 4)
            {
                ADD_FAILURE() << name << ": the composite is " << width << 'x' << height;
                return std::vector<u8>(static_cast<sizet>(kWidth) * kHeight * 4, 0);
            }
            const auto directory = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/tests/visual";
            std::filesystem::create_directories(directory);
            stbi_flip_vertically_on_write(1);
            EXPECT_NE(stbi_write_png((directory / (name + ".png")).string().c_str(), static_cast<int>(width), static_cast<int>(height), 4,
                                     pixels.data(), static_cast<int>(width * 4)),
                      0);
            stbi_flip_vertically_on_write(0);
            return pixels;
        }

        Entity m_Sun;
        Entity m_Terrain;
    };

    TEST_P(FoliageLeafReliefEvidence, ALeafThatLeansUpIsBrighterUnderALightFromAbove)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath path = GetParam();
        Renderer3D::GetRendererSettings().Path = path;
        Renderer3D::ApplyRendererSettings();

        const std::string white = WriteTexture("White.png", { 255, 255, 255, 255 });
        const std::string leaf = WriteLeaf("Leaf", 0.0f);
        const std::string leafLeaningBack = WriteLeaf("LeafLeaningBack", 3.0f);
        WriteHoles("Holes.png");
        const std::string leafWithHoles = WriteLeaf("LeafWithHoles", 0.0f, "Holes.png");
        // Tangent-space (0, +-0.57, 0.82): a lean of 35 degrees.
        const std::string up = WriteTexture("Up.png", { 128, 200, 232, 255 });
        const std::string down = WriteTexture("Down.png", { 128, 55, 232, 255 });

        constexpr std::array<Shape, 7> shapes{ { { "Mesh", true, true, false, 30.0f },
                                                 { "MeshBack", true, true, true, 30.0f },
                                                 { "Closeup", true, true, false, 0.6f },
                                                 { "Cutout", true, true, false, 30.0f, false, true },
                                                 { "MeshCard", true, false, false, 30.0f },
                                                 { "FlatCard", false, false, false, 30.0f },
                                                 // Last: it makes the ground a slope.
                                                 { "SlopeCard", true, false, false, 30.0f, true } } };
        for (const Shape& shape : shapes)
        {
            SCOPED_TRACE(shape.Name);
            const bool flatCard = !shape.HasMesh;
            const f32 side = shape.FromBehind ? -1.0f : 1.0f;
            m_Sun.GetComponent<DirectionalLightComponent>().m_Direction = { 0.0f, -0.8f, -0.6f * side };
            EditorCamera camera(shape.FieldOfView, static_cast<f32>(kWidth) / kHeight, 0.1f, 500.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            // Above the leaves: a flat card's upward normal is turned round below eye level.
            camera.SetPose({ 0.0f, 5.0f, 38.0f * side }, shape.FromBehind ? glm::pi<f32>() : 0.0f, 0.1f);

            if (shape.OnSlope)
            {
                // Rises by its own length away from the viewer, who looks up at every leaf.
                constexpr u32 resolution = 65;
                TArray<f32> heights;
                for (u32 z = 0; z < resolution; ++z)
                    for (u32 x = 0; x < resolution; ++x)
                        heights.Add(1.0f - static_cast<f32>(z) / (resolution - 1));
                auto& terrain = m_Terrain.GetComponent<TerrainComponent>();
                terrain.m_TerrainData->SetHeights(resolution, MoveTemp(heights));
                terrain.m_HeightScale = kSize;
                terrain.m_NeedsRebuild = true;
                m_Sun.GetComponent<DirectionalLightComponent>().m_Direction = { 0.0f, -0.1f, 0.995f };
                camera.SetPose({ 0.0f, 0.0f, 38.0f }, 0.0f, -0.65f);
            }

            FoliageLayer layer;
            layer.Name = "Leaves";
            layer.MeshPath = !shape.HasMesh ? std::string{} : shape.OnSlope ? leafLeaningBack
                                                          : shape.HasHoles  ? leafWithHoles
                                                                            : leaf;
            layer.AlbedoPath = white;
            layer.Density = 0.3f;
            layer.MinScale = layer.MaxScale = 1.0f;
            layer.MinHeight = layer.MaxHeight = 2.0f;
            layer.RandomRotation = false;
            layer.ViewDistance = 400.0f;
            layer.FadeStartDistance = 390.0f;
            layer.UseAuthoredMesh = shape.HasMesh;
            layer.MeshViewDistance = shape.DrawsMesh ? 300.0f : 2.0f;
            layer.MeshFadeStartDistance = shape.DrawsMesh ? 290.0f : 1.0f;
            layer.WindStrength = 0.0f;
            layer.InteractionResponse = 0.0f;
            layer.BaseColor = glm::vec3(0.4f);
            layer.Roughness = 1.0f;
            layer.CastShadows = false;
            layer.MaxSlopeAngle = 60.0f;

            auto& foliage = m_Terrain.GetComponent<FoliageComponent>();
            const auto show = [&](const char* arm, const std::string& normalMap)
            {
                layer.NormalMapPath = normalMap;
                foliage.m_Enabled = std::string_view(arm) != "Ground";
                foliage.m_Layers.Reset();
                foliage.m_Layers.Add(layer);
                foliage.m_NeedsRebuild = true;
                if (foliage.m_Enabled)
                    WaitForPlants(m_Terrain, [&]()
                                  { RunEditorFrames(camera, 1u, 0.0f); });
                return Capture(camera, TestRenderBackend::EvidenceName("LeafRelief") + PathName(path) + "_" + shape.Name + arm);
            };
            const auto ground = show("Ground", {});
            const auto none = show("None", {});
            const auto leansUp = show("Up", up);
            const auto leansDown = show("Down", down);

            std::array<f64, 3> mean{};
            u64 count = 0;
            u64 inOrder = 0;
            for (sizet pixel = 0; pixel < none.size(); pixel += 4)
            {
                const f64 behind = Luma(ground, pixel);
                const f64 lit = Luma(leansUp, pixel);
                const f64 plain = Luma(none, pixel);
                const f64 dark = Luma(leansDown, pixel);
                if (std::max({ std::abs(lit - behind), std::abs(plain - behind), std::abs(dark - behind) }) < 4.0)
                    continue;
                mean[0] += lit;
                mean[1] += plain;
                mean[2] += dark;
                ++count;
                inOrder += flatCard ? lit < dark : lit > dark;
            }
            ASSERT_GT(count, 20000u) << "no leaves in the frame";
            for (f64& value : mean)
                value /= static_cast<f64>(count);
            const f64 share = static_cast<f64>(inOrder) / static_cast<f64>(count);
            GTEST_LOG_(INFO) << PathName(path) << ' ' << shape.Name << ": " << count << " leaf pixels, luma +v " << mean[0] << ", no map "
                             << mean[1] << ", -v " << mean[2] << ", in order " << share;
            if (flatCard)
            {
                EXPECT_GT(mean[2], mean[0] * 1.2) << "the relief of a flat card is turned over";
            }
            else
            {
                EXPECT_GT(mean[0], mean[1] * 1.05) << "a leaf that leans into the light is no brighter than a flat one";
                EXPECT_LT(mean[2], mean[1] * 0.8) << "a leaf that leans away from the light is no darker than a flat one";
            }
            EXPECT_GT(share, 0.99) << "part of the leaves have their relief turned over";
        }
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, FoliageLeafReliefEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return PathName(info.param); });
} // namespace OloEngine::Tests
