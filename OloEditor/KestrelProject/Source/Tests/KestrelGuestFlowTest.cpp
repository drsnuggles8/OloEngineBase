// OLO_TEST_LAYER: Functional
//
// The Guests overlay and the lift queue texts (#1861) say what the simulation holds:
// skiers per run, guests an hour, who waits at each lift and why. The worlds are the
// guest fixture's 1k rung (four lift groups on a flat parcel, KestrelGuestsScale) in
// the middle of a busy morning, and First Descent on the real valley. That reading
// them changes no authoritative state at any speed or camera is the GuestFlow
// variants of KestrelInvariance (KestrelReplayTest.cpp); the picture on the terrain
// is KestrelGuestFlowVisualEvidence.

#include "OloEnginePCH.h"

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/OverlayPlacement.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace GuestFlow;

    namespace
    {
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        void RunUntil(Scene& scene, u64 second)
        {
            while (Clock::Now(scene) < second)
                scene.OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        }

        // A thousand guests on four lift groups, one clock tick per engine step.
        Ref<Scene> BusyMorning(u64 second = 11 * 3'600)
        {
            const auto load = [](const char* name)
            {
                std::ifstream input(ProjectDirectory() / "Fixtures" / name);
                return nlohmann::json::parse(input);
            };
            ResetWaterSystems();
            auto scene = PrepareGameFixtureScene(load("cp1-guests.json"), load("cp1-guests-ladder.json").at("configurations").at(0), 42);
            RunUntil(*scene, second);
            return scene;
        }

        // The picture's inputs, as HashOverlay reads them, written out independently.
        std::vector<std::tuple<u64, u32, u32, bool>> Classes(const Reading& reading)
        {
            std::vector<std::tuple<u64, u32, u32, bool>> classes;
            for (const auto& run : reading.Runs)
                classes.emplace_back(run.Segment, static_cast<u32>(CrowdingOf(run)), FlowLevel(run.PerHour), run.Open);
            for (const auto& lift : reading.Lifts)
                classes.emplace_back(lift.Id, QueueLevel(lift.Waiting), FlowLevel(lift.ActualPerHour), WaitsTooLong(lift));
            return classes;
        }

        std::vector<u32> Numbers(const Reading& reading)
        {
            std::vector<u32> numbers;
            for (const auto& run : reading.Runs)
                numbers.push_back(run.Skiers);
            for (const auto& lift : reading.Lifts)
                numbers.push_back(lift.Waiting);
            return numbers;
        }

        // A lift that boarded 50 in the last five minutes.
        LiftFlow QueueOf(u32 waiting, u32 waitMinutes, u32 missedPercent, u32 joined = 75, Lifts::LiftState state = Lifts::LiftState::Running)
        {
            LiftFlow lift;
            lift.State = state;
            lift.Waiting = waiting;
            lift.WaitSeconds = waitMinutes * 60;
            lift.Joined = std::min(joined, waiting);
            lift.Boarded = 50;
            lift.RatedPerHour = 600;
            lift.MissedPercent = missedPercent;
            return lift;
        }
    } // namespace

    TEST(KestrelGuestFlow, TheReadingIsTheSimulationsOwnCount)
    {
        auto scene = BusyMorning();
        const auto before = StateDigest::Compute(*scene);
        const Reading reading = Read(*scene);
        const auto& guests = *Guests::Find(*scene);
        const auto& lifts = *Lifts::Find(*scene);
        const auto census = Guests::CensusOf(guests);
        ASSERT_GT(census.Skiing, 50u) << "a busy morning";
        EXPECT_EQ(reading.Guests, census.Present);

        u32 skiers = 0;
        for (const auto& run : reading.Runs)
        {
            const auto kept = guests.Occupancy.find(run.Segment);
            EXPECT_EQ(run.Skiers, kept == guests.Occupancy.end() ? 0u : kept->second) << run.Segment;
            EXPECT_TRUE(run.Open) << run.Segment;
            skiers += run.Skiers;
        }
        EXPECT_EQ(skiers, census.Skiing) << "every skier is on one run, and no run counts one twice";

        ASSERT_EQ(reading.Lifts.Num(), lifts.Operated.Num());
        u32 waiting = 0;
        for (i32 i = 0; i < reading.Lifts.Num(); ++i)
        {
            const auto& flow = reading.Lifts[i];
            const auto& lift = lifts.Operated[i];
            ASSERT_EQ(flow.Id, lift.Id);
            std::array<u32, Lifts::kSkillCount> skills{};
            for (i32 at = static_cast<i32>(lift.QueueHead); at < lift.Queue.Num(); ++at)
                ++skills[static_cast<sizet>(lift.Queue[at].Level)];
            EXPECT_EQ(flow.Skills, skills) << "the skill mix is the riders standing in the queue of " << lift.Id;
            EXPECT_EQ(flow.Waiting, lift.QueueLength());
            EXPECT_EQ(flow.WaitSeconds, Lifts::WaitEstimateSeconds(*scene, lift));
            const auto coming = std::ranges::count_if(guests.Present, [&](const Guests::Guest& guest)
                                                      { return guest.Target == lift.Id && guest.Leaving == Guests::Departure::None &&
                                                               (guest.Act == Guests::Activity::Skiing || guest.Act == Guests::Activity::Deciding); });
            EXPECT_EQ(flow.OnTheirWay, static_cast<u32>(coming)) << lift.Id;
            const auto alone = ReadLift(*scene, lift.Id);
            ASSERT_TRUE(alone);
            EXPECT_EQ(alone->Waiting, flow.Waiting);
            EXPECT_EQ(alone->OnTheirWay, flow.OnTheirWay);
            waiting += flow.Waiting;
        }
        EXPECT_GT(waiting, 0u) << "a busy morning has queues";
        EXPECT_FALSE(ReadLift(*scene, 987'654'321).has_value());
        EXPECT_EQ(StateDigest::Compute(*scene), before);
    }

    // The arrows' rate is an estimate from the skiers on the runs now. Over half an hour
    // the simulation finishes as many runs as the estimates said, within a tenth.
    TEST(KestrelGuestFlow, TheFlowIsTheRunsTheSimulationFinishes)
    {
        auto scene = BusyMorning();
        const u64 finished = Guests::Find(*scene)->RunsToday;
        const u64 from = Clock::Now(*scene);
        f64 expected = 0.0;
        while (Clock::Now(*scene) < from + 1'800)
        {
            f64 perHour = 0.0;
            for (const auto& run : Read(*scene).Runs)
                perHour += run.PerHour;
            const u64 at = Clock::Now(*scene);
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
            expected += perHour * static_cast<f64>(Clock::Now(*scene) - at) / 3'600.0;
        }
        const auto actual = static_cast<f64>(Guests::Find(*scene)->RunsToday - finished);
        ASSERT_GT(actual, 200.0);
        EXPECT_NEAR(expected, actual, 0.1 * actual);
    }

    TEST(KestrelGuestFlow, ThePictureShowsEachRunAndQueueInItsClass)
    {
        auto scene = BusyMorning();
        const auto before = StateDigest::Compute(*scene);
        Overlays::Description description;
        TerrainOverlayField field;
        u64 terrain = 0;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*scene, Overlays::Kind::Guests, description, reason)) << reason;
        ASSERT_TRUE(Overlays::BuildField(*scene, Overlays::Kind::Guests, field, terrain, reason)) << reason;
        ASSERT_TRUE(field.IsValid());
        EXPECT_EQ(StateDigest::Compute(*scene), before);

        // Never colour alone: a label for each class, and a pattern of its own for each
        // class that fills an area (the arrows are told by their shape).
        ASSERT_EQ(description.Legend.Classes.Num(), 7);
        std::set<TerrainOverlayPattern> patterns;
        for (i32 i = 0; i < 6; ++i)
        {
            patterns.insert(description.Legend.Classes[i].Pattern);
            EXPECT_FALSE(description.Legend.Classes[i].Label.IsEmpty());
        }
        EXPECT_EQ(patterns.size(), 6u);

        constexpr f32 kParcel = 4'096.0f;
        const auto classAt = [&](glm::vec2 metres)
        {
            return field.At(static_cast<u32>(metres.x / kParcel * static_cast<f32>(field.Width)), static_cast<u32>(metres.y / kParcel * static_cast<f32>(field.Height)));
        };
        const auto& network = *PisteNetwork::Find(*scene);
        const auto metres = [](PisteNetwork::Point point)
        { return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f; };
        const Reading reading = Read(*scene);

        // Each upper lift's bottom station lies alone: its queue's mark, or no mark.
        u32 marks = 0;
        for (const auto& lift : reading.Lifts)
        {
            const auto& segment = network.GetGraph().Segments.at(lift.Id);
            const glm::vec2 bottom = metres(network.GetNodes().at(segment.From).Position);
            if (bottom.y < 100.0f)
                continue;
            if (lift.Waiting == 0)
            {
                EXPECT_LT(classAt(bottom), 4) << lift.Id;
                continue;
            }
            EXPECT_EQ(classAt(bottom), WaitsTooLong(lift) ? 5 : 4) << lift.Id << " with " << lift.Waiting << " waiting";
            ++marks;
        }
        EXPECT_GT(marks, 0u);

        // The fullest run on the parcel is painted over the others: along it only its class
        // and its arrows. (The first group's outer run bends off the parcel's edge.)
        const auto& run = *std::ranges::max_element(reading.Runs, {}, [&](const RunFlow& candidate)
                                                    {
            const auto& corridor = network.GetCorridors().at(candidate.Segment);
            return std::ranges::all_of(corridor.Samples, [](const PisteNetwork::Sample& sample)
                                       { return sample.Position.X > 5'000 && sample.Position.Z >= 0; })
                       ? candidate.Skiers
                       : 0u; });
        ASSERT_GT(run.Skiers, 0u);
        const auto& samples = network.GetCorridors().at(run.Segment).Samples;
        std::map<u8, u32> seen;
        for (u32 i = 0; i <= 40; ++i)
        {
            const glm::vec2 at = glm::mix(metres(samples[0].Position), metres(samples[1].Position), 0.4f + 0.01f * static_cast<f32>(i));
            ++seen[classAt(at)];
        }
        EXPECT_GT(seen[static_cast<u8>(CrowdingOf(run))], 20u);
        EXPECT_GT(seen[6], 0u) << "an arrow every 240 m or closer on a run with " << run.PerHour << " guests an hour";
        EXPECT_EQ(classAt({ 3'900.0f, 3'900.0f }), kTerrainOverlayNoData) << "away from the runs the mountain stays clear";
    }

    // The overlay is drawn again when a class or level changes, and not for a number inside
    // one: move one skier at a time to another run.
    TEST(KestrelGuestFlow, TheRevisionFollowsTheClassesNotTheNumbers)
    {
        auto scene = BusyMorning();
        auto& guests = Guests::Ensure(*scene);
        const Reading before = Read(*scene);
        const u64 revision = Overlays::Revision(*scene, Overlays::Kind::Guests);
        EXPECT_EQ(Overlays::Revision(*scene, Overlays::Kind::Guests), revision) << "the same world reads the same";
        u32 redrawn = 0, kept = 0;
        for (Guests::Guest& guest : guests.Present)
        {
            if (guest.Act != Guests::Activity::Skiing)
                continue;
            const u64 run = guest.Where;
            guest.Where = before.Runs[static_cast<i32>(guest.Id % static_cast<u64>(before.Runs.Num()))].Segment;
            const Reading moved = Read(*scene);
            const bool changed = Overlays::Revision(*scene, Overlays::Kind::Guests) != revision;
            EXPECT_EQ(changed, Classes(moved) != Classes(before)) << "guest " << guest.Id << " from run " << run << " to " << guest.Where;
            redrawn += changed ? 1u : 0u;
            kept += !changed && Numbers(moved) != Numbers(before) ? 1u : 0u;
            guest.Where = run;
        }
        EXPECT_GT(redrawn, 0u);
        EXPECT_GT(kept, 0u) << "a skier more inside a class draws nothing again";
        EXPECT_EQ(Overlays::Revision(*scene, Overlays::Kind::Guests), revision);
    }

    // The notes name the longest waits first, and the pointer over a queue's mark reads the
    // same words and opens that lift.
    TEST(KestrelGuestFlow, TheNotesAndThePointerNameTheSameQueues)
    {
        auto scene = BusyMorning();
        const Reading picture = Read(*scene);
        Reading reading = picture;
        reading.Lifts.RemoveAll([](const LiftFlow& lift)
                                { return lift.Waiting == 0; });
        ASSERT_FALSE(reading.Lifts.IsEmpty());
        std::ranges::stable_sort(reading.Lifts, std::ranges::greater{}, &LiftFlow::WaitSeconds);
        const auto lineOf = [](const LiftFlow& lift)
        { return std::format("Lift #{}: {}", lift.Construction, QueueLine(lift.Waiting, lift.WaitSeconds, true)); };

        Overlays::Description description;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*scene, Overlays::Kind::Guests, description, reason)) << reason;
        EXPECT_TRUE(std::string_view(description.Notes[0]).starts_with(lineOf(reading.Lifts[0]) + ". " + DescribeQueue(reading.Lifts[0])))
            << std::string_view(description.Notes[0]);

        const auto& network = *PisteNetwork::Find(*scene);
        for (const LiftFlow& lift : reading.Lifts)
        {
            const auto bottom = network.GetNodes().at(network.GetGraph().Segments.at(lift.Id).From).Position;
            const glm::vec3 mark(static_cast<f32>(bottom.X) * 0.01f, 0.0f, static_cast<f32>(bottom.Z) * 0.01f);
            EXPECT_EQ(DescribeAt(*scene, picture, mark), std::format("{}\n{} of {} riders an hour up, {} on their way", lineOf(lift), lift.ActualPerHour,
                                                                     lift.RatedPerHour, lift.OnTheirWay));
            EXPECT_EQ(LiftAt(*scene, picture, mark), lift.Id);
        }
        const glm::vec3 empty(3'900.0f, 0.0f, 3'900.0f);
        EXPECT_EQ(DescribeAt(*scene, picture, empty), "") << "nothing is drawn there";
        EXPECT_EQ(LiftAt(*scene, picture, empty), 0u);
        EXPECT_EQ(DescribeAt(*scene, picture, { std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f }), "");
    }

    // The picture stays on screen for a few seconds. A queue that boards meanwhile keeps its mark
    // there, and the mark keeps its lift; the numbers are those of now.
    TEST(KestrelGuestFlow, AMarkOnScreenOpensItsLiftAfterItsQueueHasBoarded)
    {
        auto scene = BusyMorning();
        const Reading picture = Read(*scene);
        auto& lifts = Lifts::Ensure(*scene);
        const auto& network = *PisteNetwork::Find(*scene);
        u32 marks = 0;
        for (Lifts::Lift& lift : lifts.Operated)
        {
            const auto& line = network.GetGraph().Segments.at(lift.Id);
            const auto bottom = network.GetNodes().at(line.From).Position, top = network.GetNodes().at(line.To).Position;
            if (lift.QueueLength() == 0 || bottom.Z < 10'000)
                continue; // the stations of the base area lie close together
            const glm::vec2 along = glm::normalize(glm::vec2(static_cast<f32>(top.X - bottom.X), static_cast<f32>(top.Z - bottom.Z)));
            // Inside the smallest mark (20 m), outside the lift's line (14 m).
            const glm::vec3 beside(static_cast<f32>(bottom.X) * 0.01f - along.y * 18.0f, 0.0f, static_cast<f32>(bottom.Z) * 0.01f + along.x * 18.0f);
            lift.QueueHead = static_cast<u32>(lift.Queue.Num());
            lift.Queued = {};
            EXPECT_EQ(LiftAt(*scene, Read(*scene), beside), 0u) << "the next picture has no mark there";
            EXPECT_EQ(LiftAt(*scene, picture, beside), lift.Id);
            const std::string text = DescribeAt(*scene, picture, beside);
            EXPECT_TRUE(text.starts_with(std::format("Lift #{}: 0 waiting", lift.ConstructionObject))) << text;
            ++marks;
        }
        EXPECT_GT(marks, 0u);
    }

    // The samples a straight strip covers are left out of a run's line. One in a line with its
    // neighbours but wider than both is not covered: the run is drawn, and answers, at its width.
    TEST(KestrelGuestFlow, AWideStretchBetweenNarrowOnesKeepsItsWidth)
    {
        auto scene = BusyMorning(1);
        const auto metres = [](PisteNetwork::Point point)
        { return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f; };
        const auto corridors = PisteNetwork::Find(*scene)->GetCorridors();
        bool found = false;
        for (const auto& [id, corridor] : corridors)
        {
            ASSERT_EQ(corridor.Samples.Num(), 3) << "a straight stretch, a bend and another";
            const PisteNetwork::Sample& from = corridor.Samples[0];
            const PisteNetwork::Sample& to = corridor.Samples[1];
            const glm::vec2 span = metres(to.Position) - metres(from.Position);
            const f32 length = glm::length(span);
            const glm::vec2 middle = metres(from.Position) + span * 0.5f;
            const glm::vec2 beside = middle + glm::vec2(-span.y, span.x) / length * 30.0f;
            const Reading before = Read(*scene);
            if (length < 200.0f || glm::any(glm::lessThan(beside, glm::vec2(50.0f))) || !DescribeAt(*scene, before, { beside.x, 0.0f, beside.y }).empty())
                continue;
            found = true;
            ASSERT_NE(DescribeAt(*scene, before, { middle.x, 0.0f, middle.y }), "");
            // 28 m wide, but 80 m in the middle, 20 m from the samples before and after it.
            PisteNetwork::CorridorEdit edit;
            edit.Edge = corridor.Edge;
            for (const auto& [at, width] : std::initializer_list<std::pair<f32, u32>>{
                     { 0.0f, 2'800u }, { 0.5f - 20.0f / length, 2'800u }, { 0.5f, 8'000u }, { 0.5f + 20.0f / length, 2'800u }, { 1.0f, 2'800u } })
            {
                const auto part = [at](i32 a, i32 b)
                { return a + static_cast<i32>(std::lround(at * static_cast<f32>(b - a))); };
                edit.Samples[edit.SampleCount++] = { { part(from.Position.X, to.Position.X), part(from.Position.Z, to.Position.Z) },
                                                     part(from.Height, to.Height),
                                                     width };
            }
            edit.Samples[edit.SampleCount++] = corridor.Samples[2];
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, PisteNetwork::kEditCorridor, edit));
            EXPECT_EQ(DescribeAt(*scene, before, { middle.x, 0.0f, middle.y }), "") << "the picture on screen shows the network before the edit";
            const Reading picture = Read(*scene);
            EXPECT_NE(DescribeAt(*scene, picture, { beside.x, 0.0f, beside.y }), "") << "run " << id;
            TerrainOverlayField field;
            u64 terrain = 0;
            std::string reason;
            ASSERT_TRUE(BuildOverlay(*scene, picture, field, terrain, reason)) << reason;
            const glm::uvec2 cell(beside / 4'096.0f * glm::vec2(field.Width, field.Height));
            EXPECT_EQ(field.At(cell.x, cell.y), static_cast<u8>(Crowding::Quiet)) << "run " << id;
            break;
        }
        EXPECT_TRUE(found);
    }

    // The symbol over a valley station (#2207): only a lift that needs the player has one.
    TEST(KestrelGuestFlow, OnlyALiftThatNeedsThePlayerHasASymbol)
    {
        using LiftVisuals::Attention;
        LiftVisuals::Line line;
        line.Status = { Lifts::LiftState::Running, Lifts::StopCause::None };
        EXPECT_EQ(LiftVisuals::AttentionOf(line), Attention::None);
        line.WaitSeconds = Guests::Tuning::kToleratedWaitSeconds;
        EXPECT_EQ(LiftVisuals::AttentionOf(line), Attention::None) << "a wait guests accept is no alarm";
        line.WaitSeconds = 14 * 60;
        EXPECT_EQ(LiftVisuals::AttentionOf(line), Attention::Queue);
        line.Status = { Lifts::LiftState::Closing, Lifts::StopCause::AfterHours };
        EXPECT_EQ(LiftVisuals::AttentionOf(line), Attention::Queue) << "its last riders still wait";
        line.WaitSeconds = 0;
        line.Status = { Lifts::LiftState::TestRun, Lifts::StopCause::TestRun };
        EXPECT_EQ(LiftVisuals::AttentionOf(line), Attention::None) << "the player is testing it";
        line.Status = { Lifts::LiftState::Closing, Lifts::StopCause::Wind };
        EXPECT_EQ(LiftVisuals::AttentionOf(line), Attention::Wind) << "its last riders go up, and nobody follows them";
        const std::array<std::pair<Lifts::StopCause, Attention>, 8> causes{ { { Lifts::StopCause::AfterHours, Attention::None },
                                                                              { Lifts::StopCause::OutOfSeason, Attention::None },
                                                                              { Lifts::StopCause::UnderConstruction, Attention::Closed },
                                                                              { Lifts::StopCause::TemporaryClosure, Attention::Closed },
                                                                              { Lifts::StopCause::Wind, Attention::Wind },
                                                                              { Lifts::StopCause::NoOperators, Attention::Fault },
                                                                              { Lifts::StopCause::NotInNetwork, Attention::Fault },
                                                                              { Lifts::StopCause::LineRebound, Attention::Fault } } };
        for (const auto& [cause, attention] : causes)
        {
            line.Status = { Lifts::LiftState::Stopped, cause };
            EXPECT_EQ(LiftVisuals::AttentionOf(line), attention) << Lifts::Describe(cause);
        }
        // Each state says one thing in one sentence at most, never "it is this or that".
        for (u32 cause = 0; cause <= static_cast<u32>(Lifts::StopCause::LineRebound); ++cause)
            EXPECT_EQ(Lifts::Describe(static_cast<Lifts::StopCause>(cause)).find("or closed by"), std::string_view::npos);
    }

    TEST(KestrelGuestFlow, AQueueIsExplainedByItsCause)
    {
        EXPECT_EQ(ReasonOf(QueueOf(0, 0, 40)), QueueReason::None) << "missed seats without a queue are not a queue's cause";
        EXPECT_EQ(ReasonOf(QueueOf(80, 10, 40)), QueueReason::Accepted) << "guests lose no mood up to ten minutes";
        EXPECT_EQ(ReasonOf(QueueOf(120, 11, 4)), QueueReason::Full);
        EXPECT_EQ(ReasonOf(QueueOf(120, 11, 5)), QueueReason::Loading);
        EXPECT_EQ(ReasonOf(QueueOf(120, 90, 0, 0, Lifts::LiftState::Closing)), QueueReason::NotServing);
        EXPECT_EQ(ReasonOf(QueueOf(120, 11, 0, 39)), QueueReason::Clearing) << "clearly fewer joined than the 50 who boarded";
        EXPECT_EQ(ReasonOf(QueueOf(120, 11, 50, 39)), QueueReason::Clearing);
        EXPECT_EQ(ReasonOf(QueueOf(120, 11, 0, 40)), QueueReason::Full) << "a queue that only wavers keeps its cause";
        EXPECT_EQ(ReasonOf(QueueOf(30, 11, 50, 30)), QueueReason::Loading) << "all 30 joined just now, and already wait too long";

        EXPECT_EQ(DescribeQueue(QueueOf(120, 11, 0)), "At its limit of 600 an hour: 75 joined in the last 5 min, 50 boarded.");
        EXPECT_EQ(DescribeQueue(QueueOf(75, 11, 0)), "At its limit of 600 an hour: at least 75 joined in the last 5 min, 50 boarded.");
        EXPECT_EQ(DescribeQueue(QueueOf(120, 11, 28)), "Less skilled riders miss 28 % of its seats: 75 joined in the last 5 min, 50 boarded.");
        LiftFlow insideAMinute = QueueOf(120, 11, 0);
        insideAMinute.TrendSeconds = 330;
        EXPECT_EQ(DescribeQueue(insideAMinute), "At its limit of 600 an hour: 75 joined in the last 5 min 30 s, 50 boarded.");
        EXPECT_EQ(DescribeQueue(QueueOf(120, 11, 0, 0)), "Getting shorter: 0 joined in the last 5 min, 50 boarded.");
        for (const auto& lift : { QueueOf(0, 0, 0), QueueOf(5, 2, 0), QueueOf(120, 11, 0, 0), QueueOf(120, 90, 0, 0, Lifts::LiftState::Closing) })
            EXPECT_TRUE(DescribeRemedy(lift).empty()) << "nothing to fix, nothing offered: " << DescribeQueue(lift);
        for (const auto& lift : { QueueOf(120, 11, 0), QueueOf(120, 11, 28) })
            EXPECT_FALSE(DescribeRemedy(lift).empty()) << DescribeQueue(lift);
    }

    // #2293: the lift that holds everything up says so whatever its queue is like now, and what helps.
    TEST(KestrelGuestFlow, TheLiftThatHoldsEverythingUpSaysSoWithoutAQueueToo)
    {
        const auto holding = [](LiftFlow lift)
        {
            lift.BottleneckSeconds = 18 * 60 + 29;
            return lift;
        };
        EXPECT_EQ(DescribeQueue(holding(QueueOf(0, 0, 0))), "Nobody is waiting. It holds everything up today: guests waited 18 min on average.");
        for (const auto& lift : { QueueOf(0, 0, 0), QueueOf(5, 2, 0), QueueOf(120, 11, 0, 0), QueueOf(120, 11, 0), QueueOf(120, 11, 28) })
        {
            EXPECT_TRUE(DescribeQueue(holding(lift)).starts_with(DescribeQueue(lift) + " It holds")) << DescribeQueue(holding(lift));
            EXPECT_FALSE(DescribeRemedy(holding(lift)).empty());
            EXPECT_EQ(QueueStaysLong(holding(lift)), QueueStaysLong(lift)) << "the queue itself is no longer for it";
        }
        LiftFlow evening = holding(QueueOf(0, 0, 0, 0, Lifts::LiftState::Stopped));
        EXPECT_FALSE(HeldEverythingUp(evening)) << "stopped for another reason than the hour";
        evening.Cause = Lifts::StopCause::AfterHours;
        EXPECT_EQ(DescribeQueue(evening), "It held everything up today: guests waited 18 min on average.");
        EXPECT_FALSE(DescribeRemedy(evening).empty());
        LiftFlow lastRiders = evening;
        lastRiders.State = Lifts::LiftState::Closing;
        EXPECT_EQ(DescribeQueue(lastRiders), "Closing: it serves this queue, then stops. " + DescribeQueue(evening)) << "closed for the day, with the last riders still on it";
        lastRiders.Cause = Lifts::StopCause::TemporaryClosure;
        EXPECT_FALSE(HeldEverythingUp(lastRiders)) << "the player closed it: the day goes on";
        EXPECT_FALSE(QueueStaysLong(QueueOf(120, 11, 0, 0))) << "it is getting shorter";
        EXPECT_TRUE(QueueStaysLong(QueueOf(120, 11, 0)));
        EXPECT_EQ(DescribeRemedy(holding(QueueOf(120, 11, 28))), DescribeRemedy(QueueOf(120, 11, 28)));
    }

    TEST(KestrelGuestFlow, TheBandsMeetWhereTheirLabelsSay)
    {
        const auto crowding = [](u32 skiers, u32 capacity)
        { return CrowdingOf(RunFlow{ 1, skiers, capacity, 0, true }); };
        EXPECT_EQ(crowding(9, 100), Crowding::Quiet);
        EXPECT_EQ(crowding(10, 100), Crowding::Some);
        EXPECT_EQ(crowding(39, 100), Crowding::Some);
        EXPECT_EQ(crowding(40, 100), Crowding::Busy);
        EXPECT_EQ(crowding(99, 100), Crowding::Busy);
        EXPECT_EQ(crowding(100, 100), Crowding::Full) << "where route choice starts to avoid the run";
        EXPECT_EQ(crowding(5'000, 0), Crowding::Quiet) << "no capacity is no limit";
        TerrainOverlayLegend legend;
        TArray<FString> notes;
        DescribeOverlay(*Scene::Create(), legend, notes);
        ASSERT_EQ(legend.Classes.Num(), 7);
        EXPECT_EQ(std::string_view(legend.Classes[static_cast<i32>(Crowding::Quiet)].Label), "Quiet run: under 10 % full");
        EXPECT_EQ(std::string_view(legend.Classes[static_cast<i32>(Crowding::Some)].Label), "10 to 39 % full");
        EXPECT_EQ(std::string_view(legend.Classes[static_cast<i32>(Crowding::Busy)].Label), "Busy: 40 % full or more");
        EXPECT_EQ(FlowLevel(0), 0u);
        EXPECT_EQ(FlowLevel(kMediumFlow - 1), 1u);
        EXPECT_EQ(FlowLevel(kMediumFlow), 2u);
        EXPECT_EQ(FlowLevel(kStrongFlow), 3u);
        EXPECT_EQ(QueueLevel(0), 0u);
        EXPECT_EQ(QueueLevel(9), 1u);
        EXPECT_EQ(QueueLevel(10), 2u);
        EXPECT_EQ(QueueLevel(39), 3u);
        EXPECT_EQ(QueueLevel(1'000'000), 7u);
    }

    // The real valley and the player's own tools: a piste shows once it is open, by its name.
    TEST(KestrelGuestFlow, APisteThePlayerBuiltShowsOnceItIsOpen)
    {
        Ref<Scene> scene;
        ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(scene));

        // The middle of the long stretch. The short ones at its ends touch the stations of the
        // tow, which stays closed here, so guests cannot use them and they stay clear.
        const glm::vec2 middle = (FirstDescent::Metres(FirstDescent::kRun[1]) + FirstDescent::Metres(FirstDescent::kRun[2])) * 0.5f;
        const glm::vec3 onRun(middle.x, 0.0f, middle.y);
        const auto painted = [&]
        {
            TerrainOverlayField field;
            u64 terrain = 0;
            std::string reason;
            EXPECT_TRUE(Overlays::BuildField(*scene, Overlays::Kind::Guests, field, terrain, reason)) << reason;
            EXPECT_EQ(terrain, FirstDescent::kParcel);
            return std::ranges::count_if(field.Classes, [](u8 value)
                                         { return value != kTerrainOverlayNoData; });
        };
        const u64 closed = Overlays::Revision(*scene, Overlays::Kind::Guests);
        EXPECT_EQ(painted(), 0) << "closed, with nobody on it";
        EXPECT_EQ(DescribeAt(*scene, Read(*scene), onRun), "");
        CoverWithSnow(*scene);
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kOpen, Construction::ObjectCommand{ Construction::Find(*scene)->Records.Last().Id }));
        EXPECT_NE(Overlays::Revision(*scene, Overlays::Kind::Guests), closed);
        EXPECT_GT(painted(), 300) << "an open run is drawn, wide enough to see, before anyone skis it";
        EXPECT_EQ(DescribeAt(*scene, Read(*scene), onRun), "Larch Meadow: 0 skiers\n0 % full, 0 an hour down");

        Overlays::Description description;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*scene, Overlays::Kind::Guests, description, reason)) << reason;
        EXPECT_EQ(std::string_view(description.Notes[0]), "No guests on the mountain now.");
    }

    // Two stretches of First Descent's run meet at this point, one 2 m and one 8 m from it. The
    // pointer reads the one the picture shows there, the fuller, and not always the nearer.
    TEST(KestrelGuestFlow, ThePointerReadsTheRunPaintedOnTopWhereRunsMeet)
    {
        Ref<Scene> scene;
        ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(scene));
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kOpen, Construction::ObjectCommand{ Construction::Find(*scene)->Records.Last().Id }));
        const glm::vec2 meeting = FirstDescent::Metres(FirstDescent::kRun[1]) + glm::vec2(8.0f, 2.0f);
        std::string reason;
        Overlays::ParcelTerrain parcel;
        ASSERT_TRUE(Overlays::FindParcelTerrain(*scene, parcel, reason)) << reason;
        auto& guests = Guests::Ensure(*scene);
        const auto runs = Read(*scene).Runs;
        u32 onTop = 0;
        for (const RunFlow& run : runs)
        {
            // Half of what this stretch holds stand on it and one skier on every other, so all
            // of them are drawn. They stand too long to draw an arrow.
            ASSERT_GT(run.Capacity, 4u);
            const u32 crowd = (run.Capacity + 1) / 2;
            guests.Present.Reset();
            for (const RunFlow& other : runs)
            {
                Guests::Guest skier;
                skier.Act = Guests::Activity::Skiing;
                skier.Where = other.Segment;
                skier.WakeAt = std::numeric_limits<u64>::max();
                for (u32 i = 0; i < (other.Segment == run.Segment ? crowd : 1u); ++i)
                    guests.Present.Add(skier);
            }
            TerrainOverlayField field;
            u64 terrain = 0;
            ASSERT_TRUE(Overlays::BuildField(*scene, Overlays::Kind::Guests, field, terrain, reason)) << reason;
            auto placement = Overlays::PlanPlacement::Create(*scene, parcel, field, reason);
            ASSERT_TRUE(placement) << reason;
            const glm::uvec2 cell(placement->CellOf(meeting));
            const bool busy = field.At(cell.x, cell.y) == static_cast<u8>(Crowding::Busy);
            const std::string text = DescribeAt(*scene, Read(*scene), { meeting.x, 0.0f, meeting.y });
            EXPECT_TRUE(text.starts_with(busy ? std::format("Larch Meadow: {} skiers\n", crowd) : std::string("Larch Meadow: 1 skier\n")))
                << "stretch " << run.Segment << (busy ? " is" : " is not") << " on top: " << text;
            onTop += busy ? 1u : 0u;
        }
        EXPECT_EQ(onTop, 2u) << "both stretches cover the point, so each is on top when it is the full one";

        // The tow is closed and draws no arrows: a run drawn over its line is what shows there,
        // and its line answers only where nothing else is drawn.
        const auto& network = *PisteNetwork::Find(*scene);
        const Reading picture = Read(*scene);
        ASSERT_EQ(picture.Lifts.Num(), 1);
        const u64 tow = picture.Lifts[0].Id;
        const auto& line = network.GetGraph().Segments.at(tow);
        const auto metres = [&](u64 node)
        {
            const auto at = network.GetNodes().at(node).Position;
            return glm::vec3(static_cast<f32>(at.X), 0.0f, static_cast<f32>(at.Z)) * 0.01f;
        };
        const glm::vec3 bottom = metres(line.From), top = metres(line.To);
        const glm::vec3 nearTop = top + glm::normalize(bottom - top) * 5.0f;
        EXPECT_TRUE(DescribeAt(*scene, picture, nearTop).starts_with("Larch Meadow: ")) << DescribeAt(*scene, picture, nearTop);
        EXPECT_EQ(LiftAt(*scene, picture, nearTop), 0u);
        EXPECT_EQ(LiftAt(*scene, picture, (bottom + top) * 0.5f), tow);
    }
} // namespace Kestrel::Tests
