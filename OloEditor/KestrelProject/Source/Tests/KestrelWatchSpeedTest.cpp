// OLO_TEST_LAYER: Functional
//
// The watch speed (#2182): one simulated second takes a real one, and people and
// lifts do not wait for the clock's 60 s tick. On First Descent's tow and piste,
// whose run is three segments on, so guests pass junctions, queue, ride and set
// off again: what the presentation sees coming is what the simulation then does,
// nobody jumps between two frames, an order shows at once, a loaded save looks the
// same, and none of it reaches the digest.

#include "OloEnginePCH.h"

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LookAhead.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace GC = GuestCrowd;

    namespace
    {
        constexpr f32 kFrame = 1.0f / 60.0f;
        constexpr u64 kQuiet = (8 * 60 + 32) * 60; // the lift has just opened
        constexpr u64 kBusy = (9 * 60 + 20) * 60;  // more guests than the tow carries

        void AdvanceClockTo(Scene& scene, u64 when)
        {
            if (Clock::Now(scene) >= when)
                return;
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }));
            for (u32 i = 0; i < 10'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ kFrame });
            ASSERT_EQ(Clock::Now(scene), when);
        }

        // The tow and its piste, open, with a steady stream of day visitors.
        struct Resort
        {
            Ref<Scene> World;
            u64 Tow = 0;    // the operated lift
            u64 Record = 0; // its construction record

            void Open(u64 when, u32 visitorsPerDay = 2'500)
            {
                ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(World));
                CoverWithSnow(*World); // the piste needs it to open (#2169)
                Clock::Find(*World)->StepBudgetMicroseconds = 0;
                const auto* site = Construction::Find(*World);
                const auto built = LiftTool::FindBuilt(*World, site->Records[0].Id);
                ASSERT_TRUE(built);
                Tow = built->Segment;
                Record = built->Record;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Construction::kTest, Construction::ObjectCommand{ Record }));
                const u64 ready = Clock::Now(*World) + site->TestDurationSeconds;
                ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*World, (ready + 59) / 60 * 60));
                for (const u64 object : { Record, site->Records[1].Id })
                    ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Construction::kOpen, Construction::ObjectCommand{ object }));
                // The test command takes only an access node; guests do arrive at a lift in the base area.
                auto& guests = Guests::Ensure(*World);
                guests.Sources.Add({ built->Bottom, visitorsPerDay, 40, 30, 0 });
                ++guests.Revision;
                ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*World, when));
                ASSERT_GT(Guests::CensusOf(*Guests::Find(*World)).Present, 5u);
            }

            void Watch()
            {
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*World, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            }
        };

        // Everybody's place in the world, by the guest's serial.
        std::map<u64, glm::vec3> Places(const Scene& scene, const std::array<std::span<const InstanceData>, GC::kMaxBodies>& bodies)
        {
            std::map<u64, glm::vec3> places;
            for (const auto& body : bodies)
            {
                for (const auto& member : body)
                {
                    if (member.StableID < GC::kAttendantIds)
                        places.emplace(member.StableID, scene.RebasedToAbsolute(glm::vec3(member.Transform[3])));
                }
            }
            return places;
        }

        // A guest's record, for a failure.
        std::string DoesWhat(const Scene& scene, u64 serial)
        {
            const auto* guest = Guests::FindGuest(*Guests::Find(scene), Lifts::kGuestRiderBit | serial);
            if (!guest)
                return std::format("guest {} is not there at {}", serial, Clock::Now(scene));
            return std::format("guest {} at {}: act {} errand {} stands {} leaving {} from {} to {} since {} until {} runs {} rides {} cold {} queue breaks {}", serial, Clock::Now(scene),
                               static_cast<u32>(guest->Act), static_cast<u32>(guest->About), static_cast<u32>(guest->Day.Standing), static_cast<u32>(guest->Leaving), guest->Where,
                               guest->Destination, guest->Since, guest->WakeAt, guest->Runs, guest->Rides, guest->Day.Cold, guest->Day.QueueBreaks);
        }

        auto Summary(const Guests::Guest& guest)
        {
            return std::tuple{ guest.Act, guest.Where, guest.Destination, guest.Target, guest.Since, guest.WakeAt, guest.Runs, guest.Rides, guest.Mood, guest.Budget };
        }

        auto Summary(const LookAhead::Act& act)
        {
            return std::tuple{ act.After.Id, act.At, act.After.Act, act.After.Where, act.After.WakeAt, act.From };
        }
    } // namespace

    // The heart of it: what is shown before the clock gets there is what it then does,
    // for every guest, one tick ahead and two; and looking changes nothing.
    TEST(KestrelWatchSpeed, WhatIsSeenComingIsWhatHappens)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(kQuiet));
        auto& scene = *resort.World;
        LookAhead::State ahead;
        std::vector<LookAhead::Act> second; // the acts foreseen for the tick after the next
        u32 acts = 0, joined = 0, arrived = 0;
        for (u32 minute = 0; minute < 40; ++minute)
        {
            SCOPED_TRACE(minute);
            const auto digest = StateDigest::Compute(scene);
            const u32 runs = ahead.Runs;
            LookAhead::Refresh(scene, ahead);
            LookAhead::Refresh(scene, ahead);
            EXPECT_EQ(ahead.Runs, runs + 1) << "once an instant, not once a frame";
            ASSERT_EQ(StateDigest::Compute(scene), digest) << "the world is only read";
            const u64 now = Clock::Now(scene);
            ASSERT_EQ(ahead.From, now);
            ASSERT_EQ(ahead.Until, now + 120);

            std::map<u64, Guests::Guest> expected;
            for (const auto& guest : Guests::Find(scene)->Present)
                expected.insert_or_assign(guest.Id, guest);
            std::vector<LookAhead::Act> first;
            std::vector<LookAhead::Act> later;
            for (const auto& act : ahead.Known())
            {
                (act.At < now + 60 ? first : later).push_back(act);
                if (act.At >= now + 60)
                    continue;
                arrived += expected.contains(act.After.Id) ? 0u : 1u;
                joined += act.After.Act == Guests::Activity::WithLift;
                expected.insert_or_assign(act.After.Id, act.After);
                ++acts;
            }
            if (minute > 0)
            {
                ASSERT_EQ(first.size(), second.size());
                for (sizet i = 0; i < first.size(); ++i)
                    EXPECT_EQ(Summary(first[i]), Summary(second[i])) << "foreseen two ticks ahead as well";
            }
            second = std::move(later);

            ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(scene, now + 60));
            for (const auto& guest : Guests::Find(scene)->Present)
            {
                // Handed back at the very second the tick ended: its first act is in the next.
                if (guest.Act == Guests::Activity::Deciding && guest.Since == now + 60)
                    continue;
                const auto known = expected.find(guest.Id);
                ASSERT_NE(known, expected.end()) << "guest " << guest.Id << " came unseen";
                EXPECT_EQ(Summary(guest), Summary(known->second)) << "guest " << guest.Id;
            }
        }
        EXPECT_GT(acts, 200u);
        EXPECT_GT(joined, 50u);
        EXPECT_GT(arrived, 50u);
    }

    // Acceptance: at the watch speed and 60 frames a second nobody moves more than
    // 0.3 m between two frames, from the run into the queue, onto the lift, off it and
    // down again, over three ticks. This is the mapping alone: nothing here holds
    // anybody back. And who skis on does not stop where one run meets the next.
    TEST(KestrelWatchSpeed, NobodyJumpsAndNobodyWaitsForTheTick)
    {
        for (const u64 when : { kQuiet, kBusy })
        {
            SCOPED_TRACE(when == kQuiet ? "quiet" : "busy");
            Resort resort;
            ASSERT_NO_FATAL_FAILURE(resort.Open(when));
            auto& scene = *resort.World;
            ASSERT_NO_FATAL_FAILURE(resort.Watch());
            GC::ProxyWorld world;
            world.Watching = true;
            world.Cableways.Joining = &world.Ahead.Joining;
            world.Cableways.ForecastSeconds = 65.0;
            std::array<GC::BodyClips, GC::kMaxBodies> clips{};
            for (auto& body : clips)
                body.Duration.fill(1.0f);
            GC::Frame previous, frame;
            std::map<u64, glm::vec3> before;
            std::map<u64, f32> pace; // the last frame's step
            u32 jumps = 0, onward = 0, stopped = 0, boarded = 0;
            f32 widest = 0.0f;
            const u64 from = Clock::Now(scene);
            for (u32 i = 0; i < 3 * 60 * 60; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ kFrame });
                const f64 now = GC::PresentationSeconds(scene);
                LookAhead::Refresh(scene, world.Ahead);
                LiftVisuals::Present(scene, world.Cableways, now, false);
                GC::Refresh(scene, world);
                (void)GC::BuildMembers(scene, world, now, 0.0f, clips, previous, frame);
                std::array<std::span<const InstanceData>, GC::kMaxBodies> bodies;
                for (u32 body = 0; body < GC::kMaxBodies; ++body)
                    bodies[body] = { frame.Members[body].GetData(), static_cast<sizet>(frame.Members[body].Num()) };
                auto places = Places(scene, bodies);
                for (const auto& [id, at] : places)
                {
                    const auto last = before.find(id);
                    if (last == before.end())
                        continue;
                    const f32 step = glm::distance(at, last->second);
                    pace[id] = step;
                    widest = std::max(widest, step);
                    if (step >= 0.3f && ++jumps < 20)
                    {
                        const auto* guest = Guests::FindGuest(*Guests::Find(scene), Lifts::kGuestRiderBit | id);
                        ADD_FAILURE() << "guest " << id << " moves " << step << " m at " << now - static_cast<f64>(from) << " s"
                                      << (guest ? std::format(" (as the clock has it: activity {}, place {}, since {} s, until {} s)", static_cast<u32>(guest->Act), guest->Where,
                                                              static_cast<f64>(guest->Since) - static_cast<f64>(from), static_cast<f64>(guest->WakeAt) - static_cast<f64>(from))
                                                : std::string(" (not there by the clock)"));
                    }
                }
                // The frame in which somebody passes a junction, or joins the queue.
                for (const auto& act : world.Ahead.Known())
                {
                    if (static_cast<f64>(act.At) > now || static_cast<f64>(act.At) <= now - kFrame || act.From != LookAhead::Came::Run)
                        continue;
                    const u64 id = act.After.Id & ~Lifts::kGuestRiderBit;
                    boarded += act.After.Act == Guests::Activity::WithLift;
                    // Over a run of a second beside a station it stands.
                    if (act.After.Act != Guests::Activity::Skiing || !pace.contains(id) || act.By.Rest != 0 || act.By.OffLift != 0)
                        continue;
                    // Whoever stops for breath beside the run stands there, and starts from there (#2358).
                    if (act.After.Day.Standing == Guests::Halt::Breather || act.After.Day.Standing == Guests::Halt::AfterBreather)
                        continue;
                    ++onward;
                    stopped += pace[id] < 0.02f;
                }
                before = std::move(places);
                std::swap(previous, frame);
            }
            EXPECT_EQ(Clock::Now(scene), from + 3 * 60) << "a second is a second";
            EXPECT_EQ(jumps, 0u);
            EXPECT_GT(widest, 0.05f) << "control: they do move";
            EXPECT_LT(widest, GC::kWatchMetresPerSecond * kFrame) << "slower than anybody is ever held back to";
            EXPECT_GT(onward, 5u);
            EXPECT_EQ(stopped, 0u) << "of " << onward << " who ski on";
            // Fewer come by in the quiet minutes since guests stop at the top (#2293).
            EXPECT_GT(boarded, when == kQuiet ? 2u : 5u);
        }
    }

    // At speed 1 a tick takes six real seconds (#2283): nobody waits for its end there either.
    // From speed 2 on the crowd stays as it was.
    TEST(KestrelWatchSpeed, SpeedOneLooksAheadTooAndTheFasterSpeedsDoNot)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(kBusy));
        auto& scene = *resort.World;
        const auto& clock = *Clock::Find(scene);
        for (const u32 speed : { 1u, 2u, 3u, 5u, Clock::kWatchSpeed })
        {
            SCOPED_TRACE(speed);
            const bool ahead = speed == 1 || speed == Clock::kWatchSpeed;
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 }));
            EXPECT_EQ(Clock::LooksAhead(clock), ahead);
            const u32 runs = GC::LookAheadRuns(scene);
            const u64 from = Clock::Now(scene);
            // Half a second a frame: at speed 1 a dozen frames a tick.
            for (u32 i = 0; i < 26; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ 0.5f });
                GC::Present(scene, 0.5f, false);
            }
            const auto ticks = static_cast<u32>((Clock::Now(scene) - from) / 60);
            const u32 looked = GC::LookAheadRuns(scene) - runs;
            if (ahead)
            {
                EXPECT_GE(looked, 1u);
                EXPECT_LE(looked, ticks + 2) << "once a tick, not once a frame";
            }
            else
            {
                EXPECT_EQ(looked, 0u);
            }
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
            EXPECT_EQ(Clock::LooksAhead(clock), ahead) << "a pause shows the same";
        }
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 }));
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(scene) + 7'200, 0, 1 }));
        EXPECT_FALSE(Clock::LooksAhead(clock)) << "an advance is not watched";
    }

    // What a look costs: once in six real seconds at speed 1, once a minute at the watch speed.
    // A measurement for a Release build on a quiet computer, not a check.
    TEST(KestrelWatchSpeed, TheCostOfALook)
    {
        if (!Env::IsTruthy("OLO_KESTREL_LOOK_COST"))
            GTEST_SKIP() << "Set OLO_KESTREL_LOOK_COST=1 to time a look ahead beside a tick";
        const auto time = [](const char* name, Scene& scene)
        {
            const u32 guests = static_cast<u32>(Guests::CensusOf(*Guests::Find(scene)).Present);
            std::vector<f64> looks, ticks;
            const auto milliseconds = [](std::vector<f64>& into, const auto& work)
            {
                const auto begin = std::chrono::steady_clock::now();
                work();
                into.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count());
            };
            for (u32 i = 0; i < 30; ++i)
            {
                LookAhead::State state;
                milliseconds(looks, [&]
                             { LookAhead::Refresh(scene, state); });
                const u64 next = Clock::Now(scene) + 60;
                milliseconds(ticks, [&]
                             { AdvanceClockTo(scene, next); });
            }
            std::ranges::sort(looks);
            std::ranges::sort(ticks);
            std::cout << std::format("[LookAhead] {}, {} guests: a look median {:.2f} ms, most {:.2f} ms; a tick with its frames {:.2f} ms\n", name, guests, looks[15],
                                     looks.back(), ticks[15]);
        };
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(12 * 3'600));
        time("one lift at noon", *resort.World);
        auto busy = Stress::BusyWorld(1);
        Clock::Find(*busy)->StepBudgetMicroseconds = 0;
        time("the stress mountain", *busy);
    }

    // #2191: with nobody waiting the next carrier is the guest's own. It is seen to take it, not
    // to stand there until the tick ends, and it is the carrier the simulation then gives it.
    TEST(KestrelWatchSpeed, AGuestAtAnEmptyLiftIsSeenToTakeTheNextCarrier)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(9 * 60 * 60, 120)); // half of what the tow carries
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Lifts::kSetLoadingDisruptionCommand, Lifts::LoadingDisruptionCommand{ 0, 0 }));
        ASSERT_NO_FATAL_FAILURE(resort.Watch());
        GC::ProxyWorld world;
        world.Watching = true;
        world.Cableways.Joining = &world.Ahead.Joining;
        world.Cableways.ForecastSeconds = 65.0;
        std::map<u64, u64> joined;                             // the second of the last act, for those with the lift
        std::map<std::pair<u64, u64>, std::pair<f64, u64>> on; // guest and that second: when first seen on a carrier, and its arrival
        for (u32 i = 0; i < 6 * 60 * 60; ++i)
        {
            const u64 tick = Clock::Now(scene);
            scene.OnUpdateRuntime(Timestep{ kFrame });
            if (Clock::Now(scene) != tick)
            {
                const auto* tow = Lifts::FindLift(*Lifts::Find(scene), resort.Tow);
                const u64 ride = *Lifts::RideSecondsOf(scene, *tow);
                for (i32 k = static_cast<i32>(tow->LineHead); k < tow->Line.Num(); ++k)
                {
                    const auto& rider = tow->Line[k];
                    const u64 since = Guests::FindGuest(*Guests::Find(scene), rider.Id)->Since;
                    if (const auto seen = on.find({ rider.Id, since }); seen != on.end())
                        EXPECT_EQ(seen->second.second, rider.Since) << "guest " << (rider.Id & ~Lifts::kGuestRiderBit) << " is on another carrier";
                    else if (joined.contains(rider.Id) && rider.Since - ride + 1 < Clock::Now(scene)) // later: between two pictures
                        ADD_FAILURE() << "guest " << (rider.Id & ~Lifts::kGuestRiderBit) << " boarded unseen";
                }
            }
            if (i % 6 != 0)
                continue;
            const f64 now = GC::PresentationSeconds(scene);
            LookAhead::Refresh(scene, world.Ahead);
            LiftVisuals::Present(scene, world.Cableways, now, false);
            GC::Refresh(scene, world);
            for (const auto& act : world.Ahead.Known())
            {
                if (static_cast<f64>(act.At) > now)
                    continue;
                if (act.After.Act == Guests::Activity::WithLift)
                    joined[act.After.Id] = act.At;
                else
                    joined.erase(act.After.Id);
            }
            for (const auto& [id, since] : joined)
            {
                const auto pose = world.Cableways.Riders.find(id);
                if (pose != world.Cableways.Riders.end() && pose->second.Delivery > static_cast<f64>(since))
                    on.try_emplace({ id, since }, now, static_cast<u64>(std::llround(pose->second.Delivery)));
            }
        }
        const f64 interval = world.Cableways.Lines.at(resort.Record).Machine.IntervalMs * 0.001;
        u32 inTheTick = 0;
        f64 waited = 0.0;
        for (const auto& [who, seen] : on)
        {
            waited += seen.first - static_cast<f64>(who.second);
            inTheTick += static_cast<u64>(seen.first) / 60 == who.second / 60;
        }
        ASSERT_GT(on.size(), 15u);
        EXPECT_GT(inTheTick, on.size() / 2);
        EXPECT_LT(waited / static_cast<f64>(on.size()), 2.0 * interval) << "half full, so a short queue at most";
    }

    // What the player orders shows in the next frame, though the simulation acts on it
    // at its next tick; the ticks ahead are run again with it. People then go to where
    // the order has them, none faster than the acceptance allows. And the outcome is
    // the one of the same order in a world nobody looked at.
    TEST(KestrelWatchSpeed, AnOrderShowsAtOnceAndTheDigestDoesNotSeeTheWatching)
    {
        Resort watched, unseen;
        ASSERT_NO_FATAL_FAILURE(watched.Open(kBusy));
        ASSERT_NO_FATAL_FAILURE(unseen.Open(kBusy));
        auto& scene = *watched.World;
        ASSERT_EQ(StateDigest::Compute(scene), StateDigest::Compute(*unseen.World));
        const auto* tow = Lifts::FindLift(*Lifts::Find(scene), watched.Tow);
        ASSERT_GT(tow->QueueLength(), 10u);
        std::vector<u64> waiting;
        for (u32 i = 4; i < 10; ++i)
            waiting.push_back(tow->Queue[static_cast<i32>(tow->QueueHead + i)].Id & ~Lifts::kGuestRiderBit);
        const auto drawn = [&](const std::map<u64, glm::vec3>& places)
        { return std::ranges::count_if(waiting, [&](u64 id)
                                       { return places.contains(id); }); };

        ASSERT_NO_FATAL_FAILURE(watched.Watch());
        std::map<u64, glm::vec3> before;
        f64 then = GC::PresentationSeconds(scene);
        const auto run = [&](u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ kFrame });
                GC::Present(scene, kFrame, false);
                // An order takes a moment of its own between two frames.
                const f64 passed = GC::PresentationSeconds(scene) - std::exchange(then, GC::PresentationSeconds(scene));
                const f32 most = GC::kWatchMetresPerSecond * static_cast<f32>(std::max<f64>(passed, kFrame)) + 0.03f; // and a step aside for somebody
                auto places = Places(scene, GC::Members(scene));
                for (const auto& [id, at] : places)
                {
                    if (const auto last = before.find(id); last != before.end())
                        ASSERT_LT(glm::distance(at, last->second), most) << "guest " << id << ", frame " << i;
                }
                before = std::move(places);
            }
        };
        ASSERT_NO_FATAL_FAILURE(run(2 * 60));
        ASSERT_EQ(drawn(before), std::ssize(waiting));
        const u32 looked = GC::LookAheadRuns(scene);
        const u64 instant = Clock::Now(scene);
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kSetClosures, Construction::ClosuresCommand{ watched.Record, Construction::Safety }));
        ASSERT_NO_FATAL_FAILURE(run(1));
        EXPECT_EQ(Clock::Now(scene), instant) << "still inside the same tick";
        EXPECT_EQ(GC::LookAheadRuns(scene), looked + 1);
        EXPECT_EQ(drawn(before), std::ssize(waiting)) << "turned away, they set off home on foot: nobody vanishes (#2209)";
        ASSERT_NO_FATAL_FAILURE(run(50));
        EXPECT_EQ(Clock::Now(scene), instant);
        // Not by how far they went: each takes the skis off first, and some stood beside the place for that.
        for (const u64 id : waiting)
        {
            const auto* shown = GC::GuestShown(scene, Lifts::kGuestRiderBit | id);
            EXPECT_TRUE(shown && shown->Act == Guests::Activity::Walking && shown->About == Guests::Errand::Home)
                << "on the way home at once, not at the end of the minute: " << DoesWhat(scene, id);
        }
        ASSERT_NO_FATAL_FAILURE(run(2 * 60 * 60 - 50));
        for (const u64 id : waiting)
        {
            const auto* guest = Guests::FindGuest(*Guests::Find(scene), Lifts::kGuestRiderBit | id);
            EXPECT_TRUE(!guest || (guest->Act != Guests::Activity::WithLift && guest->Leaving != Guests::Departure::None)) << "guest " << id;
        }

        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*unseen.World, instant));
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*unseen.World, Construction::kSetClosures, Construction::ClosuresCommand{ unseen.Record, Construction::Safety }));
        const u64 end = Clock::Now(scene);
        ASSERT_GT(end, instant);
        ASSERT_NO_FATAL_FAILURE(AdvanceClockTo(*unseen.World, end));
        EXPECT_EQ(StateDigest::Compute(scene), StateDigest::Compute(*unseen.World));
    }

    // An order can leave somebody metres from where it should be now, and it walks there. A
    // pause stops that as well: nobody moves until the clock does, also when the next order
    // is given in the pause.
    TEST(KestrelWatchSpeed, NobodyMovesInAPauseWhateverIsOrdered)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(kBusy));
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(resort.Watch());
        const auto run = [&](u32 frames, const auto& check)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ kFrame });
                GC::Present(scene, kFrame, false);
                ASSERT_NO_FATAL_FAILURE(check(i));
            }
        };
        const auto pause = [&](bool on)
        { return SetSimulationSpeedCommand{ on ? 0u : Clock::kWatchSpeed, 0 }; };
        ASSERT_NO_FATAL_FAILURE(run(60, [](u32) {}));
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, pause(true)));
        GC::Present(scene, kFrame, false);

        // Somebody well back in the queue is five metres from its place, as after an order.
        const auto* tow = Lifts::FindLift(*Lifts::Find(scene), resort.Tow);
        ASSERT_GT(tow->QueueLength(), 10u);
        const u64 astray = tow->Queue[static_cast<i32>(tow->QueueHead + 8)].Id & ~Lifts::kGuestRiderBit;
        const glm::vec3 home = Places(scene, GC::Members(scene)).at(astray);
        for (const auto entity : scene.GetAllEntitiesWith<InstancedMeshComponent>())
        {
            auto& instances = Entity{ entity, &scene }.GetComponent<InstancedMeshComponent>().Instances;
            for (const auto& body : GC::Members(scene))
            {
                for (i32 i = 0; !body.empty() && body.data() == instances.GetData() && i < instances.Num(); ++i)
                {
                    if (instances[i].StableID == astray)
                        instances[i].Transform[3].x += 5.0f;
                }
            }
        }
        auto held = Places(scene, GC::Members(scene));
        ASSERT_NEAR(glm::distance(held.at(astray), home), 5.0f, 1e-3f);
        const auto still = [&](u32 frame)
        {
            for (const auto& [id, at] : Places(scene, GC::Members(scene)))
            {
                if (const auto last = held.find(id); last != held.end())
                    ASSERT_LT(glm::distance(at, last->second), 1e-4f) << "guest " << id << ", frame " << frame << " of the pause";
            }
        };
        ASSERT_NO_FATAL_FAILURE(run(60, still));

        // The clock runs again: it walks over, no faster than anybody may.
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, pause(false)));
        auto before = held;
        ASSERT_NO_FATAL_FAILURE(run(60, [&](u32 frame)
                                    {
            auto places = Places(scene, GC::Members(scene));
            for (const auto& [id, at] : places)
            {
                if (const auto last = before.find(id); last != before.end())
                    ASSERT_LT(glm::distance(at, last->second), 0.3f) << "guest " << id << ", frame " << frame;
            }
            before = std::move(places); }));
        EXPECT_LT(glm::distance(before.at(astray), home), 2.0f) << "control: it was held back by the pause alone";

        // An order given in a pause shows, but moves nobody.
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, pause(true)));
        GC::Present(scene, kFrame, false);
        held = Places(scene, GC::Members(scene));
        const u32 looked = GC::LookAheadRuns(scene);
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kSetClosures, Construction::ClosuresCommand{ resort.Record, Construction::Safety }));
        ASSERT_NO_FATAL_FAILURE(run(60, still));
        EXPECT_EQ(GC::LookAheadRuns(scene), looked + 1) << "the order was seen";
        EXPECT_TRUE(Places(scene, GC::Members(scene)).contains(astray)) << "turned away, it sets off on foot when the clock runs (#2209)";
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, pause(false)));
        ASSERT_NO_FATAL_FAILURE(run(120, [](u32) {}));
        const auto after = Places(scene, GC::Members(scene));
        ASSERT_TRUE(after.contains(astray));
        EXPECT_GT(glm::distance(after.at(astray), held.at(astray)), 1.0f) << "and does";
    }

    // A standing clock looks ahead once and never again, however many frames pass: the ticks
    // ahead are run on a copy of the whole world (#2281). Nor does it at a faster speed, or
    // in a pause of one.
    TEST(KestrelWatchSpeed, AStandingClockLooksAheadOnce)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(kBusy));
        auto& scene = *resort.World;
        const auto looksIn = [&](u32 speed, u32 frames)
        {
            EXPECT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 }));
            GC::Present(scene, kFrame, false);
            const u32 looked = GC::LookAheadRuns(scene);
            for (u32 i = 0; i < frames; ++i)
            {
                // A slow frame: four steps to catch up, then one picture.
                scene.OnUpdateRuntimeFixed(Timestep{ 4.0f * kFrame + 1e-4f }, kFrame);
                GC::Present(scene, 4.0f * kFrame, false);
            }
            return GC::LookAheadRuns(scene) - looked;
        };
        ASSERT_NO_FATAL_FAILURE(resort.Watch());
        GC::Present(scene, kFrame, false);
        ASSERT_GE(GC::LookAheadRuns(scene), 1u) << "control: the watch speed looks ahead";
        EXPECT_EQ(looksIn(0, 600), 0u) << "paused out of the watch speed";
        EXPECT_EQ(looksIn(2, 600), 0u) << "at speed 2";
        EXPECT_EQ(looksIn(0, 600), 0u) << "paused out of speed 2";
    }

    // A game saved while it is watched, in the middle of a tick, comes back at the watch
    // speed and with everybody where they were.
    TEST(KestrelWatchSpeed, ASaveInsideATickComesBackAsItWas)
    {
        Resort resort;
        ASSERT_NO_FATAL_FAILURE(resort.Open(kBusy));
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(resort.Watch());
        for (u32 i = 0; i < 90 * 60; ++i)
        {
            scene.OnUpdateRuntime(Timestep{ kFrame });
            if (i % 60 == 0)
                GC::Present(scene, 1.0f, false);
        }
        // Pausing keeps the picture as well: it is still the watched one.
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
        EXPECT_TRUE(Clock::IsWatching(*Clock::Find(scene)));
        ASSERT_GT(Clock::Find(scene)->Pacing.OwedMicroseconds, 20'000'000u);

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(scene)));
        const auto& pacing = Clock::Find(*restored)->Pacing;
        EXPECT_EQ(pacing.LastRunningSpeed, Clock::kWatchSpeed) << "resuming goes back to watching";
        EXPECT_EQ(pacing.OwedMicroseconds, Clock::Find(scene)->Pacing.OwedMicroseconds);
        GC::Present(scene, 1.0f, false);
        GC::Present(*restored, 0.0f, false);
        const auto here = Places(scene, GC::Members(scene));
        const auto there = Places(*restored, GC::Members(*restored));
        ASSERT_EQ(here.size(), there.size());
        ASSERT_GT(here.size(), 100u);
        u32 apart = 0, atTheStop = 0;
        for (const auto& [id, at] : here)
        {
            ASSERT_TRUE(there.contains(id));
            // Places at the coach stop are given out in the order people were seen to come (#2209), which no save
            // knows: after a load they stand elsewhere at the stop.
            const auto* guest = Guests::FindGuest(*Guests::Find(scene), Lifts::kGuestRiderBit | id);
            if (guest && (guest->About == Guests::Errand::Home || guest->About == Guests::Errand::Coach))
            {
                ++atTheStop;
                EXPECT_LT(glm::distance(at, there.at(id)), 2.0f * Arrival::kStopReach) << DoesWhat(scene, id);
                continue;
            }
            // Nor who came to whom at the top of a lift (#2358): after a load they stand in other company there, beside
            // the same start of the run.
            if (guest && guest->Act == Guests::Activity::Deciding && guest->Day.Standing != Guests::Halt::None && glm::distance(at, there.at(id)) > 0.05f)
            {
                ++atTheStop;
                EXPECT_LT(glm::distance(at, there.at(id)), 45.0f) << DoesWhat(scene, id);
                continue;
            }
            if (glm::distance(at, there.at(id)) > 0.05f)
            {
                ++apart;
                const glm::vec3& now = there.at(id);
                ADD_FAILURE() << std::format("at {:.1f} {:.1f} {:.1f}, after the load {:.1f} {:.1f} {:.1f}: ", at.x, at.y, at.z, now.x, now.y, now.z) << DoesWhat(scene, id);
            }
        }
        EXPECT_EQ(apart, 0u) << "of " << here.size();
        EXPECT_LT(atTheStop, here.size() / 10) << "control: nearly everybody is compared";
    }

    // Day visitors who come in at the end of a tick are still on their way to the queue when
    // it is saved. The save does not say how they came; that they have not skied yet does.
    TEST(KestrelWatchSpeed, WhoHasJustArrivedIsStillOnItsWayToTheQueueAfterALoad)
    {
        Resort resort;
        // While newcomers still join the queue: later it is longer than most of them wait (#2293).
        ASSERT_NO_FATAL_FAILURE(resort.Open(kQuiet + 10 * 60));
        auto& scene = *resort.World;
        ASSERT_NO_FATAL_FAILURE(resort.Watch());
        u32 arrivals = 0, onTheirWay = 0;
        for (u32 minute = 0; minute < 15; ++minute)
        {
            const u64 next = Clock::Now(scene) + 60;
            for (u32 i = 0; i < 120 && Clock::Now(scene) < next; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ 0.5f });
                GC::Present(scene, 0.5f, false);
            }
            ASSERT_EQ(Clock::Now(scene), next);
            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(scene)));
            GC::Present(*restored, 0.0f, false);
            const auto here = Places(scene, GC::Members(scene));
            const auto there = Places(*restored, GC::Members(*restored));
            std::vector<u64> fresh;
            for (const auto& guest : Guests::Find(scene)->Present)
            {
                const u64 id = guest.Id & ~Lifts::kGuestRiderBit;
                if (guest.Act != Guests::Activity::WithLift || guest.Runs != 0 || guest.Rides != 0 || guest.Since + 5 <= next || !here.contains(id))
                    continue;
                ++arrivals;
                fresh.push_back(id);
                ASSERT_TRUE(there.contains(id));
                EXPECT_LT(glm::distance(here.at(id), there.at(id)), 0.05f) << "guest " << id << ", in the queue since " << next - guest.Since << " s";
            }
            for (u32 i = 0; i < 16; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ 0.5f });
                GC::Present(scene, 0.5f, false);
            }
            const auto later = Places(scene, GC::Members(scene));
            for (const u64 id : fresh)
                onTheirWay += later.contains(id) && glm::distance(later.at(id), here.at(id)) > 1.0f;
        }
        EXPECT_GT(arrivals, 2u);
        EXPECT_GT(onTheirWay, 0u) << "control: they were still on their way when it was saved";
    }

    TEST(KestrelWatchSpeed, LiftTestProgressFillsAtEverySpeedWhenPausedAndAfterLoading)
    {
        Ref<Scene> world;
        ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(world));
        Clock::Find(*world)->StepBudgetMicroseconds = 0;
        const auto* site = Construction::Find(*world);
        ASSERT_NE(site, nullptr);
        ASSERT_EQ(site->TestDurationSeconds, 60u);
        const u64 record = site->Records[0].Id;

        ASSERT_NO_FATAL_FAILURE(ApplyNow(*world, Construction::kTest, Construction::ObjectCommand{ record }));
        EXPECT_NEAR(World::TestProgress(*world, record), 0.0f, 0.01f);

        // At Watch speed (1 sim s / real s), 30 real seconds is halfway through the 60 s test.
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*world, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
        for (int i = 0; i < 30; ++i)
            world->OnUpdateRuntime(Timestep{ 1.0f });
        const f32 halfWatch = World::TestProgress(*world, record);
        EXPECT_GT(halfWatch, 0.45f) << "bar must fill during watch speed even within a 60 s tick";
        EXPECT_LT(halfWatch, 0.55f);

        // Paused: progress holds its value.
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*world, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
        for (int i = 0; i < 5; ++i)
            world->OnUpdateRuntime(Timestep{ 1.0f });
        EXPECT_NEAR(World::TestProgress(*world, record), halfWatch, 0.01f) << "paused holds progress";

        // Save and load mid-test: progress survives intact.
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(*world)));
        EXPECT_NEAR(World::TestProgress(*restored, record), halfWatch, 0.01f) << "save/load preserves progress";

        // Resume at speed 1 (10 sim s / real s): 1.5 real seconds adds 15 sim seconds -> ~0.75.
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*restored, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 }));
        for (int i = 0; i < 15; ++i)
            restored->OnUpdateRuntime(Timestep{ 0.1f });
        const f32 threeQuarters = World::TestProgress(*restored, record);
        EXPECT_GT(threeQuarters, 0.70f) << "bar fills at faster speeds too";
        EXPECT_LT(threeQuarters, 0.80f);
    }
} // namespace Kestrel::Tests
