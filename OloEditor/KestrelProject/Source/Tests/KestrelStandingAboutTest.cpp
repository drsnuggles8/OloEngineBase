// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Who stands about on the start scene, and why (issue #2284). The owner saw somebody in a red
// jacket beside the top of a rope tow for minutes and took them for a stuck guest. This plays an
// open day with a tow, its run, the automatic ski patrol and the guests who come by themselves, watches everybody as the
// crowd draws them, and lists whoever does not move for long. A guest may not; somebody at work
// may, and somebody hurt lies there until help is done; the pointer says so (PeopleAt).

#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PeopleAt.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelWorld.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <iostream>
#include <map>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelStandingAbout, NoGuestStandsAboutForLongAndWhoeverWorksThereSaysWhy)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        scene->PinGameContent();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        GameModuleHost::GetActive()->StartWorld(*scene);
        World::OpenResort(*scene); // as New game does: with a ski patrol
        auto& clock = Clock::Ensure(*scene);
        clock.StepBudgetMicroseconds = 0;
        clock.Pacing.Speed = 0;
        const auto frame = [&]
        { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); };
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            frame();
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        const auto runUntil = [&](u64 second)
        {
            ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < second; ++i)
                frame();
            ASSERT_EQ(Clock::Now(*scene), second);
        };

        frame();
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 1'000'000), Ledger::PostingError::None);
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = Construction::Find(*scene)->Records[0].Id;
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 piste = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(runUntil(FirstDescent::kMorning));
        for (const u64 object : { lift, piste })
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ object }));
        ASSERT_TRUE(Patrol::Find(std::as_const(*scene))) << "a new game has a patrol";

        // Everybody where the crowd draws them, once a simulated minute.
        struct Watched
        {
            glm::vec3 Anchor{ 0.0f };
            u64 Since = 0;
            u64 Longest = 0;
            glm::vec3 Where{ 0.0f };
            std::string Words;
            std::string Said; // why it stands here, by its own words, since when and for how long
            u64 Asked = 0;
            u64 Explained = 0;
        };
        std::map<u64, Watched> seen;
        const auto& node = PisteNetwork::Find(*scene)->GetNodes().at(built->Top).Position;
        const glm::vec2 top{ static_cast<f32>(node.X) / 100.0f, static_cast<f32>(node.Z) / 100.0f };
        const u64 end = Clock::Now(*scene) + 4 * 3'600;
        bool pointed = false;
        u32 explained = 0;
        f32 farthest = 0.0f;
        while (Clock::Now(*scene) < end)
        {
            ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) / 60 * 60 + 60));
            GuestCrowd::Present(*scene, 1.0f / 60.0f, false);
            const u64 now = Clock::Now(*scene);
            for (const auto& body : GuestCrowd::Members(*scene))
            {
                for (const auto& member : body)
                {
                    const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    const auto [it, first] = seen.try_emplace(member.StableID);
                    auto& person = it->second;
                    if (first || glm::distance(at, person.Anchor) > 0.5f)
                    {
                        person.Anchor = at;
                        person.Since = now;
                        person.Said.clear();
                        continue;
                    }
                    // Whoever stops at the top or waits for a queue to get shorter says so (#2293): that is no
                    // standing about without a reason, for as long as it can take: one stop, or a day's breaks in a row.
                    if (const auto says = PeopleAt::Describe(*scene, member.StableID);
                        says.contains("\nRests") || says.ends_with("\nLooks at the view") || says.ends_with("\nWaits for the queue to get shorter"))
                    {
                        const bool looks = !says.ends_with("shorter");
                        if (looks)
                            farthest = std::max(farthest, glm::distance(glm::vec2(at.x, at.z), top));
                        person.Explained = person.Said == says ? person.Explained + (now - person.Asked) : 0;
                        person.Said = says;
                        person.Asked = now;
                        EXPECT_LE(person.Explained, looks ? Guests::Energy::kStopLongest : Guests::Tuning::kQueueBreaks * Guests::Tuning::kQueueBreakMax)
                            << "guest " << member.StableID << ": " << says;
                        person.Since = now;
                        ++explained;
                        continue;
                    }
                    if (now - person.Since <= person.Longest)
                        continue;
                    person.Longest = now - person.Since;
                    person.Where = at;
                    person.Words = PeopleAt::Describe(*scene, member.StableID);
                    // The pointer over them, as from a camera above the slope.
                    if (!pointed && (member.StableID & GuestCrowd::kRescuerMember) == GuestCrowd::kPatrolMember)
                    {
                        const glm::vec3 eye = at + glm::vec3(18.0f, 25.0f, 12.0f);
                        const glm::vec3 aim = at + glm::vec3(0.0f, 1.0f, 0.0f);
                        const auto hit = PeopleAt::Along(*scene, eye, glm::normalize(aim - eye), 1'000.0f);
                        ASSERT_TRUE(hit);
                        EXPECT_EQ(hit->Member, member.StableID);
                        EXPECT_NEAR(hit->Distance, glm::distance(aim, eye), 0.5f);
                        EXPECT_FALSE(PeopleAt::Along(*scene, eye, glm::normalize(aim - eye), 20.0f)) << "behind something nearer";
                        const glm::vec3 beside = aim + glm::vec3(0.0f, 0.0f, 2.0f);
                        const auto miss = PeopleAt::Along(*scene, eye, glm::normalize(beside - eye), 1'000.0f);
                        EXPECT_TRUE(!miss || miss->Member != member.StableID) << "two metres beside them";
                        pointed = true;
                    }
                }
            }
        }

        // At the watch speed the picture is ahead of the simulation, and the words go with the picture.
        clock.Pacing.Speed = Clock::kWatchSpeed;
        const auto& start = PisteNetwork::Find(*scene)->GetNodes().at(built->Bottom).Position;
        const glm::vec2 foot{ static_cast<f32>(start.X) / 100.0f, static_cast<f32>(start.Z) / 100.0f };
        u32 ahead = 0, towed = 0;
        for (u32 i = 0; i < 1'800 && (ahead < 20 || towed < 20); ++i)
        {
            scene->OnUpdateRuntime(Timestep{ 0.1f });
            GuestCrowd::Present(*scene, 0.1f, false);
            for (const auto& body : GuestCrowd::Members(*scene))
            {
                for (const auto& member : body)
                {
                    const u64 id = Lifts::kGuestRiderBit | member.StableID;
                    const auto* live = member.StableID < GuestCrowd::kAttendantIds ? Guests::FindGuest(*Guests::Find(*scene), id) : nullptr;
                    const auto* shown = live ? GuestCrowd::GuestShown(*scene, id) : nullptr;
                    if (!shown || shown->Day.Injured == Guests::kDown)
                        continue;
                    const std::string words = PeopleAt::Describe(*scene, member.StableID);
                    if (shown->Act == Guests::Activity::WithLift)
                    {
                        // The queue stretches down the slope from the lift: whoever is up the line is being towed.
                        const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                        const auto& line = Lifts::FindLift(*Lifts::Find(*scene), shown->Where)->Line;
                        const bool boarded = std::ranges::any_of(line, [&](const auto& rider)
                                                                 { return rider.Id == id && rider.Since > shown->Since; });
                        const f32 up = glm::dot(glm::vec2(at.x, at.z) - foot, glm::normalize(top - foot));
                        if (up > 20.0f)
                        {
                            EXPECT_TRUE(words.contains("Rides the lift")) << words << ", " << up << " m up the line";
                            towed += boarded ? 0 : 1;
                        }
                    }
                    if (shown->Act == live->Act)
                        continue;
                    const bool byLift = words.contains("Rides the lift") || words.ends_with("for the lift");
                    EXPECT_EQ(byLift, shown->Act == Guests::Activity::WithLift) << words;
                    ++ahead;
                }
            }
        }
        EXPECT_GE(ahead, 20u) << "control: somebody was drawn ahead of the simulation";
        EXPECT_GE(towed, 20u) << "control: somebody was towed before the simulation had boarded them";

        u32 guests = 0, guards = 0;
        for (const auto& [id, person] : seen)
        {
            const f32 away = glm::distance(glm::vec2(person.Where.x, person.Where.z), top);
            guests += id < GuestCrowd::kAttendantIds ? 1 : 0;
            if (person.Longest < 5 * 60)
                continue;
            std::cout << "[Standing about] " << (id < GuestCrowd::kAttendantIds ? "guest " : "staff ") << std::hex << id << std::dec << ": "
                      << person.Longest / 60 << " min, " << away << " m from the lift's top: " << person.Words.substr(0, person.Words.find('\n')) << " / "
                      << person.Words.substr(person.Words.find('\n') + 1) << '\n';
            // Whoever is hurt lies on the piste until the patrol has treated them. Coaches come every 20 minutes (#2209).
            const bool coach = person.Words.ends_with("\nWaits for the coach") && person.Longest <= Arrival::Tuning::kEverySeconds;
            if (id < GuestCrowd::kAttendantIds && !coach && person.Words.find("\nHurt, ") == std::string::npos)
                ADD_FAILURE() << "a guest stood still for " << person.Longest / 60 << " minutes";
            else if ((id & GuestCrowd::kRescuerMember) == GuestCrowd::kPatrolMember)
            {
                EXPECT_EQ(person.Words, "Ski patroller\nStands by here until somebody is hurt");
                EXPECT_LT(away, 10.0f) << "the post is at the lift's top";
                ++guards;
            }
        }
        EXPECT_GT(guests, 40u) << "control: there were guests to watch";
        EXPECT_GE(guards, 1u) << "the one the owner saw";
        EXPECT_GT(explained, 20u) << "control: some stopped at the top, and said why";
        EXPECT_GT(farthest, 8.0f) << "each at their own place, not all in one ring round the lift";
        EXPECT_TRUE(pointed);
    }
} // namespace Kestrel::Tests
