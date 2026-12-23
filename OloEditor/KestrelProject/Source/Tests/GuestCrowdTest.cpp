// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Guests on screen (issue #1863): the mapping from a guest record to a crowd
// member. Skiers follow their run and turn across it with the clip of their
// ability, an injured skier falls and stays down, queueing and riding guests are
// at their lift with the queue, chair or T-bar clip, guests indoors or gone home
// are not drawn. On the kestrel.cp1.guests fixture at its 1k rung at 12:30, every guest
// on the snow is one member, the members keep their identity and last frame's
// transform, and presenting changes nothing the digest covers. The proxies-on
// and moving-camera digest cases are in KestrelReplayTest (KestrelInvariance).

#include "KestrelTestSupport.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <tuple>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace GC = GuestCrowd;
    namespace G = Guests;

    namespace
    {
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        // A straight run 100 m down and 100 m along, 30 m wide.
        GC::ProxyWorld OneRun(u64 run, u64 from, u64 to)
        {
            GC::ProxyWorld world;
            GC::Path path;
            for (const glm::vec3 point : { glm::vec3(0.0f, 100.0f, 0.0f), glm::vec3(0.0f, 50.0f, 50.0f), glm::vec3(0.0f, 0.0f, 100.0f) })
            {
                path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), point));
                path.Points.Add(point);
                path.HalfWidth.Add(15.0f);
            }
            path.Length = path.Along.Last();
            world.Runs.emplace(run, std::move(path));
            world.Nodes.emplace(from, glm::vec3(0.0f, 100.0f, 0.0f));
            world.Nodes.emplace(to, glm::vec3(0.0f, 0.0f, 100.0f));
            return world;
        }

        G::Guest Skier(u64 serial, u16 skill, u64 run, u64 to)
        {
            G::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | serial;
            guest.Act = G::Activity::Skiing;
            guest.Where = run;
            guest.Destination = to;
            guest.Since = 1'000;
            guest.WakeAt = 1'100;
            guest.Skill = skill;
            guest.Lateral = 40;
            return guest;
        }

        // The XZ distance from a point to the straight run of OneRun.
        f32 OffLine(const glm::vec3& point)
        {
            return std::abs(point.x);
        }

        // Bit-for-bit: a copied value, not a computed one (no float ==).
        template<typename T>
        bool Same(const T& a, const T& b)
        {
            return std::memcmp(&a, &b, sizeof(T)) == 0;
        }

        nlohmann::json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return nlohmann::json::parse(input);
        }
    } // namespace

    TEST(GuestCrowd, ASkierFollowsItsRunAndTurnsAcrossItWithTheClipsOfItsAbility)
    {
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        for (const u16 skill : { u16{ 150 }, u16{ 800 } })
        {
            SCOPED_TRACE(skill);
            const G::Guest guest = Skier(11, skill, 7, 2);
            const bool plough = skill < 420;
            std::set<GC::Clip> seen;
            f32 lastAlong = -1.0f;
            for (u32 second = 1'000; second <= 1'100; ++second)
            {
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(second), 0.0f, proxy));
                EXPECT_LE(OffLine(proxy.Position), 0.9f * 15.0f + 1e-3f) << "inside the run's width";
                EXPECT_GE(proxy.Position.z, lastAlong) << "always down the run";
                lastAlong = proxy.Position.z;
                EXPECT_NEAR(proxy.Position.y, 100.0f - proxy.Position.z, 1e-3f) << "on the snow";
                EXPECT_TRUE(std::isfinite(proxy.Yaw));
                EXPECT_LT(proxy.Hold, 0.0f);
                seen.insert(proxy.Pose);
            }
            EXPECT_NEAR(lastAlong, 100.0f, 1e-3f) << "at the run's end when it wakes";
            const std::set<GC::Clip> allowed = plough ? std::set{ GC::Clip::Snowplough, GC::Clip::SnowploughLeft, GC::Clip::SnowploughRight }
                                                      : std::set{ GC::Clip::Straight, GC::Clip::ParallelLeft, GC::Clip::ParallelRight };
            for (const GC::Clip clip : seen)
                EXPECT_TRUE(allowed.contains(clip)) << static_cast<u32>(clip);
            EXPECT_TRUE(seen.contains(plough ? GC::Clip::SnowploughLeft : GC::Clip::ParallelLeft)) << "it turns one way";
            EXPECT_TRUE(seen.contains(plough ? GC::Clip::SnowploughRight : GC::Clip::ParallelRight)) << "and the other";
        }
    }

    TEST(GuestCrowd, AnInjuredSkierFallsPartWayDownAndStaysDown)
    {
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        G::Guest guest = Skier(12, 500, 7, 2);
        guest.Day.Injured = 1;
        GC::Proxy start, down, end;
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, start));
        EXPECT_NE(start.Pose, GC::Clip::Fall) << "it sets off skiing";
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'095.0, 0.0f, down));
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'100.0, 0.0f, end));
        EXPECT_EQ(down.Pose, GC::Clip::Fall);
        EXPECT_EQ(end.Pose, GC::Clip::Fall);
        EXPECT_GE(end.Hold, 0.0f) << "a held pose, not a looping fall";
        EXPECT_TRUE(Same(down.Position, end.Position)) << "it lies where it fell";
        EXPECT_GT(end.Position.z, 25.0f);
        EXPECT_LT(end.Position.z, 75.0f) << "part-way down";

        guest.Day.Injured = 0;
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'095.0, 0.0f, down));
        EXPECT_NE(down.Pose, GC::Clip::Fall) << "control: uninjured, it skis on";
    }

    TEST(GuestCrowd, QueueingAndRidingGuestsAreAtTheirLift)
    {
        GC::ProxyWorld world;
        GC::Line chair;
        chair.Bottom = { 0.0f, 0.0f, 0.0f };
        chair.Top = { 0.0f, 100.0f, 500.0f };
        chair.RideSeconds = 500;
        chair.Aerial = true;
        // The ground falls 0.2 m per metre behind the bottom station.
        for (u32 i = 0; i < 32; ++i)
            chair.QueueGround.Add(-0.2f * GC::kQueueGroundStep * static_cast<f32>(i));
        Lifts::Machine machine;
        machine.Aerial = true;
        machine.CarrierCapacity = 1;
        chair.Queue = LiftBoarding::PlanValley(machine, 1.5f);
        GC::Line tbar = chair;
        tbar.Aerial = false;
        world.Lifts.emplace(30, chair);
        world.Lifts.emplace(31, tbar);
        const u64 queueing = Lifts::kGuestRiderBit | 1;
        const u64 seated = Lifts::kGuestRiderBit | 2;
        const u64 towed = Lifts::kGuestRiderBit | 3;
        world.Riders.Add({ queueing, 30, 4, 0, 0.0f, false, 104 });
        world.Riders.Add({ seated, 30, 0, 2'250, 0.0f, true });
        world.Riders.Add({ towed, 31, 0, 2'250, 0.45f, true });

        G::Guest guest;
        guest.Act = G::Activity::WithLift;
        guest.Where = 30;
        GC::Proxy proxy;

        guest.Id = queueing;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::Queue);
        const auto fifth = LiftBoarding::Waiting(chair.Queue, {}, 4, 104, queueing, 2'000.0).Place.At;
        EXPECT_NEAR(proxy.Position.x, fifth.x, 1e-3f) << "the fifth in line stands in the fifth place";
        EXPECT_NEAR(proxy.Position.z, fifth.z, 1e-3f);
        EXPECT_LT(proxy.Position.z, chair.Queue.Queue.Points[0].At.z - 3.0f) << "behind the four ahead of it";
        EXPECT_NEAR(proxy.Position.y, 0.2f * fifth.z, 1e-3f) << "standing on the ground behind the station, not at its height";
        EXPECT_NEAR(proxy.Yaw, 0.0f, 0.4f) << "facing up the line, more or less";

        // A queue longer than the sampled ground carries on along its slope.
        world.Riders[0].Index = 600; // past the 124 m sampled
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_LT(proxy.Position.z, -200.0f);
        EXPECT_NEAR(proxy.Position.y, 0.2f * proxy.Position.z, 2e-2f) << "on the continued slope, not level with the last sample";
        world.Riders[0].Index = 4;

        guest.Id = seated;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::Chair);
        EXPECT_NEAR(proxy.Position.z, 250.0f, 1e-2f) << "half way: 250 of 500 seconds to the top";
        EXPECT_NEAR(proxy.Position.y, 55.0f, 1e-2f) << "seated above the line";

        guest.Id = towed;
        guest.Where = 31;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::TBar);
        EXPECT_NEAR(proxy.Position.y, 50.0f, 1e-2f) << "towed along the ground";
        EXPECT_NEAR(proxy.Position.x, 0.45f, 1e-3f) << "on its side of a shared carrier";

        guest.Where = 99;
        EXPECT_FALSE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy)) << "a lift with no line is not drawn";
    }

    TEST(GuestCrowd, GuestsIndoorsOrGoneHomeAreNotDrawnAndDecidingGuestsStandAtTheirNode)
    {
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        G::Guest guest = Skier(13, 500, 7, 2);
        GC::Proxy proxy;
        guest.Act = G::Activity::Resting;
        guest.Where = 1;
        EXPECT_FALSE(GC::MapGuest(guest, world, 1'000.0, 0.0f, proxy));
        guest.Act = G::Activity::Departed;
        EXPECT_FALSE(GC::MapGuest(guest, world, 1'000.0, 0.0f, proxy));
        guest.Act = G::Activity::Deciding;
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::Queue);
        const f32 distance = glm::distance(proxy.Position, glm::vec3(0.0f, 100.0f, 0.0f));
        EXPECT_GE(distance, 2.0f - 1e-3f);
        EXPECT_LE(distance, 6.0f + 1e-3f);
    }

    // #2175: a guest is handed back, or ends a run, inside a tick, and what it does
    // next is known only at the tick's end. It waits in its own place until then and
    // sets off from there, instead of appearing part-way down its next run.
    TEST(GuestCrowd, AGuestSetsOffFromItsPlaceWhenItsRunIsKnownAndStillArrivesOnTime)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.TickSeconds = 60.0;
        world.Runs.at(7).From = 1;
        world.Runs.at(7).To = 2;
        for (u64 serial = 1; serial <= 40; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(25 * serial), 7, 2);
            guest.Since = 1'000 + serial; // known from 1 020 or 1 080: a tick's last second is the next one's first
            guest.WakeAt = guest.Since + 150;
            const f64 known = guest.Since < 1'020 ? 1'020.0 : 1'080.0;
            G::Guest waiting = guest;
            waiting.Act = G::Activity::Deciding;
            GC::Proxy place, proxy, last;
            waiting.Where = 1;
            ASSERT_TRUE(GC::MapGuest(waiting, world, known, 0.0f, place));
            ASSERT_TRUE(GC::MapGuest(guest, world, known, 0.0f, last));
            EXPECT_TRUE(Same(last.Position, place.Position)) << "where it stood while it chose";
            EXPECT_TRUE(Same(last.Yaw, place.Yaw));
            f32 fastest = 0.0f;
            for (f64 now = known; now <= static_cast<f64>(guest.WakeAt); now += 1.0 / 60.0)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                const f32 step = glm::distance(proxy.Position, last.Position);
                fastest = std::max(fastest, step * 60.0f);
                ASSERT_LT(step, 0.3f) << now;
                last = proxy;
            }
            EXPECT_GT(fastest, 1.0f) << "control: it skis";
            waiting.Where = 2;
            ASSERT_TRUE(GC::MapGuest(waiting, world, static_cast<f64>(guest.WakeAt), 0.0f, place));
            EXPECT_LT(glm::distance(last.Position, place.Position), 0.05f) << "in its own place at the bottom, in its own second";
        }
    }

    // A run can end soon after it becomes known, or have begun long before that for its
    // length: it still starts at the top, and nobody races down it to be in time.
    TEST(GuestCrowd, AShortRunStartsAtItsTopWhenItBecomesKnown)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.TickSeconds = 60.0;
        world.Runs.at(7).From = 1;
        world.Runs.at(7).To = 2;
        for (const u64 since : { 1'020ull, 1'021ull, 1'055ull, 1'060ull, 1'079ull })
        {
            for (const u64 seconds : { 20ull, 60ull, 100ull })
            {
                const f64 known = 1'080.0;
                if (static_cast<f64>(since + seconds) < known)
                    continue; // over before anybody could know of it
                SCOPED_TRACE(std::to_string(since) + " for " + std::to_string(seconds) + " s");
                G::Guest guest = Skier(3, 500, 7, 2);
                guest.Since = since;
                guest.WakeAt = since + seconds;
                G::Guest waiting = guest;
                waiting.Act = G::Activity::Deciding;
                waiting.Where = 1;
                GC::Proxy place, proxy, last;
                ASSERT_TRUE(GC::MapGuest(waiting, world, known, 0.0f, place));
                ASSERT_TRUE(GC::MapGuest(guest, world, known, 0.0f, last));
                EXPECT_TRUE(Same(last.Position, place.Position)) << "where it stood while it chose";
                // Until the end of the tick it wakes in: from then on its next act is known. Who
                // wakes at a tick's end acts in the next.
                const f64 until = (std::floor(static_cast<f64>(guest.WakeAt) / 60.0) + 1.0) * 60.0;
                const auto fastest = [&](const GC::ProxyWorld& in, f64 from, f64 to)
                {
                    f32 most = 0.0f;
                    EXPECT_TRUE(GC::MapGuest(guest, in, from, 0.0f, last));
                    for (f64 now = from; now <= to; now += 1.0 / 60.0)
                    {
                        EXPECT_TRUE(GC::MapGuest(guest, in, now, 0.0f, proxy));
                        most = std::max(most, 60.0f * glm::distance(proxy.Position, last.Position));
                        last = proxy;
                    }
                    return most;
                };
                // The same run known from its first second.
                auto open = world;
                open.TickSeconds = 0.0;
                const f32 own = fastest(open, static_cast<f64>(since), static_cast<f64>(guest.WakeAt));
                // At most twice that; getting up to speed takes a larger share of a shorter time.
                EXPECT_LT(fastest(world, known, until), 2.0f / 0.85f * own);
                waiting.Where = 2;
                ASSERT_TRUE(GC::MapGuest(waiting, world, until, 0.0f, place));
                EXPECT_LT(glm::distance(last.Position, place.Position), 0.05f) << "at the bottom before its next act is known";
            }
        }
    }

    // The way out of a lift ends metres along the run that begins there, or against it: a short
    // run still never goes backwards, and it begins exactly there.
    TEST(GuestCrowd, NobodySkisBackwardsOnTheWayOutOfALift)
    {
        Lifts::Machine machine;
        machine.CarrierCapacity = 2;
        machine.RopeSpeedMm = 2'200;
        machine.Aerial = true;
        for (const f32 length : { 16.0f, 20.0f, 40.0f, 200.0f })
        {
            for (const f32 side : { 1.0f, -1.0f })
            {
                GC::ProxyWorld world;
                world.Watching = true;
                world.TickSeconds = 60.0;
                GC::Path path;
                path.Points.Add({ 0.0f, 10.0f, 0.0f });
                path.Points.Add({ side * length, 10.0f, 0.0f });
                path.HalfWidth.Add(6.0f);
                path.HalfWidth.Add(6.0f);
                path.Along.Add(0.0f);
                path.Along.Add(length);
                path.Length = length;
                path.From = 1;
                path.To = 2;
                world.Runs.emplace(7, std::move(path));
                world.Nodes.emplace(1, glm::vec3(0.0f, 10.0f, 0.0f));
                world.Nodes.emplace(2, glm::vec3(side * length, 10.0f, 0.0f));
                auto& line = world.Cableways.Lines[50];
                line.Lift = 9;
                line.Machine = machine;
                line.Top = LiftBoarding::PlanSummit(machine, 2.1f);
                line.Stations[1].Origin = world.Nodes.at(1);
                world.Cableways.Records.emplace(9, 50);
                world.Lifts[9].From = 2;
                world.Lifts[9].To = 1;
                const auto exit = line.Stations[1].PointAt(LiftBoarding::ClearPlace(line.Top, 2, 0), line.Yaw);
                ASSERT_GT(exit.x, 6.0f) << "control: metres along the run";
                for (u64 serial = 1; serial <= 20; ++serial)
                {
                    SCOPED_TRACE(std::to_string(side * length) + " m, guest " + std::to_string(serial));
                    G::Guest guest = Skier(serial, static_cast<u16>(50 * serial), 7, 2);
                    guest.Recent = { 9, 0 };
                    guest.WakeAt = guest.Since + static_cast<u64>(length / 4.0f);
                    world.Cableways.Seats[guest.Id] = { 9, 0, static_cast<f64>(guest.Since) };
                    GC::Passage passage;
                    passage.From = LookAhead::Came::Lift;
                    GC::Proxy proxy, last;
                    const auto from = static_cast<f64>(guest.Since), to = static_cast<f64>(guest.WakeAt);
                    ASSERT_TRUE(GC::MapGuest(guest, world, from, 0.0f, last, passage));
                    EXPECT_LT(glm::distance(last.Position, exit), 1e-3f) << "where the way out ends";
                    for (f64 now = from; now <= to; now += 1.0 / 60.0)
                    {
                        ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage));
                        ASSERT_GE(side * proxy.Position.x, side * last.Position.x - 1e-3f) << now - from << " s";
                        ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.3f) << now - from << " s";
                        last = proxy;
                    }
                    EXPECT_LE(glm::distance(last.Position, world.Nodes.at(2)), 6.1f);
                }
            }
        }
    }

    // The trail tool makes a run of its own between two points a metre apart. Who skis through
    // passes both ends by the same metre or more, also along the run: it goes on all the same.
    TEST(GuestCrowd, AStretchShorterThanThePlacesAtItsEndsIsSkiedForwards)
    {
        for (const f32 length : { 1.0f, 3.0f, 10.0f })
        {
            GC::ProxyWorld world;
            world.Watching = true;
            world.TickSeconds = 60.0;
            for (const u64 run : { 7ull, 8ull })
            {
                GC::Path path;
                const f32 start = run == 7 ? 0.0f : length;
                path.Points.Add({ 0.0f, 10.0f, start });
                path.Points.Add({ 0.0f, 10.0f, start + (run == 7 ? length : 50.0f) });
                path.HalfWidth.Add(6.0f);
                path.HalfWidth.Add(6.0f);
                path.Along.Add(0.0f);
                path.Along.Add(path.Points[1].z - start);
                path.Length = path.Along.Last();
                path.From = run == 7 ? 1 : 2;
                path.To = run == 7 ? 2 : 3;
                world.Runs.emplace(run, std::move(path));
            }
            world.Nodes.emplace(1, glm::vec3(0.0f, 10.0f, 0.0f));
            world.Nodes.emplace(2, glm::vec3(0.0f, 10.0f, length));
            world.Nodes.emplace(3, glm::vec3(0.0f, 10.0f, length + 50.0f));
            f32 furthest = 0.0f;
            for (u64 serial = 1; serial <= 60; ++serial)
            {
                SCOPED_TRACE(std::to_string(length) + " m, guest " + std::to_string(serial));
                G::Guest guest = Skier(serial, 500, 7, 2);
                guest.WakeAt = guest.Since + 1;
                LookAhead::Act next;
                next.At = guest.WakeAt;
                next.After = Skier(serial, 500, 8, 3);
                next.After.Since = guest.WakeAt;
                next.After.WakeAt = guest.WakeAt + 10;
                GC::Passage passage{ LookAhead::Came::Run, &next };
                GC::Proxy proxy, last;
                ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since), 0.0f, last, passage));
                furthest = std::max(furthest, std::abs(last.Position.z));
                for (u32 i = 0; i <= 60; ++i)
                {
                    ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since) + i / 60.0, 0.0f, proxy, passage));
                    ASSERT_GE(proxy.Position.z, last.Position.z - 1e-3f) << i;
                    last = proxy;
                }
                GC::Proxy on;
                ASSERT_TRUE(GC::MapGuest(next.After, world, static_cast<f64>(next.At), 0.0f, on, { LookAhead::Came::Run, nullptr }));
                EXPECT_LT(glm::distance(on.Position, last.Position), 1e-2f) << "and the next run begins there";
            }
            EXPECT_GT(furthest, 1.0f) << "control: the place is a metre along the run";
        }
    }

    // In an outer lane a corner of the run is metres away: it is skied round, not jumped.
    TEST(GuestCrowd, NobodyJumpsAtACornerOfARun)
    {
        GC::ProxyWorld world;
        GC::Path path;
        for (const glm::vec3 point : { glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, 10.0f, 50.0f), glm::vec3(50.0f, 10.0f, 50.0f) })
        {
            path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), point));
            path.Points.Add(point);
            path.HalfWidth.Add(15.0f);
        }
        path.Length = path.Along.Last();
        path.Direction = GC::DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
        world.Runs.emplace(7, std::move(path));
        for (const i8 lateral : { i8{ -127 }, i8{ 127 } })
        {
            G::Guest guest = Skier(5, 900, 7, 2);
            guest.Lateral = lateral;
            GC::Proxy proxy, last;
            ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since), 0.0f, last));
            f32 most = 0.0f;
            for (f64 now = static_cast<f64>(guest.Since); now <= static_cast<f64>(guest.WakeAt); now += 1.0 / 60.0)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                most = std::max(most, glm::distance(proxy.Position, last.Position));
                last = proxy;
            }
            EXPECT_GT(most, 0.01f) << "control: it skis";
            EXPECT_LT(most, 0.1f) << "100 m in 100 s";
        }
    }

    // Two who shared a carrier are handed back in the same second and may both set off at
    // once: each from its own side of the way out, at any speed.
    TEST(GuestCrowd, TwoWhoRodeTogetherSetOffBesideEachOther)
    {
        Lifts::Machine machine;
        machine.CarrierCapacity = 2;
        machine.RopeSpeedMm = 3'000;
        for (const bool aerial : { false, true })
        {
            machine.Aerial = aerial;
            for (const bool watching : { false, true })
            {
                SCOPED_TRACE(std::string(aerial ? "double chair" : "T-bar") + (watching ? ", watched" : ""));
                GC::ProxyWorld world = OneRun(7, 1, 2);
                world.TickSeconds = 60.0;
                world.Watching = watching;
                world.Runs.at(7).From = 1;
                world.Runs.at(7).To = 2;
                auto& line = world.Cableways.Lines[50];
                line.Lift = 9;
                line.Machine = machine;
                line.Top = LiftBoarding::PlanSummit(machine, 1.5f);
                line.Stations[1].Origin = world.Nodes.at(1);
                world.Cableways.Records.emplace(9, 50);
                world.Lifts[9].From = 2;
                world.Lifts[9].To = 1;
                auto& place = world.Places[1];
                place.Record = 50;
                place.End = 1;
                place.ByLift = true;
                const auto start = [&](u64 serial)
                {
                    G::Guest guest = Skier(serial, 500, 7, 2);
                    guest.Recent = { 9, 0 };
                    GC::Passage passage;
                    passage.From = LookAhead::Came::Lift;
                    GC::Proxy proxy;
                    EXPECT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since), 0.0f, proxy, passage));
                    return proxy.Position;
                };
                // The right seat's rider has the lower number: it is the seat that counts.
                world.Cableways.Seats[Lifts::kGuestRiderBit | 4] = { 9, 1, 1'000.0 };
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 0, 1'000.0 };
                const glm::vec3 right = start(4);
                const glm::vec3 left = start(6);
                EXPECT_NEAR(glm::distance(right, left), 0.56f, 0.03f);
                const auto own = line.Stations[1].PointAt(LiftBoarding::ClearPlace(line.Top, 2, 1), line.Yaw);
                EXPECT_LT(glm::distance(right, own), 0.05f) << "where the lift's way out left it";

                // A save loaded at this moment: nobody saw them ride, and still they are two.
                KestrelGuestsComponent guests;
                for (const u64 serial : { 4u, 6u })
                {
                    guests.Present.Add(Skier(serial, 500, 7, 2));
                    guests.Present.Last().Recent = { 9, 0 };
                }
                // With them somebody who joins that lift's queue again in the same second.
                guests.Present.EmplaceAt(1, Skier(5, 500, 9, 0));
                guests.Present[1].Act = G::Activity::WithLift;
                guests.Present[1].Recent = { 9, 0 };
                world.Cableways.Seats.clear();
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_NEAR(glm::distance(start(4), start(6)), 0.56f, 0.03f);
                EXPECT_FALSE(world.Cableways.Seats.contains(Lifts::kGuestRiderBit | 5)) << "it came off no lift just now";
                // A seat from an earlier ride on the same lift says nothing about this one.
                world.Cableways.Seats.clear();
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 1, 800.0 };
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_NEAR(glm::distance(start(4), start(6)), 0.56f, 0.03f);
                EXPECT_NEAR(world.Cableways.Seats.at(Lifts::kGuestRiderBit | 6).Delivery, 1'000.0, 1e-6) << "it got one of this ride";
                // One seat is known: the other gets the one that is left.
                world.Cableways.Seats.clear();
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 0, 1'000.0 };
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_LT(glm::distance(start(4), right), 1e-3f);
                // A lift that hands back more than one carrier's people at once: nobody in another's place.
                auto many = guests;
                for (const u64 serial : { 8ull, 10ull, 12ull })
                {
                    many.Present.Add(Skier(serial, 500, 7, 2));
                    many.Present.Last().Recent = { 9, 0 };
                }
                world.Cableways.Seats.clear();
                GC::RecallSeats(many, 1'000, world);
                for (const u64 a : { 4ull, 6ull, 8ull, 10ull, 12ull })
                    for (const u64 b : { 4ull, 6ull, 8ull, 10ull, 12ull })
                        if (a < b)
                            EXPECT_GT(glm::distance(start(a), start(b)), 0.3f) << a << " and " << b;
                // Seats somebody did see stay.
                world.Cableways.Seats[Lifts::kGuestRiderBit | 4] = { 9, 1, 1'000.0 };
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 0, 1'000.0 };
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_LT(glm::distance(start(4), right), 1e-3f);
            }
        }
    }

    // Who is not where the picture would have it, because an order changed that, goes there
    // no faster than `reach`; and with none, in a pause, it does not move at all.
    TEST(GuestCrowd, ReachIsHowFarAnybodyMovesAndNoneIsNowhere)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        auto& guests = Guests::Ensure(*scene);
        guests.Present.Add(Skier(1, 500, 7, 2));
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        std::array<GC::BodyClips, GC::kBodyCount> clips{};
        for (auto& body : clips)
            body.Duration.fill(1.0f);
        const auto build = [&](const GC::Frame& previous, f64 now, f32 reach)
        {
            GC::Frame frame;
            EXPECT_EQ(GC::BuildMembers(*scene, world, now, 0.3f, clips, previous, frame, reach), 1u);
            return frame;
        };
        const auto only = [](GC::Frame& frame) -> InstanceData&
        {
            for (auto& members : frame.Members)
            {
                if (members.Num() > 0)
                    return members[0];
            }
            ADD_FAILURE() << "nobody is drawn";
            frame.Members[0].Add({});
            return frame.Members[0][0];
        };
        auto there = build({}, 1'050.0, -1.0f);
        const glm::vec3 place = glm::vec3(only(there).Transform[3]);
        auto astray = there;
        only(astray).Transform[3].x += 5.0f;
        only(astray).Custom = 0.125f;
        const auto was = only(astray);

        auto held = build(astray, 1'050.0, 0.0f);
        EXPECT_TRUE(Same(only(held).Transform, was.Transform));
        EXPECT_TRUE(Same(only(held).PrevTransform, was.Transform)) << "and leaves no motion behind";
        EXPECT_FLOAT_EQ(only(held).Custom, 0.125f) << "nor does its pose change";
        auto walking = build(astray, 1'050.0, 0.29f);
        EXPECT_NEAR(glm::distance(glm::vec3(only(walking).Transform[3]), glm::vec3(was.Transform[3])), 0.29f, 1e-4f);
        auto cut = build(astray, 1'050.0, -1.0f);
        EXPECT_LT(glm::distance(glm::vec3(only(cut).Transform[3]), place), 1e-4f);
    }

    // The clips the mapping plays are in every body, held ones long enough to hold.
    TEST(GuestCrowd, EveryBodyHasEveryClip)
    {
        for (const std::string_view body : GC::BodyModels())
        {
            SCOPED_TRACE(body);
            std::ifstream input(ProjectDirectory() / "Assets" / body);
            const auto document = nlohmann::json::parse(input);
            for (const std::string_view name : GC::ClipNames())
            {
                const auto& animations = document.at("animations");
                EXPECT_TRUE(std::any_of(animations.begin(), animations.end(), [&](const auto& clip)
                                        { return clip.at("name").template get<std::string>() == name; }))
                    << name;
            }
        }
    }

    TEST(GuestCrowd, AMemberCarriesItsClipPhaseIdentityAndLastTransform)
    {
        GC::BodyClips clips;
        clips.Index.fill(-1);
        clips.Duration.fill(1.0f);
        clips.Index[static_cast<u32>(GC::Clip::Chair)] = 11;
        clips.Duration[static_cast<u32>(GC::Clip::Chair)] = 2.0f;
        GC::Proxy proxy;
        proxy.Position = { 110.0f, 5.0f, 20.0f };
        proxy.Yaw = 1.5707963f;
        proxy.Pose = GC::Clip::Chair;
        proxy.Seconds = 5.0f;
        const glm::mat4 last = glm::mat4(2.0f);
        const auto member = GC::ToMember(proxy, 42, { 100.0f, 0.0f, 0.0f }, clips, &last);
        EXPECT_EQ(member.StableID, 42u);
        EXPECT_EQ(member.GetCrowdClipIndex(), 11);
        EXPECT_NEAR(member.Custom, 0.5f, 1e-5f) << "5 s into a 2 s loop";
        EXPECT_TRUE(Same(member.PrevTransform, last));
        EXPECT_NEAR(member.Transform[3].x, 10.0f, 1e-4f) << "rebased";
        const glm::vec3 forward = glm::vec3(member.Transform * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));
        EXPECT_NEAR(forward.x, 1.0f, 1e-4f) << "the model's +Z turned by the yaw";

        proxy.Hold = 0.95f;
        const auto held = GC::ToMember(proxy, 42, glm::vec3(0.0f), clips, nullptr);
        EXPECT_FLOAT_EQ(held.Custom, 0.95f);
        EXPECT_TRUE(Same(held.PrevTransform, held.Transform)) << "a new member has no motion";
    }

    // The 1k rung of the guest fixture at 12:30, when guests ski, queue, ride and rest.
    TEST(GuestCrowd, EveryGuestOnTheSnowIsOneMemberAndPresentingChangesNoState)
    {
        const auto fixture = LoadDocument("cp1-guests.json");
        auto configuration = LoadDocument("cp1-guests-ladder.json").at("configurations").at(0);
        configuration["data"]["restaurant"] = 1u;
        auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
        while (Clock::Now(*scene) < 12 * 3'600 + 1'800)
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        const auto* guests = G::Find(*scene);
        ASSERT_NE(guests, nullptr);
        const auto census = G::CensusOf(*guests);
        ASSERT_GT(census.Skiing, 0u);
        ASSERT_GT(census.WithLifts, 0u);
        ASSERT_GT(census.Resting, 0u) << "the restaurant is open";

        const auto digest = StateDigest::Compute(*scene);
        const u64 revision = guests->Revision;
        GC::Present(*scene, kFixedStep, false);
        const auto first = GC::Members(*scene);
        std::vector<std::pair<u64, glm::mat4>> before;
        for (const auto& members : first)
            for (const auto& member : members)
                before.emplace_back(member.StableID, member.Transform);
        GC::Present(*scene, kFixedStep, false);
        EXPECT_EQ(StateDigest::Compute(*scene), digest) << "presenting changes no simulation state";
        EXPECT_EQ(guests->Revision, revision);

        // KESTREL guest crowd owners cast shadows into every CSM cascade: #2086's
        // interim 0-1 limit ended with the GPU crowd shadow path (#2085).
        u32 crowdOwners = 0;
        for (const auto entity : scene->GetAllEntitiesWith<CrowdAnimationComponent>())
        {
            const auto& crowdAnim = scene->GetAllEntitiesWith<CrowdAnimationComponent>().get<CrowdAnimationComponent>(entity);
            EXPECT_EQ(crowdAnim.m_ShadowCascadeMask, 0xFu);
            ++crowdOwners;
        }
        EXPECT_EQ(crowdOwners, GC::kBodyCount);

        // Every guest outdoors is drawn, once, with its serial as its identity.
        const auto members = GC::Members(*scene);
        std::set<u64> ids;
        sizet drawn = 0;
        for (const auto& body : members)
        {
            drawn += body.size();
            for (sizet i = 0; i < body.size(); ++i)
            {
                EXPECT_LT(body[i].StableID, InstancedMeshComponent::AssetStableIDNamespace);
                EXPECT_NE(body[i].StableID, 0u);
                if (i > 0)
                    EXPECT_LT(body[i - 1].StableID, body[i].StableID) << "sorted, so last frame's member is found by a walk";
                EXPECT_TRUE(ids.insert(body[i].StableID).second);
                EXPECT_GE(body[i].GetCrowdClipIndex(), -1);
                EXPECT_GE(body[i].Custom, 0.0f);
                EXPECT_LT(body[i].Custom, 1.0f);
            }
        }
        EXPECT_EQ(drawn, census.Present - census.Resting);
        for (const auto& [id, transform] : before)
        {
            for (const auto& body : members)
            {
                const auto it = std::lower_bound(body.begin(), body.end(), id, [](const InstanceData& m, u64 v)
                                                 { return m.StableID < v; });
                if (it != body.end() && it->StableID == id)
                    EXPECT_TRUE(Same(it->PrevTransform, transform)) << "last frame's transform, for motion vectors";
            }
        }

        // No two guests stand in one place: riders who share a carrier sit side by
        // side, and a queue's rows are one guest each.
        {
            std::set<std::tuple<i64, i64, i64>> places;
            u32 counted = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                {
                    const glm::vec3 at(member.Transform[3]);
                    const auto key = std::make_tuple(std::llround(at.x * 100.0f), std::llround(at.y * 100.0f), std::llround(at.z * 100.0f));
                    EXPECT_TRUE(places.insert(key).second) << "two members at " << at.x << ", " << at.y << ", " << at.z;
                    ++counted;
                }
            EXPECT_GT(counted, 0u);
        }

        // Pausing keeps the part of a tick the clock owes, so the crowd does not
        // step back; between steps the crowd moves at the player's speed.
        {
            auto& pacing = Clock::Find(*scene)->Pacing;
            const auto saved = pacing;
            pacing.OwedMicroseconds = 30'000'000;
            pacing.Speed = 0;
            EXPECT_DOUBLE_EQ(GC::PresentationSeconds(*scene), static_cast<f64>(Clock::Now(*scene)) + 30.0) << "paused";

            // Start the glide at the owed instant: an earlier frame carried the
            // crowd a whole tick, and a new base ahead of the old one keeps what
            // was shown. A base that moved back is shown as it is.
            pacing.OwedMicroseconds = 59'000'000;
            GC::Present(*scene, 0.0f, false);
            pacing.OwedMicroseconds = 30'000'000;
            pacing.Speed = 1;
            GC::Present(*scene, 0.0f, false);
            std::vector<glm::vec3> before;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    before.emplace_back(member.Transform[3]);
            GC::Present(*scene, 0.25f, false); // no simulation step in between
            u32 moved = 0;
            sizet i = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < before.size() && glm::distance(before[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++moved;
            EXPECT_GT(moved, 0u) << "skiers glide between steps";

            // Pausing on a frame with no step keeps them where they glided to.
            std::vector<glm::vec3> glided;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    glided.emplace_back(member.Transform[3]);
            pacing.Speed = 0;
            GC::Present(*scene, 0.25f, false);
            i = 0;
            u32 jumped = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < glided.size() && glm::distance(glided[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++jumped;
            EXPECT_EQ(jumped, 0u) << "a pause freezes the crowd; it does not step back";

            // A step that credits less than the frames already carried (the
            // player slowed down between them) keeps the instant shown: the
            // crowd does not step back to the new base.
            pacing.Speed = 1;
            pacing.OwedMicroseconds = 0;
            GC::Present(*scene, 0.0f, false); // a fresh base at the tick
            const u64 rate = Clock::RateOf(*Clock::Find(*scene), 1);
            ASSERT_GT(rate, 0u);
            GC::Present(*scene, static_cast<f32>(30.0 / static_cast<f64>(rate)), false); // carries 30 simulated seconds
            std::vector<glm::vec3> carried;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    carried.emplace_back(member.Transform[3]);
            pacing.OwedMicroseconds = 1'000'000; // the step credits one simulated second
            GC::Present(*scene, 0.0f, false);
            i = 0;
            u32 back = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < carried.size() && glm::distance(carried[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++back;
            EXPECT_EQ(back, 0u) << "a slower step keeps what the crowd has shown";

            // Control: a base that moves back (a load, a reset) is shown as it is.
            pacing.OwedMicroseconds = 0;
            GC::Present(*scene, 0.0f, false);
            i = 0;
            u32 reset = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < carried.size() && glm::distance(carried[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++reset;
            EXPECT_GT(reset, 0u) << "a base moved back is not held at the old instant";
            pacing = saved;
            GC::Present(*scene, 0.0f, false); // settle on the restored clock before the rebase check
        }

        // A world-origin rebase moves last frame's members with the world: the
        // next frame's motion is the guests' own, not the 2 km shift.
        // No real time passes (the fixture's clock runs at 3,600x, so one frame
        // could carry a skier a whole tick): only the rebase can move anyone.
        scene->RebaseOrigin({ 2'000.0f, 0.0f, -1'500.0f });
        GC::Present(*scene, 0.0f, false);
        for (const auto& body : GC::Members(*scene))
            for (const auto& member : body)
                EXPECT_LT(glm::distance(glm::vec3(member.Transform[3]), glm::vec3(member.PrevTransform[3])), 5.0f)
                    << "guest " << member.StableID << " moved by the rebase";

        // Each skier is on its run: within its corridor's half width of the centre line.
        GC::ProxyWorld world;
        GC::Refresh(*scene, world);
        const f64 now = GC::PresentationSeconds(*scene);
        u32 checked = 0;
        for (const auto& guest : guests->Present)
        {
            GC::Proxy proxy;
            if (guest.Act != G::Activity::Skiing || !GC::MapGuest(guest, world, now, 0.0f, proxy))
                continue;
            const auto& path = world.Runs.at(guest.Where);
            // The first and last stretch join it to where people stand by the stations.
            const auto apart = [&](const glm::vec3& end)
            { return glm::distance(glm::vec2(proxy.Position.x, proxy.Position.z), glm::vec2(end.x, end.z)); };
            if (apart(path.Points[0]) < 40.0f || apart(path.Points.Last()) < 40.0f)
                continue;
            f32 nearest = 1e9f;
            for (i32 i = 1; i < path.Points.Num(); ++i)
            {
                const glm::vec2 a(path.Points[i - 1].x, path.Points[i - 1].z), b(path.Points[i].x, path.Points[i].z);
                const glm::vec2 p(proxy.Position.x, proxy.Position.z);
                const f32 f = std::clamp(glm::dot(p - a, b - a) / std::max(glm::dot(b - a, b - a), 1e-6f), 0.0f, 1.0f);
                nearest = std::min(nearest, glm::distance(p, a + f * (b - a)));
            }
            EXPECT_LE(nearest, 15.0f + 0.5f) << "guest " << guest.Id << " on run " << guest.Where;
            ++checked;
        }
        EXPECT_GT(checked, 0u);
    }
} // namespace Kestrel::Tests
