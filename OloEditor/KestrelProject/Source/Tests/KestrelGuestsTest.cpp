// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Guests (issue #1745): day visitors choosing lifts and runs on small piste
// networks. Skill-weighted, safety-bounded choice (G-02, G-06); a closed run or
// lift reroutes the next choice; a long queue diverts some guests (G-07, G-08);
// everyone is home by closing by a safe route (G-05, G-14); the day pass posts to
// the ledger; save/load, the digest, refusals and the lift hand-off seam. The
// replay at every speed is a scenario of the invariance suite in
// KestrelReplayTest.cpp; scale is KestrelGuestsScaleTest.cpp.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Guests/KestrelFootLinks.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace G = Guests;
    namespace L = Lifts;
    namespace N = PisteNetwork;

    namespace
    {
        constexpr u64 kTerrainId = 18745001;
        constexpr u64 kSiteId = 18745002;
        constexpr u64 kHour = 3'600;
        constexpr N::Id kHome = 1;

        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return static_cast<u64>(hour) * kHour + static_cast<u64>(minute) * 60;
        }

        template<typename T>
        GameCommandReceipt Submit(Scene& scene, std::string_view command, const T& payload)
        {
            return scene.GetGameState().Commands.Submit(scene, command, payload);
        }

        template<typename T>
        void Apply(Scene& scene, std::string_view command, const T& payload)
        {
            const auto receipt = Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        }

        template<typename T>
        void ExpectRefused(Scene& scene, std::string_view command, const T& payload, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, command, payload);
            EXPECT_FALSE(receipt.Accepted) << command;
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        i64 ContentInteger(std::string_view id, std::string_view field)
        {
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(id) : nullptr;
            EXPECT_NE(definition, nullptr) << id;
            return definition ? definition->GetInteger(field).value_or(-1) : -1;
        }

        void RunUntil(Scene& scene, u64 when)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        // Runs to `when` a minute at a time, calling `sample` after each minute.
        template<typename Sample>
        void RunSampled(Scene& scene, u64 when, Sample&& sample)
        {
            for (u64 at = Clock::Now(scene) + 60; at <= when; at += 60)
            {
                RunUntil(scene, at);
                sample();
            }
        }

        // A world that starts at 00:00 on Monday 6 January 1958 (in the ski season,
        // late enough for every 1950-65 lift type), with every lift technology
        // researched and the test-only staffing policy.
        void StartWorld(Scene& scene, u32 tickSeconds = 60, u32 openMinute = 8 * 60 + 30, bool withSnow = false, bool fixtureStaff = true, const std::filesystem::path& heights = {})
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            // Flat and 8 km square: room for each lift's whole line (#1990).
            auto& ground = terrain.AddComponent<TerrainComponent>();
            ground.m_WorldSizeX = 8192.0f;
            ground.m_WorldSizeZ = 8192.0f;
            if (!heights.empty())
            {
                ground.m_HeightmapPath = heights.string();
                ground.m_HeightScale = 100.0f;
            }
            if (withSnow)
            {
                terrain.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = 800.0f;
                terrain.AddComponent<KestrelWeatherComponent>();
            }
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 100'000'000;
            auto& clock = Clock::Ensure(scene);
            clock.StartYear = 1958;
            clock.StartMonth = 1;
            clock.StartDay = 6;
            clock.TickSeconds = tickSeconds;
            clock.LiftsOpenMinute = openMinute;
            scene.PrepareNewGameWorld({});
            auto& started = Clock::Ensure(scene);
            started.Pacing.Speed = 0;
            started.State.Now = 0;
            started.DriveTimeOfDay = false;
            started.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
                Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            if (fixtureStaff)
                Apply(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
        }

        // A construction record of `kind` (a lift's or a trail's, #1990): a straight
        // line `length` metres long in slot `slot` (lines 25 m apart on the flat
        // parcel), quoted and opened after any required test. A lift or a run follows it.
        u64 BuildObject(Scene& scene, u32 slot, C::Kind kind, std::string_view definition, u32 length)
        {
            const f32 x = 20.0f + 25.0f * static_cast<f32>(slot);
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, 20.0f }, glm::vec2{ x, 20.0f + static_cast<f32>(length) } };
            auto command = C::ShapeAt(kind, ContentRef::FromId(definition), 0, line, kind == C::Kind::Lift ? kLiftCorridor : 3.0f);
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            Apply(scene, C::kPlace, command);
            const u64 object = C::Find(scene)->Records.Last().Id;
            if (kind == C::Kind::Lift)
            {
                Apply(scene, C::kTest, C::ObjectCommand{ object });
                const u64 tick = Clock::Find(scene)->TickSeconds;
                const u64 ready = Clock::Now(scene) + C::Find(scene)->TestDurationSeconds;
                RunUntil(scene, (ready + tick - 1) / tick * tick);
            }
            Apply(scene, C::kOpen, C::ObjectCommand{ object });
            return object;
        }

        template<sizet Size>
        void CopyText(std::array<char, Size>& target, std::string_view text)
        {
            target.fill('\0');
            std::copy_n(text.data(), std::min(text.size(), Size - 1), target.data());
        }

        constexpr std::array<std::string_view, 4> kRatings = { "", "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red",
                                                               "kestrel.piste_rule.eu_black" };

        // A small mountain built through the network and lift commands.
        class Mountain
        {
          public:
            explicit Mountain(Scene& scene) : m_Scene(scene)
            {
                Node(kHome, 0, 0, N::NodeKind::Access);
            }

            // A node another command registered (the lift tool's stations), so runs can end at it.
            void Known(N::Id id, N::Point at)
            {
                m_At[id] = at;
            }

            void Node(N::Id id, i32 x, i32 z, N::NodeKind kind = N::NodeKind::LiftStation)
            {
                m_At[id] = { x, z };
                Apply(m_Scene, N::kEditNode, N::Node{ id, { x, z }, kind });
            }

            // A ski segment of `rank` (0: unrated, no piste) as its own named piste.
            void Run(N::Id id, N::Id from, N::Id to, u32 travel, u32 rank, u64 object = 0, u32 capacity = 200, u32 width = 3'000)
            {
                N::CorridorEdit corridor;
                corridor.Edge = { id, from, to, travel, capacity, object };
                corridor.SampleCount = 3;
                const N::Point a = m_At.at(from), b = m_At.at(to);
                corridor.Samples[0] = { a, 100'000, width };
                corridor.Samples[1] = { { (a.X + b.X) / 2 + static_cast<i32>(id % 7) * 1'500, (a.Z + b.Z) / 2 }, 90'000, width };
                corridor.Samples[2] = { b, 80'000, width };
                Apply(m_Scene, N::kEditCorridor, corridor);
                m_Rank[id] = rank == 0 ? G::Tuning::kUnratedRank : rank;
                if (rank == 0)
                    return;
                N::PisteEdit piste;
                piste.Key = id;
                piste.SegmentCount = 1;
                piste.Segments[0] = id;
                CopyText(piste.Name, std::format("Run {}", id));
                CopyText(piste.Assessed, kRatings[rank]);
                CopyText(piste.Advertised, kRatings[rank]);
                CopyText(piste.Current, kRatings[rank]);
                Apply(m_Scene, N::kEditPiste, piste);
            }

            // A lift of `type` from `bottom` to `top`, on its own opened lift record
            // of the same type and length (on flat ground: no rise).
            u64 Lift(N::Id id, N::Id bottom, N::Id top, std::string_view type, u32 length = 600)
            {
                const u64 object = BuildObject(m_Scene, m_Slot++, C::Kind::Lift, type, length);
                Apply(m_Scene, N::kEditLift, N::Link{ id, bottom, top, 300, 200, object });
                Apply(m_Scene, L::kRegisterCommand, L::RegisterLiftCommand{ id, ContentRef::FromId(type), object, length, 0 });
                return object;
            }

            // An opened trail record a run can follow.
            u64 Object(u32 slot)
            {
                (void)slot;
                return BuildObject(m_Scene, m_Slot++, C::Kind::Trail, "kestrel.work.trail", 100);
            }

            [[nodiscard]] u32 RankOf(u64 segment) const
            {
                const auto found = m_Rank.find(segment);
                return found != m_Rank.end() ? found->second : 0;
            }

          private:
            Scene& m_Scene;
            std::map<N::Id, N::Point> m_At;
            std::map<N::Id, u32> m_Rank;
            u32 m_Slot = 0;
        };

        void Arrivals(Scene& scene, u32 visitors, u16 beginners = 34, u16 intermediates = 33)
        {
            Apply(scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, visitors, beginners, intermediates });
        }

        const KestrelGuestsComponent& GuestsOf(const Scene& scene)
        {
            const auto* guests = G::Find(scene);
            EXPECT_NE(guests, nullptr);
            static const KestrelGuestsComponent s_None;
            return guests ? *guests : s_None;
        }

        u64 LeftTotal(const KestrelGuestsComponent& guests)
        {
            u64 left = 0;
            for (const u64 count : guests.LeftToday)
                left += count;
            return left;
        }

        // Every arrival is on the mountain or has left for a counted reason, and
        // the counts the module keeps agree with its records.
        void ExpectConserved(const Scene& scene)
        {
            const auto& guests = GuestsOf(scene);
            const auto census = G::CensusOf(guests);
            const auto counted = G::CountGuests(guests);
            EXPECT_EQ(guests.ArrivedToday, census.Present + LeftTotal(guests));
            EXPECT_EQ(census.Present, counted.Present);
            EXPECT_EQ(census.Skiing, counted.Skiing);
            EXPECT_EQ(census.Resting, counted.Resting);
            EXPECT_EQ(census.WithLifts, counted.WithLifts);
            EXPECT_EQ(census.MoodSum, counted.MoodSum);
        }

        // The guest riders in each lift's queue and line, by lift.
        std::map<u64, std::vector<u64>> RidersByLift(const Scene& scene)
        {
            std::map<u64, std::vector<u64>> riders;
            if (const auto* lifts = L::Find(scene))
            {
                for (const L::Lift& lift : lifts->Operated)
                {
                    for (u32 i = lift.QueueHead; i < static_cast<u32>(lift.Queue.Num()); ++i)
                        riders[lift.Id].push_back(lift.Queue[static_cast<i32>(i)].Id);
                    for (u32 i = lift.LineHead; i < static_cast<u32>(lift.Line.Num()); ++i)
                        riders[lift.Id].push_back(lift.Line[static_cast<i32>(i)].Id);
                }
            }
            return riders;
        }

        Ledger::Money Balance(const Scene& scene, Ledger::Account account)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, C::kBook) : nullptr;
            EXPECT_NE(book, nullptr);
            return book ? Ledger::Balance(*book, account) : -1;
        }

        u64 PlaceFood(Scene& scene, std::string_view type, f32 x = 40.0f, f32 z = 10.0f)
        {
            auto command = C::BuildingAt(ContentRef::FromId(type), 0, x, z);
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            Apply(scene, C::kPlace, command);
            return C::Find(scene)->Records.Last().Id;
        }

        // Pin a single visitor so both sides of a service comparison have
        // identical wants, admission time and budget. All actions run live.
        G::Guest& OneVisitor(Scene& scene)
        {
            auto& guests = G::Ensure(scene);
            G::Guest visitor;
            visitor.Id = L::kGuestRiderBit | guests.NextSerial++;
            visitor.Home = visitor.Where = kHome;
            visitor.Since = visitor.WakeAt = Clock::Now(scene);
            visitor.Skill = 350;
            visitor.Mood = 700;
            visitor.Patience = 5;
            visitor.StaminaSeconds = G::Tuning::kStaminaMax;
            visitor.Budget = 500;
            guests.Present.Add(visitor);
            guests.Wakes.Add({ visitor.WakeAt, visitor.Id });
            std::ranges::make_heap(guests.Wakes, [](const G::Wake& a, const G::Wake& b)
                                   { return a.At != b.At ? a.At > b.At : a.Id > b.Id; });
            ++guests.ArrivedToday;
            G::Recount(guests);
            return guests.Present.Last();
        }

        // A state of the guests' random numbers with which `guest` rolls what `wants` on `run` when it sets off
        // at once. The dice of a fall come from the state, the guest, the second and the run (StartSkiing).
        KestrelRng RollsOn(const G::Guest& guest, u64 run, const std::function<bool(u32 roll, bool hurt)>& wants)
        {
            for (u64 seed = 1; seed < 1'000'000; ++seed)
            {
                const auto state = KestrelRng::FromSeed(seed, 1);
                auto incident = KestrelRng::FromSeed(state.State ^ guest.Id, guest.WakeAt ^ run);
                const u32 roll = incident.UniformU32(G::Tuning::kRiskScale);
                if (wants(roll, incident.UniformU32(10) == 0))
                    return state;
            }
            throw std::runtime_error("no such roll");
        }

        // Two open ski schools (#1859), one a minute's skiing from home and one four, with or
        // without a run back from the near one. It is nine o'clock.
        struct Schools
        {
            static constexpr f32 kNearX = 60.0f, kFarX = 600.0f, kZ = 85.0f; // metres
            u64 Near = 0;
            u64 Far = 0;
        };

        Schools TwoSchools(Scene& scene, bool wayBack)
        {
            constexpr std::string_view tech = "kestrel.tech.ski_school";
            Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            Schools schools;
            schools.Near = PlaceFood(scene, SkiSchool::kBuilding, Schools::kNearX, Schools::kZ);
            schools.Far = PlaceFood(scene, SkiSchool::kBuilding, Schools::kFarX, Schools::kZ);
            Mountain mountain(scene);
            mountain.Node(20, 6'000, 10'000);
            mountain.Node(30, 60'000, 10'000);
            mountain.Run(221, kHome, 20, 60, 1);
            if (wayBack)
                mountain.Run(222, 20, kHome, 60, 1);
            mountain.Run(231, kHome, 30, 240, 1);
            mountain.Run(232, 30, kHome, 240, 1);
            RunUntil(scene, At(9));
            for (const u64 school : { schools.Near, schools.Far })
                Apply(scene, C::kOpen, C::ObjectCommand{ school });
            return schools;
        }

        // A beginner who wants a lesson and can pay for one.
        G::Guest& OneLearner(Scene& scene)
        {
            G::Guest& guest = OneVisitor(scene);
            guest.Skill = 100;
            guest.Challenge = G::Tuning::kChallengeSpread;
            guest.Budget = 2'000;
            return guest;
        }

        // Three lifts serving one rank each: blue (10), red (20), black (30), each
        // reached from the base area and back by short blue connectors.
        Mountain ThreeLifts(Scene& scene)
        {
            Mountain mountain(scene);
            for (u32 i = 1; i <= 3; ++i)
            {
                const N::Id bottom = 10 * i, top = 10 * i + 1;
                mountain.Node(bottom, static_cast<i32>(i) * 20'000, 10'000);
                mountain.Node(top, static_cast<i32>(i) * 20'000, 90'000);
            }
            for (u32 i = 1; i <= 3; ++i)
            {
                const N::Id bottom = 10 * i, top = 10 * i + 1;
                mountain.Lift(100 + i, bottom, top, "kestrel.lift.t_bar");
                mountain.Run(200 + i, kHome, bottom, 60, 1);
                mountain.Run(210 + i, bottom, kHome, 60, 1);
                mountain.Run(220 + i, top, bottom, 300, i);
            }
            return mountain;
        }

        // Without weather the terrace is always open: 30 sit inside and 40 outside.
        constexpr u32 kHutSeats = 70;

        // `count` visitors at `node` who want lunch now.
        void HungryVisitors(Scene& scene, u32 count, u64 node = kHome)
        {
            for (u32 i = 0; i < count; ++i)
            {
                auto& guest = OneVisitor(scene);
                guest.Where = node;
                guest.Day.Hunger = G::Tuning::kLunch;
            }
        }

        // Who sits in `building`, counted guest by guest, which its kept count has to agree with.
        std::pair<u32, u32> Seated(const Scene& scene, u64 building)
        {
            u32 inside = 0, outside = 0;
            for (const auto& guest : GuestsOf(scene).Present)
            {
                if (guest.Act == G::Activity::Resting && guest.Day.Facility == building)
                    ++(guest.Day.Outside ? outside : inside);
            }
            const auto seating = G::SeatingOf(scene, building);
            EXPECT_TRUE(seating && seating->InsideTaken == inside && seating->TerraceTaken == outside);
            return { inside, outside };
        }
    } // namespace

    using KestrelGuests = KestrelSceneTest;

    // #1741: a lift the lift tool built in one command (its record, its stations
    // in the network and the operated lift) is a lift guests ride, once its record
    // is open and runs join its stations to the base area.
    TEST_F(KestrelGuests, GuestsRideALiftTheLiftToolBuilt)
    {
        StartWorld(*m_Scene, 60, 8 * 60 + 30, false, false);
        Mountain mountain(*m_Scene);
        const std::array<glm::vec2, 2> line{ glm::vec2{ 200.0f, 100.0f }, glm::vec2{ 200.0f, 900.0f } };
        auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.t_bar"), 0, line, kLiftCorridor);
        const auto quote = C::QuotePlacement(*m_Scene, command);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        command.QuotedCost = quote.Cost;
        command.Uses = quote.Required;
        Apply(*m_Scene, LiftTool::kBuildCommand, command);
        const u64 object = C::Find(*m_Scene)->Records.Last().Id;
        const auto built = LiftTool::FindBuilt(*m_Scene, object);
        ASSERT_TRUE(built.has_value());
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ object });
        const u64 tick = Clock::Find(*m_Scene)->TickSeconds;
        const u64 ready = Clock::Now(*m_Scene) + C::Find(*m_Scene)->TestDurationSeconds;
        RunUntil(*m_Scene, (ready + tick - 1) / tick * tick);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ object });

        mountain.Known(built->Bottom, { 20'000, 10'000 });
        mountain.Known(built->Top, { 20'000, 90'000 });
        mountain.Run(301, kHome, built->Bottom, 60, 1);
        mountain.Run(302, built->Top, built->Bottom, 300, 1);
        mountain.Run(303, built->Bottom, kHome, 60, 1);
        Arrivals(*m_Scene, 300);
        RunUntil(*m_Scene, At(11));
        const auto* lift = L::FindLift(*L::Find(*m_Scene), built->Segment);
        ASSERT_NE(lift, nullptr);
        EXPECT_GT(lift->BoardedToday, 0u) << "guests rode the lift the tool built";
        EXPECT_GT(lift->DeliveredToday, 0u);
        ASSERT_GT(lift->OnLine(), 0u);
        Apply(*m_Scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ 0 });
        const u64 boarded = lift->BoardedToday;
        RunUntil(*m_Scene, At(11, 5));
        EXPECT_EQ(lift->BoardedToday, boarded);
        EXPECT_EQ(lift->QueueLength() + lift->OnLine(), 0u);
        ExpectConserved(*m_Scene);
        Apply(*m_Scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ L::kMaxLifts });
        RunUntil(*m_Scene, At(12));
        EXPECT_GT(lift->BoardedToday, boarded);
        ExpectConserved(*m_Scene);
    }

    // #2191: a carrier takes whoever joined before it passes, also inside a clock tick. Every
    // boarding of a morning, against a queue worked out from the seconds the guests joined in
    // and the carriers' interval alone: first come, first served, on the first carrier after
    // its second with a seat left. Nobody misses a seat here (the disruption is off). How long
    // the tick is makes no difference to the rule, nor a ride that ends in the tick it began.
    TEST_F(KestrelGuests, AGuestHasTheFirstCarrierAfterItsSecondBehindThoseWhoCameBefore)
    {
        struct Case
        {
            const char* Name;
            std::string_view Type;
            u32 Length;
            u32 Visitors;
            u32 TickSeconds;
            bool Busy;
        };
        constexpr std::array cases{ Case{ "quiet T-bar", "kestrel.lift.t_bar", 600, 40, 60, false },
                                    Case{ "busy T-bar", "kestrel.lift.t_bar", 600, 3'000, 60, true },
                                    Case{ "quiet rope tow of 27 s", "kestrel.lift.rope_tow", 60, 30, 60, false },
                                    Case{ "double chair, ticks of 15 minutes", "kestrel.lift.double_chair", 600, 40, 900, false } };
        for (const Case& run : cases)
        {
            SCOPED_TRACE(run.Name);
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            StartWorld(*m_Scene, run.TickSeconds);
            Mountain mountain(*m_Scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 90'000);
            mountain.Lift(100, 10, 11, run.Type, run.Length);
            mountain.Run(200, kHome, 10, 60, 1);
            mountain.Run(201, 10, kHome, 60, 1);
            mountain.Run(202, 11, 10, 300, 1);
            Apply(*m_Scene, L::kSetLoadingDisruptionCommand, L::LoadingDisruptionCommand{ 0, 0 });
            Arrivals(*m_Scene, run.Visitors);
            G::Ensure(*m_Scene).RecordActs = true;
            RunUntil(*m_Scene, At(12));

            const auto content = GameModuleHost::GetActiveContent();
            const auto machine = L::MachineOf(*content->Database->Find(run.Type));
            ASSERT_TRUE(machine);
            const L::Lift& lift = *L::FindLift(*L::Find(*m_Scene), 100);
            const u64 ride = *L::RideSecondsOf(*m_Scene, lift);
            const u64 interval = machine->IntervalMs;
            const u64 grid = (At(12) * 1'000 - lift.CarrierPhaseMs) % interval; // carriers pass at grid + n x interval

            // Who joined, in the order they did, and when each came off again: its next act.
            struct Ride
            {
                u64 Guest = 0;
                u64 Joined = 0;
                u64 Off = 0; // 0: still with the lift
            };
            std::vector<Ride> rides;
            std::map<u64, sizet> with;
            for (const G::ActRecord& act : GuestsOf(*m_Scene).Acts)
            {
                if (const auto it = with.find(act.After.Id); it != with.end())
                {
                    rides[it->second].Off = act.At;
                    with.erase(it);
                }
                if (act.After.Act != G::Activity::WithLift)
                    continue;
                with.emplace(act.After.Id, rides.size());
                rides.push_back({ act.After.Id, act.At, 0 });
            }

            u64 carrier = 0;
            u32 taken = 0;
            u32 known = 0, wrong = 0, sameTick = 0, offInTick = 0, inTheHour = 0;
            u64 waited = 0;
            for (const Ride& trip : rides)
            {
                const u64 joined = trip.Joined * 1'000;
                const u64 first = joined < grid ? grid : joined + interval - (joined - grid) % interval;
                if (first > carrier)
                {
                    carrier = first;
                    taken = 0;
                }
                else if (taken == machine->CarrierCapacity)
                {
                    carrier += interval;
                    taken = 0;
                }
                ++taken;
                if (trip.Off == 0)
                    continue;
                const u64 boarded = trip.Off - ride;
                ++known;
                waited += boarded - trip.Joined;
                sameTick += boarded / run.TickSeconds == trip.Joined / run.TickSeconds;
                offInTick += trip.Off / run.TickSeconds == trip.Joined / run.TickSeconds;
                inTheHour += boarded >= At(10) && boarded < At(11);
                if (boarded != carrier / 1'000 && ++wrong <= 5)
                    ADD_FAILURE() << "guest " << (trip.Guest & ~L::kGuestRiderBit) << " joined at " << trip.Joined << " s and boarded at " << boarded
                                  << " s, not at " << carrier / 1'000 << " s";
            }
            EXPECT_EQ(wrong, 0u) << "of " << known;
            ASSERT_GT(known, 100u);
            const f64 average = static_cast<f64>(waited) / known;
            RecordProperty(std::string(run.Name) + ", average wait in s", std::to_string(average));
            if (run.Busy)
            {
                EXPECT_GT(average, 120.0) << "control: there is a real queue";
                EXPECT_NEAR(inTheHour, L::MachineCapacityPerHour(*machine), 2.0) << "a full lift carries what it did";
            }
            else
            {
                EXPECT_GT(sameTick, known / 2) << "most do not see the tick end";
                EXPECT_LT(average, 1.5 * static_cast<f64>(interval) / 1'000.0) << "half a carrier's interval, and now and then somebody in front";
            }
            if (ride < run.TickSeconds)
                EXPECT_GT(offInTick, 0u) << "up and off inside one tick";
            ExpectConserved(*m_Scene);
        }
    }

    // Acceptance (as amended): choice is skill-weighted and safety-bounded, and
    // probabilistic among safe options. A guest never skis a run rated above
    // what its skill allows (TierOf); beginners ride only the lift that serves
    // them; experts drift to the steepest open terrain without riding it alone.
    TEST_F(KestrelGuests, ChoiceIsSkillWeightedAndSafetyBoundedOnASmallGraph)
    {
        StartWorld(*m_Scene);
        const Mountain mountain = ThreeLifts(*m_Scene);
        Arrivals(*m_Scene, 900);

        // Rides by ability tier and by experts, per lift: a rider counts once per
        // ride, when it first appears in the lift's queue or line (a ride and the
        // runs after it last minutes, so every ride spans a sample and two never merge).
        std::map<u64, std::set<u64>> previous;
        std::map<u32, std::map<u64, u32>> byTier;
        std::map<u64, u32> byExperts;
        u64 unsafe = 0;
        u64 skiing = 0;
        RunSampled(*m_Scene, At(13), [&]
                   {
                       const auto& guests = GuestsOf(*m_Scene);
                       std::map<u64, std::set<u64>> current;
                       for (const auto& [lift, riders] : RidersByLift(*m_Scene))
                       {
                           for (const u64 rider : riders)
                           {
                               const G::Guest* guest = G::FindGuest(guests, rider);
                               ASSERT_NE(guest, nullptr);
                               current[lift].insert(rider);
                               if (previous[lift].contains(rider))
                                   continue;
                               ++byTier[G::TierOf(guest->Skill)][lift];
                               if (guest->Skill >= G::Tuning::kSkillBands[2])
                                   ++byExperts[lift];
                           }
                       }
                       previous = std::move(current);
                       for (const G::Guest& guest : guests.Present)
                       {
                           if (guest.Act != G::Activity::Skiing)
                               continue;
                           ++skiing;
                           if (mountain.RankOf(guest.Where) > G::TierOf(guest.Skill))
                               ++unsafe;
                       } });

        EXPECT_GT(skiing, 1'000u) << "guests skied all morning";
        EXPECT_EQ(unsafe, 0u) << "no guest ever skied a run rated above what its skill allows";
        // Tier 1 (skill below 250): only the blue lift's terrain is safe.
        EXPECT_GT(byTier[1][101], 20u);
        EXPECT_EQ(byTier[1][102] + byTier[1][103], 0u) << "tier-1 guests never ride to red or black terrain";
        EXPECT_EQ(byTier[2][103], 0u) << "tier-2 guests never ride to black terrain";
        EXPECT_GT(byTier[2][102], 0u) << "tier-2 guests do ride to red terrain";
        // Experts prefer the steepest open terrain, and still choose otherwise sometimes.
        EXPECT_GT(byExperts[103], byExperts[102]);
        EXPECT_GT(byExperts[103], byExperts[101]);
        EXPECT_GT(byExperts[101] + byExperts[102], 0u) << "the choice is probabilistic, not a rule";
        ExpectConserved(*m_Scene);
        RecordProperty("expert_rides_blue_red_black", std::format("{} {} {}", byExperts[101], byExperts[102], byExperts[103]));
    }

    // Acceptance: closing a run reroutes guests on the next choice. A run bound to
    // a construction object closes with a closure on it; from then on no guest
    // starts down it, and the parallel run carries them.
    TEST_F(KestrelGuests, AClosedRunIsAvoidedFromTheNextChoice)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        const u64 trail = mountain.Object(1);
        mountain.Run(201, kHome, 10, 60, 1);
        mountain.Run(202, 10, kHome, 60, 1);
        mountain.Run(301, 11, 10, 300, 1, trail);
        mountain.Run(302, 11, 10, 300, 1);
        Arrivals(*m_Scene, 500);

        std::set<u64> before;
        RunSampled(*m_Scene, At(11), [&]
                   {
                       for (const G::Guest& guest : GuestsOf(*m_Scene).Present)
                       {
                           if (guest.Act == G::Activity::Skiing && guest.Where == 301)
                               before.insert(guest.Id);
                       } });
        ASSERT_GT(before.size(), 10u) << "both runs carry skiers while open";

        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ trail, 1, 0 });
        const u64 closed = Clock::Now(*m_Scene);
        u64 started = 0;
        u64 alternative = 0;
        RunSampled(*m_Scene, At(13), [&]
                   {
                       for (const G::Guest& guest : GuestsOf(*m_Scene).Present)
                       {
                           if (guest.Act != G::Activity::Skiing)
                               continue;
                           // Who was on it goes on after a breather.
                           if (guest.Where == 301 && guest.Since >= closed && guest.Day.Standing != G::Halt::AfterBreather)
                               ++started;
                           if (guest.Where == 302 && guest.Since >= closed)
                               ++alternative;
                       } });
        EXPECT_EQ(started, 0u) << "no guest starts down the closed run";
        EXPECT_GT(alternative, 0u) << "the open run carries them instead";
        EXPECT_EQ(GuestsOf(*m_Scene).Occupancy.count(301), 0u) << "the skiers already on it finished";
        ExpectConserved(*m_Scene);
    }

    // A piste that closes while people are on it, on the way to their breather or in the middle of it: they ski down, and
    // what they skied before the closure counts once.
    TEST_F(KestrelGuests, ARunThatClosesUnderAGuestCountsItsWayOnce)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        const u64 trail = mountain.Object(1);
        mountain.Run(201, kHome, 10, 60, 1);
        mountain.Run(202, 10, kHome, 60, 1);
        mountain.Run(301, 11, 10, 900, 1, trail);
        Arrivals(*m_Scene, 500, 90, 10);
        RunSampled(*m_Scene, At(11), [] {});

        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ trail, 1, 0 });
        std::map<u64, G::Guest> before, after;
        std::map<G::Halt, u32> checked;
        for (const G::Guest& guest : GuestsOf(*m_Scene).Present)
        {
            if (guest.Act == G::Activity::Skiing && guest.Where == 301 && (guest.Day.Standing == G::Halt::OffLift || guest.Day.Standing == G::Halt::Breather))
                before[guest.Id] = guest;
        }
        RunSampled(*m_Scene, At(12), [&]
                   {
                       for (const G::Guest& guest : GuestsOf(*m_Scene).Present)
                       {
                           const auto was = before.find(guest.Id);
                           if (was == before.end())
                               continue;
                           const bool onIt = guest.Act == G::Activity::Skiing && guest.Where == 301;
                           const auto goesOn = after.find(guest.Id);
                           if (onIt && goesOn == after.end() && guest.Day.Standing == G::Halt::AfterBreather)
                           {
                               after[guest.Id] = guest;
                               EXPECT_GE(guest.Since, was->second.WakeAt) << "the picture would set it back to where it began";
                           }
                           else if (!onIt && goesOn != after.end())
                           {
                               // The last stretch began when the one before it, or the breather, was over.
                               EXPECT_EQ(guest.SkiedSeconds - goesOn->second.SkiedSeconds, goesOn->second.WakeAt - was->second.WakeAt) << "the way to the breather counts once";
                               EXPECT_LE(guest.Day.Hunger - std::min(guest.Day.Hunger, was->second.Day.Hunger), Clock::Now(*m_Scene) - was->second.Since) << "and so does the time";
                               ++checked[was->second.Day.Standing];
                               before.erase(was);
                           }
                       } });
        EXPECT_GT(checked[G::Halt::OffLift], 1u) << "control: on the way to it";
        EXPECT_GT(checked[G::Halt::Breather], 1u) << "control: in the middle of it";
        ExpectConserved(*m_Scene);
    }

    // Two lifts side by side, as they are drawn: neither queue goes through the other's people or station, whatever else is
    // round them, and the snow under each of them is known.
    TEST_F(KestrelGuests, TheQueuesOfLiftsSideBySideAreLaidBesideEachOther)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 2'000, 2'000);
        mountain.Node(11, 2'000, 62'000);
        mountain.Node(12, 4'500, 2'000);
        mountain.Node(13, 4'500, 62'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.t_bar");
        mountain.Lift(102, 12, 13, "kestrel.lift.t_bar");
        // A road behind both, straight or askew, and a piste to the left of them or not.
        LiftVisuals::World world;
        const auto road = [](glm::vec2 a, glm::vec2 b)
        { return LiftBoarding::KeepOut{ a, b, 5.0f, false, false, true }; };
        u32 folded = 0;
        for (const f32 askew : { 0.0f, 30.0f, -30.0f, 60.0f, -60.0f, 90.0f, -90.0f })
        {
            for (const bool piste : { false, true })
            {
                SCOPED_TRACE(std::format("{} {}", askew, piste));
                std::vector<LiftBoarding::KeepOut> around{ road({ -170.0f, -4.0f - askew }, { 230.0f, -4.0f + askew }) };
                if (piste)
                    around.push_back({ { 0.0f, -80.0f }, { 0.0f, 120.0f }, 6.0f });
                world.KeepOut = around;
                ++world.KeepOutKey;
                LiftVisuals::Present(*m_Scene, world, static_cast<f64>(Clock::Now(*m_Scene)), false);
                ASSERT_EQ(world.Lines.size(), 2u);
                std::array<std::vector<glm::vec2>, 2> queues;
                sizet lift = 0;
                for (const u64 id : world.Drawn)
                {
                    const auto& line = world.Lines.at(id);
                    folded += line.Bottom.Head > 0;
                    for (f32 back = 0.0f; back < std::min(line.Bottom.Queue.Length(), LiftBoarding::kQueueRoom); back += 1.0f)
                    {
                        const auto place = line.Bottom.Queue.At(back);
                        EXPECT_LT(glm::distance(line.Stations[0].Ground.Within({ place.At.x, place.At.z }), { place.At.x, place.At.z }), 0.01f) << "no snow known under lift " << lift << " at " << back;
                        const auto at = line.Stations[0].PointAt(place, line.Yaw);
                        queues[lift].push_back({ at.x, at.z });
                    }
                    ++lift;
                }
                f32 nearest = 1e9f;
                for (const glm::vec2 one : queues[0])
                {
                    for (const glm::vec2 other : queues[1])
                        nearest = std::min(nearest, glm::distance(one, other));
                }
                EXPECT_GT(nearest, 2.0f) << "four people stand side by side in each";
            }
        }
        EXPECT_GT(folded, 10u) << "control";
    }

    // A breather takes time: whoever has to ride another lift to get home still has it at the end of the run, with the
    // margin everybody plans with. And nobody stops beside a run too narrow to stand aside.
    TEST_F(KestrelGuests, ABreatherLeavesTheWayHomeAndNeedsRoom)
    {
        for (const u32 width : { 3'000u, 900u })
        {
            SCOPED_TRACE(width);
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            StartWorld(*m_Scene);
            Mountain mountain(*m_Scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 90'000);
            mountain.Node(12, 60'000, 10'000);
            mountain.Node(13, 60'000, 90'000);
            mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
            mountain.Lift(102, 12, 13, "kestrel.lift.double_chair", 1'200);
            mountain.Run(201, kHome, 10, 60, 1);
            // Home takes two lifts from there: the second has to be reached before it closes.
            mountain.Node(14, 90'000, 10'000);
            mountain.Node(15, 90'000, 90'000);
            mountain.Lift(103, 14, 15, "kestrel.lift.double_chair");
            mountain.Run(203, 13, 14, 60, 1);
            mountain.Run(202, 15, kHome, 60, 1);
            mountain.Run(301, 11, 12, 600, 1, 0, 200, width);
            Arrivals(*m_Scene, 900, 90, 10);
            const u64 close = Clock::ConfigOf(*Clock::Find(*m_Scene)).LiftsCloseSecond;
            // And one every few seconds at the top of the run in the hour in which it gets too late for it.
            RunUntil(*m_Scene, close - 3'600);
            for (u64 at = close - 3'600; at < close - 600; at += 4)
            {
                G::Guest& guest = OneVisitor(*m_Scene);
                guest.Where = 11;
                guest.Since = guest.WakeAt = at;
                auto& wakes = G::Ensure(*m_Scene).Wakes;
                const auto later = [](const G::Wake& a, const G::Wake& b)
                { return a.At != b.At ? a.At > b.At : a.Id > b.Id; };
                std::ranges::find(wakes, guest.Id, &G::Wake::Id)->At = at;
                std::ranges::make_heap(wakes, later);
            }
            u32 breathers = 0, late = 0;
            u64 shortest = ~0ull;
            RunSampled(*m_Scene, At(18), [&]
                       {
                           const auto& guests = GuestsOf(*m_Scene);
                           for (const G::Guest& guest : guests.Present)
                           {
                               if (guest.Act != G::Activity::Skiing || guest.Where != 301 || guest.Day.Standing != G::Halt::AfterBreather)
                                   continue;
                               ++breathers;
                               // A few seconds are lost where its parts are rounded.
                               EXPECT_TRUE(G::GetsHome(guests.Routing, G::TierOf(guest.Skill), G::HomeSlot(guests.Routing, G::NodeIndex(guests.Routing, kHome)),
                                                       G::NodeIndex(guests.Routing, 12), guest.WakeAt, close, G::Tuning::kReturnMarginSeconds - 20));
                               late += guest.WakeAt + 3'600 > close;
                               shortest = std::min(shortest, close - std::min(close, guest.WakeAt));
                           } });
            std::cout << "[Breathers] " << breathers << ", in the last hour " << late << ", the last " << shortest << " s before the lifts close\n";
            if (width == 3'000)
            {
                EXPECT_GT(breathers, 20u);
                EXPECT_GT(late, 0u) << "control: somebody did late in the day";
            }
            else
                EXPECT_EQ(breathers, 0u);
        }
    }

    // A guest heads for the lift it chose: at a base area with a dozen connectors
    // it takes the one toward its lift, never a run away from it. A ride is
    // followed by its run down and at most the two connectors to another lift.
    TEST_F(KestrelGuests, AGuestHeadsStraightForTheLiftItChose)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        constexpr u32 kLifts = 12;
        for (u32 i = 0; i < kLifts; ++i)
        {
            mountain.Node(100 + 2 * i, static_cast<i32>(i) * 20'000, 10'000);
            mountain.Node(101 + 2 * i, static_cast<i32>(i) * 20'000, 90'000);
        }
        for (u32 i = 0; i < kLifts; ++i)
        {
            const N::Id bottom = 100 + 2 * i;
            mountain.Lift(1'000 + i, bottom, bottom + 1, "kestrel.lift.double_chair");
            mountain.Run(2'000 + i, kHome, bottom, 60, 1);
            mountain.Run(3'000 + i, bottom, kHome, 60, 1);
            mountain.Run(4'000 + i, bottom + 1, bottom, 300, 1);
        }
        Arrivals(*m_Scene, 600);
        RunUntil(*m_Scene, At(14));
        const auto& guests = GuestsOf(*m_Scene);
        ASSERT_GT(guests.RidesToday, 1'000u);
        EXPECT_LE(guests.RunsToday, 3 * guests.RidesToday + guests.ArrivedToday) << "no guest wanders between the base area and the lifts";
        RecordProperty("runs_per_ride", std::format("{:.2f}", static_cast<f64>(guests.RunsToday) / static_cast<f64>(guests.RidesToday)));
        ExpectConserved(*m_Scene);
    }

    // The way-home table keeps the latest moment to leave a node over every way
    // home, each lift boarded before closing: from X, the short run to lift B
    // beats the long run to lift A; from Y, the deadline of the second lift (C)
    // on its way home reaches back through the first (D) and the runs between.
    TEST_F(KestrelGuests, TheWayHomeTableKeepsTheLatestDepartureOverEveryRouteAndLift)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000, N::NodeKind::Junction); // X
        mountain.Node(20, 30'000, 20'000);                        // A bottom
        mountain.Node(21, 30'000, 80'000);                        // A top
        mountain.Node(30, 50'000, 20'000);                        // B bottom
        mountain.Node(31, 50'000, 80'000);                        // B top
        mountain.Node(40, 70'000, 10'000, N::NodeKind::Junction); // Y
        mountain.Node(50, 80'000, 20'000);                        // D bottom
        mountain.Node(51, 80'000, 80'000);                        // D top
        mountain.Node(60, 90'000, 20'000);                        // C bottom
        mountain.Node(61, 90'000, 80'000);                        // C top
        mountain.Lift(120, 20, 21, "kestrel.lift.rope_tow");
        mountain.Lift(130, 30, 31, "kestrel.lift.rope_tow");
        mountain.Lift(150, 50, 51, "kestrel.lift.rope_tow");
        mountain.Lift(160, 60, 61, "kestrel.lift.rope_tow");
        mountain.Run(201, 10, 20, 1'000, 1); // the long way, to A
        mountain.Run(202, 10, 30, 100, 1);   // the short way, to B
        mountain.Run(203, 21, kHome, 60, 1);
        mountain.Run(204, 31, kHome, 60, 1);
        mountain.Run(205, 40, 50, 100, 1);
        mountain.Run(206, 51, 60, 50, 1);
        mountain.Run(207, 61, kHome, 60, 1);
        RunUntil(*m_Scene, At(10));
        G::RoutingCache cache;
        G::RefreshRouting(*m_Scene, cache, Clock::Now(*m_Scene));
        const u32 home = G::HomeSlot(cache, G::NodeIndex(cache, kHome));
        const auto slack = [&](N::Id node)
        { return G::HomeSlackOf(cache, 1, home, G::NodeIndex(cache, node)); };
        const i64 slow = G::Tuning::kSlowest;
        // X: board B (1 s before closing at the latest) after 100 s of skiing at the slowest speed.
        EXPECT_EQ(slack(10), 1 + 100 * slow / 1'000);
        EXPECT_EQ(slack(20), 1) << "A's bottom: board before closing";
        // An expert's tier skis at its least skilled guest's speed, not tier 1's.
        EXPECT_EQ(G::HomeSlackOf(cache, 3, home, G::NodeIndex(cache, 10)), 1 + 100 * (slow - 550 * G::Tuning::kSpeedSlope / 1'000) / 1'000);
        EXPECT_LT(slack(21), 0) << "A's top skis home: no deadline";
        // Y: C must be boarded by closing, so D's ride and the run between come before it.
        const auto ride = L::RideSecondsOf(*m_Scene, *L::FindLift(*L::Find(*m_Scene), 150));
        ASSERT_TRUE(ride.has_value());
        const i64 atD = std::max<i64>(1 + 50 * slow / 1'000 + *ride, 1);
        EXPECT_EQ(slack(50), atD);
        EXPECT_EQ(slack(40), atD + 100 * slow / 1'000);
        const u64 close = At(16, 30);
        EXPECT_TRUE(G::GetsHome(cache, 1, home, G::NodeIndex(cache, 40), close - static_cast<u64>(slack(40)), close));
        EXPECT_FALSE(G::GetsHome(cache, 1, home, G::NodeIndex(cache, 40), close - static_cast<u64>(slack(40)) + 1, close));
    }

    // A day's visitors all arrive when the opening is off the tick grid: the tick
    // that holds the opening counts its open seconds.
    TEST_F(KestrelGuests, AllOfADaysVisitorsArriveWhenTheOpeningIsOffTheTickGrid)
    {
        StartWorld(*m_Scene, 900, 8 * 60 + 31);
        (void)ThreeLifts(*m_Scene);
        Arrivals(*m_Scene, 300);
        RunUntil(*m_Scene, At(13));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(guests.ArrivedToday + guests.DeclinedToday, 300u);
        ExpectConserved(*m_Scene);
    }

    // Guests arriving inside the tick that holds the opening see the lifts open:
    // with hour-long ticks and a 09:30 opening, nobody leaves for want of a lift.
    TEST_F(KestrelGuests, GuestsInTheTickThatHoldsTheOpeningSeeTheLiftsOpen)
    {
        StartWorld(*m_Scene, 3'600, 9 * 60 + 30);
        (void)ThreeLifts(*m_Scene);
        Arrivals(*m_Scene, 300);
        RunUntil(*m_Scene, At(12));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_GT(guests.ArrivedToday, 0u);
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::NoTerrain)], 0u);
        EXPECT_GT(guests.RidesToday, 0u);
        ExpectConserved(*m_Scene);
    }

    // A queue its lift cannot clear by midnight: the guests still in it are taken
    // off the lift and recovered, and the night's recoveries survive the reset.
    TEST_F(KestrelGuests, GuestsStillWithALiftAtMidnightAreRecovered)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.rope_tow");
        mountain.Run(201, kHome, 10, 60, 1);
        mountain.Run(202, 10, kHome, 60, 1);
        mountain.Run(301, 11, 10, 300, 1);
        // Test riders far beyond the tow's capacity, so its queue outlasts the night.
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 101, 60'000, 0, 0 });
        Arrivals(*m_Scene, 300);
        (void)Reputation::Ensure(*m_Scene);
        // Nobody joins such a queue of its own accord (#2293), so those at the station are put into it.
        RunUntil(*m_Scene, At(10));
        auto& waiting = G::Ensure(*m_Scene);
        for (G::Guest& guest : waiting.Present)
        {
            if (guest.Act != G::Activity::Deciding || guest.Where != 10 || !L::Join(*m_Scene, 101, guest.Id, G::LiftSkillOf(guest.Skill)))
                continue;
            guest.Act = G::Activity::WithLift;
            guest.Where = 101;
            guest.Target = 101;
            guest.Since = Clock::Now(*m_Scene);
            guest.WakeAt = 0;
            guest.Day.Standing = G::Halt::None;
        }
        G::Recount(waiting);
        RunUntil(*m_Scene, At(23, 59));
        ASSERT_GT(G::CensusOf(GuestsOf(*m_Scene)).WithLifts, 0u) << "guests are still in the queue before midnight";
        // Their queues count with the day's, as long as they were (#1860): hours, the worst there is,
        // also for one who boards in the last minute.
        Reputation::Inputs whole = Reputation::Find(*m_Scene)->Today;
        u64 queuing = 0;
        for (const u64 id : RidersByLift(*m_Scene).at(101))
        {
            const bool boarded = (id & L::kGuestRiderBit) == 0 ||
                                 std::ranges::any_of(L::FindLift(*L::Find(*m_Scene), 101)->Line, [id](const L::Rider& rider)
                                                     { return rider.Id == id; });
            if (boarded)
                continue;
            Reputation::CountTurnedAway(&whole);
            ++queuing;
        }
        ASSERT_GT(queuing, 0u);
        const auto expected = Reputation::CountsOf(&GuestsOf(*m_Scene), whole);
        RunUntil(*m_Scene, At(24, 1));
        constexpr auto kWaits = static_cast<sizet>(Reputation::Cause::LongWaits);
        EXPECT_EQ(Reputation::Find(*m_Scene)->Memory.Causes[kWaits], expected.Causes[kWaits] * Reputation::kEvidenceScale + expected.Fractions[kWaits]);
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(G::CensusOf(guests).Present, 0u);
        EXPECT_GT(guests.RecoveredOvernight, 0u);
        const auto riders = RidersByLift(*m_Scene);
        const auto queue = riders.find(101);
        const bool guestLeft = queue != riders.end() && std::ranges::any_of(queue->second, [](u64 id)
                                                                            { return (id & L::kGuestRiderBit) != 0; });
        EXPECT_FALSE(guestLeft) << "no guest rider is left with the lift";
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(G::kView, "RecoveredLastNight")[0], guests.RecoveredOvernight);
    }

    // An access node removed from the network sells no passes, and its source can
    // still be removed by setting zero visitors.
    TEST_F(KestrelGuests, ARemovedAccessNodeSellsNothingAndItsSourceCanBeRemoved)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        Mountain(*m_Scene).Node(99, -40'000, 0, N::NodeKind::Access);
        Apply(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ 99, 500, 30, 30 });
        Apply(*m_Scene, N::kRemove, N::Removal{ 99, N::ElementKind::Node });
        RunUntil(*m_Scene, At(12));
        EXPECT_EQ(GuestsOf(*m_Scene).ArrivedToday, 0u);
        EXPECT_EQ(GuestsOf(*m_Scene).RevenueToday, 0);
        Apply(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ 99, 0, 0, 0 });
        EXPECT_TRUE(GuestsOf(*m_Scene).Sources.IsEmpty());
    }

    // Removing the guest record republishes the default row, price included.
    TEST_F(KestrelGuests, RemovingTheGuestRecordRepublishesTheDefaultRow)
    {
        StartWorld(*m_Scene);
        Apply(*m_Scene, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ 700 });
        RunFrames(1);
        auto& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(views.GetColumn<i64>(G::kView, "DayPassPrice")[0], 700);
        Simulation::WorldEntity(*m_Scene).RemoveComponent<KestrelGuestsComponent>();
        RunFrames(1);
        EXPECT_EQ(views.GetColumn<i64>(G::kView, "DayPassPrice")[0], KestrelGuestsComponent{}.DayPassPrice);
    }

    // A lift whose top only transfers to further lifts serves what they serve, in
    // a chain of any length and whatever the lifts' IDs: here the only lift from
    // the base area (101) leads through 102 and 103 to the one run.
    TEST_F(KestrelGuests, AChainOfTransferLiftsServesTheTerrainAtItsEnd)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 50'000);
        mountain.Node(12, 20'000, 90'000);
        mountain.Node(13, 20'000, 130'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Lift(102, 11, 12, "kestrel.lift.double_chair");
        mountain.Lift(103, 12, 13, "kestrel.lift.double_chair");
        mountain.Run(201, kHome, 10, 60, 1);
        mountain.Run(202, 10, kHome, 60, 1);
        mountain.Run(301, 13, 10, 600, 1);
        Arrivals(*m_Scene, 200);
        RunUntil(*m_Scene, At(11));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 101)->BoardedToday, 0u);
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 103)->BoardedToday, 0u);
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::NoTerrain)], 0u) << "the base lift is offered";
        ExpectConserved(*m_Scene);
    }

    // A lift that closes turns its queue back to the guests, who choose again and
    // reach another lift: none of them is lost, and none joins the closed lift.
    TEST_F(KestrelGuests, AClosedLiftTurnsItsQueueBackAndItsGuestsReroute)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(20, 40'000, 10'000);
        mountain.Node(21, 40'000, 90'000);
        const u64 first = mountain.Lift(101, 10, 11, "kestrel.lift.rope_tow");
        mountain.Lift(102, 20, 21, "kestrel.lift.t_bar");
        for (const N::Id bottom : { N::Id{ 10 }, N::Id{ 20 } })
        {
            mountain.Run(200 + bottom, kHome, bottom, 60, 1);
            mountain.Run(250 + bottom, bottom, kHome, 60, 1);
            mountain.Run(300 + bottom, bottom + 1, bottom, 300, 1);
        }
        Arrivals(*m_Scene, 1'200);
        RunUntil(*m_Scene, At(10, 30));
        ASSERT_GT(L::FindLift(*L::Find(*m_Scene), 101)->QueueLength(), 0u) << "the rope tow has a queue when it closes";

        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ first, 1, 0 });
        RunUntil(*m_Scene, At(10, 32));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_GT(guests.TurnedAwayToday, 0u);
        const auto queueComplaints = std::ranges::count_if(guests.Present, [](const G::Guest& guest)
                                                           { return (guest.Day.Complaints & G::ReasonBit(G::Reason::Queue)) != 0; });
        EXPECT_GT(queueComplaints, 0);
        EXPECT_TRUE(std::ranges::any_of(guests.Present, [](const G::Guest& guest)
                                        { return guest.Day.QueueLift == 101; }));
        EXPECT_EQ(guests.Day.Complaints[static_cast<u32>(G::Reason::Queue)], static_cast<u64>(queueComplaints));
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(G::kView, "QueueComplaints")[0], static_cast<u64>(queueComplaints));
        EXPECT_GT(guests.ReroutedToday, 0u) << "the guests whose lift closed chose another";
        u64 joinedClosed = 0;
        RunSampled(*m_Scene, At(12), [&]
                   { joinedClosed += RidersByLift(*m_Scene)[101].size(); });
        EXPECT_EQ(joinedClosed, 0u) << "nobody joins the closed lift";
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 102)->BoardedToday, 0u);
        ExpectConserved(*m_Scene);
    }

    // Acceptance: a long queue diverts some guests to other lifts. Guests choose
    // their next lift from the posted average waits (G-08) and see the real queue
    // only when they come near its bottom station; a long queue there sends some of
    // them on to the other lift. Most go there at once, warned by the posted wait, so
    // it is the other lift's riders that tell, not how many changed their mind.
    TEST_F(KestrelGuests, ALongQueueDivertsSomeGuestsToAnotherLift)
    {
        const auto day = [](Scene& scene, bool longQueue)
        {
            StartWorld(scene);
            Mountain mountain(scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 90'000);
            mountain.Node(20, 40'000, 10'000);
            mountain.Node(21, 40'000, 90'000);
            mountain.Lift(101, 10, 11, "kestrel.lift.rope_tow");
            mountain.Lift(102, 20, 21, "kestrel.lift.rope_tow");
            mountain.Run(210, kHome, 10, 60, 1);
            mountain.Run(220, kHome, 20, 240, 1);
            mountain.Run(230, 10, 20, 60, 1);
            mountain.Run(240, 20, 10, 60, 1);
            mountain.Run(250, 10, kHome, 60, 1);
            mountain.Run(260, 20, kHome, 60, 1);
            mountain.Run(310, 11, 10, 300, 1);
            mountain.Run(320, 21, 20, 300, 1);
            if (longQueue)
                Apply(scene, L::kSetDemandCommand, L::SetDemandCommand{ 101, 2'400, 0, 0 });
            Arrivals(scene, 400);
            RunUntil(scene, At(11, 30));
            return GuestsOf(scene).DivertedToday;
        };
        const u64 diverted = day(*m_Scene, true);
        auto control = Scene::Create();
        control->SetRenderingEnabled(false);
        control->PinGameContent();
        const u64 controlDiverted = day(*control, false);
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 101)->QueueLength(), 200u) << "the first lift's queue is long";
        EXPECT_GT(diverted, 20u) << "the long queue sends guests on to the other lift";
        const u64 riders = L::FindLift(*L::Find(*m_Scene), 102)->BoardedToday, controlRiders = L::FindLift(*L::Find(*control), 102)->BoardedToday;
        EXPECT_GT(riders * 10, controlRiders * 11) << riders << " ride the other lift, " << controlRiders << " on a day without the queue";
        RecordProperty("diverted_long_queue_vs_control", std::format("{} vs {}, riders {} vs {}", diverted, controlDiverted, riders, controlRiders));
    }

    // #2293: where one valley lift feeds several upper lifts, everybody goes through it, so
    // its queue is the long one and the game names it, not one of the lifts it feeds.
    TEST_F(KestrelGuests, TheValleyLiftThatFeedsTheUpperLiftsIsNamedAsTheBottleneck)
    {
        StartWorld(*m_Scene);
        Economy::Ensure(*m_Scene).MarketPercent = 0; // only the arrivals below
        Mountain mountain(*m_Scene);
        // The valley lift has the last ID, so the first in the list is another.
        constexpr N::Id kValley = 190, kHub = 11;
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(kHub, 20'000, 60'000);
        mountain.Lift(kValley, 10, kHub, "kestrel.lift.rope_tow");
        mountain.Run(201, kHome, 10, 60, 1);
        mountain.Run(202, 10, kHome, 60, 1);
        mountain.Run(203, kHub, 10, 300, 1);
        for (N::Id i = 1; i <= 3; ++i)
        {
            const N::Id bottom = 20 * i, top = bottom + 1;
            const auto x = static_cast<i32>(i) * 25'000 + 5'000;
            mountain.Node(bottom, x, 70'000);
            mountain.Node(top, x, 140'000);
            mountain.Lift(100 + i, bottom, top, "kestrel.lift.t_bar");
            mountain.Run(300 + i, kHub, bottom, 60, 1);
            mountain.Run(320 + i, bottom, kHub, 60, 1);
            mountain.Run(340 + i, top, bottom, 300, static_cast<u32>(i));
        }
        Arrivals(*m_Scene, 2'400);
        RunUntil(*m_Scene, At(12));

        const auto wait = [&](N::Id lift)
        { return L::AverageWaitSecondsToday(*L::FindLift(*L::Find(*m_Scene), lift)); };
        ASSERT_GT(wait(kValley), G::Tuning::kToleratedWaitSeconds) << "control: guests mind the queue in the valley";
        for (N::Id i = 1; i <= 3; ++i)
        {
            EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 100 + i)->BoardedToday, 50u) << "control: the lifts above are used";
            EXPECT_LT(wait(100 + i), wait(kValley));
        }
        const auto& ahead = Economy::Find(*m_Scene)->Ahead;
        EXPECT_EQ(ahead.BottleneckLift, kValley);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(Economy::kOutlookView, "BottleneckLift")[0], kValley);
        ExpectConserved(*m_Scene);
    }

    // Closing time (G-05, G-14): every guest is home after the lifts close, by a
    // safe route, and none is stranded. The side valley's lift (40) is the only
    // way home from its bottom, so a guest takes the run there only while that
    // lift still takes riders.
    TEST_F(KestrelGuests, EveryoneGetsHomeByASafeRouteAfterClosing)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(40, 60'000, 60'000);
        mountain.Node(41, 60'000, 120'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Lift(140, 40, 41, "kestrel.lift.t_bar");
        mountain.Run(201, kHome, 10, 60, 1);
        mountain.Run(202, 10, kHome, 60, 1);
        mountain.Run(301, 11, 10, 300, 1);
        mountain.Run(302, 11, 40, 240, 1); // into the side valley
        mountain.Run(303, 41, kHome, 420, 1);
        Arrivals(*m_Scene, 700);
        // Who comes in the afternoon is neither tired nor hungry before the lifts close.
        RunUntil(*m_Scene, At(14, 30));
        for (u32 i = 0; i < 20; ++i)
            (void)OneVisitor(*m_Scene);

        u64 inValleyAfterClose = 0;
        RunSampled(*m_Scene, At(18), [&]
                   {
                       if (Clock::Now(*m_Scene) <= At(16, 30))
                           return;
                       for (const G::Guest& guest : GuestsOf(*m_Scene).Present)
                       {
                           if (guest.Act == G::Activity::Skiing && guest.Where == 302 && guest.Since >= At(16, 30))
                               ++inValleyAfterClose;
                       } });
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(G::CensusOf(guests).Present, 0u) << "every day visitor went home";
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Recovered)], 0u) << "nobody was stranded";
        EXPECT_GT(guests.LeftToday[static_cast<u32>(G::Departure::Closing)], 0u) << "the last guests left at closing, not tired " << guests.LeftToday[1] << ", unhappy " << guests.LeftToday[2] << ", without terrain " << guests.LeftToday[4] << " or for the queue " << guests.LeftToday[7];
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 140)->BoardedToday, 0u) << "the side valley was skied";
        EXPECT_EQ(inValleyAfterClose, 0u) << "nobody skis into the valley once its lift is closed";
        ExpectConserved(*m_Scene);
    }

    TEST_F(KestrelGuests, AnEarlyUnloadPreservesTheQueueComplaint)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        const u64 lift = mountain.Lift(101, 10, 11, "kestrel.lift.rope_tow");
        mountain.Run(211, 10, kHome, 60, 1);
        mountain.Run(221, 11, 10, 240, 1);
        RunUntil(*m_Scene, At(9));
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 10;
        RunUntil(*m_Scene, At(9, 2));
        ASSERT_EQ(guest.Act, G::Activity::WithLift);
        const auto* record = L::FindLift(*L::Find(*m_Scene), 101);
        ASSERT_NE(record, nullptr);
        ASSERT_EQ(record->OnLine(), 1u);
        // Model eleven minutes in the queue before this real boarding.
        // Closing now cuts more than a minute off the scheduled ride.
        const u64 arrival = record->Line.Last().Since;
        ASSERT_GT(arrival, Clock::Now(*m_Scene) + 60);
        guest.Since = arrival - L::RideSecondsOf(*m_Scene, *record).value() - 11 * 60;
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ lift, 1, 0 });
        RunUntil(*m_Scene, At(9, 3));
        EXPECT_EQ(guest.Day.QueueLift, 101u);
        EXPECT_NE(guest.Day.Complaints & G::ReasonBit(G::Reason::Queue), 0);
    }

    TEST_F(KestrelGuests, SlowSkierTravelDoesNotWrapToZero)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Run(211, 10, kHome, 3'303'820'997u, 1);
        RunUntil(*m_Scene, At(9));
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 10;
        guest.Skill = 0;
        guest.Leaving = G::Departure::Tired;
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(guest.Act, G::Activity::Skiing);
        EXPECT_EQ(guest.WakeAt - guest.Since, 1ull << 32);
    }

    TEST_F(KestrelGuests, LunchKeepsTheSameVisitorLongerAndHappier)
    {
        struct Visit
        {
            u64 LeftAt;
            u16 Score;
        };
        const auto day = [&](Scene& scene, bool serve)
        {
            StartWorld(scene);
            Mountain mountain(scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 90'000);
            mountain.Lift(101, 10, 11, "kestrel.lift.t_bar");
            mountain.Run(201, kHome, 10, 60, 1);
            mountain.Run(211, 10, kHome, 60, 1);
            mountain.Run(221, 11, 10, 240, 1);
            if (serve)
            {
                const u64 restaurant = PlaceFood(scene, "kestrel.building.restaurant");
                RunUntil(scene, At(8));
                Apply(scene, C::kOpen, C::ObjectCommand{ restaurant });
            }
            RunUntil(scene, At(9));
            const auto& guest = OneVisitor(scene);
            while (guest.Act != G::Activity::Departed && Clock::Now(scene) < At(18))
                RunUntil(scene, Clock::Now(scene) + 60);
            const auto& guests = GuestsOf(scene);
            EXPECT_EQ(guest.Act, G::Activity::Departed);
            EXPECT_EQ(guest.Day.Ate, serve ? 1 : 0);
            EXPECT_EQ(guests.Day.Meals, serve ? 1u : 0u);
            EXPECT_EQ(guest.Budget, 500 - guests.Day.FoodRevenue);
            EXPECT_EQ(Balance(scene, Ledger::Account::FoodAndBeverage), serve ? G::Tuning::kMealPrice : 0);
            EXPECT_TRUE(Ledger::CheckInvariants(*Ledger::Find(scene)).empty());
            const bool hungry = (guest.Day.Complaints & G::ReasonBit(G::Reason::Hunger)) != 0;
            EXPECT_EQ(hungry, !serve);
            const auto& views = scene.GetGameState().Views;
            EXPECT_EQ(views.GetColumn<u64>(G::kView, "HungerComplaints")[0], hungry ? 1u : 0u);
            EXPECT_EQ(views.GetColumn<u32>(G::kView, "Satisfaction")[0], guest.Mood) << "departures stay in the daily score";
            ExpectConserved(scene);
            return Visit{ Clock::Now(scene), guest.Mood };
        };
        auto second = Scene::Create();
        second->SetRenderingEnabled(false);
        second->PinGameContent();
        const Visit hungry = day(*m_Scene, false);
        const Visit fed = day(*second, true);
        EXPECT_LT(hungry.LeftAt, fed.LeftAt);
        EXPECT_LT(hungry.Score, fed.Score);
        RecordProperty("no_food", std::format("{} s, {}/1000", hungry.LeftAt, hungry.Score));
        RecordProperty("restaurant", std::format("{} s, {}/1000", fed.LeftAt, fed.Score));
    }

    TEST_F(KestrelGuests, OnlyOpenHutsSellAndRepeatedExposureCannotFarmFees)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut");
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ hut });
        RunUntil(*m_Scene, At(9));
        G::RoutingCache cache;
        G::RefreshRouting(*m_Scene, cache, At(9));
        EXPECT_TRUE(cache.Service.IsEmpty()) << "testing is not green";
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ hut, 1, 0 });
        G::RefreshRouting(*m_Scene, cache, At(9));
        EXPECT_TRUE(cache.Service.IsEmpty()) << "a closed facility cannot take revenue";
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ hut, 0, 0 });
        auto& guest = OneVisitor(*m_Scene);
        guest.Day.Cold = G::Tuning::kChilled;
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(guest.Act, G::Activity::Resting);
        EXPECT_EQ(guest.Day.Facility, hut);
        EXPECT_EQ(guest.Day.Cold, 0u);
        EXPECT_EQ(guest.Budget, 500) << "warming up is free";
        guest.Day.Hunger = G::Tuning::kLunch;
        // With a view a break takes up to two minutes longer.
        RunUntil(*m_Scene, At(9, 23));
        ASSERT_EQ(guest.Day.Ate, 1);
        EXPECT_EQ(guest.Day.Hunger, 0u);
        EXPECT_EQ(guest.Budget, 500 - G::Tuning::kMealPrice);
        guest.Day.Cold = G::Tuning::kChilled;
        guest.Day.Hunger = G::Tuning::kLunch;
        for (u32 minute = 24; minute < 60 && guest.Day.Cold > 0; ++minute)
            RunUntil(*m_Scene, At(9, minute));
        EXPECT_EQ(guest.Day.Cold, 0u);
        EXPECT_EQ(guest.Budget, 500 - G::Tuning::kMealPrice);
        EXPECT_EQ(GuestsOf(*m_Scene).Day.Meals, 1u);
        EXPECT_EQ(GuestsOf(*m_Scene).UnpostedFood, 0);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::FoodAndBeverage), G::Tuning::kMealPrice);
        EXPECT_TRUE(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)).empty());
        ExpectConserved(*m_Scene);
    }

    TEST_F(KestrelGuests, HourlyWeatherAcceleratesColdAndCountsTheGuestOnce)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        RunUntil(*m_Scene, At(9));
        auto station = m_Scene->CreateEntity("Guest weather");
        station.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = Weather::kValleyFloorMetres;
        auto& weather = station.AddComponent<KestrelWeatherComponent>();
        Weather::OpenDay(*m_Scene, weather, Clock::ConfigOf(*Clock::Find(*m_Scene)), 0);
        ASSERT_TRUE(weather.Normals);
        weather.Today.Station.TemperatureC = -30.0f;
        const auto hour = Weather::AtHour(*m_Scene, glm::vec3{ 0.0f }, 9);
        ASSERT_TRUE(hour);
        ASSERT_LT(hour->Weather.TemperatureC, -8.0f);
        const auto& guest = OneVisitor(*m_Scene);
        RunUntil(*m_Scene, At(9, 20));
        EXPECT_GT(guest.Day.Hunger, 0u);
        EXPECT_GE(guest.Day.Cold, 2 * guest.Day.Hunger);
        EXPECT_GT(guest.Day.Fatigue, guest.Day.Hunger);
        EXPECT_NE(guest.Day.Complaints & G::ReasonBit(G::Reason::Weather), 0);
        EXPECT_EQ(GuestsOf(*m_Scene).Day.Complaints[static_cast<u32>(G::Reason::Weather)], 1u);
    }

    // #2358: the kind of lift decides who needs a stop at its top. All of them are rested before this, their first, ride.
    TEST_F(KestrelGuests, ALongSteepTBarTiresAndAChairDoesNot)
    {
        struct Top
        {
            u32 Came = 0;
            u32 Stop = 0;
            u64 Spent = 0;
        };
        const auto ride = [](Scene& scene, std::string_view type, u32 length, u32 rise)
        {
            StartWorld(scene);
            Mountain mountain(scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 10'000 + static_cast<i32>(length) * 100);
            mountain.Lift(101, 10, 11, type, length);
            // The ground here is flat.
            const_cast<L::Lift*>(L::FindLift(*L::Find(scene), 101))->RiseMetres = rise;
            mountain.Run(201, kHome, 10, 60, 1);
            mountain.Run(211, 10, kHome, 60, 1);
            mountain.Run(221, 11, 10, 300, 1);
            RunUntil(scene, At(9));
            for (u32 i = 0; i < 300; ++i)
                OneVisitor(scene).Where = 10;
            Top top;
            std::set<u64> came;
            RunSampled(scene, At(10, 30), [&]
                       {
                           for (const auto& guest : GuestsOf(scene).Present)
                           {
                               if (guest.Rides != 1 || !came.insert(guest.Id).second)
                                   continue;
                               ++top.Came;
                               const bool stops = guest.Day.Standing == G::Halt::Looking;
                               top.Stop += stops ? 1 : 0;
                               top.Spent += stops ? guest.Day.Spent : 0;
                           } });
            std::cout << std::format("[Energy] {} {} m, {} m up: {} of {} stop, {} used up\n", type, length, rise, top.Stop, top.Came, top.Stop ? top.Spent / top.Stop : 0);
            EXPECT_GE(top.Came, 200u);
            return top;
        };
        const auto fresh = []
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            return scene;
        };
        const auto bar = ride(*m_Scene, "kestrel.lift.t_bar", 1'080, 500), chair = ride(*fresh(), "kestrel.lift.double_chair", 1'080, 500), tow = ride(*fresh(), "kestrel.lift.rope_tow", 250, 40);
        EXPECT_EQ(chair.Spent, 0u);
        EXPECT_LE(chair.Stop * 100, chair.Came * 20);
        EXPECT_LE(tow.Stop * 100, tow.Came * 20) << "a short tow";
        EXPECT_GE(bar.Stop * chair.Came * 10, chair.Stop * bar.Came * 15) << "half again as many at least";
        ASSERT_GT(bar.Stop, 0u);
        const u32 six = G::Energy::Ride(*G::Energy::EffortOf("kestrel.lift.t_bar"), 0, 0, 350, 1'080, 500, 360);
        EXPECT_NEAR(static_cast<f64>(bar.Spent) / bar.Stop, six, 0.05 * six) << "six minutes of it";
    }

    TEST_F(KestrelGuests, TheSameRollsCrashMoreOftenWithMismatchIceAndSpeed)
    {
        const auto count = [](u32 skill, Snow::Quality surface, u32 speed)
        {
            u32 crashes = 0;
            for (u32 roll = 0; roll < G::Tuning::kRiskScale; roll += 10)
                crashes += G::Crashes(skill, 2, surface, speed, 1'000, roll) ? 1u : 0u;
            return crashes;
        };
        const u32 control = count(550, Snow::Quality::Packed, 1'000);
        EXPECT_GT(control, 0u);
        EXPECT_GT(count(300, Snow::Quality::Packed, 1'000), control);
        EXPECT_GT(count(550, Snow::Quality::Ice, 1'000), control);
        EXPECT_GT(count(550, Snow::Quality::Packed, 1'400), control);
        EXPECT_GT(G::ExposureRate(-10, 10, 1), G::ExposureRate(0, 0, 0));
    }

    TEST_F(KestrelGuests, ADeadEndHutDoesNotHideTheSafeRestaurant)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(12, 30'000, 10'000);
        mountain.Run(210, 10, 12, 30, 1);
        mountain.Run(211, 10, kHome, 60, 1);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut", 300, 100);
        const u64 restaurant = PlaceFood(*m_Scene, "kestrel.building.restaurant");
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ restaurant });
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 10;
        guest.Day.Hunger = G::Tuning::kLunch;
        RunUntil(*m_Scene, At(9, 3));
        ASSERT_EQ(guest.Act, G::Activity::Resting);
        EXPECT_EQ(guest.Day.Facility, restaurant);
        EXPECT_EQ(guest.Day.Ate, 1);
    }

    // What the build tool tells the player about a site is what guests would do there.
    TEST_F(KestrelGuests, TheFoodStopAdviceFollowsTheWayThereAndTheWayHome)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(12, 40'000, 10'000);
        mountain.Node(13, 60'000, 10'000);
        mountain.Node(14, 20'000, 60'000);
        mountain.Run(210, kHome, 10, 60, 1);
        mountain.Run(211, 10, kHome, 60, 1);
        mountain.Run(212, 10, 12, 30, 1);
        mountain.Run(213, 13, kHome, 90, 1);
        const auto stop = [&](f32 x, f32 z)
        { return G::FindFoodStop(*m_Scene, x, z); };
        EXPECT_EQ(stop(0.0f, 10.0f).State, G::FoodStopState::Open) << "the access node itself";
        EXPECT_EQ(stop(200.0f, 110.0f).State, G::FoodStopState::Open);
        const auto deadEnd = stop(400.0f, 110.0f);
        EXPECT_EQ(deadEnd.Node, 12u);
        EXPECT_EQ(deadEnd.State, G::FoodStopState::NoWayHome);
        EXPECT_NEAR(deadEnd.Metres, 10.0f, 0.1f);
        EXPECT_EQ(stop(600.0f, 110.0f).State, G::FoodStopState::NoWayThere) << "a run leaves it, none leads to it";
        EXPECT_EQ(stop(1'000.0f, 1'000.0f).State, G::FoodStopState::None);

        // In by one entrance and out only by another: a guest goes home to their own.
        mountain.Node(15, 80'000, 10'000, N::NodeKind::Access);
        mountain.Node(16, 100'000, 10'000);
        mountain.Run(215, 15, 16, 60, 1);
        mountain.Run(216, 16, kHome, 60, 1);
        EXPECT_EQ(stop(1'000.0f, 110.0f).State, G::FoodStopState::NoWayHome);
        mountain.Run(217, 16, 15, 60, 1);
        EXPECT_EQ(stop(1'000.0f, 110.0f).State, G::FoodStopState::Open);

        // A stop only a lift serves: the hour does not change the advice, the lift does.
        const u64 lift = mountain.Lift(301, 10, 14, "kestrel.lift.t_bar", 200);
        EXPECT_EQ(stop(200.0f, 600.0f).State, G::FoodStopState::NoWayHome) << "nothing leads down from the top yet";
        mountain.Run(214, 14, 10, 120, 3);
        ASSERT_LT(Clock::Now(*m_Scene), At(8, 30));
        EXPECT_EQ(stop(200.0f, 600.0f).State, G::FoodStopState::Open) << "before the lifts open";
        RunUntil(*m_Scene, At(12));
        EXPECT_EQ(stop(200.0f, 600.0f).State, G::FoodStopState::Open);
        RunUntil(*m_Scene, At(20));
        EXPECT_EQ(stop(200.0f, 600.0f).State, G::FoodStopState::Open) << "after they closed";
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ lift, 1, 0 });
        EXPECT_EQ(stop(200.0f, 600.0f).State, G::FoodStopState::NoWayThere) << "the lift is shut";
    }

    TEST_F(KestrelGuests, WhoFindsNoSeatSkisOnAndEatsLater)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut");
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ hut });
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        HungryVisitors(*m_Scene, kHutSeats + 12);
        RunUntil(*m_Scene, At(9, 1));
        EXPECT_EQ(Seated(*m_Scene, hut), (std::pair{ 30u, 40u }));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(guests.Day.Meals, kHutSeats);
        EXPECT_EQ(G::SeatingOf(*m_Scene, hut)->Missed, 12u);
        for (const auto& guest : guests.Present)
        {
            EXPECT_EQ(guest.Leaving, G::Departure::None) << "nobody goes home for a full hut";
            EXPECT_EQ(guest.Day.SeekSeatAt != 0, guest.Act != G::Activity::Resting);
        }
        // The panel and the list say so (#2177).
        const auto told = Problems::About(*m_Scene, hut);
        ASSERT_EQ(told.Num(), 1);
        EXPECT_EQ(told[0].What.ToView(), "Hut was full today") << "it is nine in the morning";
        while (Clock::Now(*m_Scene) < At(10, 45))
        {
            RunUntil(*m_Scene, Clock::Now(*m_Scene) + 60);
            const auto [inside, outside] = Seated(*m_Scene, hut);
            EXPECT_LE(inside, 30u);
            EXPECT_LE(outside, 40u);
        }
        EXPECT_EQ(guests.Day.Meals, kHutSeats + 12);
        EXPECT_EQ(guests.Day.Complaints[static_cast<u32>(G::Reason::Hunger)], 0u);
        EXPECT_EQ(G::SeatingOf(*m_Scene, hut)->Missed, 12u) << "each is counted once";
        ExpectConserved(*m_Scene);
    }

    // Two at one stop share its guests, so a second hut beside a full one helps.
    TEST_F(KestrelGuests, ASecondHutAtTheSameStopSeatsTheRest)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Run(210, kHome, 10, 60, 1);
        mountain.Run(211, 10, kHome, 60, 1);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut", 200, 130);
        const u64 restaurant = PlaceFood(*m_Scene, "kestrel.building.restaurant", 200, 60);
        RunUntil(*m_Scene, At(9));
        for (const u64 building : { hut, restaurant })
            Apply(*m_Scene, C::kOpen, C::ObjectCommand{ building });
        HungryVisitors(*m_Scene, kHutSeats + 50, 10);
        RunUntil(*m_Scene, At(9, 1));
        const auto [inside, outside] = Seated(*m_Scene, hut);
        const auto [more, moreOutside] = Seated(*m_Scene, restaurant);
        EXPECT_EQ(inside + outside + more + moreOutside, kHutSeats + 50);
        EXPECT_EQ(outside, 40u);
        EXPECT_EQ(moreOutside, 80u) << "all sit in the sun while a terrace has room";
        EXPECT_TRUE(Problems::About(*m_Scene, hut).IsEmpty());
        EXPECT_TRUE(Problems::About(*m_Scene, restaurant).IsEmpty());
    }

    // Two lifts side by side share the hut between them, though no run leads from one bottom station to the other.
    TEST_F(KestrelGuests, AHutServesEveryStopWithinItsWalk)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 4'000, 0, N::NodeKind::Access);
        mountain.Node(12, 12'000, 0, N::NodeKind::Access);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut", 15.0f, 10.0f);
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        for (const u64 node : { u64{ kHome }, u64{ 10 }, u64{ 12 } })
        {
            HungryVisitors(*m_Scene, 1, node);
            G::Ensure(*m_Scene).Present.Last().Home = node;
        }
        RunUntil(*m_Scene, At(9, 1));
        EXPECT_EQ(Seated(*m_Scene, hut), (std::pair{ 0u, 2u })) << "the third stop is 105 m away";
    }

    // The last seat of the other hut draws five: one gets it, and the others do not go to a third place or back.
    TEST_F(KestrelGuests, NobodyGoesToAndFroBetweenFullHuts)
    {
        StartWorld(*m_Scene);
        Mountain mountain = ThreeLifts(*m_Scene);
        mountain.Node(40, 80'000, 10'000);
        mountain.Run(401, kHome, 40, 60, 1);
        mountain.Run(402, 40, kHome, 60, 1);
        const u64 closer = PlaceFood(*m_Scene, "kestrel.building.hut");
        const u64 farther = PlaceFood(*m_Scene, "kestrel.building.hut", 800.0f, 85.0f);
        RunUntil(*m_Scene, At(9));
        for (const u64 building : { closer, farther })
            Apply(*m_Scene, C::kOpen, C::ObjectCommand{ building });
        HungryVisitors(*m_Scene, kHutSeats - 1, 40);
        HungryVisitors(*m_Scene, kHutSeats + 5);
        RunUntil(*m_Scene, At(9, 1));
        const auto& guests = GuestsOf(*m_Scene);
        const auto count = [&](auto&& is)
        { return std::ranges::count_if(guests.Present, is); };
        EXPECT_EQ(count([](const G::Guest& guest)
                        { return guest.Act == G::Activity::Skiing && guest.Day.SentOn == 1 && guest.Where == 401; }),
                  5);
        RunUntil(*m_Scene, At(9, 2));
        EXPECT_EQ(guests.Day.Meals, 2 * kHutSeats);
        EXPECT_EQ(G::SeatingOf(*m_Scene, farther)->Missed, 4u);
        EXPECT_EQ(G::SeatingOf(*m_Scene, closer)->Missed, 0u);
        EXPECT_EQ(count([](const G::Guest& guest)
                        { return guest.Day.SentOn == 0 && guest.Day.FullLooks == 1 && guest.Day.SeekSeatAt > At(9, 20); }),
                  4)
            << "they ski on, and look again later";
        RunUntil(*m_Scene, At(10, 45));
        EXPECT_EQ(guests.Day.Meals, 2 * kHutSeats + 4);
        ExpectConserved(*m_Scene);
    }

    // Cold, with every seat taken: it holds out for a while, and goes home when that does not change.
    TEST_F(KestrelGuests, AColdGuestLooksForASeatThreeTimesAndThenGoesHome)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut");
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ hut });
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        auto& guest = OneVisitor(*m_Scene);
        guest.Day.Cold = G::Tuning::kChilled;
        G::Ensure(*m_Scene).FoodPlaces.Add({ hut, 0, 0, 30, 40 }); // nobody gets up
        RunUntil(*m_Scene, At(9, 1));
        EXPECT_EQ(guest.Day.FullLooks, 1u);
        EXPECT_EQ(guest.Leaving, G::Departure::None);
        RunUntil(*m_Scene, At(9, 39));
        EXPECT_EQ(guest.Leaving, G::Departure::None);
        while (guest.Act != G::Activity::Departed && Clock::Now(*m_Scene) < At(11))
            RunUntil(*m_Scene, Clock::Now(*m_Scene) + 60);
        EXPECT_EQ(guest.Leaving, G::Departure::Unhappy);
        EXPECT_EQ(guest.Day.FullLooks, G::Tuning::kFullLooks);
        EXPECT_NE(guest.Day.Complaints & G::ReasonBit(G::Reason::Cold), 0);
    }

    // From the base no run leads up to a full hut by a top station. Down there the guest still means to look again.
    TEST_F(KestrelGuests, AColdGuestHoldsOutAwayFromTheFullHutToo)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut", 200.0f, 885.0f);
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 11;
        guest.Day.Cold = G::Tuning::kChilled;
        G::Ensure(*m_Scene).FoodPlaces.Add({ hut, 0, 0, 30, 40 });
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(guest.Day.FullLooks, 1u);
        RunUntil(*m_Scene, At(9, 19));
        EXPECT_GT(guest.Runs, 0u) << "it has come down";
        EXPECT_EQ(guest.Leaving, G::Departure::None);
        RunUntil(*m_Scene, At(9, 38));
        EXPECT_EQ(guest.Leaving, G::Departure::None) << "it has time to ride up and look again";
    }

    // The terrace counts in the sun, without much wind, cold or snow. When it does not, 30 seats are left.
    TEST_F(KestrelGuests, TheTerraceIsOpenInGoodWeatherOnly)
    {
        using enum G::TerraceState;
        EXPECT_EQ(G::TerraceIn(2, 2, 0, 0.2f, 0.3f), Open);
        EXPECT_EQ(G::TerraceIn(2, 2, 0.5f, 0.2f, 0.3f), Wet);
        EXPECT_EQ(G::TerraceIn(2, 2, 0.05f, 0.2f, 0.3f), Open) << "a trace from the summit";
        EXPECT_EQ(G::TerraceIn(2, 9, 0, 0.2f, 0.3f), Windy);
        EXPECT_EQ(G::TerraceIn(-12, 2, 0, 0.2f, 0.3f), Cold);
        EXPECT_EQ(G::TerraceIn(2, 2, 0, 0.9f, 0.1f), NoSun);
        EXPECT_EQ(G::TerraceIn(2, 2, 0, 0.2f, 0), NoSun) << "the slope lies in the shade";

        const auto noon = [](Scene& scene, f32 temperature)
        {
            StartWorld(scene);
            (void)ThreeLifts(scene);
            const u64 hut = PlaceFood(scene, "kestrel.building.hut");
            RunUntil(scene, At(11));
            Apply(scene, C::kOpen, C::ObjectCommand{ hut });
            auto station = scene.CreateEntity("Guest weather");
            station.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = Weather::kValleyFloorMetres;
            auto& weather = station.AddComponent<KestrelWeatherComponent>();
            Weather::OpenDay(scene, weather, Clock::ConfigOf(*Clock::Find(scene)), 0);
            for (auto* day : { &weather.Today.Station, &weather.Today.Summit })
            {
                day->TemperatureC = temperature;
                day->PrecipitationMm = 0.0f;
                day->WindMetresPerSecond = 1.0f;
                day->CloudFraction = 0.0f;
            }
            HungryVisitors(scene, kHutSeats);
            RunUntil(scene, At(11, 1));
            EXPECT_EQ(G::SeatingOf(scene, hut)->Outdoors, temperature > 0 ? Open : Cold);
            return Seated(scene, hut);
        };
        EXPECT_EQ(noon(*m_Scene, 4.0f), (std::pair{ 30u, 40u }));
        auto second = Scene::Create();
        second->SetRenderingEnabled(false);
        second->PinGameContent();
        EXPECT_EQ(noon(*second, -20.0f), (std::pair{ 30u, 0u }));
    }

    TEST_F(KestrelGuests, LunchAtClosingUsesEachRunsActualTravelTime)
    {
        const auto visit = [](Scene& scene, u64 second)
        {
            StartWorld(scene);
            Mountain mountain(scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 90'000);
            mountain.Run(210, 11, 10, 303, 1);
            mountain.Run(211, 10, kHome, 303, 1);
            const u64 hut = PlaceFood(scene, "kestrel.building.hut");
            RunUntil(scene, At(15, 56));
            Apply(scene, C::kOpen, C::ObjectCommand{ hut });
            auto& guest = OneVisitor(scene);
            guest.Where = 11;
            guest.Skill = 0;
            guest.Day.Hunger = G::Tuning::kLunch;
            guest.Since = guest.WakeAt = At(15, 56) + second;
            G::Ensure(scene).Wakes[0].At = guest.WakeAt;
            RunUntil(scene, At(16, 11));
            return GuestsOf(scene).Day.Meals;
        };
        // At skill zero each leg takes 393 seconds. Applying the factor
        // once to 606 instead overestimates the journey by one second.
        EXPECT_EQ(visit(*m_Scene, 53), 1u) << "break finishes at 16:29:59";
        auto second = Scene::Create();
        second->SetRenderingEnabled(false);
        second->PinGameContent();
        EXPECT_EQ(visit(*second, 54), 0u) << "break would finish at closing";
    }

    TEST_F(KestrelGuests, ShortConnectorsCannotHideAFasterDirectRunAtClosing)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 40'000, 20'000);
        mountain.Node(12, 60'000, 30'000);
        mountain.Run(210, 12, 11, 1, 1);
        mountain.Run(211, 11, 10, 1, 1);
        mountain.Run(212, 10, kHome, 1, 1);
        mountain.Run(213, 12, kHome, 4, 1);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut");
        RunUntil(*m_Scene, At(16, 9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 12;
        guest.Skill = 1'000;
        guest.Day.Hunger = G::Tuning::kLunch;
        guest.Since = guest.WakeAt = At(16, 9) + 57;
        G::Ensure(*m_Scene).Wakes[0].At = guest.WakeAt;
        RunUntil(*m_Scene, At(16, 10));
        // Three nominal seconds still take three. The four-second direct
        // run takes two for an expert, just in time to eat before closing.
        EXPECT_EQ(guest.Act, G::Activity::Resting);
        EXPECT_EQ(guest.Day.Ate, 1u);
    }

    TEST_F(KestrelGuests, AnIcyDescentRecordsACrashThatPackedSnowAvoids)
    {
        const auto descend = [](Scene& scene, Snow::Quality surface)
        {
            StartWorld(scene, 60, 8 * 60 + 30, true);
            Mountain mountain(scene);
            mountain.Node(10, 40'959, 20'000);
            mountain.Run(211, 10, kHome, 60, 1);
            N::CorridorEdit corridor;
            corridor.Edge = { 211, 10, kHome, 60, 200, 0 };
            corridor.SampleCount = 2;
            corridor.Samples[0] = { { 40'959, 20'000 }, 100'000, 3'000 };
            corridor.Samples[1] = { { 0, 0 }, 80'000, 3'000 };
            Apply(scene, N::kEditCorridor, corridor);
            RunUntil(scene, At(9));
            auto& guest = OneVisitor(scene);
            guest.Where = 10;
            guest.Leaving = G::Departure::Closing;
            // The midpoint at (204.795 m, 100 m) is half a centimetre
            // short of the next tile. Refine only its tile and vary crust.
            auto world = Simulation::WorldEntity(scene);
            if (!world.HasComponent<KestrelSnowpackComponent>())
            {
                ADD_FAILURE() << "the georeferenced parcel must have a snow field";
                return u16{ 0 };
            }
            auto& field = world.GetComponent<KestrelSnowpackComponent>().Mountain;
            constexpr i32 x = 40'959 * Snow::kResolution / (8192 * 200);
            constexpr i32 z = 100 * Snow::kResolution / 8192;
            EXPECT_TRUE(field.Refine(x / Snowpack::Grid::kSide + z / Snowpack::Grid::kSide * Snow::kTiles));
            const i32 cell = field.Grid.Index(x, z);
            field.Grid[cell].Snow = { .Old = 60'000, .Crust = surface == Snow::Quality::Ice ? 500 : 0 };
            EXPECT_EQ(Snow::Classify(field.Grid[cell].Snow, field.Wear[cell]), surface);
            // Well above the risk on packed snow for these 456 m, and well below the one on ice.
            const u32 safe = G::CrashRisk(guest.Skill, 1, Snow::Quality::Packed, 1'000) * 456 / 1'000;
            Simulation::Rng(scene, RngDomain::Guests) = RollsOn(guest, 211, [safe](u32 roll, bool)
                                                                { return roll > safe * 3 / 2 && roll < safe * 3; });
            RunUntil(scene, At(9, 1));
            const auto& report = GuestsOf(scene).Day;
            EXPECT_EQ(report.Crashes, surface == Snow::Quality::Ice ? 1u : 0u);
            EXPECT_EQ(report.Complaints[static_cast<u32>(G::Reason::Crash)], report.Crashes);
            EXPECT_EQ(report.Complaints[static_cast<u32>(G::Reason::Run)], report.Crashes);
            return guest.Mood;
        };
        auto second = Scene::Create();
        second->SetRenderingEnabled(false);
        second->PinGameContent();
        const u16 packed = descend(*m_Scene, Snow::Quality::Packed);
        const u16 ice = descend(*second, Snow::Quality::Ice);
        EXPECT_LT(ice, packed);
    }

    // The snow goes at the nearer school while a guest is on its way there: the board says
    // so, and it goes on to the one that can teach. No construction record changed.
    TEST_F(KestrelGuests, ASchoolWithoutSnowHidesNoSchoolThatCanTeach)
    {
        StartWorld(*m_Scene, 60, 8 * 60 + 30, true);
        const auto schools = TwoSchools(*m_Scene, true);
        auto world = Simulation::WorldEntity(*m_Scene);
        ASSERT_TRUE(world.HasComponent<KestrelSnowpackComponent>()) << "the georeferenced parcel must have a snow field";
        auto& field = world.GetComponent<KestrelSnowpackComponent>().Mountain;
        const auto cover = [&](f32 x, const Snowpack::Column& snow)
        {
            const auto cell = [](f32 metres)
            { return static_cast<i32>(metres / 8192.0f * static_cast<f32>(Snow::kResolution)); };
            const i32 index = field.Grid.Index(cell(x), cell(Schools::kZ));
            field.Grid[index].Snow = snow;
            field.Wear[index] = 0;
        };
        const auto teaches = [&](u64 id)
        { return std::ranges::any_of(SkiSchool::SchoolsOf(*m_Scene), [&](const SkiSchool::School& school)
                                     { return school.Id == id && SkiSchool::CanTeach(*m_Scene, school); }); };
        cover(Schools::kNearX, { .Old = 60'000 });
        cover(Schools::kFarX, { .Old = 60'000 });
        ASSERT_TRUE(teaches(schools.Near) && teaches(schools.Far));
        const auto& guest = OneLearner(*m_Scene);
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(guest.Where, 221u) << "to the nearer one";

        cover(Schools::kNearX, {});
        ASSERT_TRUE(!teaches(schools.Near) && teaches(schools.Far));
        RunUntil(*m_Scene, At(9, 12));
        EXPECT_EQ(guest.Act, G::Activity::Learning);
        EXPECT_EQ(guest.Day.Facility, schools.Far);
    }

    // A patrol comes and a school loses its instructors in one minute. The two together must
    // not look to the guests' tables like what was there before.
    TEST_F(KestrelGuests, APatrolThatComesAsASchoolClosesHidesNeitherChange)
    {
        StartWorld(*m_Scene);
        const auto schools = TwoSchools(*m_Scene, true);
        const u64 first = OneLearner(*m_Scene).Id;
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(G::FindGuest(*G::Find(*m_Scene), first)->Where, 221u) << "to the nearer one";

        Apply(*m_Scene, Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 0, 1, 0, 0 });
        // The number the tables take for the patrol is then the nearer school's ID.
        Patrol::Ensure(*m_Scene).SweepRevision = schools.Near - 1;
        Apply(*m_Scene, SkiSchool::kSetInstructorsCommand, SkiSchool::SetInstructorsCommand{ schools.Near, 0, 0 });
        const u64 second = OneLearner(*m_Scene).Id;
        RunUntil(*m_Scene, At(9, 2));
        EXPECT_EQ(G::FindGuest(*G::Find(*m_Scene), second)->Where, 231u) << "to the one that teaches";
    }

    // Nor does one nobody gets home from (G-14).
    TEST_F(KestrelGuests, ASchoolWithNoWayHomeHidesNoSchoolThatHasOne)
    {
        StartWorld(*m_Scene);
        const auto schools = TwoSchools(*m_Scene, false);
        const auto& guest = OneLearner(*m_Scene);
        RunUntil(*m_Scene, At(9, 1));
        EXPECT_EQ(guest.Where, 231u);
        RunUntil(*m_Scene, At(9, 12));
        EXPECT_EQ(guest.Act, G::Activity::Learning);
        EXPECT_EQ(guest.Day.Facility, schools.Far);
    }

    TEST_F(KestrelGuests, AnInjuredSkierWithNoMoneyIsRecoveredWithoutACharge)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut");
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ hut });
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 10;
        guest.Budget = 0;
        guest.Day.Cold = G::Tuning::kChilled;
        // A direct descent toward the hut needs no route draw.
        Simulation::Rng(*m_Scene, RngDomain::Guests) = RollsOn(guest, 211, [](u32 roll, bool hurt)
                                                               { return roll < 50 && hurt; });
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(guest.Act, G::Activity::Skiing);
        ASSERT_EQ(guest.Day.Injured, 1u);
        EXPECT_NE(guest.Day.Complaints & G::ReasonBit(G::Reason::Crash), 0);
        EXPECT_EQ(GuestsOf(*m_Scene).Day.Crashes, 1u);
        const u64 segment = guest.Where;
        EXPECT_EQ(segment, 211u);
        RunUntil(*m_Scene, At(9, 3));
        EXPECT_EQ(guest.Act, G::Activity::Departed);
        EXPECT_EQ(guest.Leaving, G::Departure::Injured);
        EXPECT_EQ(guest.Budget, 0);
        EXPECT_EQ(GuestsOf(*m_Scene).Occupancy.count(segment), 0u);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(G::kView, "InjuriesRecoveredToday")[0], 1u);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::OtherRevenue), 0);
        ExpectConserved(*m_Scene);
    }

    // The day pass posts to the ledger as PassSales, balanced; a pass above a
    // visitor's budget is G-03's no-visit alternative.
    TEST_F(KestrelGuests, DayPassRevenueIsPostedAndAPriceAboveTheBudgetTurnsVisitorsAway)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        Apply(*m_Scene, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ 1'500 });
        Arrivals(*m_Scene, 600);
        RunUntil(*m_Scene, At(12));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_GT(guests.ArrivedToday, 0u);
        EXPECT_GT(guests.DeclinedToday, 0u) << "some budgets are below 1 500";
        EXPECT_GT(guests.Day.Complaints[static_cast<u32>(G::Reason::Price)], 0u);
        EXPECT_EQ(guests.RevenueToday, static_cast<i64>(guests.ArrivedToday) * 1'500);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::PassSales), guests.RevenueToday);
        EXPECT_EQ(guests.UnpostedRevenue, 0);
        EXPECT_TRUE(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)).empty());
        const auto& views = m_Scene->GetGameState().Views;
        EXPECT_EQ(views.GetColumn<i64>(G::kView, "RevenueToday")[0], guests.RevenueToday);
        EXPECT_EQ(views.GetColumn<u32>(G::kView, "Present")[0], G::CensusOf(guests).Present);
        EXPECT_EQ(views.GetColumn<u64>(G::kView, "DeclinedToday")[0], guests.DeclinedToday);

        // Above every budget: nobody comes.
        Apply(*m_Scene, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ G::Tuning::kBudgetMax + 1 });
        const u64 arrived = guests.ArrivedToday;
        RunUntil(*m_Scene, At(13));
        EXPECT_EQ(GuestsOf(*m_Scene).ArrivedToday, arrived);
    }

    // A world without guests publishes zero guests, so the HUD reads 0.
    TEST_F(KestrelGuests, AWorldWithoutGuestsPublishesNone)
    {
        StartWorld(*m_Scene);
        RunFrames(2);
        const auto& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(views.GetColumn<u32>(G::kView, "Present").size(), 1u);
        EXPECT_EQ(views.GetColumn<u32>(G::kView, "Present")[0], 0u);
        EXPECT_EQ(G::Find(*m_Scene), nullptr) << "publishing creates nothing";
    }

    // Saves round-trip the guests in every activity: the restored world has the
    // same digest and continues to the same state.
    TEST_F(KestrelGuests, SaveRestoresTheGuestsAndContinuesWithTheSameDigest)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut");
        RunUntil(*m_Scene, At(8));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });
        Arrivals(*m_Scene, 800);
        RunUntil(*m_Scene, At(13, 17));
        ASSERT_GT(G::CensusOf(GuestsOf(*m_Scene)).Resting, 0u);
        ASSERT_GT(G::SeatingOf(*m_Scene, hut)->Missed, 0u) << "in the middle of a full lunch";
        const auto census = G::CensusOf(GuestsOf(*m_Scene));
        ASSERT_GT(census.Skiing, 0u);
        ASSERT_GT(census.WithLifts, 0u);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        EXPECT_EQ(G::CensusOf(GuestsOf(*restored)).Present, census.Present);
        EXPECT_EQ(Seated(*restored, hut), Seated(*m_Scene, hut));
        EXPECT_EQ(G::SeatingOf(*restored, hut)->Missed, G::SeatingOf(*m_Scene, hut)->Missed);
        EXPECT_EQ(GuestsOf(*restored).Wakes.Num(), GuestsOf(*m_Scene).Wakes.Num() - 0) << "the wake heap is rebuilt";

        for (auto scene : { m_Scene, restored })
            RunUntil(*scene, At(15));
        EXPECT_NE(StateDigest::Compute(*restored), before);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    // A save from before guests (#1745) has no guest block, like one made in a
    // world that never had guests: it loads with no guests and takes arrivals after.
    TEST_F(KestrelGuests, ASaveFromBeforeGuestsLoadsWithNoGuestsAndTakesArrivalsAfter)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        RunUntil(*m_Scene, At(8));
        ASSERT_EQ(G::Find(*m_Scene), nullptr);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(G::Find(*restored), nullptr);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        Arrivals(*restored, 300);
        RunUntil(*restored, At(11));
        EXPECT_GT(GuestsOf(*restored).ArrivedToday, 0u);
        EXPECT_GT(GuestsOf(*restored).RidesToday, 0u);
    }

    // D-6: a guest block from another format, or one this module could not have
    // written, refuses the load with an error.
    TEST_F(KestrelGuests, AnOldOrInconsistentGuestSaveIsRefusedLoudly)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelGuestsComponent");
        ASSERT_NE(info, nullptr);
        KestrelGuestsComponent guests;
        guests.NextSerial = 3;
        guests.ArrivedToday = 2;
        guests.Sources.Add({ kHome, 500, 30, 40, 7 });
        G::Guest skier;
        skier.Id = L::kGuestRiderBit | 1;
        skier.Home = kHome;
        skier.Where = 301;
        skier.Destination = 10;
        skier.Since = 100;
        skier.WakeAt = 400;
        skier.Skill = 420;
        skier.Mood = 700;
        skier.StaminaSeconds = 9'000;
        skier.Act = G::Activity::Skiing;
        G::Guest queuing = skier;
        queuing.Id = L::kGuestRiderBit | 2;
        queuing.Where = 101;
        queuing.Destination = 0;
        queuing.WakeAt = 0;
        queuing.Act = G::Activity::WithLift;
        guests.Present.Add(skier);
        guests.Present.Add(queuing);
        const auto write = [&](KestrelGuestsComponent& component)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            info->SerializeSaveGame(writer, &component);
            return bytes;
        };
        const std::vector<u8> bytes = write(guests);
        {
            KestrelGuestsComponent loaded;
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &loaded);
            ASSERT_FALSE(reader.IsError());
            ASSERT_EQ(loaded.Present.Num(), 2);
            EXPECT_EQ(loaded.Present[1].Act, G::Activity::WithLift);
            EXPECT_EQ(loaded.Wakes.Num(), 1) << "only the skier waits on the clock";
            EXPECT_EQ(loaded.Occupancy.at(301), 1u);
            EXPECT_EQ(loaded.Sources[0].Credit, 7u);
        }
        u32 savedVersion = 0;
        std::memcpy(&savedVersion, bytes.data(), sizeof(u32));
        ASSERT_EQ(savedVersion, 7u) << "the format version leads the block";
        {
            KestrelGuestsComponent most = guests;
            most.Present[0].Day.Spent = G::Energy::kFull;
            most.Present[0].Day.Fatigue = 5 * kSecondsPerDay;
            const auto full = write(most);
            KestrelGuestsComponent again;
            FMemoryReader fullReader(full);
            info->SerializeSaveGame(fullReader, &again);
            ASSERT_FALSE(fullReader.IsError());
            EXPECT_EQ(again.Present[0].Day.Spent, G::Energy::kFull);
            EXPECT_EQ(again.Present[0].Day.Fatigue, 5 * kSecondsPerDay);
        }
        for (const u32 other : { 0u, 2u, 5u, 6u, 8u })
        {
            auto foreign = bytes;
            std::memcpy(foreign.data(), &other, sizeof(other));
            KestrelGuestsComponent loaded;
            FMemoryReader reader(foreign);
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << "format " << other << " is refused";
            EXPECT_TRUE(loaded.Present.IsEmpty()) << "and leaves nothing behind";
        }
        const auto refused = [&](auto&& corrupt, std::string_view what)
        {
            KestrelGuestsComponent broken = guests;
            corrupt(broken);
            const auto brokenBytes = write(broken);
            KestrelGuestsComponent loaded;
            FMemoryReader reader(brokenBytes);
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << what;
            EXPECT_TRUE(loaded.Present.IsEmpty()) << what;
        };
        refused([](KestrelGuestsComponent& broken)
                { broken.Day.DepartedMood = 1; }, "departed score without a departure");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.Standing = G::Halt::Count; }, "a reason to stand about that does not exist");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.QueueBreaks = G::Tuning::kQueueBreaks + 1; }, "more breaks than a guest takes");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.Spent = G::Energy::kFull + 1; }, "more strength used up than there is");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.Outside = 1; }, "a skier on a terrace");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.FullLooks = 1; }, "a full place without a time to look again");
        refused([](KestrelGuestsComponent& broken)
                { broken.FoodPlaces.Add({ 7, 3 }); }, "more guests without a seat than came");
        refused([](KestrelGuestsComponent& broken)
                { broken.Day.Complaints[0] = 1; }, "queue complaint without a complainant");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.Ate = 1; }, "a meal absent from the report");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Day.Ate = 2; }, "a meal flag other than 0 or 1");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[1].Day.Injured = 1; }, "a pending run recovery on a lift");
        refused([](KestrelGuestsComponent& broken)
                { broken.Day.FoodRevenue = 1; }, "food revenue without meals");
        refused([](KestrelGuestsComponent& broken)
                { std::swap(broken.Present[0], broken.Present[1]); }, "guests out of ID order");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Id = 1; }, "an ID without the guest rider bit");
        refused([](KestrelGuestsComponent& broken)
                { broken.NextSerial = 2; }, "an ID this world never gave");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Skill = 1'001; }, "a skill above the scale");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].WakeAt = 50; }, "a run that ends before it starts");
        refused([](KestrelGuestsComponent& broken)
                { broken.Present[0].Committed = 2; }, "a commitment flag other than 0 or 1");
        refused([](KestrelGuestsComponent& broken)
                { broken.Sources[0].Credit = G::Tuning::kArrivalWindowSeconds; }, "a whole visitor of unused arrival credit");
        refused([](KestrelGuestsComponent& broken)
                { broken.Sources[0].BeginnerPercent = 80; }, "a skill mix above 100 %");
    }

    // A seeded day is digest-deterministic: the same commands give the same
    // digest. Negative control: reseeding the guests' random domain alone gives
    // other choices, hence another digest, with the same arrivals counted.
    TEST_F(KestrelGuests, ASeededDayIsDigestDeterministic)
    {
        const auto day = [](Scene& scene, bool reseed)
        {
            StartWorld(scene);
            (void)ThreeLifts(scene);
            if (reseed)
                Apply(scene, Simulation::kReseedCommand, ReseedFutureUncertaintyCommand{ 1745, RngDomainBit(RngDomain::Guests), 0 });
            Arrivals(scene, 600);
            RunUntil(scene, At(17));
            return StateDigest::Compute(scene);
        };
        const auto first = day(*m_Scene, false);
        auto again = Scene::Create();
        again->SetRenderingEnabled(false);
        again->PinGameContent();
        EXPECT_EQ(day(*again, false), first);
        auto reseeded = Scene::Create();
        reseeded->SetRenderingEnabled(false);
        reseeded->PinGameContent();
        EXPECT_NE(day(*reseeded, true), first);
        EXPECT_EQ(GuestsOf(*reseeded).ArrivedToday + GuestsOf(*reseeded).DeclinedToday,
                  GuestsOf(*m_Scene).ArrivedToday + GuestsOf(*m_Scene).DeclinedToday)
            << "the arrivals are counted, not drawn";
    }

    // Negative control for the digest: one guest's changed want changes exactly
    // the Kestrel.Guests part, and nothing else.
    TEST_F(KestrelGuests, OneGuestsChangeIsSeenInTheGuestsSectionAlone)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        Arrivals(*m_Scene, 200);
        RunUntil(*m_Scene, At(9));
        ASSERT_GT(G::CensusOf(GuestsOf(*m_Scene)).Present, 0u);
        const auto before = StateDigest::ComputeParts(*m_Scene);
        auto& guests = *const_cast<KestrelGuestsComponent*>(G::Find(*m_Scene));
        guests.Present[0].Day.Hunger ^= 1;
        const auto after = StateDigest::ComputeParts(*m_Scene);
        ASSERT_EQ(before.size(), after.size());
        std::vector<std::string> changed;
        for (sizet i = 0; i < before.size(); ++i)
        {
            if (before[i].Value != after[i].Value)
                changed.push_back(before[i].Name);
        }
        EXPECT_EQ(changed, std::vector<std::string>{ "Kestrel.Guests" });
    }

    TEST_F(KestrelGuests, MalformedGuestCommandsAreRefusedWithTheirReason)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        ExpectRefused(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ 10, 100, 30, 30 }, "access node");
        ExpectRefused(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ 99, 100, 30, 30 }, "access node");
        ExpectRefused(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, 100, 60, 50 }, "100 %");
        ExpectRefused(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, G::kMaxVisitorsPerDay + 1, 0, 0 }, "visitors a day");
        ExpectRefused(*m_Scene, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ -1 }, "minor units");
        ExpectRefused(*m_Scene, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ G::kMaxDayPassPrice + 1 }, "minor units");
        // Zero visitors removes a source.
        Arrivals(*m_Scene, 100);
        ASSERT_EQ(GuestsOf(*m_Scene).Sources.Num(), 1);
        Arrivals(*m_Scene, 0);
        EXPECT_TRUE(GuestsOf(*m_Scene).Sources.IsEmpty());
    }

    // The #2015 seam (D-19): a rider a lift hands back as fallen is at the bottom
    // station and makes its own next choice there.
    TEST_F(KestrelGuests, AFallenRiderChoosesItsNextMoveAtTheBottomStation)
    {
        StartWorld(*m_Scene);
        (void)ThreeLifts(*m_Scene);
        Arrivals(*m_Scene, 300);
        RunUntil(*m_Scene, At(10));
        const auto& guests = GuestsOf(*m_Scene);
        const auto riding = std::ranges::find_if(guests.Present, [](const G::Guest& guest)
                                                 { return guest.Act == G::Activity::WithLift; });
        ASSERT_NE(riding, guests.Present.end());
        const u64 id = riding->Id;
        const u64 lift = riding->Where;
        // As #2015's surface-lift fall will: the lift lets go of the rider and hands it back.
        ASSERT_TRUE(L::Release(*m_Scene, lift, id)) << "the rider is in the live part of its lift's queue or line";
        auto& lifts = *const_cast<KestrelLiftsComponent*>(L::Find(*m_Scene));
        lifts.GuestHandoffs.Add(L::Handoff{ id, lift, Clock::Now(*m_Scene), L::HandoffKind::Fell });
        RunUntil(*m_Scene, At(10, 1));
        const G::Guest* fallen = G::FindGuest(GuestsOf(*m_Scene), id);
        ASSERT_NE(fallen, nullptr);
        EXPECT_NE(fallen->Act, G::Activity::Departed);
        EXPECT_TRUE(lifts.GuestHandoffs.IsEmpty()) << "the hand-off is taken in the tick";
        // It chose again from the bottom station: queuing (here or elsewhere) or skiing on.
        EXPECT_TRUE(fallen->Act == G::Activity::WithLift || fallen->Act == G::Activity::Skiing || fallen->Act == G::Activity::Deciding);
        ExpectConserved(*m_Scene);
    }

    namespace
    {
        Mountain TwoLiftAreas(Scene& scene)
        {
            Mountain mountain(scene);
            // Lift A: bottom 10 (200 m, 100 m) -> top 11 (200 m, 300 m), run 11 -> 10, kHome <-> 10.
            // Open hut at node 10 (200 m, 100 m).
            mountain.Node(10, 20'000, 10'000, N::NodeKind::LiftStation);
            mountain.Node(11, 20'000, 30'000, N::NodeKind::LiftStation);
            (void)mountain.Lift(301, 10, 11, "kestrel.lift.t_bar", 200);
            mountain.Run(209, kHome, 10, 30, 1);
            mountain.Run(210, 11, 10, 60, 1);
            mountain.Run(214, 10, kHome, 30, 1);
            // Lift B (the other side): bottom 20 (600 m, 100 m) -> top 21 (600 m, 300 m),
            // loop run 21 -> 20, connector 11 -> 20, and return run 21 -> 10.
            mountain.Node(20, 60'000, 10'000, N::NodeKind::LiftStation);
            mountain.Node(21, 60'000, 30'000, N::NodeKind::LiftStation);
            (void)mountain.Lift(302, 20, 21, "kestrel.lift.t_bar", 200);
            mountain.Run(211, 21, 20, 60, 1);
            mountain.Run(212, 11, 20, 90, 1);
            mountain.Run(213, 21, 10, 90, 1);
            return mountain;
        }
    } // namespace

    // Finding 6: hungry guests on another lift area must find an open hut they can reach by lift and piste.
    TEST_F(KestrelGuests, HungryGuestsReachAnOpenHutOnAnotherLiftAreaByLiftAndPiste)
    {
        StartWorld(*m_Scene);
        (void)TwoLiftAreas(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut", 200.0f, 100.0f);
        RunUntil(*m_Scene, At(9));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ hut });

        // Hungry guests standing at Lift B's bottom (node 20): no ski run leads from 20 to the hut at node 10;
        // they must ride Lift B (20 -> 21) and ski 21 -> 10.
        // So hungry that whoever sees no way to food there gives up and goes home.
        HungryVisitors(*m_Scene, 20, 20);
        for (auto& guest : G::Ensure(*m_Scene).Present)
            guest.Day.Hunger = G::Tuning::kHungry;
        RunUntil(*m_Scene, At(11, 30));

        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(guests.Day.Meals, 20u) << "all 20 hungry guests on Lift B should ride up and ski over to eat";
        EXPECT_EQ(guests.Day.Complaints[static_cast<u32>(G::Reason::Hunger)], 0u);
        EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Unhappy)], 0u);
        ExpectConserved(*m_Scene);
    }

    // Many are hungry at once, and nearly all of them take the way all know: nobody searches the network for it, nor for
    // a seat that no place has.
    TEST_F(KestrelGuests, ACrowdFindsTheHutBeyondALiftWithoutSearchingTheNetwork)
    {
        StartWorld(*m_Scene);
        (void)TwoLiftAreas(*m_Scene);
        const u64 hut = PlaceFood(*m_Scene, "kestrel.building.hut", 200.0f, 100.0f);
        RunUntil(*m_Scene, At(9));
        HungryVisitors(*m_Scene, 60, 20);
        RunUntil(*m_Scene, At(9, 1));
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(guests.Routing.Searches, 0u);
        for (const auto& guest : guests.Present)
        {
            EXPECT_EQ(guest.Act, G::Activity::WithLift);
            EXPECT_EQ(guest.Where, 302u);
        }

        auto full = Scene::Create();
        full->SetRenderingEnabled(false);
        full->PinGameContent();
        StartWorld(*full);
        (void)TwoLiftAreas(*full);
        ASSERT_EQ(PlaceFood(*full, "kestrel.building.hut", 200.0f, 100.0f), hut);
        RunUntil(*full, At(9));
        G::Ensure(*full).FoodPlaces.Add({ hut, 0, 0, 30, 40 }); // nobody gets up
        HungryVisitors(*full, 60, 20);
        RunUntil(*full, At(9, 1));
        EXPECT_EQ(GuestsOf(*full).Routing.Searches, 0u);
        EXPECT_EQ(G::SeatingOf(*full, hut)->Missed, 60u) << "each still counts as one who found no seat";
    }

    // A lift whose queue takes nobody more is no way to food: the other one is, though it takes longer.
    TEST_F(KestrelGuests, AHungryGuestPassesALiftWhoseQueueIsFull)
    {
        StartWorld(*m_Scene);
        Mountain mountain = TwoLiftAreas(*m_Scene);
        mountain.Node(22, 70'000, 40'000, N::NodeKind::LiftStation);
        (void)mountain.Lift(303, 20, 22, "kestrel.lift.t_bar", 400);
        mountain.Run(218, 22, 10, 200, 1);
        PlaceFood(*m_Scene, "kestrel.building.hut", 200.0f, 100.0f);
        RunUntil(*m_Scene, At(9));
        HungryVisitors(*m_Scene, 1, 20);
        auto& operated = L::Ensure(*m_Scene).Operated;
        L::Lift& nearer = *std::ranges::find(operated, 302u, &L::Lift::Id);
        nearer.Queue.Init(L::Rider{ 1, At(9), L::Skill::Beginner }, static_cast<i32>(L::kMaxQueue));
        nearer.Queued[static_cast<u32>(L::Skill::Beginner)] = L::kMaxQueue;
        RunUntil(*m_Scene, At(9, 1));
        EXPECT_EQ(GuestsOf(*m_Scene).Present[0].Where, 303u);
        EXPECT_EQ(nearer.TurnedAwayToday, 0u);
    }

    namespace
    {
        // One stop with a lift and a way home, and whoever is hungry there.
        u64 HutAtAStop(Scene& scene)
        {
            Mountain mountain(scene);
            mountain.Node(10, 20'000, 10'000, N::NodeKind::LiftStation);
            mountain.Node(11, 20'000, 30'000, N::NodeKind::LiftStation);
            (void)mountain.Lift(301, 10, 11, "kestrel.lift.t_bar", 200);
            mountain.Run(209, kHome, 10, 30, 1);
            mountain.Run(210, 11, 10, 60, 1);
            mountain.Run(214, 10, kHome, 30, 1);
            return PlaceFood(scene, "kestrel.building.hut", 200.0f, 100.0f);
        }
    } // namespace

    TEST_F(KestrelGuests, EachHutKnowsItsOwnMealsAndHowOftenGuestsComeBy)
    {
        StartWorld(*m_Scene);
        const u64 hut = HutAtAStop(*m_Scene);
        const u64 second = PlaceFood(*m_Scene, "kestrel.building.hut", 200.0f, 130.0f);
        RunUntil(*m_Scene, At(9));
        EXPECT_EQ(G::PassesNear(*m_Scene, 200.0f, 100.0f), 0u);
        HungryVisitors(*m_Scene, 100, 10);
        RunUntil(*m_Scene, At(12));

        const auto first = G::SeatingOf(*m_Scene, hut), other = G::SeatingOf(*m_Scene, second);
        ASSERT_TRUE(first && other);
        EXPECT_GE(first->Meals, 40u);
        EXPECT_GT(other->Meals, 0u) << "the terrace of the first is too small for all";
        EXPECT_EQ(first->Meals + other->Meals, GuestsOf(*m_Scene).Day.Meals);
        const u64 passes = G::PassesNear(*m_Scene, 200.0f, 100.0f);
        EXPECT_GT(passes, 0u) << "they come back down to the lift";
        EXPECT_EQ(G::PassesNear(*m_Scene, 2'000.0f, 2'000.0f), 0u);

        const auto digest = StateDigest::Compute(*m_Scene);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        EXPECT_EQ(StateDigest::Compute(*loaded), digest);
        EXPECT_EQ(G::SeatingOf(*loaded, hut)->Meals, first->Meals);
        EXPECT_EQ(G::PassesNear(*loaded, 200.0f, 100.0f), passes);

        // The next morning the day before still tells what the spot is worth.
        RunUntil(*m_Scene, 86'400 + At(8));
        EXPECT_EQ(G::SeatingOf(*m_Scene, hut)->Meals, 0u);
        EXPECT_GE(G::PassesNear(*m_Scene, 200.0f, 100.0f), passes);
    }

    TEST_F(KestrelGuests, AnExtendedHutSeatsThirtyMoreInsideAndKeepsWhoSitsThere)
    {
        StartWorld(*m_Scene);
        const u64 hut = HutAtAStop(*m_Scene);
        RunUntil(*m_Scene, At(9));
        HungryVisitors(*m_Scene, 110, 10);
        RunUntil(*m_Scene, At(9, 1));
        const auto before = G::SeatingOf(*m_Scene, hut);
        ASSERT_TRUE(before);
        EXPECT_EQ(before->Inside, 30u);
        EXPECT_EQ(before->InsideTaken, 30u);
        EXPECT_EQ(before->Meals, 70u);

        Apply(*m_Scene, C::kExtend, C::ObjectCommand{ hut });
        const auto after = G::SeatingOf(*m_Scene, hut);
        EXPECT_EQ(after->Inside, 60u);
        EXPECT_EQ(after->InsideTaken, 30u) << "nobody has to get up";
        EXPECT_EQ(after->Meals, 70u) << "and its day goes on";
        HungryVisitors(*m_Scene, 30, 10);
        RunUntil(*m_Scene, At(9, 2));
        EXPECT_EQ(G::SeatingOf(*m_Scene, hut)->InsideTaken, 60u);
        ExpectConserved(*m_Scene);
    }

    // The same hut, the same hungry guests, the same sunny day: once in the sun and once in the shadow of the mountain.
    TEST_F(KestrelGuests, AHutInTheSunServesMoreAndPleasesMoreThanOneInTheShade)
    {
        struct Result
        {
            u32 Meals = 0;
            i64 Mood = 0;
            u64 Stays = 0;
        };
        const auto lunch = [](bool shade)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartWorld(*scene, 60, 8 * 60 + 30, true);
            const u64 hut = HutAtAStop(*scene);
            RunUntil(*scene, At(11));
            auto& weather = *const_cast<KestrelWeatherComponent*>(Weather::Find(std::as_const(*scene)));
            weather.Today.Station.CloudFraction = 0.0f;
            weather.Today.Station.PrecipitationMm = 0.0f;
            weather.Today.Station.WindMetresPerSecond = 1.0f;
            weather.Today.Station.TemperatureC = 2.0f;
            weather.Today.Station.GustMetresPerSecond = 1.0f;
            weather.Today.Summit = weather.Today.Station;
            auto& guests = G::Ensure(*scene);
            (void)OneVisitor(*scene);
            RunUntil(*scene, At(11, 1));
            if (guests.Routing.Spots.Num() != 1)
            {
                ADD_FAILURE() << "the spot of the open hut is not known";
                return Result{};
            }
            guests.Routing.Spots[0].Spot = { shade ? ~0u : 0u, 50 };
            HungryVisitors(*scene, 110, 10);
            RunUntil(*scene, At(11, 2));
            Result result;
            result.Meals = G::SeatingOf(*scene, hut)->Meals;
            for (const auto& guest : guests.Present)
            {
                if (guest.Act != G::Activity::Resting)
                    continue;
                result.Mood += guest.Mood;
                result.Stays = std::max(result.Stays, guest.WakeAt - guest.Since);
            }
            return result;
        };
        const Result sun = lunch(false), shade = lunch(true);
        EXPECT_EQ(shade.Meals, 30u) << "only the seats inside";
        EXPECT_EQ(sun.Meals, 70u);
        EXPECT_GT(sun.Mood / sun.Meals, shade.Mood / shade.Meals);
        EXPECT_EQ(shade.Stays, G::Tuning::kBreak);
        EXPECT_EQ(sun.Stays, G::Tuning::kBreak + G::Tuning::kSunBreak + G::Tuning::kViewBreak / 2);
    }

    // ── How a resort of several lifts hangs together (playtest of 1 January 2027) ──

    // Two lifts whose valley stations stand beside each other, with no piste from one to the other: the
    // owner's resort had three such pairs, and the lifts on the far side carried nobody for two winters.
    TEST_F(KestrelGuests, GuestsWalkToTheLiftThatStartsBesideTheOneTheyAreAt)
    {
        const auto boarded = [](Scene& scene, i32 metresApart, u64* walks = nullptr)
        {
            StartWorld(scene);
            Mountain mountain(scene);
            mountain.Node(10, 20'000, 10'000);
            mountain.Node(11, 20'000, 90'000);
            mountain.Node(20, 20'000 + metresApart * 100, 10'000);
            mountain.Node(21, 60'000, 90'000);
            mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
            mountain.Lift(102, 20, 21, "kestrel.lift.double_chair");
            mountain.Run(210, kHome, 10, 60, 1);
            mountain.Run(250, 10, kHome, 60, 1);
            mountain.Run(310, 11, 10, 300, 1);
            mountain.Run(320, 21, 20, 300, 1);
            Arrivals(scene, 200);
            u64 across = 0;
            RunSampled(scene, At(12), [&]
                       { across += static_cast<u64>(std::ranges::count(GuestsOf(scene).Present, G::Errand::Across, &G::Guest::About)); });
            if (walks)
                *walks = across;
            RunUntil(scene, At(20));
            const auto& guests = GuestsOf(scene);
            EXPECT_EQ(guests.LeftToday[static_cast<u32>(G::Departure::Recovered)], 0u) << "nobody is stranded";
            ExpectConserved(scene);
            return L::FindLift(*L::Find(scene), 102)->BoardedToday;
        };
        u64 walks = 0;
        EXPECT_GT(boarded(*m_Scene, 40, &walks), 200u);
        EXPECT_GT(walks, 0u) << "they are seen walking";
        auto apart = Scene::Create();
        apart->SetRenderingEnabled(false);
        apart->PinGameContent();
        EXPECT_EQ(boarded(*apart, 90), 0u) << "too far to carry the skis";
    }

    // That a guest would rather ski ten minutes longer than carry the skis is a taste. A clock counts the minute the
    // way takes: who stands 40 m from the lift home twelve minutes before it closes gets home.
    TEST_F(KestrelGuests, TheClockCountsWhatAWayOnFootTakes)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(20, 24'000, 10'000);
        mountain.Node(21, 60'000, 90'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Lift(102, 20, 21, "kestrel.lift.double_chair");
        mountain.Run(210, kHome, 10, 60, 1);
        mountain.Run(250, 11, kHome, 300, 1);
        mountain.Run(320, 21, 20, 300, 1);
        const u64 close = Clock::ConfigOf(*Clock::Find(*m_Scene)).LiftsCloseSecond;
        RunUntil(*m_Scene, close - 12 * 60);
        auto& guest = OneVisitor(*m_Scene);
        guest.Where = 20;
        guest.Skill = 50;
        guest.Leaving = G::Departure::Closing;
        RunUntil(*m_Scene, close - 8 * 60);
        const auto& guests = GuestsOf(*m_Scene);
        EXPECT_EQ(guest.Act, G::Activity::WithLift) << "it walked over and rides home";
        EXPECT_EQ(guest.Where, 101u);
        EXPECT_EQ(guest.Leaving, G::Departure::Closing) << "nobody has to fetch it";

        const auto& routing = guests.Routing;
        const auto link = std::ranges::find_if(routing.FootLinks, [](const G::FootLink& way)
                                               { return way.From == 20 && way.To == 10; });
        ASSERT_NE(link, routing.FootLinks.end());
        EXPECT_LT(link->Seconds, 90u);
        const u32 here = G::NodeIndex(routing, 20), there = G::NodeIndex(routing, 10), home = G::HomeSlot(routing, G::NodeIndex(routing, kHome));
        for (u32 tier = 1; tier <= 3; ++tier)
            EXPECT_EQ(G::HomeSlackOf(routing, tier, home, here) - G::HomeSlackOf(routing, tier, home, there), link->Seconds) << "tier " << tier;
        const auto lift = std::ranges::find(routing.Lifts, 101u, &G::RoutingLift::Id);
        ASSERT_NE(lift, routing.Lifts.end());
        const auto index = static_cast<u32>(lift - routing.Lifts.begin());
        EXPECT_EQ(G::SkiToLift(routing, 1, index, here), link->Seconds + G::Tuning::kFootReluctance) << "the taste is what it weighs";
        EXPECT_EQ(G::FootToLift(routing, 1, index, here).Seconds, link->Seconds);
        EXPECT_EQ(G::FootToLift(routing, 1, index, here).Carried, 1u);
    }

    // Where people walk: not uphill like a wall, not through a house, not over the track of a T-bar.
    TEST_F(KestrelGuests, NobodyWalksUpAWallThroughAHouseOrAcrossATBar)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        // 20 is 40 m from 10 and a T-bar runs between 10 and 30; a run from 40, 30 m from 10, starts 200 m higher.
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(20, 24'000, 10'000);
        mountain.Node(21, 60'000, 90'000);
        mountain.Node(30, 16'000, 10'000);
        mountain.Node(31, 0, 90'000);
        mountain.Node(50, 18'000, 5'000);
        mountain.Node(51, 18'000, 60'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Lift(102, 20, 21, "kestrel.lift.double_chair");
        mountain.Lift(103, 30, 31, "kestrel.lift.double_chair");
        const auto joins = [&](N::Id from, N::Id to)
        {
            return std::ranges::any_of(G::FootLinksOf(*m_Scene, *N::Find(*m_Scene)), [&](const G::FootLink& link)
                                       { return link.From == from && link.To == to; });
        };
        EXPECT_TRUE(joins(10, 20));
        EXPECT_TRUE(joins(20, 10));
        EXPECT_TRUE(joins(10, 30));
        mountain.Lift(104, 50, 51, "kestrel.lift.t_bar");
        EXPECT_FALSE(joins(10, 30)) << "the T-bar's track lies between them";
        EXPECT_TRUE(joins(10, 20));

        mountain.Node(40, 20'000, 7'000, N::NodeKind::Junction);
        mountain.Run(340, 40, kHome, 60, 1); // its start lies 1,000 m high, the station on the flat ground
        EXPECT_FALSE(joins(10, 40)) << "too steep to climb on foot";

        // From the start of one piste to the next one: who walked there to find it closed meanwhile walks back.
        mountain.Node(60, 30'000, 60'000, N::NodeKind::Junction);
        mountain.Node(61, 33'000, 60'000, N::NodeKind::Junction);
        mountain.Run(360, 60, kHome, 60, 1);
        mountain.Run(361, 61, kHome, 60, 1);
        EXPECT_TRUE(joins(60, 61));
        EXPECT_TRUE(joins(61, 60));

        auto& site = m_Scene->GetEntityByUUID(UUID(kSiteId)).GetComponent<KestrelConstructionComponent>();
        C::Record house;
        house.Id = 999;
        house.Kind = C::Kind::Building;
        house.Center = { 220.0f, 0.0f, 100.0f };
        house.Size = { 8.0f, 5.0f, 12.0f };
        house.TargetHeight = 0.7f;
        site.Records.Add(house);
        EXPECT_FALSE(joins(10, 20)) << "the house stands between them";
    }

    // The ends are level with each other, and between them the ground was heaped up.
    TEST_F(KestrelGuests, NobodyWalksOverARidgeBetweenTwoStations)
    {
        // A height every 8 m, and 20 m more along x = 624 m.
        const auto file = FreshTempDir("foot-ridge") / "ridge.pgm";
        {
            constexpr u32 kAcross = 1'025;
            std::string samples(static_cast<sizet>(kAcross) * kAcross, '\0');
            for (u32 z = 0; z < kAcross; ++z)
                samples[static_cast<sizet>(z) * kAcross + 78] = '\x33';
            std::ofstream out(file, std::ios::binary);
            out << "P5\n1025 1025\n255\n"
                << samples;
        }
        const auto joins = [](Scene& scene, const std::filesystem::path& heights)
        {
            StartWorld(scene, 60, 8 * 60 + 30, false, true, heights);
            Mountain mountain(scene);
            mountain.Node(10, 60'000, 50'000);
            mountain.Node(11, 60'000, 90'000);
            mountain.Node(20, 65'000, 50'000);
            mountain.Node(21, 90'000, 90'000);
            mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
            mountain.Lift(102, 20, 21, "kestrel.lift.double_chair");
            const auto height = [&](f32 x)
            { return C::GroundHeight(scene, { x, 500.0f }).value_or(-1.0f); };
            EXPECT_NEAR(height(600.0f), height(650.0f), 0.01f);
            EXPECT_NEAR(height(624.0f) - height(600.0f), heights.empty() ? 0.0f : 20.0f, 0.1f);
            return std::ranges::any_of(G::FootLinksOf(scene, *N::Find(scene)), [](const G::FootLink& link)
                                       { return link.From == 10 && link.To == 20; });
        };
        EXPECT_TRUE(joins(*m_Scene, {}));
        auto ridged = Scene::Create();
        ridged->SetRenderingEnabled(false);
        ridged->PinGameContent();
        EXPECT_FALSE(joins(*ridged, file));
    }

    // Two stations can lie on the same point: who walks to one of them comes to that one.
    TEST_F(KestrelGuests, WhoWalksToOneOfTwoStationsOnOnePointComesToThatOne)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(20, 24'000, 10'000);
        for (const N::Id node : { N::Id{ 10 }, N::Id{ 12 }, N::Id{ 14 }, N::Id{ 16 } })
            mountain.Node(node, 20'000, 10'000);
        mountain.Run(250, 20, kHome, 60, 1);
        RunUntil(*m_Scene, At(10));
        for (const N::Id node : { N::Id{ 10 }, N::Id{ 12 }, N::Id{ 14 }, N::Id{ 16 } })
        {
            auto& guests = G::Ensure(*m_Scene);
            auto& guest = OneVisitor(*m_Scene);
            const u64 id = guest.Id;
            guest.Act = G::Activity::Walking;
            guest.About = G::Errand::Across;
            guest.Where = 20;
            guest.Destination = node;
            guest.Since = guest.WakeAt - 30;
            G::Recount(guests);
            RunUntil(*m_Scene, Clock::Now(*m_Scene) + 120);
            EXPECT_TRUE(std::ranges::any_of(guests.Passes, [&](const auto& pass)
                                            { return pass.Node == node; }))
                << node << " guest " << id;
        }
    }

    // Skiing is as quick as carrying the skis, with how little they like that counted in: they ski.
    TEST_F(KestrelGuests, NobodyCarriesTheSkisWhereSkiingIsAsGood)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(20, 24'000, 10'000);
        mountain.Node(21, 60'000, 90'000);
        mountain.Node(45, 40'000, 10'000, N::NodeKind::Junction);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Lift(102, 20, 21, "kestrel.lift.double_chair");
        mountain.Run(310, 11, 10, 300, 1);
        mountain.Run(250, 10, kHome, 60, 1);
        mountain.Run(210, kHome, 20, 60, 1);
        mountain.Run(320, 21, 20, 300, 1);
        const auto links = G::FootLinksOf(*m_Scene, *N::Find(*m_Scene));
        const auto link = std::ranges::find_if(links, [](const G::FootLink& way)
                                               { return way.From == 20 && way.To == 10; });
        ASSERT_NE(link, links.end());
        mountain.Run(401, 20, 45, 300, 1, 0, 1); // easy and crowded: not what an expert likes, but on skis
        mountain.Run(402, 45, 10, link->Seconds + G::Tuning::kFootReluctance - 300, 1);
        Arrivals(*m_Scene, 300, 0, 0);
        u64 carried = 0, skied = 0;
        RunSampled(*m_Scene, At(12), [&]
                   { carried += static_cast<u64>(std::ranges::count_if(GuestsOf(*m_Scene).Present, [](const G::Guest& guest)
                                                                       { return guest.About == G::Errand::Across && guest.Where == 20 && guest.Destination == 10; }));
                     skied += GuestsOf(*m_Scene).Occupancy.contains(401) ? GuestsOf(*m_Scene).Occupancy.at(401) : 0u; });
        EXPECT_EQ(carried, 0u) << skied << " on the piste instead";
        EXPECT_GT(skied, 0u);
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 101)->BoardedToday, 50u);
    }

    // A lift is worth what it leads to: from its top a piste goes on to another lift with the slopes the guest wants.
    TEST_F(KestrelGuests, ALiftIsWorthTheSlopesBehindTheNextOne)
    {
        // Two lifts that both serve a blue run; from the top of the first a piste leads on to a lift with a black one.
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(20, 60'000, 10'000);
        mountain.Node(21, 60'000, 90'000);
        mountain.Node(30, 20'000, 120'000);
        mountain.Node(31, 20'000, 190'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Lift(102, 20, 21, "kestrel.lift.double_chair");
        mountain.Lift(103, 30, 31, "kestrel.lift.double_chair");
        for (const N::Id bottom : { N::Id{ 10 }, N::Id{ 20 } })
        {
            mountain.Run(200 + bottom, kHome, bottom, 60, 1);
            mountain.Run(250 + bottom, bottom, kHome, 60, 1);
            mountain.Run(300 + bottom, bottom + 1, bottom, 300, 1);
        }
        mountain.Run(401, 11, 30, 120, 1);
        mountain.Run(402, 31, 30, 300, 3);
        mountain.Run(403, 30, 10, 240, 1);
        Arrivals(*m_Scene, 60, 0, 0); // few: a queue would weigh against the better lift
        std::set<u64> first, second;
        RunSampled(*m_Scene, At(11), [&]
                   {
            for (const auto& guest : GuestsOf(*m_Scene).Present)
            {
                if (guest.Rides == 0 && guest.Act == G::Activity::WithLift)
                    (guest.Where == 101 ? first : second).insert(guest.Id);
            } });
        RecordProperty("first_lift", std::format("{} and {}", first.size(), second.size()));
        EXPECT_GT(first.size(), 2 * second.size()) << first.size() << " take the lift that leads to the black run first, " << second.size() << " the one that leads nowhere";
        EXPECT_GT(L::FindLift(*L::Find(*m_Scene), 103)->BoardedToday, 60u);
        const auto& routing = GuestsOf(*m_Scene).Routing;
        const auto lift = std::ranges::find(routing.Lifts, 101u, &G::RoutingLift::Id);
        ASSERT_NE(lift, routing.Lifts.end());
        EXPECT_EQ(lift->Beyond[2][1], 0u);
        EXPECT_EQ(lift->Beyond[2][2], G::kUnreachable);
        EXPECT_GE(lift->Beyond[2][3], 120u + 30u) << "the way down to the next lift and its ride";
        EXPECT_LT(lift->Beyond[2][3], 1'000u);
    }

    // Two lifts beside each other and one of them is what everybody would like best: when its queue is long,
    // the others fill up too. In the owner's first resort 218 people stood for 15 minutes beside two empty lifts.
    TEST_F(KestrelGuests, ACrowdSpreadsOverTheLiftsItSees)
    {
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Node(20, 24'000, 10'000);
        mountain.Node(21, 60'000, 90'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.rope_tow");
        mountain.Lift(102, 20, 21, "kestrel.lift.rope_tow");
        mountain.Run(210, kHome, 10, 60, 1);
        mountain.Run(250, 10, kHome, 60, 1);
        mountain.Run(220, 10, 20, 20, 1);
        mountain.Run(230, 20, 10, 20, 1);
        mountain.Run(310, 11, 10, 300, 3);
        mountain.Run(320, 21, 20, 300, 2);
        Arrivals(*m_Scene, 900, 0, 0);
        u64 favourite = 0, other = 0, minutes = 0;
        RunUntil(*m_Scene, At(11));
        RunSampled(*m_Scene, At(13), [&]
                   {
            favourite += L::WaitEstimateSeconds(*m_Scene, *L::FindLift(*L::Find(*m_Scene), 101));
            other += L::WaitEstimateSeconds(*m_Scene, *L::FindLift(*L::Find(*m_Scene), 102));
            ++minutes; });
        RecordProperty("average_waits", std::format("{} s and {} s", favourite / minutes, other / minutes));
        EXPECT_GT(favourite, 3 * 60 * minutes) << "there is a crowd";
        EXPECT_LT(favourite, other + 2 * 60 * minutes) << favourite / minutes << " s at the favourite, " << other / minutes << " s at the lift beside it";
        ExpectConserved(*m_Scene);
    }

    // A fall is a matter of how far somebody skis: ten short runs are as dangerous as one that is as long.
    TEST_F(KestrelGuests, TenShortRunsAreAsDangerousAsOneLongOne)
    {
        u32 once = 0, often = 0;
        for (u32 roll = 0; roll < G::Tuning::kRiskScale; roll += 7)
        {
            once += G::Crashes(400, 2, Snow::Quality::Powder, 1'000, 2'000, roll) ? 1u : 0u;
            often += G::Crashes(400, 2, Snow::Quality::Powder, 1'000, 200, roll) ? 10u : 0u;
        }
        EXPECT_GT(once, 0u);
        EXPECT_NEAR(static_cast<f64>(often), once, 0.02 * once);

        // And the guests are asked about the length the piste has on the ground.
        StartWorld(*m_Scene);
        Mountain mountain(*m_Scene);
        mountain.Node(10, 20'000, 10'000);
        mountain.Node(11, 20'000, 90'000);
        mountain.Lift(101, 10, 11, "kestrel.lift.double_chair");
        mountain.Run(210, kHome, 10, 60, 1);
        mountain.Run(250, 10, kHome, 60, 1);
        mountain.Run(315, 11, 10, 300, 1);
        Arrivals(*m_Scene, 10);
        RunUntil(*m_Scene, At(9));
        const auto& segments = GuestsOf(*m_Scene).Routing.Segments;
        const auto run = std::ranges::find(segments, 315u, &G::RoutingSegment::Id);
        ASSERT_NE(run, segments.end());
        EXPECT_EQ(run->WholeMetres, 800u);
    }
} // namespace Kestrel::Tests
