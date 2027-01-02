// OLO_TEST_LAYER: L6

// Visual evidence and contract of the soft shade of a cloudy day (#2359): what stands on the snow
// takes part of the closed sky from it, and a slope without trees shows its shape.
//
// Every picture is taken twice at the same instant, without that shade (Renderer3D::SetClosedSkyShade(0),
// "old") and with it ("new"). Off unless asked for, one process per backend:
//
//     set "OLO_CLOUDY_SHADE_VISUAL=vulkan"   (or gl)
//     set "OLO_CLOUDY_SHADE_PATH=Forward"    (or ForwardPlus, Deferred)
//     set "OLO_CLOUDY_SHADE_SHOTS=Near,Far"  (a part of the shots; then only pictures, no assertions)
//     set "OLO_CLOUDY_SHADE_TIMING=1"        (also the card's time, old, new, new, old)
//     set "OLO_CLOUDY_SHADE_TIMING=1440"     (the same at 2560x1440)
//     set "OLO_CLOUDY_SHADE_GUESTS=300"      (that many at the lift, and the time is taken where they queue)
//     set "OLO_CLOUDY_SHADE_STRIP=1"         (also a slow camera move, for what flickers or crawls)
//     set "OLO_CLOUDY_SHADE_HOUSES=restaurant:45,hut:0"  (only these buildings beside the lift, each turned
//                                            by so many degrees, from above and from the side)
//     Kestrel-Tests.exe --gtest_filter=KestrelCloudyShade.*
//
// PNGs: OloEditor/assets/tests/visual/cloudy_shade/<Backend>_<Path>_<Weather>_<Shot>_<old|new>.png

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"

#include "Kestrel/Simulation/FirstDescentLab.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr glm::vec2 kLiftBottom{ 3545.0f, -2805.0f };
        constexpr glm::vec2 kLiftTop{ 3437.0f, -3084.0f };
        constexpr f32 kStep = 1.0f / 30.0f;
        constexpr std::array<u16, 3> kSkills{ 100, 400, 700 };

        struct Percentiles
        {
            f64 Median = 0.0;
            f64 P95 = 0.0;
            f64 P99 = 0.0;
        };

        Percentiles ComputePercentiles(std::vector<f64> samples)
        {
            if (samples.empty())
                return {};
            std::sort(samples.begin(), samples.end());
            const auto at = [&](f64 q)
            {
                const sizet idx = std::min(samples.size() - 1, static_cast<sizet>(std::floor(q * static_cast<f64>(samples.size() - 1))));
                return samples[idx];
            };
            return { at(0.50), at(0.95), at(0.99) };
        }

        struct Shot
        {
            std::string Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };

        TEST(KestrelCloudyShade, MeasureAndVerifyCloudySnowShade)
        {
            const auto mode = Env::Get("OLO_CLOUDY_SHADE_VISUAL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_CLOUDY_SHADE_VISUAL=vulkan or gl to run the cloudy-shade measurement";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            const std::string backend = vulkan ? "Vulkan" : "OpenGL";
            const std::string pathName = Env::Get("OLO_CLOUDY_SHADE_PATH").value_or("Forward");
            const std::string wanted = Env::Get("OLO_CLOUDY_SHADE_SHOTS").value_or("");
            const auto wants = [&](const std::string& name)
            { return wanted.empty() || ("," + wanted + ",").find("," + name + ",") != std::string::npos; };

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL cloudy shade"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            u64 record = 0;
            ASSERT_NO_FATAL_FAILURE(OpenLift(*scene, Shaped(*scene, C::Kind::Lift, "kestrel.lift.double_chair", { kLiftBottom, kLiftTop }, 3.5f), record));
            const auto built = LiftTool::FindBuilt(*scene, record);
            const auto crowd = Env::Get("OLO_CLOUDY_SHADE_GUESTS");
            const u32 guests = crowd ? static_cast<u32>(std::stoul(*crowd)) : 40u;
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(FillLift(*scene, *built, guests, kSkills, 120));

            auto suns = scene->GetAllEntitiesWith<TimeOfDayComponent, ProceduralSkyComponent>();
            ASSERT_NE(suns.begin(), suns.end());
            auto& day = suns.get<TimeOfDayComponent>(*suns.begin());
            auto* clock = Clock::Find(*scene);
            ASSERT_NE(clock, nullptr);
            clock->DriveTimeOfDay = false;
            day.m_Paused = true;
            day.m_DayOfYear = 50;
            day.m_TimeOfDayHours = 12.0f;

            StartPicture(*scene);
            ASSERT_TRUE(pathName == "Forward" || pathName == "ForwardPlus" || pathName == "Deferred") << pathName;
            scene->SetRenderingPath(pathName == "Forward" ? RenderingPath::Forward : pathName == "ForwardPlus" ? RenderingPath::ForwardPlus
                                                                                                               : RenderingPath::Deferred);
            SceneTransition::ApplySceneRenderSettings(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);

            const auto& line = GuestCrowd::LiftFrame(*scene)->Lines.at(record);
            const auto& layout = line.Layout;
            const auto& middle = layout.Supports[layout.Supports.Num() / 2];
            const auto at = layout.PointAt(middle.Distance);
            const glm::vec3 towerFoot(static_cast<f32>(at.x), static_cast<f32>(middle.Ground), static_cast<f32>(at.y));
            const glm::vec3 cable = towerFoot + glm::vec3(0.0f, static_cast<f32>(middle.Height), 0.0f);
            const auto along = glm::vec2(layout.Direction());
            const glm::vec3 up(along.x, 0.0f, along.y);
            const glm::vec3 aside(along.y, 0.0f, -along.x);
            const glm::vec3 valley = line.Stations[0].Origin;
            const TerrainGroundSampler ground(*scene);
            const auto above = [&](glm::vec3 from, f32 metres)
            { return glm::vec3(from.x, ground.HeightAt(from.x, from.z).value_or(from.y) + metres, from.z); };

            std::vector<Shot> shots{
                { "Near", cable + 28.0f * aside - 22.0f * up + glm::vec3(0.0f, 3.0f, 0.0f), cable + glm::vec3(0.0f, -3.0f, 0.0f) },
                { "Queue", above(valley + 22.0f * aside - 14.0f * up, 9.0f), valley + glm::vec3(0.0f, 1.5f, 0.0f) },
                { "Middle", above(valley + 70.0f * aside - 40.0f * up, 30.0f), 0.5f * (valley + towerFoot) },
                { "Far", above(towerFoot + 110.0f * aside - 90.0f * up, 55.0f), towerFoot },
                { "Slope", above(valley - 45.0f * aside + 20.0f * up, 12.0f), above(valley - 20.0f * aside + 190.0f * up, 0.0f) },
                { "Strategy", towerFoot + 420.0f * aside - 380.0f * up + glm::vec3(0.0f, 420.0f, 0.0f), towerFoot },
                { "Overlook", FirstDescent::kOverlook, FirstDescent::OverlookTarget() },
            };
            if (const auto more = Env::Get("OLO_CLOUDY_SHADE_VIEW"))
            {
                // name,x,z,above,x,z,above
                std::array<f32, 6> v{};
                std::array<char, 32> name{};
                ASSERT_EQ(std::sscanf(more->c_str(), "%31[^,],%f,%f,%f,%f,%f,%f", name.data(), &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]), 7);
                shots.push_back({ name.data(), above({ v[0], 0.0f, v[1] }, v[2]), above({ v[3], 0.0f, v[4] }, v[5]) });
            }

            const auto setWeather = [&](f32 precipitationMm, f32 cloudFraction)
            {
                auto* weather = Weather::Find(*scene);
                ASSERT_NE(weather, nullptr);
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->WindMetresPerSecond = 2.0f;
                    sky->GustMetresPerSecond = 4.0f;
                    sky->PrecipitationMm = precipitationMm;
                    sky->CloudFraction = cloudFraction;
                }
                weather->Today.PrecipitationStartHour = 0;
                weather->Today.PrecipitationHours = 24;
            };

            struct Restore
            {
                ~Restore()
                {
                    Time::ClearMockTime();
                    Renderer3D::SetClosedSkyShade(1.0f);
                }
            } restore;
            f32 now = Time::GetTime();
            const auto frames = [&](int count)
            {
                for (int i = 0; i < count; ++i)
                {
                    now += kStep;
                    Time::SetMockTime(now);
                    device.Frame([&]()
                                 {
                        Show(*scene, kStep);
                        scene->OnUpdateRuntime(Timestep{ kStep }); });
                }
            };

            const auto outDir = ProjectDirectory().parent_path() / "assets/tests/visual/cloudy_shade";
            std::filesystem::create_directories(outDir);
            std::map<std::string, std::array<std::vector<u8>, 2>> taken;
            const auto photograph = [&](const std::string& weather, const Shot& shot, int settle)
            {
                Aim(*scene, camera, shot.Eye, shot.Target);
                frames(settle);
                for (const int shaded : { 0, 1 })
                {
                    Renderer3D::SetClosedSkyShade(static_cast<f32>(shaded));
                    frames(20);
                    const auto file = std::format("{}_{}_{}_{}_{}.png", backend, pathName, weather, shot.Name, shaded ? "new" : "old");
                    taken[weather + "_" + shot.Name][static_cast<sizet>(shaded)] = CaptureUIComposite(outDir / file);
                }
            };
            for (const auto& box : line.Hides)
                std::cout << std::format("[CloudyShade] hides the sky: {:.1f} x {:.1f} x {:.1f} m, density {:.2f}\n", 2.0f * box.HalfExtents.x, 2.0f * box.HalfExtents.y, 2.0f * box.HalfExtents.z, box.Density);
            const auto pixels = [&](const std::string& name, bool shaded) -> const std::vector<u8>&
            { return taken.at(name)[shaded ? 1 : 0]; };

            setWeather(0.0f, 0.95f);
            const auto& first = shots[crowd ? 1 : 0];
            Aim(*scene, camera, first.Eye, first.Target);
            frames(kWarmupFrames);

            if (const auto timing = Env::Get("OLO_CLOUDY_SHADE_TIMING"))
            {
                // GPU time at 1080p or 1440p: old, new, new, old.
                const bool large = *timing == "1440";
                const u32 width = large ? 2560u : kCaptureWidth;
                const u32 height = large ? 1440u : kCaptureHeight;
                const auto resize = [&](u32 w, u32 h)
                {
                    scene->OnViewportResize(w, h);
                    Renderer3D::OnWindowResize(w, h);
                    frames(30);
                };
                if (large)
                    resize(width, height);
                std::cout << std::format("[CloudyShade] {} guests, boxes handed over: {}\n", guests, scene->GetAmbientOccluders().Num());
                std::array<std::vector<f64>, 2> ao;
                std::array<std::vector<f64>, 2> boxes;
                std::array<std::vector<f64>, 2> whole;
                for (const int shaded : { 0, 1, 1, 0 })
                {
                    Renderer3D::SetClosedSkyShade(static_cast<f32>(shaded));
                    frames(15);
                    for (int i = 0; i < 60; ++i)
                    {
                        frames(1);
                        const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                        if (timings.IsStale() || !timings.Frame.IsValid())
                            continue;
                        whole[static_cast<sizet>(shaded)].push_back(timings.Frame.GpuMs);
                        f64 passes = 0.0;
                        f64 ofBoxes = 0.0;
                        for (const auto& pass : timings.Passes)
                        {
                            if ((pass.Name == "GTAOPass" || pass.Name == "SphereProxyAOPass") && pass.Sample.IsValid())
                                passes += pass.Sample.GpuMs;
                            if (pass.Name == "SphereProxyAOPass" && pass.Sample.IsValid())
                                ofBoxes += pass.Sample.GpuMs;
                        }
                        boxes[static_cast<sizet>(shaded)].push_back(ofBoxes);
                        ao[static_cast<sizet>(shaded)].push_back(passes);
                    }
                }
                for (const int shaded : { 0, 1 })
                {
                    const auto a = ComputePercentiles(ao[static_cast<sizet>(shaded)]);
                    const auto w = ComputePercentiles(whole[static_cast<sizet>(shaded)]);
                    std::cout << std::format("[CloudyShade] {} {} {} {}x{} GPU ms: occlusion passes med={:.3f} p95={:.3f}, of it the boxes med={:.3f} | frame med={:.2f} p95={:.2f} p99={:.2f} (n={})\n",
                                             backend, pathName, shaded ? "new" : "old", width, height, a.Median, a.P95, ComputePercentiles(boxes[static_cast<sizet>(shaded)]).Median, w.Median, w.P95, w.P99, ao[static_cast<sizet>(shaded)].size());
                }
                if (large)
                    resize(kCaptureWidth, kCaptureHeight);
            }

            if (const auto houses = Env::Get("OLO_CLOUDY_SHADE_HOUSES"))
            {
                std::istringstream list(*houses);
                for (std::string house; std::getline(list, house, ',');)
                {
                    const auto colon = house.find(':');
                    ASSERT_NE(colon, std::string::npos) << house;
                    const auto name = house.substr(0, colon) + house.substr(colon + 1);
                    // The restaurant's level ground takes every other building: what one costs and needs is not
                    // the question here, so another one then stands in its place.
                    C::PlacementCommand place;
                    C::PlacementQuote quote;
                    for (i32 i = 0; i < 24 && (i == 0 || !quote.Verdict.Accepted); ++i)
                    {
                        const glm::vec3 spot = valley + (24.0f + 6.0f * static_cast<f32>(i % 6)) * aside - 14.0f * static_cast<f32>(i / 6) * up;
                        place = C::BuildingAt(ContentRef::FromId("kestrel.building.restaurant"), 0, spot.x, spot.z, glm::radians(std::stof(house.substr(colon + 1))));
                        quote = C::QuotePlacement(*scene, place);
                    }
                    ASSERT_TRUE(quote.Verdict.Accepted) << house << ": " << quote.Verdict.Reason;
                    place.QuotedCost = quote.Cost;
                    place.Uses = quote.Required;
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, place));
                    auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
                    auto& site = sites.get<KestrelConstructionComponent>(*sites.begin());
                    auto& placed = site.Records.Last();
                    const auto kind = "kestrel.building." + house.substr(0, colon);
                    const auto* definition = GameModuleHost::GetActiveContent()->Database->Find(kind);
                    ASSERT_NE(definition, nullptr) << kind;
                    const glm::vec3 size(definition->GetVec3("Size").value());
                    placed.Center.y += 0.5f * (size.y - placed.Size.y);
                    placed.Size = size;
                    placed.Definition = FString(kind);
                    ++site.Revision;
                    C::DrawBuildings(*scene);

                    const glm::vec3 floor = placed.Center - glm::vec3(0.0f, 0.5f * size.y, 0.0f);
                    const Shot views[]{ { name + "_Above", floor + glm::vec3(0.0f, 42.0f, 0.0f) + 0.1f * up, floor },
                                        { name + "_Side", floor + 26.0f * aside - 22.0f * up + glm::vec3(0.0f, 12.0f, 0.0f), floor + glm::vec3(0.0f, 2.0f, 0.0f) } };
                    for (const auto& view : views)
                    {
                        photograph("Cloudy", view, 60);
                        // Where the house's own axes lie in the picture, to measure at the wall and beside it.
                        const auto seen = camera.GetComponent<CameraComponent>().Camera.GetProjection() * glm::inverse(camera.GetComponent<TransformComponent>().GetTransform());
                        const auto pixel = [&](glm::vec3 local)
                        {
                            const glm::vec3 world = floor + glm::mat3(glm::rotate(glm::mat4(1.0f), placed.TargetHeight, { 0.0f, 1.0f, 0.0f })) * local;
                            const glm::vec4 clip = seen * glm::vec4(scene->AbsoluteToRebased(world), 1.0f);
                            return glm::ivec2((0.5f + 0.5f * clip.x / clip.w) * kCaptureWidth, (0.5f - 0.5f * clip.y / clip.w) * kCaptureHeight);
                        };
                        u32 compared = 0;
                        for (const char side : { 'f', 'r', 'b', 'l' })
                        {
                            std::string line;
                            std::array<std::array<f64, 2>, 2> snow{}; // the bank at the wall and the ground beside it, without and with the shade
                            for (const f32 out : { -2.0f, -1.5f, -1.0f, -0.5f, -0.2f, 0.5f, 1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 12.0f })
                            {
                                const f32 x = 0.5f * size.x + out;
                                const f32 z = 0.5f * size.z + out;
                                const f32 along = side == 'f' || side == 'b' ? 0.2f * size.x : 0.2f * size.z;
                                const glm::ivec2 at = pixel(side == 'f' ? glm::vec3(along, 0.2f, z) : side == 'b' ? glm::vec3(-along, 0.2f, -z)
                                                                                                  : side == 'r'   ? glm::vec3(x, 0.2f, -along)
                                                                                                                  : glm::vec3(-x, 0.2f, along));
                                line += std::format(" {} {} {}", out, at.x, at.y);
                                if ((out != -0.5f && out != 1.0f) || at.x < 2 || at.y < 2 || at.x + 3 > static_cast<i32>(kCaptureWidth) || at.y + 3 > static_cast<i32>(kCaptureHeight))
                                    continue;
                                for (const bool shaded : { false, true })
                                    snow[out > 0.0f][shaded] = MeanLuminance(pixels("Cloudy_" + view.Name, shaded), static_cast<u32>(at.x - 2), static_cast<u32>(at.y - 2), static_cast<u32>(at.x + 3), static_cast<u32>(at.y + 3));
                            }
                            // From above the eaves hide the bank. What is no snow is darker than that without the shade too.
                            if (view.Name.ends_with("_Side") && snow[0][0] > 195.0 && snow[1][0] > 195.0)
                            {
                                ++compared;
                                EXPECT_LE(snow[0][1] - snow[1][1], 28.0) << view.Name << ' ' << side << ": a bright rim along the wall";
                            }
                            std::cout << std::format("[CloudyShade] at {} {} {}:{}\n", pathName, view.Name, side, line);
                        }
                        if (view.Name.ends_with("_Side"))
                        {
                            std::cout << std::format("[CloudyShade] {} {}: {} walls compared\n", pathName, view.Name, compared);
                            EXPECT_GT(compared, 0u) << view.Name << ": no wall with bright snow at it and beside it was seen, so nothing is known about its rim";
                        }
                    }
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{ placed.Id }));
                }
                return;
            }

            for (const auto& shot : shots)
            {
                if (wants(shot.Name))
                    photograph("Cloudy", shot, 60);
            }

            if (Env::Get("OLO_CLOUDY_SHADE_STRIP"))
            {
                Renderer3D::SetClosedSkyShade(1.0f);
                for (const auto& shot : shots)
                {
                    if (!wants(shot.Name) || (shot.Name != "Near" && shot.Name != "Far"))
                        continue;
                    for (int i = 0; i < 16; ++i)
                    {
                        const f32 moved = 0.15f * static_cast<f32>(i);
                        Aim(*scene, camera, shot.Eye + moved * up, shot.Target + moved * up);
                        frames(i == 0 ? 30 : 1);
                        ASSERT_FALSE(CaptureUIComposite(outDir / std::format("{}_{}_Strip_{}_{:02}.png", backend, pathName, shot.Name, i)).empty());
                    }
                }
            }

            if (!wanted.empty())
                return;

            // A clear day pays nothing for the boxes: their pass is not in the frame.
            const auto drawsBoxes = []
            {
                const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                return std::ranges::any_of(timings.Passes, [](const auto& pass)
                                           { return pass.Name == "SphereProxyAOPass"; });
            };
            EXPECT_TRUE(drawsBoxes());

            setWeather(40.0f, 1.0f);
            photograph("Snowfall", shots[0], 90);
            setWeather(0.0f, 0.10f);
            photograph("Clear", shots[0], 90);
            photograph("Clear", shots[3], 60);
            EXPECT_FALSE(drawsBoxes());
            EXPECT_TRUE(scene->GetAmbientOccluders().IsEmpty());

            // The snow round the tower's foot, beside the station and in the open, in the near view.
            struct Lost
            {
                f64 Foot, House, Open;
            };
            const auto lost = [&](const std::string& weather)
            {
                const auto& before = pixels(weather + "_Near", false);
                const auto& after = pixels(weather + "_Near", true);
                const auto patch = [&](u32 x0, u32 y0, u32 x1, u32 y1)
                { return MeanLuminance(before, x0, y0, x1, y1) - MeanLuminance(after, x0, y0, x1, y1); };
                return Lost{ patch(890, 706, 1040, 722), patch(520, 500, 660, 515), patch(1100, 780, 1500, 980) };
            };
            const Lost cloudy = lost("Cloudy");
            const Lost clear = lost("Clear");
            std::cout << std::format("[CloudyShade] {} {} light lost (of 255): cloudy foot={:.1f} house={:.1f} open={:.1f} | clear foot={:.1f} house={:.1f} open={:.1f}\n",
                                     backend, pathName, cloudy.Foot, cloudy.House, cloudy.Open, clear.Foot, clear.House, clear.Open);
            EXPECT_GE(cloudy.Foot, 10.0) << "the tower floats over the snow";
            EXPECT_GE(cloudy.House, 10.0) << "the station floats over the snow";
            EXPECT_LE(std::abs(cloudy.Open), 6.0) << "open snow keeps the brightness of a cloudy day";
            EXPECT_LE(std::max({ std::abs(clear.Foot), std::abs(clear.House), std::abs(clear.Open) }), 1.0) << "a sunny day changed";
        }
    } // namespace
} // namespace Kestrel::Tests
