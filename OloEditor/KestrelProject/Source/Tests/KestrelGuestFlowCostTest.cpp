// OLO_TEST_LAYER: Functional
//
// What the Guests overlay and the lift queue panel cost with 20,000 simulated guests on
// the mountain (#1861): the kestrel.cp1.guests fixture's ladder at 12:00 (1k to 20k),
// its parcel terrain widened to hold every lift group. Opt-in, because a timing means
// nothing on a shared or busy machine:
//
//     set OLO_KESTREL_GUEST_FLOW_COST=gl      (or vulkan: the backend the picture uploads to; cpu: no upload, no GPU)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelGuestFlowCost.*
//
// Per rung it prints median and p95 milliseconds of what the HUD asks for, with how often:
//   Revision, Describe   once a second while the overlay is on;
//   DescribeAt           ten times a second while the pointer is over the mountain;
//   ReadLift             once per published tick while a lift's panel is open;
//   BuildField, Bake (with its crop), Upload   when a class changes, at most every four seconds.
// The ladder's network fills its parcel, so its picture is nearly the whole field; the
// last lines are First Descent's, the size a CP3 resort redraws.
// No assertion on the numbers (testing-architecture rule 5); the PR records them.

#include "OloEnginePCH.h"

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Task/Scheduler.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelGuestFlowCost, TheOverlayAndThePanelOnTheLadder)
    {
        const auto mode = Env::Get("OLO_KESTREL_GUEST_FLOW_COST");
        if (!mode)
            GTEST_SKIP() << "timing run; set OLO_KESTREL_GUEST_FLOW_COST=gl, vulkan or cpu on a quiet machine";
        ASSERT_TRUE(*mode == "gl" || *mode == "vulkan" || *mode == "cpu") << *mode;
        VisualCaptureDevice device;
        // The bake's workers: the device starts and stops its own.
        struct Workers
        {
            bool Started = false;
            ~Workers()
            {
                if (Started)
                    LowLevelTasks::FScheduler::Get().StopWorkers();
            }
        } workers;
        if (*mode == "cpu")
        {
            LowLevelTasks::FScheduler::Get().StartWorkers();
            workers.Started = true;
        }
        else
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL guest flow cost"));

        const auto measure = [&](const std::string& id, const char* what, u32 count, const std::function<void()>& work)
        {
            work();
            std::vector<f64> samples;
            for (u32 i = 0; i < count; ++i)
            {
                const auto start = std::chrono::steady_clock::now();
                work();
                samples.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count());
            }
            std::ranges::sort(samples);
            const f64 median = samples[samples.size() / 2], p95 = samples[samples.size() * 95 / 100];
            std::printf("[GuestFlowCost] %-10s %-10s median %8.3f ms   p95 %8.3f ms\n", id.c_str(), what, median, p95);
            RecordProperty(id + "_" + what + "_median_ms", std::format("{:.3f}", median));
            RecordProperty(id + "_" + what + "_p95_ms", std::format("{:.3f}", p95));
        };

        // One redraw: the class field, its crop and bake, and the texture.
        const auto measurePicture = [&](const std::string& id, const Scene& scene)
        {
            Overlays::Description description;
            TerrainOverlayField field;
            TerrainOverlayImage image;
            Ref<Texture2D> texture;
            u64 terrain = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::Describe(scene, Overlays::Kind::Guests, description, reason)) << reason;
            measure(id, "BuildField", 30, [&]
                    { ASSERT_TRUE(Overlays::BuildField(scene, Overlays::Kind::Guests, field, terrain, reason)) << reason; });
            measure(id, "Bake", 30, [&]
                    { image = BakeTerrainOverlay(field, description.Legend, CropTerrainOverlay(field).Settings); });
            ASSERT_GT(image.Width, 0u);
            if (*mode != "cpu")
            {
                device.Frame([&]
                             { measure(id, "Upload", 30, [&]
                                       { texture = CreateTerrainOverlayTexture(image, reason); }); });
                ASSERT_TRUE(texture) << reason;
            }
            std::printf("[GuestFlowCost] %-10s field %ux%u, image %u\n", id.c_str(), field.Width, field.Height, image.Width);
        };

        std::ifstream fixtureFile(ProjectDirectory() / "Fixtures" / "cp1-guests.json");
        std::ifstream ladderFile(ProjectDirectory() / "Fixtures" / "cp1-guests-ladder.json");
        const auto fixture = nlohmann::json::parse(fixtureFile);
        const auto ladder = nlohmann::json::parse(ladderFile);
        for (const auto& configuration : ladder.at("configurations"))
        {
            if (configuration.at("stress").get<bool>())
                continue;
            const std::string id = configuration.at("id").get<std::string>();
            ResetWaterSystems();
            auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
            while (Clock::Now(*scene) < 12 * 3'600)
                scene->OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
            // The groups stand 400 m apart: cover them all, never less than the slice's 10 km.
            auto& ground = scene->TryGetEntityWithUUID(OloEngine::UUID(Construction::Find(*scene)->Parcel))->GetComponent<TerrainComponent>();
            ground.m_WorldSizeX = ground.m_WorldSizeZ =
                std::max(10'000.0f, 400.0f * configuration.at("data").at("groups").get<f32>() + 400.0f);

            const GuestFlow::Reading picture = GuestFlow::Read(*scene);
            const auto& busiest = picture.Lifts;
            const u64 lift = std::ranges::max_element(busiest, {}, &GuestFlow::LiftFlow::Waiting)->Id;
            // Half way down a run of the first group, beside its lift: a run's numbers read every guest.
            const glm::vec3 pointer(20.0f, 0.0f, 750.0f);
            ASSERT_NE(GuestFlow::DescribeAt(*scene, picture, pointer).find(" skier"), std::string::npos);
            Overlays::Description description;
            u64 sink = 0;
            std::string reason;
            std::printf("[GuestFlowCost] %-10s %u guests, %d lifts, parcel %.0f m, %s\n", id.c_str(), Guests::CensusOf(*Guests::Find(*scene)).Present,
                        busiest.Num(), ground.m_WorldSizeX, mode->c_str());
            measure(id, "Revision", 60, [&]
                    { sink += Overlays::Revision(*scene, Overlays::Kind::Guests); });
            measure(id, "Describe", 60, [&]
                    { ASSERT_TRUE(Overlays::Describe(*scene, Overlays::Kind::Guests, description, reason)) << reason; });
            measure(id, "DescribeAt", 60, [&]
                    { sink += GuestFlow::DescribeAt(*scene, picture, pointer).size(); });
            measure(id, "ReadLift", 60, [&]
                    { sink += GuestFlow::ReadLift(*scene, lift)->Waiting; });
            ASSERT_NO_FATAL_FAILURE(measurePicture(id, *scene));
            EXPECT_GT(sink, 0u);
        }

        Ref<Scene> first;
        ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(first));
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*first, Construction::kOpen, Construction::ObjectCommand{ Construction::Find(*first)->Records.Last().Id }));
        ASSERT_NO_FATAL_FAILURE(measurePicture("first-descent", *first));
    }
} // namespace Kestrel::Tests
