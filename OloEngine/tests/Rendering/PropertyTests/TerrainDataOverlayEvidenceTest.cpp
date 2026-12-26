// OLO_TEST_LAYER: L8
// =============================================================================
// TerrainDataOverlayEvidenceTest.cpp  (#1754)
//
// The terrain data overlay drawn by the real Scene pipeline, on every rendering
// path, in the default (OpenGL) process and the --olo-rhi=vulkan process.
//
// The terrain is a 64 m square: flat for x < 32 m, then a ramp up to a plateau.
// The overlay field marks three quadrant classes, each with its own colour and
// pattern: magenta solid (x < 32, z < 32), yellow cross-hatch (x < 32, z >= 32)
// and cyan diagonal stripes (x >= 32). Looking straight down (image right is +X,
// image up is -Z), the test asserts each class lands in its quadrant (the
// field's orientation), the striped class carries its pattern, whose stripes rise
// to the right on both backends as the legend shows them, and the frame with the
// overlay hidden is the terrain alone (the A/B control).
//
// A 20 m wall stands on the flat part inside the projection box. Looking level
// at its face, the overlay's normal threshold keeps the wall uncovered; with
// the threshold at 0 (the negative control) the same face takes the overlay.
// That pins DecalComponent::m_NormalAngleThreshold, which no decal shader read
// before #1754.
//
// Pines stand on the flat part in one test (#2282). Their crowns lie inside the projection box and
// a leaf may face any way, so the overlay painted some of a crown's pixels and not others, and
// others again after each step of the camera. Every plant pixel must keep its picture, on every
// step, and every ground pixel beside a plant must still take the overlay.
//
// Writes TerrainDataOverlay[Off|Wall|WallNoThreshold]_<Backend>_<Path>_<Angle>.png
// to OloEditor/assets/tests/visual/. SKIPs cleanly without a GPU context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "../../TestTempDir.h"

#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PlantEntityID.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kSize = 256;
        // The scene is still, with no TAA and no auto exposure: every capture here read back
        // the same bytes after its first frame as after its sixth on lavapipe, in every
        // path. Two leaves a frame of margin; six cost the software Vulkan job three times
        // as much (lavapipe-scene-cost-is-cpu-geometry-and-settle-frames.md).
        constexpr u32 kFramesPerCapture = 2;
        constexpr f32 kWorldSize = 64.0f;
        constexpr f32 kHeightScale = 12.0f;
        constexpr u32 kHeightmapSize = 65;

        enum Quadrant : u8
        {
            NearWest = 0, // x < 32, z < 32: magenta, solid
            FarWest = 1,  // x < 32, z >= 32: yellow, cross-hatch
            East = 2      // x >= 32: cyan, diagonal stripes
        };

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

        // Flat for x < 32 m, a ramp to kHeightScale by x = 48 m, then a plateau.
        void WriteHeightmap(const fs::path& file)
        {
            std::vector<u8> pixels(static_cast<sizet>(kHeightmapSize) * kHeightmapSize);
            for (u32 y = 0; y < kHeightmapSize; ++y)
                for (u32 x = 0; x < kHeightmapSize; ++x)
                    pixels[static_cast<sizet>(y) * kHeightmapSize + x] =
                        static_cast<u8>(std::lround(std::clamp((static_cast<f32>(x) - 32.0f) / 16.0f, 0.0f, 1.0f) * 255.0f));
            ASSERT_NE(::stbi_write_png(file.string().c_str(), static_cast<int>(kHeightmapSize), static_cast<int>(kHeightmapSize), 1,
                                       pixels.data(), static_cast<int>(kHeightmapSize)),
                      0);
        }

        // Rows arrive bottom-up; the PNG is written top-down.
        void WriteEvidence(const std::string& name, const std::vector<u8>& rgba)
        {
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            const std::string file = (dir / (name + ".png")).string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(rgba.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(rgba.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes, topDown.data() + static_cast<sizet>(y) * rowBytes);
            ::stbi_flip_vertically_on_write(0);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }

        struct Region
        {
            f32 R = 0.0f, G = 0.0f, B = 0.0f;
            f32 LumaStdDev = 0.0f;
        };

        // Mean colour and luminance spread over a square of the bottom-up frame,
        // given in top-down image coordinates (the way the PNG reads).
        Region Measure(const std::vector<u8>& rgba, u32 cx, u32 cyTopDown, u32 half)
        {
            f64 r = 0.0, g = 0.0, b = 0.0, l = 0.0, l2 = 0.0;
            u32 n = 0;
            for (u32 y = cyTopDown - half; y < cyTopDown + half; ++y)
            {
                const u32 row = kSize - 1u - y;
                for (u32 x = cx - half; x < cx + half; ++x)
                {
                    const sizet i = (static_cast<sizet>(row) * kSize + x) * 4u;
                    const f64 pr = rgba[i] / 255.0, pg = rgba[i + 1] / 255.0, pb = rgba[i + 2] / 255.0;
                    const f64 luma = 0.2126 * pr + 0.7152 * pg + 0.0722 * pb;
                    r += pr;
                    g += pg;
                    b += pb;
                    l += luma;
                    l2 += luma * luma;
                    ++n;
                }
            }
            const f64 mean = l / n;
            return { static_cast<f32>(r / n), static_cast<f32>(g / n), static_cast<f32>(b / n),
                     static_cast<f32>(std::sqrt(std::max(0.0, l2 / n - mean * mean))) };
        }

        // Mean luminance change between each pixel of a square and the one (dx, dy) from it, in
        // top-down image coordinates: small along a stripe, large across it.
        f32 StepAlong(const std::vector<u8>& rgba, u32 cx, u32 cyTopDown, u32 half, i32 dx, i32 dy)
        {
            const auto luma = [&](i32 x, i32 y)
            {
                const sizet i = (static_cast<sizet>(kSize - 1 - y) * kSize + static_cast<sizet>(x)) * 4u;
                return 0.2126 * rgba[i] / 255.0 + 0.7152 * rgba[i + 1] / 255.0 + 0.0722 * rgba[i + 2] / 255.0;
            };
            f64 sum = 0.0;
            u32 n = 0;
            for (i32 y = static_cast<i32>(cyTopDown - half); y < static_cast<i32>(cyTopDown + half); ++y)
            {
                for (i32 x = static_cast<i32>(cx - half); x < static_cast<i32>(cx + half); ++x)
                {
                    sum += std::abs(luma(x, y) - luma(x + dx, y + dy));
                    ++n;
                }
            }
            return static_cast<f32>(sum / n);
        }

        TerrainOverlayLegend Legend()
        {
            TerrainOverlayLegend legend;
            legend.Title = "Quadrants";
            legend.Classes.Add({ "Near west", glm::vec3(1.0f, 0.0f, 1.0f), TerrainOverlayPattern::Solid });
            legend.Classes.Add({ "Far west", glm::vec3(1.0f, 1.0f, 0.0f), TerrainOverlayPattern::CrossHatch });
            legend.Classes.Add({ "East", glm::vec3(0.0f, 1.0f, 1.0f), TerrainOverlayPattern::Diagonal });
            return legend;
        }

        TerrainOverlayImage QuadrantImage()
        {
            TerrainOverlayField field = TerrainOverlayField::Empty(64, 64);
            for (u32 z = 0; z < 64; ++z)
                for (u32 x = 0; x < 64; ++x)
                    field.Classes[static_cast<i32>(z * 64 + x)] = x >= 32 ? East : (z < 32 ? NearWest : FarWest);
            TerrainOverlayBakeSettings settings;
            settings.Resolution = 512;
            return BakeTerrainOverlay(field, Legend(), settings);
        }
    } // namespace

    class TerrainDataOverlayEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kSize, kSize);
            auto& rs = Renderer3D::GetRendererSettings();
            rs.Path = GetParam();
            rs.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            pp.Tonemap = TonemapOperator::None;
            Renderer3D::ApplyRendererSettings();

            const fs::path heightmap = TempDir("terrain-data-overlay") / "height.png";
            ASSERT_NO_FATAL_FAILURE(WriteHeightmap(heightmap));

            m_Camera = GetScene().CreateEntity("Camera");
            auto& cam = m_Camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetViewportSize(kSize, kSize);

            Entity sun = GetScene().CreateEntity("Sun");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.m_Direction = glm::normalize(glm::vec3(0.3f, -0.9f, 0.2f));
            dl.m_Color = glm::vec3(1.0f);
            dl.m_Intensity = 2.0f;
            dl.m_CastShadows = false;

            m_Terrain = GetScene().CreateEntity("Terrain");
            auto& terrain = m_Terrain.AddComponent<TerrainComponent>();
            terrain.m_HeightmapPath = heightmap.generic_string();
            terrain.m_WorldSizeX = kWorldSize;
            terrain.m_WorldSizeZ = kWorldSize;
            terrain.m_HeightScale = kHeightScale;
            terrain.m_CollisionEnabled = false;

            // A grey wall on the flat part, its +X face at x = 17 m, inside the projection box.
            m_Wall = GetScene().CreateEntity("Wall");
            auto& wt = m_Wall.GetComponent<TransformComponent>();
            wt.Translation = { 16.0f, 10.0f, 40.0f };
            wt.Scale = { 2.0f, 20.0f, 20.0f };
            auto& mesh = m_Wall.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                mesh.m_MeshSource = cube->GetMeshSource();
            auto& material = m_Wall.AddComponent<MaterialComponent>();
            material.m_Material.SetBaseColorFactor(glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
            material.m_Material.SetMetallicFactor(0.0f);
            material.m_Material.SetRoughnessFactor(1.0f);
        }

        // Straight down over the terrain's centre: image right is +X, image up is -Z.
        void LookDown()
        {
            auto& transform = m_Camera.GetComponent<TransformComponent>();
            transform.Translation = { kWorldSize * 0.5f, 80.0f, kWorldSize * 0.5f };
            transform.SetRotationEuler({ -glm::half_pi<f32>(), 0.0f, 0.0f });
            m_Camera.GetComponent<CameraComponent>().Camera.SetPerspective(glm::radians(45.0f), 0.5f, 1000.0f);
        }

        // Level with the wall's middle, looking along -X at its +X face. Orthographic: 0.5 m
        // from the face, the 20 m view filling the frame with it, so a pixel's footprint
        // (0.078 m) is large next to the distance (the case a distance-based silhouette
        // test took for a depth step).
        void LookAtWall(bool orthographic = false)
        {
            auto& transform = m_Camera.GetComponent<TransformComponent>();
            transform.Translation = { orthographic ? 17.5f : 30.0f, 10.0f, 40.0f };
            transform.SetRotationEuler({ 0.0f, glm::half_pi<f32>(), 0.0f });
            if (orthographic)
                m_Camera.GetComponent<CameraComponent>().Camera.SetOrthographic(20.0f, 0.1f, 1000.0f);
            else
                m_Camera.GetComponent<CameraComponent>().Camera.SetPerspective(glm::radians(50.0f), 0.5f, 1000.0f);
        }

        void ExpectTheThresholdKeepsTheOverlayOffTheWall(bool orthographic)
        {
            LookAtWall(orthographic);
            const TerrainOverlayImage image = QuadrantImage();
            ASSERT_GT(image.Width, 0u);
            const char* const angle = orthographic ? "WallOrthographic" : "Wall";

            std::vector<u8> off;
            ASSERT_NO_FATAL_FAILURE(Capture(off));
            WriteEvidence(EvidenceName("TerrainDataOverlayOff", angle), off);

            // The wall's face fills the middle of the frame.
            const u32 c = kSize / 2;
            constexpr u32 kHalf = 16;
            const Region wallOff = Measure(off, c, c, kHalf);

            ASSERT_TRUE(ShowTerrainOverlay(GetScene(), m_Terrain, image));
            std::vector<u8> on;
            ASSERT_NO_FATAL_FAILURE(Capture(on));
            WriteEvidence(EvidenceName("TerrainDataOverlayWall", angle), on);
            const Region wallOn = Measure(on, c, c, kHalf);

            // The negative control: the same overlay with no threshold covers the wall.
            TerrainOverlayPresentation everywhere;
            everywhere.NormalThreshold = 0.0f;
            ASSERT_TRUE(ShowTerrainOverlay(GetScene(), m_Terrain, image, everywhere));
            std::vector<u8> uncovered;
            ASSERT_NO_FATAL_FAILURE(Capture(uncovered));
            WriteEvidence(EvidenceName("TerrainDataOverlayWallNoThreshold", angle), uncovered);
            const Region wallControl = Measure(uncovered, c, c, kHalf);

            const auto delta = [](const Region& a, const Region& b)
            { return std::abs(a.R - b.R) + std::abs(a.G - b.G) + std::abs(a.B - b.B); };
            std::cout << "[TerrainDataOverlay] " << EvidenceName("TerrainDataOverlayWall", angle) << " wall delta with threshold "
                      << delta(wallOn, wallOff) << ", without " << delta(wallControl, wallOff) << '\n';
            EXPECT_GT(wallOff.R + wallOff.G + wallOff.B, 0.1f) << "the wall is not in the frame, so the comparison means nothing";
            EXPECT_GT(delta(wallControl, wallOff), 0.15f) << "with no threshold the overlay must project onto the wall (the control)";
            EXPECT_LT(delta(wallOn, wallOff), 0.03f) << "the default threshold must keep the overlay off a vertical wall";
        }

        void Capture(std::vector<u8>& out)
        {
            RunFrames(kFramesPerCapture);
            u32 w = 0;
            u32 h = 0;
            ASSERT_TRUE(ReadbackComposite(out, w, h)) << "no composited frame to read back";
            ASSERT_EQ(w, kSize);
            ASSERT_EQ(h, kSize);
        }

        // The quadrant capture: each class lands in its quadrant with its pattern,
        // and hiding the overlay restores the terrain. `variant` names the cell. Below a
        // render scale of 1 the frame is drawn into the [0, scale) corner of the target,
        // texel (0, 0) on both backends: the bottom rows of the GL-ordered readback on
        // GL and its top rows on Vulkan (RHI::RenderTargetRowsAreBottomUp), so each
        // probe is moved into that corner.
        void ExpectQuadrants(const char* variant, f32 renderScale = 1.0f)
        {
            LookDown();
            const TerrainOverlayImage image = QuadrantImage();
            ASSERT_GT(image.Width, 0u);
            const std::string angle = std::string("Top") + variant;

            std::vector<u8> off;
            ASSERT_NO_FATAL_FAILURE(Capture(off));
            WriteEvidence(EvidenceName("TerrainDataOverlayOff", angle.c_str()), off);

            ASSERT_TRUE(ShowTerrainOverlay(GetScene(), m_Terrain, image));
            ASSERT_TRUE(IsTerrainOverlayShown(GetScene(), m_Terrain));
            // Presentation only: the overlay is runtime-owned, so a save never contains it (#1712).
            u32 overlays = 0;
            for (const UUID child : m_Terrain.Children())
            {
                const auto entity = GetScene().TryGetEntityWithUUID(child);
                if (entity && entity->HasComponent<DecalComponent>())
                {
                    ++overlays;
                    EXPECT_TRUE(GetScene().IsRuntimeOwned(*entity)) << "a save would restore the overlay";
                }
            }
            EXPECT_EQ(overlays, 1u) << "one overlay decal under the terrain";
            std::vector<u8> on;
            ASSERT_NO_FATAL_FAILURE(Capture(on));
            WriteEvidence(EvidenceName("TerrainDataOverlay", angle.c_str()), on);

            // The 45 degree view from 80 m spans about 66 m: the terrain fills the frame.
            // The wall stands at z 30-50 on the west half, so the far-west probe sits past it.
            const auto pixel = [](f32 worldX, f32 worldZ)
            {
                const f32 metresPerPixel = 2.0f * 80.0f * std::tan(glm::radians(22.5f)) / static_cast<f32>(kSize);
                return glm::uvec2(static_cast<u32>(std::lround(kSize * 0.5f + (worldX - kWorldSize * 0.5f) / metresPerPixel)),
                                  static_cast<u32>(std::lround(kSize * 0.5f + (worldZ - kWorldSize * 0.5f) / metresPerPixel)));
            };
            const auto corner = [renderScale](glm::uvec2 p)
            {
                const f32 size = static_cast<f32>(kSize);
                const f32 rowFromBottom = (size - 1.0f - static_cast<f32>(p.y)) * renderScale;
                const f32 firstRow = RHI::RenderTargetRowsAreBottomUp() ? 0.0f : size * (1.0f - renderScale);
                return glm::uvec2(static_cast<u32>(std::lround(static_cast<f32>(p.x) * renderScale)),
                                  static_cast<u32>(std::lround(size - 1.0f - (firstRow + rowFromBottom))));
            };
            const glm::uvec2 nearWest = corner(pixel(10.0f, 12.0f));
            const glm::uvec2 farWest = corner(pixel(6.0f, 57.0f));
            const glm::uvec2 east = corner(pixel(54.0f, 32.0f));
            const u32 kHalf = std::max(4u, static_cast<u32>(std::lround(10.0f * renderScale)));
            const Region nwOff = Measure(off, nearWest.x, nearWest.y, kHalf), nwOn = Measure(on, nearWest.x, nearWest.y, kHalf);
            const Region fwOff = Measure(off, farWest.x, farWest.y, kHalf), fwOn = Measure(on, farWest.x, farWest.y, kHalf);
            const Region eOff = Measure(off, east.x, east.y, kHalf), eOn = Measure(on, east.x, east.y, kHalf);
            std::cout << "[TerrainDataOverlay] " << EvidenceName("TerrainDataOverlay", angle.c_str()) << " near-west dRGB (" << nwOn.R - nwOff.R
                      << ", " << nwOn.G - nwOff.G << ", " << nwOn.B - nwOff.B << ") far-west (" << fwOn.R - fwOff.R << ", "
                      << fwOn.G - fwOff.G << ", " << fwOn.B - fwOff.B << ") east (" << eOn.R - eOff.R << ", " << eOn.G - eOff.G << ", "
                      << eOn.B - eOff.B << ") east luma spread " << eOff.LumaStdDev << " -> " << eOn.LumaStdDev << '\n';

            EXPECT_GT(nwOff.G, 0.05f) << "the control frame is dark where the terrain should be lit";
            // Magenta over the near west: red and blue rise against green.
            EXPECT_GT((nwOn.R - nwOff.R) - (nwOn.G - nwOff.G), 0.15f) << "near west is not magenta";
            EXPECT_GT((nwOn.B - nwOff.B) - (nwOn.G - nwOff.G), 0.15f) << "near west is not magenta";
            // Yellow over the far west: red and green rise against blue.
            EXPECT_GT((fwOn.G - fwOff.G) - (fwOn.B - fwOff.B), 0.1f) << "far west is not yellow (the field's z is flipped?)";
            // Cyan over the east: green and blue rise against red.
            EXPECT_GT((eOn.B - eOff.B) - (eOn.R - eOff.R), 0.15f) << "east is not cyan (the field's x is flipped?)";
            // The stripes: the striped class varies in luminance far more than the plain
            // terrain under it. Plain terrain stays below 0.003 here; the stripes give 0.05
            // at full scale and 0.03 at 0.6, where fewer pixels per stripe soften them.
            EXPECT_GT(eOn.LumaStdDev, eOff.LumaStdDev + 0.02f) << "the east class's diagonal stripes are not visible";

            const f32 rising = StepAlong(on, east.x, east.y, kHalf, 2, -2), falling = StepAlong(on, east.x, east.y, kHalf, 2, 2);
            std::cout << "[TerrainDataOverlay] " << EvidenceName("TerrainDataOverlay", angle.c_str()) << " east step along / " << rising
                      << ", along \\ " << falling << '\n';
            EXPECT_LT(rising * 2.0f, falling) << "the stripes must rise to the right, as the legend's do";

            // Hiding restores the terrain alone.
            HideTerrainOverlay(GetScene(), m_Terrain);
            EXPECT_FALSE(IsTerrainOverlayShown(GetScene(), m_Terrain));
            std::vector<u8> hidden;
            ASSERT_NO_FATAL_FAILURE(Capture(hidden));
            const Region nwHidden = Measure(hidden, nearWest.x, nearWest.y, kHalf);
            EXPECT_NEAR(nwHidden.R, nwOff.R, 0.02f) << "the hidden overlay still tints the terrain";
            EXPECT_NEAR(nwHidden.B, nwOff.B, 0.02f) << "the hidden overlay still tints the terrain";
        }

        // Pines on the terrain, a camera that takes a few steps, and each step without and with the
        // overlay: no plant pixel changes, and the ground takes the overlay right up to the plants.
        void ExpectPlantsUntouched(const char* variant)
        {
            GetScene().DestroyEntity(m_Wall);
            auto& foliage = m_Terrain.AddComponent<FoliageComponent>();
            foliage.m_Enabled = true;
            FoliageLayer pines;
            pines.Name = "Pines";
            pines.MeshPath = "SandboxProject/Assets/Models/Vegetation/pine.obj";
            pines.Density = 0.02f;
            pines.SplatmapChannel = -1;
            pines.MinSlopeAngle = 0.0f;
            pines.MaxSlopeAngle = 60.0f;
            pines.MinHeight = 7.0f;
            pines.MaxHeight = 10.0f;
            pines.ViewDistance = 400.0f;
            pines.FadeStartDistance = 360.0f;
            // Both near representations in one frame: meshes in front, cards behind.
            pines.UseAuthoredMesh = true;
            pines.MeshViewDistance = 50.0f;
            pines.MeshFadeStartDistance = 45.0f;
            pines.WindStrength = 0.0f; // the same crowns in both frames of a pair
            pines.BaseColor = glm::vec3(0.18f, 0.42f, 0.14f);
            foliage.m_Layers.Add(pines);
            foliage.m_NeedsRebuild = true;

            const TerrainOverlayImage image = QuadrantImage();
            const i32 ground = static_cast<i32>(std::to_underlying(static_cast<entt::entity>(m_Terrain)));
            m_Camera.GetComponent<CameraComponent>().Camera.SetPerspective(glm::radians(45.0f), 0.5f, 1000.0f);
            const auto stepTo = [&](u32 step)
            {
                auto& transform = m_Camera.GetComponent<TransformComponent>();
                transform.Translation = { 20.0f + 0.37f * static_cast<f32>(step), 26.0f, 74.0f - 0.23f * static_cast<f32>(step) };
                transform.SetRotationEuler({ -0.6f, 0.0f, 0.0f });
            };
            stepTo(0);
            std::vector<u8> off, on;
            ASSERT_NO_FATAL_FAILURE(Capture(off));
            for (u32 i = 0; i < 500 && (foliage.m_NeedsRebuild || foliage.m_Renderer->IsRebuilding()); ++i)
                RunFrames(1);
            ASSERT_GT(foliage.m_Renderer->GetTotalInstanceCount(), 0u) << "no pines were planted";

            constexpr u32 kSteps = 6;
            for (u32 step = 0; step < kSteps; ++step)
            {
                SCOPED_TRACE(step);
                stepTo(step);
                HideTerrainOverlay(GetScene(), m_Terrain);
                ASSERT_NO_FATAL_FAILURE(Capture(off));
                const Ref<Framebuffer> scene = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(scene);
                ASSERT_EQ(scene->GetSpecification().Width, kSize);
                ASSERT_EQ(scene->GetSpecification().Height, kSize);
                std::vector<i32> ids(static_cast<sizet>(kSize) * kSize, -1);
                ReadbackR32Int(scene->GetColorAttachmentHandle(1), kSize, kSize, ids);

                ASSERT_TRUE(ShowTerrainOverlay(GetScene(), m_Terrain, image));
                ASSERT_NO_FATAL_FAILURE(Capture(on));
                const Ref<Framebuffer> marked = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(marked);
                std::vector<i32> underOverlay(ids.size(), -1);
                ReadbackR32Int(marked->GetColorAttachmentHandle(1), kSize, kSize, underOverlay);
                EXPECT_EQ(underOverlay, ids) << "a click on the overlay must select what it lies on";
                if (step == 0 || step + 1 == kSteps)
                {
                    const std::string angle = std::string(variant) + std::to_string(step);
                    WriteEvidence(EvidenceName("TerrainDataOverlayOff", angle.c_str()), off);
                    WriteEvidence(EvidenceName("TerrainDataOverlay", angle.c_str()), on);
                }

                u32 plants = 0, painted = 0, open = 0, covered = 0, beside = 0, bare = 0;
                for (u32 y = 2; y + 2 < kSize; ++y)
                {
                    for (u32 x = 2; x + 2 < kSize; ++x)
                    {
                        // How many of the nine pixels here show a plant, and the ground.
                        u32 plantsHere = 0, groundHere = 0;
                        for (u32 dy = 0; dy < 3; ++dy)
                        {
                            for (u32 dx = 0; dx < 3; ++dx)
                            {
                                const i32 id = ids[static_cast<sizet>(y + dy - 1) * kSize + x + dx - 1];
                                plantsHere += id == PlantEntityID(ground) ? 1u : 0u;
                                groundHere += id == ground ? 1u : 0u;
                            }
                        }
                        const sizet at = static_cast<sizet>(y) * kSize + x;
                        int most = 0;
                        for (sizet c = 0; c < 3; ++c)
                            most = std::max(most, std::abs(static_cast<int>(on[at * 4 + c]) - static_cast<int>(off[at * 4 + c])));
                        if (ids[at] == PlantEntityID(ground))
                        {
                            ++plants;
                            painted += most > 6 ? 1u : 0u;
                        }
                        else if (ids[at] == ground && groundHere == 9)
                        {
                            ++open;
                            covered += most > 6 ? 1u : 0u;
                        }
                        else if (ids[at] == ground && plantsHere > 0)
                        {
                            ++beside;
                            bare += most > 6 ? 0u : 1u;
                        }
                    }
                }
                std::cout << "[TerrainDataOverlay] " << EvidenceName("TerrainDataOverlay", variant) << " step " << step << ": " << painted << " of " << plants
                          << " plant pixels painted, " << covered << " of " << open << " open ground pixels covered, " << bare << " of " << beside
                          << " ground pixels beside a plant left bare\n";
                ASSERT_GT(plants, 1'000u) << "no plant wrote its own entity ID, or none is in the frame";
                ASSERT_GT(beside, 200u);
                EXPECT_EQ(painted, 0u) << "the overlay paints the trees";
                EXPECT_GT(covered, open * 99 / 100) << "control: the overlay is on the ground";
                EXPECT_LT(bare, beside / 50) << "a bare rim round the trees";
            }
        }

        [[nodiscard]] std::string EvidenceName(const char* feature, const char* angle) const
        {
            return TestRenderBackend::EvidenceName(feature) + PathName(GetParam()) + "_" + angle;
        }

        Entity m_Camera;
        Entity m_Terrain;
        Entity m_Wall;
    };

    TEST_P(TerrainDataOverlayEvidence, EachClassCoversItsPartOfTheTerrainWithItsPattern)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ExpectQuadrants("");
    }

    // Upscaling: at a reduced render scale the decal reconstructs from depth drawn into
    // a corner of the targets (include/RenderScaleBounds.glsl); the classes must still
    // land in their quadrants.
    TEST_P(TerrainDataOverlayEvidence, ClassesLandInPlaceAtAReducedRenderScale)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct ScopedRenderScale
        {
            f32 Saved = Renderer3D::GetRenderScale();
            ~ScopedRenderScale()
            {
                Renderer3D::SetRenderScale(Saved);
            }
        } restore;
        Renderer3D::SetRenderScale(0.6f);
        ExpectQuadrants("Scale60", 0.6f);
    }

    // A script never changes the scene inline (script-structural-command-safe-point.md):
    // Scene::ScriptSetTerrainOverlay queues the overlay, the next update's drain places it,
    // a queued hide removes it and unlinks it from the terrain, and an authored child
    // decal that happens to share the overlay's name is never reused or removed.
    TEST_P(TerrainDataOverlayEvidence, AScriptRequestAppliesAtTheNextDrainAndHidesCleanly)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        LookDown();
        std::string reason;
        const Ref<Texture2D> texture = CreateTerrainOverlayTexture(QuadrantImage(), reason);
        ASSERT_TRUE(texture) << reason;
        const TerrainOverlayPresentation presentation;
        const i32 childrenBefore = m_Terrain.Children().Num();

        GetScene().ScriptSetTerrainOverlay(m_Terrain.GetUUID(), texture, presentation);
        EXPECT_FALSE(IsTerrainOverlayShown(GetScene(), m_Terrain)) << "a script request must not change the scene inline";
        std::vector<u8> frame;
        ASSERT_NO_FATAL_FAILURE(Capture(frame));
        EXPECT_TRUE(IsTerrainOverlayShown(GetScene(), m_Terrain)) << "the drain did not place the queued overlay";
        EXPECT_EQ(m_Terrain.Children().Num(), childrenBefore + 1);

        GetScene().ScriptSetTerrainOverlay(m_Terrain.GetUUID(), nullptr, presentation);
        ASSERT_NO_FATAL_FAILURE(Capture(frame));
        EXPECT_FALSE(IsTerrainOverlayShown(GetScene(), m_Terrain));
        EXPECT_EQ(m_Terrain.Children().Num(), childrenBefore) << "the destroyed overlay is still listed among the terrain's children";

        Entity authored = GetScene().CreateEntity("Terrain Data Overlay");
        authored.SetParent(m_Terrain);
        authored.AddComponent<DecalComponent>();
        EXPECT_FALSE(IsTerrainOverlayShown(GetScene(), m_Terrain)) << "an authored decal is not the overlay";
        HideTerrainOverlay(GetScene(), m_Terrain);
        EXPECT_TRUE(GetScene().TryGetEntityWithUUID(authored.GetUUID()).has_value()) << "hiding removed an authored decal";
    }

    // A field with one strip on it (#1861): baked and projected around the strip alone, as a
    // script's request does it, it draws the frame the whole field's picture draws. Stretched
    // over the whole terrain, the control, it does not.
    TEST_P(TerrainDataOverlayEvidence, ACroppedPictureDrawsTheWholeFieldsFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        LookDown();
        TerrainOverlayField field = TerrainOverlayField::Empty(256, 256);
        ASSERT_TRUE(PaintStrip(field, { 150.0f, 40.0f }, { 205.0f, 95.0f }, 12.0f, 12.0f, FarWest));
        std::string reason;
        const auto capture = [&](const TerrainOverlayImage& image, const TerrainOverlayRegion& region, const char* angle, std::vector<u8>& frame)
        {
            const Ref<Texture2D> texture = CreateTerrainOverlayTexture(image, reason);
            ASSERT_TRUE(texture) << reason;
            TerrainOverlayPresentation presentation;
            presentation.Region = region;
            GetScene().ScriptSetTerrainOverlay(m_Terrain.GetUUID(), texture, presentation);
            ASSERT_NO_FATAL_FAILURE(Capture(frame));
            ASSERT_TRUE(IsTerrainOverlayShown(GetScene(), m_Terrain));
            WriteEvidence(EvidenceName("TerrainDataOverlayCrop", angle), frame);
        };
        const auto differs = [](const std::vector<u8>& a, const std::vector<u8>& b, sizet i)
        {
            int most = 0;
            for (sizet c = 0; c < 3; ++c)
                most = std::max(most, std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
            return most > 12;
        };
        const auto differing = [&differs](const std::vector<u8>& a, const std::vector<u8>& b)
        {
            u32 pixels = 0;
            for (sizet i = 0; i < a.size(); i += 4)
                pixels += differs(a, b, i) ? 1u : 0u;
            return pixels;
        };
        const TerrainOverlayCrop crop = CropTerrainOverlay(field);
        const TerrainOverlayImage cropped = BakeTerrainOverlay(field, Legend(), crop.Settings);
        ASSERT_LT(cropped.Width, crop.Settings.Resolution);
        std::vector<u8> off, whole, part, stretched;
        ASSERT_NO_FATAL_FAILURE(Capture(off));
        ASSERT_NO_FATAL_FAILURE(capture(BakeTerrainOverlay(field, Legend()), {}, "Whole", whole));
        ASSERT_NO_FATAL_FAILURE(capture(cropped, crop.Region, "Cropped", part));
        ASSERT_NO_FATAL_FAILURE(capture(cropped, {}, "StretchedControl", stretched));
        const u32 drawn = differing(whole, off), wrong = differing(part, whole), control = differing(stretched, whole);
        // Pixels the whole picture leaves bare and the cropped one covers. Placement errors sit
        // beside the strip; a line along the crop's own box edge sits away from it.
        u32 stray = 0;
        for (sizet i = 0; i < off.size(); i += 4)
            stray += !differs(whole, off, i) && differs(part, off, i) && differs(part, whole, i) ? 1u : 0u;
        std::cout << "[TerrainDataOverlay] " << EvidenceName("TerrainDataOverlayCrop", "Cropped") << " strip pixels " << drawn
                  << ", cropped differs in " << wrong << " (" << stray << " on bare terrain), stretched in " << control << '\n';
        EXPECT_GT(drawn, 1'000u) << "the strip is not in the frame, so the comparison means nothing";
        EXPECT_LT(wrong, drawn / 20) << "the crop does not lie where its cells are";
        EXPECT_EQ(stray, 0u) << "the crop covers terrain its field leaves bare (a line along the decal box's edge?)";
        EXPECT_GT(control, drawn / 2);
    }

    // Placement refuses a terrain of another scene before touching either, and the
    // projection box spans the heights the terrain really has, beyond [0, HeightScale].
    TEST_P(TerrainDataOverlayEvidence, PlacementStaysInItsSceneAndSpansTheRealHeights)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        LookDown();
        std::vector<u8> frame;
        ASSERT_NO_FATAL_FAILURE(Capture(frame)); // the terrain's data exists after a frame
        std::string reason;
        const Ref<Texture2D> texture = CreateTerrainOverlayTexture(QuadrantImage(), reason);
        ASSERT_TRUE(texture) << reason;

        Ref<Scene> other = Ref<Scene>::Create();
        const auto entitiesBefore = other->GetAllEntitiesWith<DecalComponent>().size();
        EXPECT_FALSE(PlaceTerrainOverlay(*other, m_Terrain, texture, TerrainOverlayPresentation{}));
        TerrainOverlayPresentation outside;
        outside.Region = { glm::vec2(0.5f), glm::vec2(1.5f) };
        EXPECT_FALSE(PlaceTerrainOverlay(GetScene(), m_Terrain, texture, outside)) << "a region past the terrain's edge";
        EXPECT_EQ(other->GetAllEntitiesWith<DecalComponent>().size(), entitiesBefore) << "a refused placement created a decal";
        EXPECT_FALSE(IsTerrainOverlayShown(GetScene(), m_Terrain));

        auto& surface = m_Terrain.GetComponent<TerrainComponent>();
        ASSERT_TRUE(surface.m_TerrainData);
        const u32 resolution = surface.m_TerrainData->GetResolution();
        TArray<f32> raised;
        raised.Init(3.0f, static_cast<i32>(resolution * resolution)); // SetHeights does not clamp to [0, 1]
        surface.m_TerrainData->SetHeights(resolution, std::move(raised));
        ASSERT_TRUE(PlaceTerrainOverlay(GetScene(), m_Terrain, texture, TerrainOverlayPresentation{}));
        Entity overlay;
        for (const UUID child : m_Terrain.Children())
        {
            if (const auto entity = GetScene().TryGetEntityWithUUID(child); entity && entity->HasComponent<DecalComponent>())
                overlay = *entity;
        }
        ASSERT_TRUE(overlay);
        const f32 centre = overlay.GetComponent<TransformComponent>().Translation.y;
        const f32 half = overlay.GetComponent<DecalComponent>().m_Size.y * 0.5f;
        const f32 surfaceY = 3.0f * surface.m_HeightScale;
        EXPECT_LE(centre - half, surfaceY);
        EXPECT_GE(centre + half, surfaceY) << "the projection box must contain the terrain's real surface";

        // Heights raised after placement: the next frame grows the box over them, without
        // another bake or placement.
        // The new surface lies above the box placed for the old one (its margin included),
        // so only a refresh can cover it.
        const f32 raisedSample = (centre + half) / surface.m_HeightScale + 5.0f;
        const f32 raisedY = raisedSample * surface.m_HeightScale;
        ASSERT_GT(raisedY, centre + half) << "the raised surface must leave the placed box, or the check proves nothing";
        TArray<f32> higher;
        higher.Init(raisedSample, static_cast<i32>(resolution * resolution));
        surface.m_TerrainData->SetHeights(resolution, std::move(higher));
        ASSERT_NO_FATAL_FAILURE(Capture(frame));
        const f32 grownHalf = overlay.GetComponent<DecalComponent>().m_Size.y * 0.5f;
        EXPECT_GT(grownHalf, half) << "the box must grow";
        EXPECT_GE(centre + grownHalf, raisedY) << "the box must follow heights raised after placement";
        EXPECT_FLOAT_EQ(overlay.GetComponent<TransformComponent>().Translation.y, centre) << "it grows about its centre";

        // No height data yet (a script showing it before the terrain's first frame):
        // placed on the nominal [0, HeightScale], and the box follows the heights as soon
        // as they arrive.
        HideTerrainOverlay(GetScene(), m_Terrain);
        const Ref<TerrainData> data = surface.m_TerrainData;
        surface.m_TerrainData = nullptr;
        std::string reason2;
        EXPECT_TRUE(CanPlaceTerrainOverlay(m_Terrain, TerrainOverlayPresentation{}, reason2)) << reason2;
        ASSERT_TRUE(PlaceTerrainOverlay(GetScene(), m_Terrain, texture, TerrainOverlayPresentation{}));
        Entity provisional;
        for (const UUID child : m_Terrain.Children())
        {
            if (const auto entity = GetScene().TryGetEntityWithUUID(child); entity && entity->HasComponent<DecalComponent>())
                provisional = *entity;
        }
        ASSERT_TRUE(provisional);
        const f32 provisionalCentre = provisional.GetComponent<TransformComponent>().Translation.y;
        const f32 placedHalf = provisional.GetComponent<DecalComponent>().m_Size.y * 0.5f;
        ASSERT_GT(raisedY, provisionalCentre + placedHalf) << "the arriving surface must leave the provisional box";
        surface.m_TerrainData = data; // its samples are all raisedSample
        ASSERT_NO_FATAL_FAILURE(Capture(frame));
        const f32 provisionalHalf = provisional.GetComponent<DecalComponent>().m_Size.y * 0.5f;
        EXPECT_GT(provisionalHalf, placedHalf) << "the provisional box must grow";
        EXPECT_GE(provisionalCentre + provisionalHalf, raisedY) << "a box placed before the data must grow over the heights once they arrive";
    }

    TEST_P(TerrainDataOverlayEvidence, TheNormalThresholdKeepsTheOverlayOffWalls)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ExpectTheThresholdKeepsTheOverlayOffTheWall(false);
    }

    // An orthographic camera close to the wall: the silhouette test measures depth steps
    // in pixel footprints, so a continuous wall is still tested and still rejected.
    TEST_P(TerrainDataOverlayEvidence, TheNormalThresholdKeepsTheOverlayOffWallsInOrthographic)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ExpectTheThresholdKeepsTheOverlayOffTheWall(true);
    }

    // A tree kept its picture in some pixels and took the overlay in others, and which ones changed
    // with every step of the camera (#2282).
    TEST_P(TerrainDataOverlayEvidence, PlantsKeepTheirPictureAndTheGroundBesideThemTakesTheOverlay)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ExpectPlantsUntouched("Plants");
    }

    // Decal_OIT.glsl draws the overlay then, a second copy of the same rules.
    TEST_P(TerrainDataOverlayEvidence, PlantsKeepTheirPictureUnderWeightedBlendedTransparency)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct Restore
        {
            bool Enabled = Renderer3D::GetRendererSettings().OITEnabled;
            ~Restore()
            {
                Renderer3D::GetRendererSettings().OITEnabled = Enabled;
                Renderer3D::ApplyRendererSettings();
            }
        } restore;
        Renderer3D::GetRendererSettings().OITEnabled = true;
        Renderer3D::ApplyRendererSettings();
        ExpectPlantsUntouched("PlantsOIT");
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, TerrainDataOverlayEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });

    // MSAA: on Deferred the decal pass reads the resolved depth of a multisampled
    // G-Buffer. Forward and Forward+ have no MSAA setting (RenderingPath.h keeps it
    // in DeferredSettings), so this suite is instantiated for Deferred only: a case
    // the Vulkan scene filter selects must run, never skip.
    class TerrainDataOverlayMsaaEvidence : public TerrainDataOverlayEvidence
    {
    };

    TEST_P(TerrainDataOverlayMsaaEvidence, ClassesLandInPlaceWithDeferredMsaa)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& settings = Renderer3D::GetRendererSettings();
        const u32 saved = settings.Deferred.MSAASampleCount;
        struct Restore
        {
            u32 Samples;
            ~Restore()
            {
                Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = Samples;
                Renderer3D::ApplyRendererSettings();
            }
        } restore{ saved };
        settings.Deferred.MSAASampleCount = 4;
        Renderer3D::ApplyRendererSettings();
        if (Renderer3D::GetRendererSettings().Deferred.MSAASampleCount != 4)
            GTEST_SKIP() << "4x MSAA is unsupported on this device";
        ExpectQuadrants("Msaa4");
    }

    INSTANTIATE_TEST_SUITE_P(DeferredOnly, TerrainDataOverlayMsaaEvidence, ::testing::Values(RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
