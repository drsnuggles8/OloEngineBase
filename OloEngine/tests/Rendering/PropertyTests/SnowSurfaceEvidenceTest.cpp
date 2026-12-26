// OLO_TEST_LAYER: integration
// =============================================================================
// SnowSurfaceEvidenceTest.cpp — the published snow map (issue #2165) on the
// real pipeline, on every rendering path and both backends.
//
// 1. A flat terrain carries one strip per kind of snow, a bare strip and a groomed
//    run across them. The bare strip must equal the frame without any snow, byte
//    for byte: no snow means none. Forward+ and Deferred must match Forward.
// 2. The same stand of trees drawn as meshes and as impostors gains the same
//    brightness from the same canopy load, so no level of detail changes a tree's snow.
// 3. That stand without snow, from above in the sun, is about as bright and as green
//    as impostors as it is as meshes with their own shade (#2345).
//
// Evidence PNGs: SnowSurface[Off]_<Backend>_<Path>_<Angle>.png and
// SnowTrees[Off]_<Backend>_<Path>_<Shape>.png and SunnyTrees_<Backend>_<Path>_<Shape>.png under OloEditor/assets/tests/visual/.
// =============================================================================
#include "OloEnginePCH.h"
#include "TestPaths.h"

#include "FoliageTestSupport.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "TestPaths.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 960;
        constexpr u32 kHeight = 540;
        constexpr f32 kSize = 192.0f;
        constexpr u32 kCells = 24; // 8 m each
        constexpr u32 kStrips = 6; // four cells each: bare, powder, packed, worn, ice, wet

        [[nodiscard]] const char* PathName(RenderingPath path)
        {
            return path == RenderingPath::Forward ? "Forward" : path == RenderingPath::ForwardPlus ? "ForwardPlus"
                                                                                                   : "Deferred";
        }

        [[nodiscard]] f64 Luma(const std::vector<u8>& image, sizet pixel)
        {
            return 0.2126 * image[pixel] + 0.7152 * image[pixel + 1] + 0.0722 * image[pixel + 2];
        }

        [[nodiscard]] SnowSurfaceMap::State Strip(u32 strip)
        {
            switch (strip)
            {
                case 1:
                    return { .DepthMetres = 0.8f, .Powder = 1.0f };
                case 2:
                    return { .DepthMetres = 0.8f, .Wind = 1.0f };
                case 3:
                    return { .DepthMetres = 0.8f, .Worn = 1.0f };
                case 4:
                    return { .DepthMetres = 0.8f, .Ice = 1.0f };
                case 5:
                    return { .DepthMetres = 0.4f, .Wet = 1.0f };
                default:
                    return {};
            }
        }
    } // namespace

    class SnowSurfaceEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            m_Built = true;
            EnableRendering(kWidth, kHeight);
            m_SavedSnow = Renderer3D::GetSnowSettings();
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
            light.m_Direction = glm::normalize(glm::vec3(0.75f, -0.42f, -0.35f));
            light.m_Color = glm::vec3(1.0f, 0.95f, 0.88f);
            light.m_Intensity = 2.4f;
            light.m_CastShadows = false;

            m_Terrain = GetScene().CreateEntity("Ground");
            auto& terrain = m_Terrain.AddComponent<TerrainComponent>();
            terrain.m_WorldSizeX = kSize;
            terrain.m_WorldSizeZ = kSize;
            terrain.m_HeightScale = 1.0f;
            terrain.m_CollisionEnabled = false;
            terrain.m_TessellationEnabled = true;
            // The ground is a plane, so finer triangles draw the same picture: at 8 pixels,
            // the default, at most 764 of the 518,400 pixels differ, and a software
            // rasteriser takes 3 to 5 times as long for a frame.
            terrain.m_TargetTriangleSize = 32.0f;
            terrain.m_TerrainData = Ref<TerrainData>::Create();
            terrain.m_TerrainData->CreateFlat(65, 0.0f);
            terrain.m_Material = Ref<TerrainMaterial>::Create();
            m_Terrain.GetComponent<TransformComponent>().Translation = { -kSize * 0.5f, 0.0f, -kSize * 0.5f };

            m_Map = Ref<SnowSurfaceMap>::Create();
            ASSERT_TRUE(m_Map->Configure(kCells, kCells, glm::vec2(-kSize * 0.5f), { kSize, 0.0f }, { 0.0f, kSize }));
            Renderer3D::GetSnowSettings() = SnowSettings{};
            m_Camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        }

        void TearDown() override
        {
            if (m_Built)
                Renderer3D::GetSnowSettings() = m_SavedSnow;
            RendererAttachedTest::TearDown();
        }

        void Fill(const std::function<SnowSurfaceMap::State(u32 x, u32 z)>& state)
        {
            TArray<SnowSurfaceMap::Cell> cells;
            for (u32 z = 0; z < kCells; ++z)
                for (u32 x = 0; x < kCells; ++x)
                    cells.Add(SnowSurfaceMap::Encode(state(x, z)));
            ASSERT_TRUE(m_Map->SetTarget({ cells.GetData(), static_cast<sizet>(cells.Num()) }));
            m_Map->Settle();
        }

        void ShowSnow(bool on)
        {
            GetScene().SetSnowSurface(on ? m_Map : nullptr);
            Renderer3D::GetSnowSettings().Surface.Enabled = on;
        }

        void UsePath(RenderingPath path)
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
        }

        // The scene is still, with no TAA and no auto exposure: on lavapipe every capture
        // read back the same bytes after its first frame as after its last, whether that
        // was the 4th or the 40th. Two leaves a frame of margin.
        static constexpr u32 kSettleFrames = 2u;

        [[nodiscard]] std::vector<u8> Capture(const std::string& name)
        {
            RunEditorFrames(m_Camera, kSettleFrames, 0.0f);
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

        // Where a ground point lands in the image, rows as they are read back.
        [[nodiscard]] glm::ivec2 Project(glm::vec3 point) const
        {
            const glm::vec4 clip = m_Camera.GetViewProjection() * glm::vec4(point, 1.0f);
            const glm::vec2 ndc = glm::vec2(clip) / clip.w;
            return glm::ivec2((ndc * 0.5f + 0.5f) * glm::vec2(kWidth, kHeight));
        }

        // A stand of spruces, all drawn as near meshes or all as impostors.
        [[nodiscard]] static FoliageLayer SpruceLayer(bool mesh)
        {
            FoliageLayer spruce;
            spruce.Name = "Spruce";
            spruce.MeshPath = (std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject/Assets/Models/Conifers/Spruce.obj").generic_string();
            spruce.Density = 0.006f;
            spruce.MinHeight = 14.0f;
            spruce.MaxHeight = 18.0f;
            spruce.ViewDistance = 1200.0f;
            spruce.FadeStartDistance = 1100.0f;
            spruce.WindStrength = 0.0f;
            spruce.Roughness = 0.84f;
            spruce.UseAuthoredMesh = true;
            spruce.MeshViewDistance = mesh ? 1000.0f : 2.0f;
            spruce.MeshFadeStartDistance = mesh ? 990.0f : 1.0f;
            spruce.UseImpostor = true;
            spruce.ImpostorStartDistance = 1.0f;
            spruce.ImpostorTransitionBand = 1.0f;
            spruce.ImpostorAtlasResolution = 2048;
            spruce.CastShadows = false;
            return spruce;
        }

        Entity m_Sun;
        Entity m_Terrain;
        Ref<SnowSurfaceMap> m_Map;
        SnowSettings m_SavedSnow{};
        EditorCamera m_Camera{ 45.0f, static_cast<f32>(kWidth) / kHeight, 0.1f, 2000.0f };
        bool m_Built = false;
    };

    TEST_P(SnowSurfaceEvidence, EveryKindOfSnowShowsAndBareGroundStaysBare)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath path = GetParam();
        // A band across every strip is groomed ground, but only the run in it is combed.
        Fill([](u32 x, u32 z)
             {
                 auto state = Strip(x / (kCells / kStrips));
                 if (z >= 9 && z < 15 && state.DepthMetres > 0.0f)
                     state = { .DepthMetres = 0.8f, .Groomed = 1.0f };
                 return state; });
        SnowSurfaceMap::Run run;
        run.Points = { { -kSize * 0.5f, -2.0f }, { 0.0f, 3.0f }, { kSize * 0.5f, -1.0f } };
        run.HalfWidths = { 9.0f, 9.0f, 9.0f };
        m_Map->SetRuns({ &run, 1 }, 512);
        // Snow on every height beyond the map must not reach the bare strip at its edge.
        m_Map->SetOutside(-10.0f, 10.0f, { 0.8f, 0.8f, 0.8f, 0.8f, 0.8f, 0.8f, 0.8f, 0.8f }, { .Powder = 1.0f });

        struct Pose
        {
            const char* Name;
            glm::vec3 Eye;
            f32 Yaw;
            f32 Pitch;
        };
        const std::array<Pose, 3> poses{ { { "Strips", { 0.0f, 95.0f, 125.0f }, 0.0f, 0.72f },
                                           { "Run100m", { -20.0f, 45.0f, 95.0f }, 0.15f, 0.45f },
                                           { "EyeHeight", { -34.0f, 1.8f, 12.0f }, 0.5f, 0.12f } } };
        for (const Pose& pose : poses)
        {
            SCOPED_TRACE(pose.Name);
            m_Camera.SetPose(pose.Eye, pose.Yaw, pose.Pitch);
            const std::string suffix = std::string("_") + pose.Name;
            UsePath(path);
            ShowSnow(false);
            const auto off = Capture(TestRenderBackend::EvidenceName("SnowSurfaceOff") + PathName(path) + suffix);
            ShowSnow(true);
            const auto on = Capture(TestRenderBackend::EvidenceName("SnowSurface") + PathName(path) + suffix);

            if (std::string_view(pose.Name) == "Strips")
            {
                for (u32 place = 0; place <= kStrips; ++place)
                {
                    // Well inside the strip and off the run. The last place is the map's
                    // outermost cell, in the bare strip.
                    const bool atEdge = place == kStrips;
                    const u32 strip = atEdge ? 0u : place;
                    const f32 x = (static_cast<f32>(strip) + 0.5f) * kSize / static_cast<f32>(kStrips) - kSize * 0.5f;
                    const glm::ivec2 middle = atEdge ? Project({ -kSize * 0.5f + 4.0f, 0.0f, -40.0f }) : Project({ x, 0.0f, 55.0f });
                    f64 gained = 0.0;
                    u32 changed = 0;
                    for (i32 dy = -6; dy <= 6; ++dy)
                    {
                        for (i32 dx = -6; dx <= 6; ++dx)
                        {
                            const sizet pixel = (static_cast<sizet>(middle.y + dy) * kWidth + static_cast<sizet>(middle.x + dx)) * 4;
                            ASSERT_LT(pixel + 3, on.size());
                            gained += (Luma(on, pixel) - Luma(off, pixel)) / 169.0;
                            changed += on[pixel] != off[pixel] || on[pixel + 1] != off[pixel + 1] || on[pixel + 2] != off[pixel + 2];
                        }
                    }
                    GTEST_LOG_(INFO) << PathName(path) << (atEdge ? " edge of strip " : " strip ") << strip << ": " << gained << " luma, " << changed << " of 169 pixels changed";
                    if (strip == 0)
                        EXPECT_EQ(changed, 0u) << "bare ground must render exactly as without snow";
                    else
                        EXPECT_GT(gained, 15.0) << "strip " << strip << " shows no snow";
                }
            }

            if (path == RenderingPath::Forward)
                continue;
            UsePath(RenderingPath::Forward);
            const auto reference = Capture(TestRenderBackend::EvidenceName("SnowSurfaceReference") + PathName(path) + suffix);
            f64 difference = 0.0;
            for (sizet pixel = 0; pixel < on.size(); pixel += 4)
                difference += std::abs(Luma(on, pixel) - Luma(reference, pixel));
            difference /= static_cast<f64>(on.size() / 4);
            GTEST_LOG_(INFO) << PathName(path) << ' ' << pose.Name << ": mean |d luma| to Forward " << difference;
            EXPECT_LT(difference, 1.5) << PathName(path) << " draws other snow than Forward";
        }
    }

    TEST_P(SnowSurfaceEvidence, ATreeKeepsItsSnowWhenItBecomesAnImpostor)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath path = GetParam();
        UsePath(path);
        m_Terrain.AddComponent<FoliageComponent>();
        m_Camera.SetPose({ 0.0f, 42.0f, 170.0f }, 0.0f, 0.22f);

        std::array<f64, 2> gained{};
        for (const bool mesh : { true, false })
        {
            const char* shape = mesh ? "Mesh" : "Impostor";
            SCOPED_TRACE(shape);
            auto& foliage = m_Terrain.GetComponent<FoliageComponent>();
            // The same plants, all on one side of the hand-over.
            foliage.m_Layers.Reset();
            foliage.m_Layers.Add(SpruceLayer(mesh));
            foliage.m_NeedsRebuild = true;

            const auto withLoad = [](f32 load)
            { return [load](u32, u32)
              { return SnowSurfaceMap::State{ .DepthMetres = 0.8f, .Powder = 1.0f, .Canopy = load }; }; };
            ShowSnow(true);
            foliage.m_Enabled = false;
            Fill(withLoad(0.0f));
            const auto ground = Capture(TestRenderBackend::EvidenceName("SnowTreesGround") + PathName(path) + "_" + shape);
            foliage.m_Enabled = true;
            ASSERT_NO_FATAL_FAILURE(WaitForPlants(m_Terrain, [this]()
                                                  { RunEditorFrames(m_Camera, 1u, 0.0f); }));
            const auto bare = Capture(TestRenderBackend::EvidenceName("SnowTreesOff") + PathName(path) + "_" + shape);
            Fill(withLoad(0.8f));
            const auto snowy = Capture(TestRenderBackend::EvidenceName("SnowTrees") + PathName(path) + "_" + shape);

            f64 sum = 0.0;
            u64 count = 0;
            for (sizet pixel = 0; pixel < bare.size(); pixel += 4)
            {
                // A bare tree in front of snow is much darker than the snow.
                if (Luma(ground, pixel) - Luma(bare, pixel) < 40.0)
                    continue;
                sum += Luma(snowy, pixel) - Luma(bare, pixel);
                ++count;
            }
            ASSERT_GT(count, 3000u) << "no trees in the frame";
            gained[mesh ? 0 : 1] = sum / static_cast<f64>(count);
            GTEST_LOG_(INFO) << PathName(path) << ' ' << shape << ": " << count << " tree pixels, " << gained[mesh ? 0 : 1] << " luma from the snow";
        }
        EXPECT_GT(gained[0], 20.0) << "the trees carry no visible snow";
        EXPECT_NEAR(gained[1] / gained[0], 1.0, 0.25) << "a tree changes its snow with its level of detail";
    }

    // An impostor has no shade finer than a tree, so its lower crown is darkened instead. That
    // darkening took the middle of the tree for its foot and covered nearly all of it, which
    // left sunlit trees blue-grey from 100 m on (#2345).
    TEST_P(SnowSurfaceEvidence, AFarTreeInTheSunLooksLikeItsNearMesh)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath path = GetParam();
        UsePath(path);
        ShowSnow(false);
        auto& light = m_Sun.GetComponent<DirectionalLightComponent>();
        light.m_MaxShadowDistance = 600.0f;
        auto& foliage = m_Terrain.AddComponent<FoliageComponent>();
        // 57 degrees down from 350 m: past 320 m the darkening is whole.
        m_Camera.SetPose({ 0.0f, 294.0f, 190.0f }, 0.0f, 0.995f);

        const auto capture = [&](const char* arm, const char* shape)
        { return Capture(TestRenderBackend::EvidenceName(std::string("SunnyTrees") + arm) + PathName(path) + "_" + shape); };
        light.m_CastShadows = false;
        foliage.m_Enabled = false;
        const auto ground = capture("Ground", "None");
        foliage.m_Enabled = true;

        std::array<glm::dvec3, 2> colour{};
        for (const bool mesh : { true, false })
        {
            const char* shape = mesh ? "Mesh" : "Impostor";
            SCOPED_TRACE(shape);
            foliage.m_Layers.Reset();
            foliage.m_Layers.Add(SpruceLayer(mesh));
            foliage.m_Layers[0].CastShadows = true;
            foliage.m_NeedsRebuild = true;
            light.m_CastShadows = false;
            ASSERT_NO_FATAL_FAILURE(WaitForPlants(m_Terrain, [this]()
                                                  { RunEditorFrames(m_Camera, 1u, 0.0f); }));
            const auto unshaded = capture("Unshaded", shape); // says which pixels are trees: the ground has no shade here
            light.m_CastShadows = true;
            const auto sunny = capture("", shape);

            u64 count = 0;
            for (sizet pixel = 0; pixel < sunny.size(); pixel += 4)
            {
                if (std::abs(Luma(ground, pixel) - Luma(unshaded, pixel)) < 12.0)
                    continue;
                for (i32 channel = 0; channel < 3; ++channel)
                    colour[mesh ? 0 : 1][channel] += std::pow(sunny[pixel + static_cast<sizet>(channel)] / 255.0, 2.2);
                ++count;
            }
            ASSERT_GT(count, 3000u) << "no trees in the frame";
            colour[mesh ? 0 : 1] /= static_cast<f64>(count);
            GTEST_LOG_(INFO) << PathName(path) << ' ' << shape << ": " << count << " tree pixels, linear " << colour[mesh ? 0 : 1].r << " / "
                             << colour[mesh ? 0 : 1].g << " / " << colour[mesh ? 0 : 1].b;
        }
        const glm::dvec3 share = colour[1] / colour[0];
        GTEST_LOG_(INFO) << PathName(path) << ": impostor over mesh " << share.r << " / " << share.g << " / " << share.b;
        // 0.75 on every path; 0.65 with the darkening counted from the middle of the tree.
        EXPECT_GT(share.g, 0.70) << "a tree turns dark with its level of detail";
        EXPECT_LT(share.g, 1.15) << "a tree turns bright with its level of detail";
        EXPECT_GT(share.g / share.b, 0.68) << "a green tree turns blue with its level of detail";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, SnowSurfaceEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return PathName(info.param); });
} // namespace OloEngine::Tests
