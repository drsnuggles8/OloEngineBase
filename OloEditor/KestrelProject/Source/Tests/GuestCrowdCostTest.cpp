// What drawing the guests costs on the CPU (issue #1863, numbers for #1757): the
// kestrel.cp1.guests fixture at each rung of its population ladder (1k, 5k, 10k
// and 20k guests, Fixtures/cp1-guests-ladder.json), simulated to 12:00, then the
// guest crowd presented frame after frame. Opt-in, because a timing means
// nothing on a shared or busy machine:
//
//     set OLO_KESTREL_GUEST_CROWD_COST=1
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=GuestCrowdCost.*
//
// Per rung it prints the guests drawn and min / median / p95 milliseconds of:
//   1. Refresh: the lifts' queues and lines read into the rider table (the
//      network and lift lines are cached and not rebuilt);
//   2. BuildMembers: every guest mapped (MapGuest) and packed as a crowd member;
//   3. Present: both plus writing the members to the three crowd owners.
// and BuildMembers again at the watch speed ("watched"), where people step aside for each other (#2377).
// The crowd renderer's own CPU submission and the GPU cost are measured in the
// editor (guests.md, "On screen"). No assertion on the numbers
// (testing-architecture rule 5); the PR records them.
//
// GuestCrowdLiveWorld writes the world those editor measurements and captures
// look at: a ladder rung on a 25 % slope (the fixture's slope_percent), at 11:30
// at speed 1, with a matching snow slope, a sun and a camera, as the newest
// quick save of the KESTREL project. In the editor: open the project, Play, then
// File > Quick Load.
//
//     set OLO_KESTREL_GUEST_CROWD_SAVE=guests-1k        (or guests-20k)
//     set OLO_KESTREL_GUEST_CROWD_SAVE_REPLACE=1        (only to overwrite an existing quicksave_0)
//     set OLO_KESTREL_GUEST_CROWD_SAVE_MINUTE=360       (optional; 06:00 is the empty-slope control)
//     build-cached\GameModule\KestrelProject\Debug\Kestrel-Tests.exe --gtest_filter=GuestCrowdLiveWorld.*
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <functional>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace GC = GuestCrowd;

    namespace
    {
        constexpr f32 kFixedStep = 1.0f / 60.0f;
        constexpr u32 kFrames = 120;

        struct Timing
        {
            f64 Min = 0.0;
            f64 Median = 0.0;
            f64 P95 = 0.0;
        };

        Timing Measure(const std::function<void()>& work)
        {
            for (u32 i = 0; i < 5; ++i)
                work();
            std::vector<f64> samples;
            samples.reserve(kFrames);
            for (u32 i = 0; i < kFrames; ++i)
            {
                const auto start = std::chrono::steady_clock::now();
                work();
                samples.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count());
            }
            std::sort(samples.begin(), samples.end());
            return { samples.front(), samples[samples.size() / 2], samples[samples.size() * 95 / 100] };
        }
    } // namespace

    TEST(GuestCrowdCost, PresentingTheLadder)
    {
        if (!Env::Get("OLO_KESTREL_GUEST_CROWD_COST"))
            GTEST_SKIP() << "timing run; set OLO_KESTREL_GUEST_CROWD_COST=1 on a quiet machine";

        std::ifstream fixtureFile(ProjectDirectory() / "Fixtures" / "cp1-guests.json");
        std::ifstream ladderFile(ProjectDirectory() / "Fixtures" / "cp1-guests-ladder.json");
        const auto fixture = nlohmann::json::parse(fixtureFile);
        const auto ladder = nlohmann::json::parse(ladderFile);
        std::printf("rung        drawn   refresh ms (min/med/p95)   build ms (min/med/p95)   present ms (min/med/p95)\n");
        for (const auto& configuration : ladder.at("configurations"))
        {
            if (configuration.at("stress").get<bool>())
                continue;
            const std::string id = configuration.at("id").get<std::string>();
            auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
            while (Clock::Now(*scene) < 12 * 3'600)
                scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);

            GC::ProxyWorld world;
            GC::Refresh(*scene, world);
            const Timing refresh = Measure([&]
                                           { GC::Refresh(*scene, world); });
            std::array<GC::BodyClips, GC::kMaxBodies> clips{};
            GC::Frame previous, frame;
            u32 drawn = 0;
            const f64 now = GC::PresentationSeconds(*scene);
            const Timing build = Measure([&]
                                         {
                drawn = GC::BuildMembers(*scene, world, now, 1.0f, clips, previous, frame);
                std::swap(previous, frame); });
            // The watch speed shows more: who comes from where, and who steps aside for whom (#2377).
            GC::ProxyWorld watched;
            watched.Watching = true;
            // As GuestCrowd::Present does: what is ahead, and the queues as far ahead as the longest walk to one.
            LookAhead::Refresh(*scene, watched.Ahead);
            watched.Cableways.Joining = &watched.Ahead.Joining;
            watched.Cableways.ForecastSeconds = 65.0;
            LiftVisuals::Present(*scene, watched.Cableways, now, false); // the stations as drawn, which it walks round
            GC::Refresh(*scene, watched);
            GC::Frame before, after;
            f64 shown = now;
            const Timing watch = Measure([&]
                                         {
                shown += static_cast<f64>(kFixedStep);
                (void)GC::BuildMembers(*scene, watched, shown, 1.0f, clips, before, after);
                std::swap(before, after); });
            std::printf("%-10s watched: %zu on foot among others, build ms %.3f / %.3f / %.3f\n", id.c_str(), before.Walkers.size(),
                        watch.Min, watch.Median, watch.P95);
            RecordProperty(id + "_watched_median_ms", std::format("{:.3f}", watch.Median));
            const Timing present = Measure([&]
                                           { GC::Present(*scene, kFixedStep, false); });
            EXPECT_GT(drawn, 0u);
            std::printf("%-10s %6u   %6.3f / %6.3f / %6.3f     %6.3f / %6.3f / %6.3f   %6.3f / %6.3f / %6.3f\n", id.c_str(), drawn,
                        refresh.Min, refresh.Median, refresh.P95, build.Min, build.Median, build.P95, present.Min, present.Median, present.P95);
            RecordProperty(id + "_drawn", std::to_string(drawn));
            RecordProperty(id + "_present_median_ms", std::format("{:.3f}", present.Median));
            RecordProperty(id + "_present_p95_ms", std::format("{:.3f}", present.P95));
        }
    }

    TEST(GuestCrowdLiveWorld, WritesTheRungAsTheNewestQuickSave)
    {
        const auto rung = Env::Get("OLO_KESTREL_GUEST_CROWD_SAVE");
        if (!rung)
            GTEST_SKIP() << "evidence tool; set OLO_KESTREL_GUEST_CROWD_SAVE=<rung id>";

        std::ifstream fixtureFile(ProjectDirectory() / "Fixtures" / "cp1-guests.json");
        std::ifstream ladderFile(ProjectDirectory() / "Fixtures" / "cp1-guests-ladder.json");
        const auto fixture = nlohmann::json::parse(fixtureFile);
        const auto ladder = nlohmann::json::parse(ladderFile);
        nlohmann::json configuration;
        for (const auto& candidate : ladder.at("configurations"))
            if (candidate.at("id") == *rung)
                configuration = candidate;
        ASSERT_FALSE(configuration.is_null()) << "no rung " << *rung;
        constexpr u32 kSlopePercent = 25;
        configuration["data"]["slope_percent"] = kSlopePercent;
        configuration["data"]["speed"] = 1u;
        // OLO_KESTREL_GUEST_CROWD_SAVE_MINUTE: another minute of the day, e.g. 360
        // (06:00, before the lifts open: the same world with nobody on the snow).
        u32 minute = 11u * 60u + 30u;
        if (const auto chosen = Env::Get("OLO_KESTREL_GUEST_CROWD_SAVE_MINUTE"))
            minute = static_cast<u32>(std::stoul(*chosen));
        ASSERT_LT(minute, 12u * 60u) << "the digest check advances to 12:00";
        configuration["data"]["warm_to_minute"] = minute;
        auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
        const u32 groups = configuration.at("data").at("groups").get<u32>();

        // The snow under the region: one box whose top face is the fixture's plane
        // (height = slope x z), from the access node to past the summits.
        const f32 grade = static_cast<f32>(kSlopePercent) / 100.0f;
        const f32 tilt = std::atan(grade);
        const f32 width = 400.0f * static_cast<f32>(groups) + 400.0f;
        const f32 minZ = -700.0f, maxZ = 3'200.0f;
        const glm::vec3 surface{ 200.0f * static_cast<f32>(groups - 1), grade * 0.5f * (minZ + maxZ), 0.5f * (minZ + maxZ) };
        const glm::vec3 normal{ 0.0f, std::cos(tilt), -std::sin(tilt) };
        Entity slope = scene->CreateEntity("Guest crowd slope");
        auto& slopeTransform = slope.GetComponent<TransformComponent>();
        slopeTransform.Translation = surface - 0.5f * normal;
        slopeTransform.SetRotationEuler({ -tilt, 0.0f, 0.0f });
        slopeTransform.Scale = { width, 1.0f, (maxZ - minZ) / std::cos(tilt) };
        slope.AddComponent<MeshComponent>().m_Primitive = MeshPrimitive::Cube;
        auto& snow = slope.AddComponent<MaterialComponent>().m_Material;
        snow.SetBaseColorFactor({ 0.92f, 0.94f, 0.97f, 1.0f });
        snow.SetMetallicFactor(0.0f);
        snow.SetRoughnessFactor(0.8f);

        Entity sun = scene->CreateEntity("Guest crowd sun");
        auto& light = sun.AddComponent<DirectionalLightComponent>();
        light.m_Direction = glm::normalize(glm::vec3(-0.3f, -1.0f, 0.4f));
        light.m_Intensity = 2.5f;

        // Strategy distance over the first group's base lift and its runs.
        Entity camera = scene->CreateEntity("Guest crowd camera");
        auto& lens = camera.AddComponent<CameraComponent>();
        lens.Primary = true;
        // A CameraComponent starts orthographic: say perspective, with a near plane
        // that keeps depth precision at strategy distance.
        lens.Camera.SetPerspective(0.7854f, 1.0f, 6'000.0f);
        auto& view = camera.GetComponent<TransformComponent>();
        view.Translation = { -260.0f, grade * 300.0f + 260.0f, 300.0f };
        view.SetRotationEuler({ -0.55f, -1.2f, 0.0f });

        const std::vector<u8> payload = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(payload.empty());
        std::vector<u8> compressed;
        ASSERT_TRUE(SaveGameFile::Compress(payload, compressed));
        SaveGameHeader header;
        SaveGameManager::StampGameModule(header, *scene);
        header.SetCompression(SaveGameCompression::Zlib);
        header.PayloadUncompressedSize = payload.size();
        SaveGameMetadata metadata;
        metadata.DisplayName = std::format("Guest crowd {} (#1863)", *rung);
        metadata.SceneName = "GuestCrowd";
        metadata.TimestampUTC = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        metadata.SlotType = SaveSlotType::QuickSave;
        const auto directory = ProjectDirectory() / "Saves";
        std::filesystem::create_directories(directory);
        const auto path = directory / "quicksave_0.olosave";
        // Never over a developer's own quick save unless told to.
        if (std::filesystem::exists(path) && !Env::Get("OLO_KESTREL_GUEST_CROWD_SAVE_REPLACE"))
            GTEST_FAIL() << path.string() << " exists; set OLO_KESTREL_GUEST_CROWD_SAVE_REPLACE=1 to overwrite it";
        ASSERT_TRUE(SaveGameFile::Write(path, header, metadata, {}, compressed));
        std::printf("wrote %s: %u guests present at minute %u, digest %s\n", path.string().c_str(), Guests::CensusOf(*Guests::Find(*scene)).Present, minute,
                    StateDigest::Compute(*scene).ToString().c_str());

        // The headless side of the editor check: the same world advanced to 12:00
        // here must reach the digest the editor reaches from the save with the
        // crowd drawing (submit Kestrel.AdvanceTo { 43200, 0, 0 } there).
        constexpr u64 kNoon = 12ull * 3'600;
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ kNoon, 0, 0 }).Accepted);
        for (u32 frame = 0; frame < 100'000 && (frame < 2 || Clock::Find(*scene)->Pacing.Advancing); ++frame)
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        ASSERT_EQ(Clock::Now(*scene), kNoon);
        std::printf("headless digest at 12:00: %s\n", StateDigest::Compute(*scene).ToString().c_str());
    }
} // namespace Kestrel::Tests
