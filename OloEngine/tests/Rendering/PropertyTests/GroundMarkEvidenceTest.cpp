// OLO_TEST_LAYER: L8
// =============================================================================
// GroundMarkEvidenceTest.cpp  (#2206)
//
// Ground marks (Terrain/GroundMark.h) drawn by the real Scene pipeline, on every rendering
// path, in the default (OpenGL) process and the --olo-rhi=vulkan process.
//
// A red band with a blue line along both edges crosses a 64 m terrain, flat for x < 32 m and
// then a ramp, and a white spot lies on it. Seen straight down (image right is +X, image up is -Z).
// Asserted: the band, its lines and the spot are where they were put, the ground beside them is
// untouched; a dyed band gets darker with the sun and a painted spot does not; the order decides
// what lies on top; a faded mark leaves the frame as it was; a script's request applies at the
// next drain.
//
// Writes GroundMark[Off|Dim|DimOff|Below]_<Backend>_<Path>_<Angle>.png to
// OloEditor/assets/tests/visual/. SKIPs cleanly without a GPU context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "../../TestTempDir.h"

#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Terrain/GroundMark.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kSize = 256;
        constexpr u32 kFramesPerCapture = 6;
        constexpr f32 kWorldSize = 64.0f;
        constexpr f32 kHeightScale = 12.0f;
        constexpr u32 kHeightmapSize = 65;
        constexpr f32 kBandZ = 20.0f;
        constexpr f32 kSpotX = 16.0f;

        const char* PathName(RenderingPath path)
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
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(), static_cast<int>(rowBytes)), 0)
                << "could not write " << file;
        }

        u32 Differing(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            u32 pixels = 0;
            for (sizet i = 0; i < a.size(); i += 4)
            {
                int most = 0;
                for (sizet c = 0; c < 3; ++c)
                    most = std::max(most, std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
                pixels += most > 6 ? 1u : 0u;
            }
            return pixels;
        }
    } // namespace

    class GroundMarkEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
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

            const fs::path heightmap = TempDir("ground-mark") / "height.png";
            ASSERT_NO_FATAL_FAILURE(WriteHeightmap(heightmap));

            Entity camera = GetScene().CreateEntity("Camera");
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetViewportSize(kSize, kSize);
            cam.Camera.SetPerspective(glm::radians(45.0f), 0.5f, 1000.0f);
            auto& view = camera.GetComponent<TransformComponent>();
            view.Translation = { kWorldSize * 0.5f, 80.0f, kWorldSize * 0.5f };
            view.SetRotationEuler({ -glm::half_pi<f32>(), 0.0f, 0.0f });

            m_Sun = GetScene().CreateEntity("Sun");
            auto& light = m_Sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(0.1f, -1.0f, 0.1f));
            light.m_Color = glm::vec3(1.0f);
            light.m_Intensity = 2.0f;
            light.m_CastShadows = false;

            Entity ground = GetScene().CreateEntity("Terrain");
            auto& terrain = ground.AddComponent<TerrainComponent>();
            terrain.m_HeightmapPath = heightmap.generic_string();
            terrain.m_WorldSizeX = kWorldSize;
            terrain.m_WorldSizeZ = kWorldSize;
            terrain.m_HeightScale = kHeightScale;
            terrain.m_CollisionEnabled = false;
        }

        void Capture(std::vector<u8>& out, const char* feature)
        {
            RunFrames(kFramesPerCapture);
            u32 w = 0;
            u32 h = 0;
            ASSERT_TRUE(ReadbackComposite(out, w, h)) << "no composited frame to read back";
            ASSERT_EQ(w, kSize);
            ASSERT_EQ(h, kSize);
            WriteEvidence(TestRenderBackend::EvidenceName(feature) + PathName(GetParam()) + "_Top", out);
        }

        // Linear mean colour of a few pixels over a place on the flat ground.
        static glm::vec3 Over(const std::vector<u8>& frame, f32 x, f32 z)
        {
            const f32 metresPerPixel = 2.0f * 80.0f * std::tan(glm::radians(22.5f)) / static_cast<f32>(kSize);
            const auto px = static_cast<i32>(std::lround(kSize * 0.5f + (x - kWorldSize * 0.5f) / metresPerPixel));
            const auto py = static_cast<i32>(kSize) - 1 - static_cast<i32>(std::lround(kSize * 0.5f + (z - kWorldSize * 0.5f) / metresPerPixel));
            glm::vec3 sum(0.0f);
            for (i32 dy = -1; dy <= 1; ++dy)
                for (i32 dx = -1; dx <= 1; ++dx)
                    for (i32 c = 0; c < 3; ++c)
                        sum[c] += std::pow(static_cast<f32>(frame[static_cast<sizet>((py + dy) * static_cast<i32>(kSize) + px + dx) * 4u + static_cast<sizet>(c)]) / 255.0f, 2.2f);
            return sum / 9.0f;
        }

        void PlaceBand(UUID id, u8 order, f32 opacity = 1.0f)
        {
            const std::array<GroundBandPoint, 2> line{ { { { 6.0f, kBandZ }, 6.0f }, { { 58.0f, kBandZ }, 6.0f } } };
            GroundBandStyle style;
            style.Fill = { 1.0f, 0.1f, 0.1f, 0.7f };
            style.Edge = { 0.05f, 0.1f, 1.0f, 1.0f };
            style.EdgeWidth = 1.5f;
            style.Texel = 0.125f;
            const auto image = BakeGroundBand(line, {}, style, GroundMarkBlend::Dye);
            std::string reason;
            const auto texture = CreateGroundMarkTexture(image, reason);
            ASSERT_TRUE(texture) << reason;
            auto placement = PlacementOf(image, 0.0f, kHeightScale, GroundMarkBlend::Dye, order);
            placement.Opacity = opacity;
            ASSERT_TRUE(SetGroundMark(GetScene(), id, texture, placement));
        }

        void PlaceSpot(UUID id, u8 order)
        {
            GroundDiscStyle style;
            style.Fill = { 0.8f, 0.8f, 0.8f, 1.0f };
            const auto image = BakeGroundDisc(style, GroundMarkBlend::Paint);
            std::string reason;
            const auto texture = CreateGroundMarkTexture(image, reason);
            ASSERT_TRUE(texture) << reason;
            GroundMarkPlacement placement;
            placement.Centre = { kSpotX, 0.0f, kBandZ };
            placement.Size = { 6.0f, 20.0f, 6.0f };
            placement.Order = order;
            ASSERT_TRUE(SetGroundMark(GetScene(), id, texture, placement));
        }

        Entity m_Sun;
    };

    TEST_P(GroundMarkEvidence, ABandDyesTheGroundInItsOwnLight)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        std::vector<u8> off, on, dimOff, dimOn;
        ASSERT_NO_FATAL_FAILURE(Capture(off, "GroundMarkOff"));
        const UUID band, spot;
        ASSERT_NO_FATAL_FAILURE(PlaceBand(band, 1));
        ASSERT_NO_FATAL_FAILURE(PlaceSpot(spot, 2));
        ASSERT_NO_FATAL_FAILURE(Capture(on, "GroundMark"));

        const glm::vec3 ground = Over(off, 26.0f, kBandZ), fill = Over(on, 26.0f, kBandZ), edge = Over(on, 26.0f, kBandZ + 5.2f),
                        beside = Over(on, 26.0f, kBandZ + 9.0f), white = Over(on, kSpotX, kBandZ);
        std::cout << "[GroundMark] " << PathName(GetParam()) << " ground " << ground.r << " " << ground.g << " " << ground.b << ", band " << fill.r << " "
                  << fill.g << " " << fill.b << ", line " << edge.r << " " << edge.g << " " << edge.b << '\n';
        ASSERT_GT(ground.g, 0.02f) << "the control frame is dark where the ground should be lit";
        EXPECT_NEAR(fill.r / ground.r, 1.0f, 0.1f) << "red ground keeps its red";
        EXPECT_NEAR(fill.g / ground.g, 0.37f, 0.08f) << "and loses its green: 0.3 uncovered and a tenth of 0.7";
        EXPECT_NEAR(edge.b / ground.b, 1.0f, 0.12f) << "the line along the edge is blue";
        EXPECT_LT(edge.r / ground.r, 0.25f);
        EXPECT_NEAR(beside.g, Over(off, 26.0f, kBandZ + 9.0f).g, 0.01f) << "the ground beside the band is untouched";
        EXPECT_NEAR(white.g, 0.8f, 0.1f) << "the spot covers the band";
        EXPECT_LT(Over(on, 54.0f, kBandZ).g, 0.6f * Over(off, 54.0f, kBandZ).g) << "the band follows the ground up the ramp";

        // A quarter of the light: the dyed band goes down with the ground, the painted spot does not.
        m_Sun.GetComponent<DirectionalLightComponent>().m_Intensity = 0.5f;
        ASSERT_NO_FATAL_FAILURE(Capture(dimOn, "GroundMarkDim"));
        GetScene().ScriptDestroyEntity(band);
        GetScene().ScriptDestroyEntity(spot);
        ASSERT_NO_FATAL_FAILURE(Capture(dimOff, "GroundMarkDimOff"));
        const glm::vec3 darkGround = Over(dimOff, 26.0f, kBandZ), darkFill = Over(dimOn, 26.0f, kBandZ);
        ASSERT_LT(darkGround.g, 0.6f * ground.g) << "the sun did not go down, so the comparison means nothing";
        EXPECT_NEAR(darkFill.g / darkGround.g, fill.g / ground.g, 0.08f) << "a dyed band must not glow in the dark";
        EXPECT_NEAR(Over(dimOn, kSpotX, kBandZ).g, white.g, 0.05f);
    }

    TEST_P(GroundMarkEvidence, TheOrderDecidesWhatLiesOnTopAndAFadedMarkIsGone)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        std::vector<u8> off, above, below, half, gone;
        ASSERT_NO_FATAL_FAILURE(Capture(off, "GroundMarkOff"));
        const UUID band, spot;
        ASSERT_NO_FATAL_FAILURE(PlaceBand(band, 1));
        ASSERT_NO_FATAL_FAILURE(PlaceSpot(spot, 2));
        ASSERT_NO_FATAL_FAILURE(Capture(above, "GroundMark"));
        // Nothing moves: only the order changes.
        ASSERT_NO_FATAL_FAILURE(PlaceSpot(spot, 0));
        ASSERT_NO_FATAL_FAILURE(Capture(below, "GroundMarkBelow"));
        EXPECT_GT(Over(above, kSpotX, kBandZ).g, 0.6f);
        EXPECT_LT(Over(below, kSpotX, kBandZ).g, 0.45f) << "the band dyes the spot under it";

        GetScene().ScriptDestroyEntity(spot);
        ASSERT_TRUE(SetGroundMarkOpacity(GetScene(), band, 0.5f));
        ASSERT_NO_FATAL_FAILURE(Capture(half, "GroundMarkHalf"));
        ASSERT_TRUE(SetGroundMarkOpacity(GetScene(), band, 0.0f));
        ASSERT_NO_FATAL_FAILURE(Capture(gone, "GroundMarkGone"));
        const f32 full = Over(above, 26.0f, kBandZ).g, ground = Over(off, 26.0f, kBandZ).g, middle = Over(half, 26.0f, kBandZ).g;
        EXPECT_GT(middle, full + 0.2f * (ground - full));
        EXPECT_LT(middle, ground - 0.2f * (ground - full));
        EXPECT_GT(Differing(above, off), 2'000u) << "the marks are not in the frame, so the comparison means nothing";
        EXPECT_LT(Differing(gone, off), 20u);
    }

    // A script never changes the scene inline (script-structural-command-safe-point.md).
    TEST_P(GroundMarkEvidence, AScriptRequestAppliesAtTheNextDrain)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        GroundDiscStyle style;
        style.Fill = { 1.0f, 1.0f, 1.0f, 1.0f };
        std::string reason;
        const auto texture = CreateGroundMarkTexture(BakeGroundDisc(style, GroundMarkBlend::Paint), reason);
        ASSERT_TRUE(texture) << reason;
        GroundMarkPlacement placement;
        placement.Centre = { 20.0f, 0.0f, 20.0f };
        placement.Size = glm::vec3(8.0f);
        const UUID id;
        GetScene().ScriptSetGroundMark(id, texture, placement);
        EXPECT_FALSE(GetScene().TryGetEntityWithUUID(id)) << "a script request must not change the scene inline";
        std::vector<u8> frame;
        ASSERT_NO_FATAL_FAILURE(Capture(frame, "GroundMarkScript"));
        const auto mark = GetScene().TryGetEntityWithUUID(id);
        ASSERT_TRUE(mark);
        EXPECT_TRUE(GetScene().IsRuntimeOwned(*mark)) << "a save would restore the mark";

        // Moved, with the image it has.
        placement.Centre.x = 40.0f;
        GetScene().ScriptSetGroundMark(id, nullptr, placement);
        ASSERT_NO_FATAL_FAILURE(Capture(frame, "GroundMarkScript"));
        EXPECT_NEAR(mark->GetComponent<TransformComponent>().Translation.x, 40.0f, 1e-4f);
        EXPECT_EQ(mark->GetComponent<DecalComponent>().m_AlbedoTexture, texture);

        // A mark is never made of somebody else's entity.
        Entity other = GetScene().CreateEntity("Not a mark");
        EXPECT_FALSE(SetGroundMark(GetScene(), other.GetUUID(), texture, placement));
        EXPECT_FALSE(other.HasComponent<DecalComponent>());

        GetScene().ScriptDestroyEntity(id);
        ASSERT_NO_FATAL_FAILURE(Capture(frame, "GroundMarkScript"));
        EXPECT_FALSE(GetScene().TryGetEntityWithUUID(id));
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, GroundMarkEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
