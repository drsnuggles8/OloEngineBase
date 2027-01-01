// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

// How people move at a lift's stations (issue #2175), without a world: the queue
// keeps its order and its distances and moves up as a wave, a rider and its carrier
// meet at one speed, one who missed a seat shares its place with nobody, and people
// who wait stay off the ground a lift needs. In a built world, through the clock,
// a stop and a save: KestrelLiftTool.* in KestrelLiftToolTest.cpp.

#include "KestrelTestSupport.h"

#include "Kestrel/Lifts/KestrelLiftStation.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/LiftVisuals.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace LB = LiftBoarding;

    namespace
    {
        Lifts::Machine Machine(LB::Kind kind, u32 seats)
        {
            Lifts::Machine machine;
            machine.Aerial = kind == LB::Kind::Chair;
            machine.CarrierCapacity = seats;
            machine.IntervalMs = 8'000;
            machine.RopeSpeedMm = kind == LB::Kind::Chair ? 2'200 : 3'000;
            machine.LoadingPercent = { 60, 85, 100 };
            machine.UnloadSeconds = 6;
            return machine;
        }

        struct Station
        {
            const char* Name;
            LB::Valley Valley;
            LB::Summit Summit;
        };

        std::vector<Station> Stations()
        {
            const auto tow = Machine(LB::Kind::RopeTow, 1);
            const auto bar = Machine(LB::Kind::TBar, 2);
            const auto single = Machine(LB::Kind::Chair, 1);
            const auto twin = Machine(LB::Kind::Chair, 2);
            return { { "rope tow", LB::PlanValley(tow, 0.9f), LB::PlanSummit(tow, 0.9f) },
                     { "T-bar", LB::PlanValley(bar, 1.5f), LB::PlanSummit(bar, 1.5f) },
                     { "single chair", LB::PlanValley(single, 1.2f), LB::PlanSummit(single, 1.2f) },
                     { "double chair", LB::PlanValley(twin, 2.1f), LB::PlanSummit(twin, 2.1f) } };
        }

        f32 Flat(const glm::vec3& a, const glm::vec3& b)
        {
            return glm::length(glm::vec2(a.x - b.x, a.z - b.z));
        }

        bool Inside(const glm::vec3& at, const glm::vec4& box)
        {
            return at.x > box.x && at.z > box.y && at.x < box.z && at.z < box.w;
        }
    } // namespace

    // The stations' generators keep the snow off these ways (kestrel_station_kit.py), which they
    // read from a file. Whoever changes PlanValley or PlanSummit changes it too and builds the
    // models again.
    TEST(LiftBoarding, TheStationModelsKeepTheseWaysFreeOfSnow)
    {
        std::ifstream file(ProjectDirectory() / "Tools/ArtPipeline/station_ways.json");
        ASSERT_TRUE(file);
        const auto ways = nlohmann::json::parse(file).at("stations");
        const auto same = [&](const char* station, const char* name, const LB::Way& plan)
        {
            SCOPED_TRACE(std::string(station) + " " + name);
            const auto& points = ways.at(station).at(name);
            ASSERT_GE(points.size(), 2u);
            ASSERT_LE(points.size(), plan.Count);
            const bool queue = std::string_view(name) == "queue";
            if (!queue)
                EXPECT_EQ(points.size(), plan.Count);
            for (sizet i = 0; i < points.size(); ++i)
            {
                const glm::vec3 at(points[i][0].get<f32>(), points[i][1].get<f32>(), points[i][2].get<f32>());
                glm::vec3 expected = plan.Points[i].At;
                // A queue goes straight back for hundreds of metres; the file follows it for a few.
                if (queue && i + 1 == points.size() && at.z > expected.z)
                {
                    const glm::vec3 before = plan.Points[i - 1].At;
                    ASSERT_LT(at.z, before.z);
                    expected = glm::mix(before, expected, (at.z - before.z) / (expected.z - before.z));
                }
                EXPECT_LT(glm::distance(at, expected), 0.01f) << "point " << i;
            }
        };
        const auto stations = Stations(); // rope tow, T-bar, single chair, double chair
        constexpr std::array valleys{ "RopeTowDrive", "TBarValley", "SingleChairValley", "DoubleChairValley" };
        constexpr std::array summits{ "RopeTowReturn", "TBarTop", "SingleChairTop", "DoubleChairTop" };
        ASSERT_EQ(stations.size(), valleys.size());
        for (sizet i = 0; i < stations.size(); ++i)
        {
            same(valleys[i], "in", stations[i].Valley.Path);
            same(valleys[i], "queue", stations[i].Valley.Queue);
            same(summits[i], "out", stations[i].Summit.Path);
        }
    }

    // The simulation clears and levels this much ground for a station (#2157): everything the
    // presentation puts there has to stand on it, the head of the queue included.
    TEST(LiftBoarding, TheStationsGroundCoversWhatStandsOnIt)
    {
        const std::array machines{ Machine(LB::Kind::RopeTow, 1), Machine(LB::Kind::TBar, 2), Machine(LB::Kind::Chair, 1), Machine(LB::Kind::Chair, 2) };
        const auto stations = Stations();
        ASSERT_EQ(stations.size(), machines.size());
        for (sizet i = 0; i < stations.size(); ++i)
        {
            const auto& valley = stations[i].Valley;
            const auto& summit = stations[i].Summit;
            SCOPED_TRACE(stations[i].Name);
            const auto ground = Lifts::StationGroundOf(machines[i]);
            const auto covers = [&](sizet end, glm::vec2 at, f32 room, const char* what)
            {
                const glm::vec4 metres = glm::vec4(ground[end]) * 0.01f;
                EXPECT_TRUE(at.x - room >= metres.x && at.y - room >= metres.y && at.x + room <= metres.z && at.y + room <= metres.w)
                    << what << " at " << at.x << ", " << at.y << (end == 0 ? " in the valley" : " at the top");
            };
            const auto box = [&](sizet end, const glm::vec4& built)
            {
                covers(end, { built.x, built.y }, 0.3f, "a corner");
                covers(end, { built.z, built.w }, 0.3f, "a corner");
            };
            box(0, valley.Footprint);
            box(1, summit.Footprint);
            covers(0, { valley.Mark.x, valley.Mark.z }, 0.5f, "the mark");
            covers(0, { valley.Attendant.x, valley.Attendant.z }, 0.3f, "the attendant");
            u32 queued = 0;
            for (u64 ordinal = 0; ordinal < 40; ++ordinal)
            {
                const auto place = LB::QueuePlace(valley, ordinal, static_cast<f32>(ordinal), glm::vec2(0.5f)).At;
                if (place.z < -6.5f)
                    continue;
                covers(0, { place.x, place.z }, 0.3f, "somebody in the queue");
                ++queued;
            }
            EXPECT_GE(queued, 4u);
            for (f32 at = 0.0f; at <= valley.Path.Length(); at += 0.2f)
                covers(0, { valley.Path.At(at).At.x, valley.Path.At(at).At.z }, 0.3f, "the way in");
            for (f32 at = 0.0f; at <= summit.Path.Length(); at += 0.2f)
            {
                // The rope tow's riders let go below the cleared ground. As long as they are within the line's
                // corridor (2 m to either side) they need no more room than the riders it tows there.
                const auto place = summit.Path.At(at).At;
                if (summit.Type != LB::Kind::RopeTow || place.z > -3.6f || std::abs(place.x) + 0.3f > 2.0f)
                    covers(1, { place.x, place.z }, 0.3f, "the way out");
            }
            covers(1, { summit.Clear.x, summit.Clear.z }, 1.0f, "where that ends");
            // At the fastest rope the type may have, a rider is on its carrier this far past the mark.
            LB::Valley fast = valley;
            fast.RopeSpeed = 3.0f;
            covers(0, { valley.Mark.x, valley.Mark.z + fast.TakeReach() }, 0.15f, "where the carrier has it");

            // In the world, for a line along the z axis.
            const auto corners = Lifts::StationCorners(machines[i], { 100.0, 50.0 }, { 100.0, 150.0 }, 1);
            EXPECT_NEAR(corners[0].x, 100.0 + ground[1].x * 0.01, 1e-9);
            EXPECT_NEAR(corners[0].y, 150.0 + ground[1].y * 0.01, 1e-9);
            EXPECT_NEAR(corners[2].x, 100.0 + ground[1].z * 0.01, 1e-9);
            EXPECT_NEAR(corners[2].y, 150.0 + ground[1].w * 0.01, 1e-9);
        }
    }

    // From wherever a guest stands beside a station to any place in its queue: never through
    // what is built there, except along the queue itself, and no further than it must be.
    TEST(LiftBoarding, TheWayToTheQueueGoesRoundTheStation)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            const glm::vec4 built = valley.Footprint;
            u32 round = 0;
            for (i32 angle = 0; angle < 360; angle += 10)
            {
                const glm::vec2 from = 9.0f * glm::vec2(std::sin(glm::radians(static_cast<f32>(angle))), std::cos(glm::radians(static_cast<f32>(angle))));
                // Both who stand abreast at the head: one of them is nearer to the ramp.
                for (const auto& [ordinal, ahead] : { std::pair{ 0u, 0.0f }, std::pair{ 1u, 0.0f }, std::pair{ 0u, 3.0f }, std::pair{ 0u, 12.0f }, std::pair{ 0u, 80.0f } })
                {
                    const auto place = LB::QueuePlace(valley, ordinal, ahead, glm::vec2(0.5f)).At;
                    const glm::vec2 to(place.x, place.z);
                    const auto way = LB::WayToQueue(valley, from, to);
                    ASSERT_NEAR(glm::distance(glm::vec2(way.At(0.0f).At.x, way.At(0.0f).At.z), from), 0.0f, 1e-3f);
                    ASSERT_NEAR(glm::distance(glm::vec2(way.At(way.Length()).At.x, way.At(way.Length()).At.z), to), 0.0f, 1e-3f);
                    EXPECT_LT(way.Length(), glm::distance(from, to) + 28.0f) << "angle " << angle << ", " << ahead << " ahead";
                    round += way.Length() > glm::distance(from, to) + 0.1f;
                    for (f32 at = 0.0f; at < way.Length(); at += 0.1f)
                    {
                        const auto here = way.At(at).At;
                        f32 besideQueue = 1.0e9f;
                        for (f32 back = 0.0f; back < 12.0f; back += 0.1f)
                            besideQueue = std::min(besideQueue, Flat(here, valley.Queue.At(back).At));
                        ASSERT_TRUE(!Inside(here, built) || besideQueue < 0.7f) << "angle " << angle << ", " << ahead << " ahead, " << at << " m along";
                        ASSERT_FALSE(Inside(here, valley.Ramp)) << "through the snow ramp, angle " << angle << ", " << ahead << " ahead, " << at << " m along";
                    }
                }
            }
            EXPECT_GT(round, 10u) << "control: the straight line often leads through it";
            // To somebody already on the ramp: by the queue's head, never through the walls.
            for (i32 angle = 0; valley.Ramp.z > valley.Ramp.x && angle < 360; angle += 10)
            {
                const glm::vec2 from = 9.0f * glm::vec2(std::sin(glm::radians(static_cast<f32>(angle))), std::cos(glm::radians(static_cast<f32>(angle))));
                const auto& up = std::ranges::find_if(valley.Path.Points, [](const LB::Waypoint& point)
                                                      { return point.Floor > 0.0f; })
                                     ->At;
                const auto way = LB::WayToQueue(valley, from, { up.x, up.z });
                ASSERT_LT(Flat(way.At(way.Length()).At, up), 1e-3f);
                for (f32 at = 0.0f; at < way.Length(); at += 0.1f)
                    ASSERT_FALSE(Inside(way.At(at).At, built)) << "to the ramp, angle " << angle << ", " << at << " m along";
            }
        }
    }

    // Not through the people who stand before that place either, wherever somebody comes from (#2377).
    TEST(LiftBoarding, TheWayToTheQueueGoesRoundThePeopleInIt)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            TArray<LB::Area> areas;
            LB::AddAreas(valley, glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), areas);
            u32 round = 0;
            for (const u32 ahead : { 6u, 20u, 60u })
            {
                const auto place = LB::QueuePlace(valley, ahead, static_cast<f32>(ahead), glm::vec2(0.5f)).At;
                for (i32 angle = 0; angle < 360; angle += 10)
                {
                    const f32 radians = glm::radians(static_cast<f32>(angle));
                    const glm::vec2 from = LB::StopBefore({ areas.GetData(), static_cast<sizet>(areas.Num()) }, glm::vec2(0.0f), { std::sin(radians), std::cos(radians) }, glm::vec2(0.5f));
                    EXPECT_FALSE(std::ranges::any_of(areas, [&](const LB::Area& area)
                                                     { return area.Contains(from); }))
                        << "stops in the way, from " << angle;
                    const auto way = LB::WayToQueue(valley, from, { place.x, place.z });
                    round += way.Count > 2;
                    for (f32 at = 0.0f; at < way.Length(); at += 0.1f)
                    {
                        const auto here = way.At(at).At;
                        for (u32 other = 0; other < ahead; ++other)
                        {
                            const auto stands = LB::QueuePlace(valley, other, static_cast<f32>(other), glm::vec2(0.5f)).At;
                            ASSERT_GT(Flat(here, stands), 0.35f) << "angle " << angle << ", place " << ahead << ", through " << other << ", " << at << " m along";
                        }
                    }
                }
            }
            EXPECT_GT(round, 20u) << "control";
        }
    }

    // Whoever waits at the head stands on level snow, a ski's length of it before the ramp, or beside it
    // by more than the 0.15 m the skis are wide (#2332).
    TEST(LiftBoarding, NobodyInTheQueueHasTheirSkisInTheRamp)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            f32 level = 0.0f;
            while (level < valley.Path.Length() && valley.Path.At(level).At.y < 0.01f)
                level += 0.05f;
            if (valley.Ramp.z <= valley.Ramp.x)
            {
                EXPECT_GE(level, valley.Path.Length()) << "control: no ramp";
                continue;
            }
            const auto climbs = valley.Path.At(level).At;
            for (u32 person = 0; person < 12; ++person)
            {
                const auto place = LB::QueuePlace(valley, person, static_cast<f32>(person), { LB::Unit(person, 21), LB::Unit(person, 22) });
                for (const f32 along : { -0.9f, 0.0f, 1.0f })
                {
                    const glm::vec3 ski = place.At + along * glm::vec3(std::sin(place.Yaw), 0.0f, std::cos(place.Yaw));
                    EXPECT_FALSE(Inside(ski, valley.Ramp)) << "person " << person << ", " << along;
                    EXPECT_GT(Flat(ski, climbs), 0.25f) << "person " << person << ", " << along;
                }
            }
        }
    }

    // A ramp is no snow the terrain knows of: skis lie along it only if the way itself says how it climbs (#2332).
    TEST(LiftBoarding, SkisLieAlongARampAndNotLevelInIt)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            const bool chair = valley.Type == LB::Kind::Chair;
            for (const LB::Way* way : { &valley.Path, &summit.Path })
            {
                f32 steepest = 0.0f;
                for (f32 at = 0.5f; at < way->Length() - 0.5f; at += 0.05f)
                {
                    const auto here = way->At(at);
                    steepest = std::max(steepest, glm::length(here.Slope));
                    // Half a metre on and back, where the ski is; over the edge of a ramp it bridges, by at most
                    // half of what the steepest climbs there (0.108). A level ski would be 0.116 m off on the gentlest ramp.
                    for (const f32 end : { -0.5f, 0.5f })
                    {
                        const auto there = way->At(at + end).At;
                        const f32 tip = here.At.y + glm::dot(here.Slope, glm::vec2(there.x - here.At.x, there.z - here.At.z));
                        ASSERT_NEAR(tip, there.y, 0.11f) << at << " m along, " << end;
                    }
                }
                EXPECT_EQ(steepest > 0.2f, chair) << "control: only a chair's deck has ramps";
                EXPECT_LT(steepest, 0.5f);
            }
            // The snow under the skis takes it over, on level ground and on a hillside alike.
            Kestrel::LiftVisuals::Station station;
            LB::Stance stance;
            stance.Floor = 1.0f;
            stance.Slope = { 0.25f, 0.0f };
            const glm::vec3 up = station.NormalAt(stance, 0.0f);
            EXPECT_NEAR(-up.x / up.y, 0.25f, 1e-4f);
            EXPECT_NEAR(up.z, 0.0f, 1e-5f);
        }
    }

    TEST(LiftBoarding, TheQueueStandsInOrderAndNobodyInAnother)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            // At the head, where the way of 400 m ends, and at the back of the longest there is.
            for (const u32 first : { 0u, 900u, 19'800u })
            {
                std::vector<LB::Stance> places;
                for (u32 i = first; i < first + 200; ++i)
                    places.push_back(LB::QueuePlace(valley, 1'000 + i, static_cast<f32>(i), { LB::Unit(i, 21), LB::Unit(i, 22) }));
                for (u32 a = 0; a < places.size(); ++a)
                {
                    for (u32 b = a + 1; b < std::min<sizet>(places.size(), a + 12); ++b)
                        EXPECT_GT(Flat(places[a].At, places[b].At), 0.45f) << first + a << " and " << first + b;
                    if (a > 0)
                        EXPECT_GT(LB::QueueDistance(valley, static_cast<f32>(first + a)), LB::QueueDistance(valley, static_cast<f32>(first + a - 1)));
                }
            }
            // 200 people in four files, not one line of 320 m.
            EXPECT_LT(LB::QueueDistance(valley, 200.0f), 100.0f);
        }
    }

    TEST(LiftBoarding, TheRowMovesUpAsAWaveAndEndsOnePlaceOn)
    {
        std::vector<LB::Departure> leaving{ { 1, 20.0, 20.0, 10.0, 0, 0 } };
        const std::span<const LB::Departure> departures(leaving);
        for (const u32 index : { 1u, 5u, 20u })
        {
            EXPECT_FLOAT_EQ(LB::Ahead(departures, index, 10.0), static_cast<f32>(index));
            EXPECT_FLOAT_EQ(LB::Ahead(departures, index, 16.0), static_cast<f32>(index - 1));
            const f64 moves = LB::StandsUntil(departures, index, 0.0);
            EXPECT_GT(moves, 10.0);
            EXPECT_LT(moves, 16.0);
            EXPECT_FLOAT_EQ(LB::Ahead(departures, index, moves), static_cast<f32>(index)) << "not yet";
            EXPECT_DOUBLE_EQ(LB::StandsUntil(departures, index, moves + 0.5), moves + 0.5) << "it is moving";
            EXPECT_GT(LB::StandsUntil(departures, index, 16.0), 1.0e6) << "and then nobody else goes";
        }
        EXPECT_LT(LB::Ahead(departures, 1, 10.7), 0.8f);
        EXPECT_FLOAT_EQ(LB::Ahead(departures, 20, 10.7), 20.0f) << "the back has not noticed yet";
        EXPECT_FLOAT_EQ(LB::Ahead(departures, 0, 16.0), 0.0f) << "nobody ahead, nothing to move up to";
    }

    TEST(LiftBoarding, ARiderAndItsCarrierMeetAtOneSpeed)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            constexpr f64 step = 1.0 / 120.0;
            f32 lastSpeed = 0.0f;
            glm::vec3 last = LB::Taking(valley, 0, 0.0, valley.CarrierForward).Place.At;
            EXPECT_LT(std::abs(last.z - valley.Mark.z), 0.02f) << "on the mark when its carrier passes the wheel";
            for (f64 since = step; since < valley.TakenAfter() + 0.2; since += step)
            {
                const f32 carried = valley.CarrierForward + valley.RopeSpeed * static_cast<f32>(since);
                const auto moment = LB::Taking(valley, 0, since, carried);
                if (moment.Carried >= 1.0f)
                {
                    EXPECT_NEAR(lastSpeed, valley.RopeSpeed, 0.1f * valley.RopeSpeed) << "at the rope's speed when they meet";
                    EXPECT_NEAR(moment.Place.At.z, carried, valley.RopeSpeed * 0.25f);
                    break;
                }
                EXPECT_GE(moment.Place.At.z, carried - 1e-3f) << "the carrier comes from behind and never through it";
                const f32 speed = (moment.Place.At.z - last.z) / static_cast<f32>(step);
                EXPECT_GE(speed, lastSpeed - 1e-2f) << "it only gets faster";
                lastSpeed = speed;
                last = moment.Place.At;
            }
            EXPECT_GT(lastSpeed, 0.0f);
            const f32 end = valley.CarrierForward + valley.RopeSpeed * valley.TakenAfter();
            EXPECT_NEAR(LB::Taking(valley, 0, valley.TakenAfter(), end).Place.At.z, end, 1e-3f);
        }
    }

    TEST(LiftBoarding, OneWhoMissesASeatWaitsByTheMarkApartFromTheNext)
    {
        const auto machine = Machine(LB::Kind::TBar, 2);
        const auto valley = LB::PlanValley(machine, 1.5f);
        Lifts::Lift lift;
        constexpr u32 count = 24;
        for (u32 i = 0; i < count; ++i)
            lift.Queue.Add({ i + 1, 0, i % 2 ? Lifts::Skill::Beginner : Lifts::Skill::Intermediate });
        const auto departures = LB::Forecast(lift, machine, valley, true, 0, 0.0, 1.0e4);
        ASSERT_EQ(departures.Num(), static_cast<i32>(count));
        u32 missed = 0;
        for (i32 i = 0; i < departures.Num(); ++i)
        {
            const auto& departure = departures[i];
            EXPECT_EQ(departure.Rider, static_cast<u64>(i) + 1);
            EXPECT_GE(departure.Pass, departure.First);
            EXPECT_LT(departure.Leave, departure.First - 3.0);
            missed += departure.Pass > departure.First;
        }
        ASSERT_GT(missed, 2u);
        const std::span<const LB::Departure> all(departures.GetData(), count);
        for (f64 time = 0.0; time < departures.Last().Pass; time += 0.05)
        {
            std::vector<glm::vec3> there;
            for (u32 i = 0; i < count; ++i)
            {
                if (time < all[i].Pass)
                    there.push_back(LB::Waiting(valley, all, i, 100 + i, i + 1, time).Place.At);
            }
            for (sizet a = 0; a < there.size(); ++a)
                for (sizet b = a + 1; b < there.size(); ++b)
                    ASSERT_GT(Flat(there[a], there[b]), 0.3f) << "at " << time << " s";
        }
        // With the disruption off nobody misses.
        for (const auto& departure : LB::Forecast(lift, machine, valley, false, 0, 0.0, 1.0e4))
            EXPECT_DOUBLE_EQ(departure.Pass, departure.First);
    }

    // Two who stand side by side talk to each other: both at the same time, one telling to
    // its left and the other listening to its right, and only once they have stood there for
    // a while. The poses never jump, although the forecast knows only the next 5 s.
    TEST(LiftBoarding, NeighboursInTheQueueTalkToEachOther)
    {
        const auto machine = Machine(LB::Kind::Chair, 1);
        const auto valley = LB::PlanValley(machine, 1.2f);
        Lifts::Lift lift;
        constexpr u32 count = 60;
        for (u32 i = 0; i < count; ++i)
            lift.Queue.Add({ i + 1, 0, Lifts::Skill::Expert });
        u32 talking = 0;
        u32 strangers = 0;
        std::vector<LB::Moment> last;
        constexpr f64 frame = 0.05;
        for (f64 time = 100.0; time < 160.0; time += frame)
        {
            const auto departures = LB::Forecast(lift, machine, valley, false, 0, time, 5.0);
            const std::span<const LB::Departure> all(departures.GetData(), static_cast<sizet>(departures.Num()));
            std::vector<LB::Moment> now;
            for (u32 i = 0; i < count; ++i)
            {
                now.push_back(LB::Waiting(valley, all, i, i, i + 1, time, { true, 0.0 }));
                strangers += LB::Waiting(valley, all, i, i, i + 1, time, { true }).Look == LB::Pose::WaitTalk;
            }
            for (u32 i = 0; i < count; ++i)
            {
                if (now[i].Look != LB::Pose::WaitTalk)
                    continue;
                ++talking;
                const u32 later = static_cast<u32>(LB::LaterOfTwo(i).value());
                const u32 other = i == later ? i - 1 : later;
                EXPECT_EQ(now[other].Look, LB::Pose::WaitTalk) << i << " talks to nobody at " << time << " s";
                EXPECT_EQ(now[i].Share < 0.5f, i == later) << "the later one tells";
                const glm::vec3 to = now[other].Place.At - now[i].Place.At;
                const f32 yaw = now[i].Place.Yaw;
                const f32 left = to.x * std::cos(yaw) - to.z * std::sin(yaw);
                EXPECT_GT(i == later ? left : -left, 0.1f) << "on the side it turns to";
            }
            const auto isScene = [](LB::Pose pose)
            { return pose == LB::Pose::Wait || pose == LB::Pose::WaitCold || pose == LB::Pose::WaitTalk; };
            for (u32 i = 0; i < count && !last.empty(); ++i)
            {
                if (now[i].Look == last[i].Look)
                {
                    if (isScene(now[i].Look))
                        ASSERT_LT(std::abs(now[i].Share - last[i].Share), 0.06f) << i << " at " << time << " s";
                    continue;
                }
                for (const auto& moment : { last[i], now[i] })
                {
                    if (isScene(moment.Look))
                        ASSERT_LT(std::abs(std::remainder(moment.Share, 0.5f)), 0.06f) << i << " is in the middle of a scene at " << time << " s";
                }
            }
            last = std::move(now);
        }
        EXPECT_GT(talking, 100u);
        EXPECT_EQ(strangers, 0u) << "nobody talks to somebody who is not known to be there";
    }

    // At a lift whose carriers come every 25 s nobody leaves within the next 5 s for a while,
    // and the forecast is empty. That is still a forecast: people go on with what they are doing,
    // and it is not the same as knowing nothing, which is a lift far from the camera.
    TEST(LiftBoarding, AnEmptyForecastIsNotTheSameAsNone)
    {
        auto machine = Machine(LB::Kind::Chair, 1);
        machine.IntervalMs = 25'000;
        const auto valley = LB::PlanValley(machine, 1.2f);
        Lifts::Lift lift;
        constexpr u32 count = 30;
        for (u32 i = 0; i < count; ++i)
            lift.Queue.Add({ i + 1, 0, Lifts::Skill::Expert });
        u32 empty = 0, busyWhileEmpty = 0, turned = 0;
        std::vector<LB::Moment> last;
        for (f64 time = 100.0; time < 190.0; time += 0.05)
        {
            const auto departures = LB::Forecast(lift, machine, valley, false, 100, time, 5.0);
            const std::span<const LB::Departure> all(departures.GetData(), static_cast<sizet>(departures.Num()));
            const bool wasEmpty = all.empty();
            empty += wasEmpty;
            std::vector<LB::Moment> now;
            for (u32 i = 0; i < count; ++i)
            {
                now.push_back(LB::Waiting(valley, all, i, i, i + 1, time, { true }));
                busyWhileEmpty += wasEmpty && now[i].Look != LB::Pose::Stand;
                EXPECT_EQ(LB::Waiting(valley, {}, i, i, i + 1, time).Look, LB::Pose::Stand) << "control: with none, everybody just stands";
                if (last.empty() || now[i].Look == last[i].Look)
                    continue;
                ++turned;
                for (const auto& moment : { last[i], now[i] })
                {
                    if (moment.Look == LB::Pose::Wait || moment.Look == LB::Pose::WaitCold)
                        EXPECT_LT(std::abs(std::remainder(moment.Share, 0.5f)), 0.06f) << i << " is in the middle of a scene at " << time << " s";
                }
            }
            last = std::move(now);
        }
        EXPECT_GT(empty, 200u);
        EXPECT_GT(busyWhileEmpty, 500u);
        EXPECT_GT(turned, 30u);
    }

    // A queue was one figure many times over: seven of ten neighbours stood alike.
    TEST(LiftBoarding, NeighboursInAQueueDoNotStandAlike)
    {
        auto machine = Machine(LB::Kind::Chair, 1);
        machine.IntervalMs = 25'000;
        const auto valley = LB::PlanValley(machine, 1.2f);
        Lifts::Lift lift;
        constexpr u32 count = 40;
        for (u32 i = 0; i < count; ++i)
            lift.Queue.Add({ i + 1, 0, Lifts::Skill::Expert });
        u32 pairs = 0, alike = 0;
        std::vector<LB::Moment> last;
        for (f64 time = 100.0; time < 190.0; time += 0.05)
        {
            const auto departures = LB::Forecast(lift, machine, valley, false, 100, time, 5.0);
            const std::span<const LB::Departure> all(departures.GetData(), static_cast<sizet>(departures.Num()));
            std::vector<LB::Moment> now;
            for (u32 i = 0; i < count; ++i)
                now.push_back(LB::Waiting(valley, all, i, i, i + 1, time, { true, 0.0 }));
            constexpr f32 way = 1.0f / static_cast<f32>(LB::kWays);
            // Which figure an eye sees: a way to stand it is well into, a scene, or just standing.
            const auto figure = [&](const LB::Moment& moment)
            {
                if (moment.Look != LB::Pose::Stand)
                    return 100 + 2 * static_cast<i32>(moment.Look) + static_cast<i32>(moment.Share >= 0.5f);
                const f32 part = std::floor(moment.Way / way);
                return moment.Way - part * way > 0.5f * LB::kWayIn * way ? static_cast<i32>(part) : -1;
            };
            for (u32 i = 0; i < count; ++i)
            {
                if (!last.empty() && now[i].Look == LB::Pose::Stand && last[i].Look == LB::Pose::Stand)
                    ASSERT_LT(std::abs(std::remainder(now[i].Way - last[i].Way, way)), 0.02f) << i << " at " << time << " s: shifts, and does not jump";
                else if (!last.empty() && now[i].Look != last[i].Look)
                    ASSERT_LT(std::abs(std::remainder(last[i].Way + now[i].Way, way)), 0.02f) << i << " at " << time << " s: anything else begins and ends in Queue";
                // The one beside it and the one behind it.
                for (const u32 other : { i + 1, i + 4 })
                {
                    if (other >= count)
                        continue;
                    ++pairs;
                    alike += figure(now[i]) == figure(now[other]);
                }
            }
            last = std::move(now);
        }
        EXPECT_LT(alike, pairs / 3);
        // A hand over the eyes is up now and then, and never for long.
        u32 looks = 0, stands = 0;
        for (u64 person = 1; person <= 60; ++person)
        {
            f64 up = 0.0;
            for (f64 time = 0.0; time < 1'200.0; time += 0.1)
            {
                LB::Moment moment;
                LB::PassTheTime(person, time, moment);
                const bool looksOut = moment.Look == LB::Pose::Stand && moment.Way * static_cast<f32>(LB::kWays) > static_cast<f32>(LB::kWays - 1);
                stands += moment.Way > 0.0f;
                looks += looksOut;
                up = looksOut ? up + 0.1 : 0.0;
                ASSERT_LT(up, 4.3) << person << " at " << time << " s";
            }
        }
        EXPECT_GT(looks, 0u);
        EXPECT_LT(looks, stands / 25);
    }

    // Every fifth stood on somebody's skis: a row is 1.6 m behind the next one, and a ski is 1.9 m long.
    TEST(LiftBoarding, NobodyInAQueueStandsOnSomebodysSkis)
    {
        const auto valley = LB::PlanValley(Machine(LB::Kind::Chair, 2), 1.2f);
        constexpr u32 count = 120;
        u32 crossed = 0, stood = 0;
        std::vector<LB::Stance> places;
        for (u32 i = 0; i < count; ++i)
            places.push_back(LB::QueuePlace(valley, i, static_cast<f32>(i), { LB::Unit(i + 1, 21), LB::Unit(i + 1, 22) }));
        const auto crosses = [&](const LB::Stance& one, const LB::Stance& other)
        {
            // Points along the skis of one, in the frame of the other.
            for (const f32 side : { -0.12f, 0.12f })
            {
                for (f32 along = -0.88f; along <= 1.0f; along += 0.04f)
                {
                    const f32 c = std::cos(one.Yaw), s = std::sin(one.Yaw);
                    const glm::vec2 at(one.At.x + side * c + along * s - other.At.x, one.At.z - side * s + along * c - other.At.z);
                    const f32 oc = std::cos(other.Yaw), os = std::sin(other.Yaw);
                    const glm::vec2 local(at.x * oc - at.y * os, at.x * os + at.y * oc);
                    if (local.y > -0.88f && local.y < 1.0f && std::abs(std::abs(local.x) - 0.12f) < 0.06f)
                        return true;
                }
            }
            return false;
        };
        for (u32 i = 12; i < count; ++i) // behind where four files become two
        {
            ++stood;
            for (u32 other = i - 9; other < i; ++other)
            {
                if (crosses(places[i], places[other]))
                {
                    ++crossed;
                    break;
                }
            }
        }
        EXPECT_LT(crossed, stood / 10);
    }

    // Long gliding steps, as people take on skis: they took five a second, half a metre each.
    TEST(LiftBoarding, NobodyTripsAlongInTinySteps)
    {
        const auto machine = Machine(LB::Kind::Chair, 2);
        const auto valley = LB::PlanValley(machine, 1.2f);
        Lifts::Lift lift;
        constexpr u32 count = 24;
        for (u32 i = 0; i < count; ++i)
            lift.Queue.Add({ i + 1, 0, Lifts::Skill::Expert });
        constexpr f64 frame = 1.0 / 60.0;
        std::vector<LB::Moment> last;
        u32 walking = 0, aside = 0;
        for (f64 time = 2.0; time < 60.0; time += frame)
        {
            const auto departures = LB::Forecast(lift, machine, valley, false, 0, time, 8.0);
            const std::span<const LB::Departure> all(departures.GetData(), static_cast<sizet>(departures.Num()));
            std::vector<LB::Moment> now;
            for (u32 i = 0; i < count; ++i)
                now.push_back(LB::Waiting(valley, all, i, i, i + 1, time, { true }));
            for (u32 i = 0; i < count && !last.empty(); ++i)
            {
                aside += now[i].Look == LB::Pose::SideStep;
                if (now[i].Look != last[i].Look || (now[i].Look != LB::Pose::Shuffle && now[i].Look != LB::Pose::SideStep))
                    continue;
                ++walking;
                const f32 steps = 2.0f * std::abs(std::remainder(now[i].Share - last[i].Share, 1.0f)) / static_cast<f32>(frame);
                ASSERT_LT(steps, now[i].Look == LB::Pose::SideStep ? 3.3f : 2.8f) << "steps a second, " << i << " at " << time << " s";
            }
            last = std::move(now);
        }
        EXPECT_GT(walking, 500u);
        EXPECT_GT(aside, 100u) << "onto the mark";
        // At one pace, but for its first and its last moments.
        f32 before = 0.0f;
        for (f32 x = 0.01f; x <= 1.0f; x += 0.01f)
        {
            const f32 at = LB::Steadily(x);
            ASSERT_GE(at, before);
            ASSERT_LT(at - before, 0.01f * LB::kSteadyPeak + 1e-4f);
            before = at;
        }
        EXPECT_FLOAT_EQ(LB::Steadily(0.0f), 0.0f);
        EXPECT_FLOAT_EQ(LB::Steadily(1.0f), 1.0f);
        EXPECT_NEAR(LB::Steadily(0.5f), 0.5f, 1e-5f);
    }

    // Who comes or goes in the middle of something does it standing: only what fits between
    // the two is begun.
    TEST(LiftBoarding, NobodyBeginsWhatTheyCannotFinish)
    {
        u32 whole = 0, kept = 0;
        for (u64 person = 1; person <= 20; ++person)
        {
            for (const f64 from : { 0.0, 7.0, 31.0 })
            {
                LB::Moment before;
                for (f64 time = from; time <= from + 40.0; time += 0.05)
                {
                    LB::Moment free, moment;
                    LB::PassTheTime(person, time, free);
                    LB::PassTheTime(person, time, moment, from, from + 40.0);
                    whole += free.Look != LB::Pose::Stand;
                    kept += moment.Look != LB::Pose::Stand;
                    if (time > from && moment.Look == before.Look)
                    {
                        if (moment.Look != LB::Pose::Stand)
                            ASSERT_LT(std::abs(moment.Share - before.Share), 0.06f) << person << " at " << time;
                    }
                    else
                    {
                        // At the first instant, and wherever it changes.
                        for (const auto& either : { before, moment })
                        {
                            if (either.Look != LB::Pose::Stand)
                                ASSERT_LT(std::abs(std::remainder(either.Share, 0.5f)), 0.06f) << person << " at " << time;
                        }
                    }
                    before = moment;
                }
                EXPECT_TRUE(before.Look == LB::Pose::Stand || std::abs(std::remainder(before.Share, 0.5f)) < 0.06f) << person << " sets off in the middle";
            }
        }
        EXPECT_GT(kept, 0u);
        EXPECT_LT(kept, whole) << "control: some are cut without it";
    }

    // Who stands about has a way of standing: at any moment they do different things.
    TEST(LiftBoarding, PeopleWhoStandAboutStandDifferently)
    {
        std::set<std::pair<LB::Pose, i32>> ways;
        std::map<u64, std::map<std::pair<LB::Pose, i32>, u32>> often;
        for (u64 person = 1; person <= 40; ++person)
        {
            LB::Moment last;
            for (f64 time = 0.0; time < 600.0; time += 0.05)
            {
                LB::Moment moment;
                LB::PassTheTime(person, time, moment);
                const std::pair way{ moment.Look, static_cast<i32>(moment.Share >= 0.5f) };
                if (moment.Look != LB::Pose::Stand)
                    ++often[person][way];
                if (time < 0.025)
                    ways.insert(way);
                EXPECT_NE(moment.Look, LB::Pose::WaitTalk) << "alone";
                if (moment.Look == last.Look && moment.Look != LB::Pose::Stand && time > 0.0)
                    ASSERT_LT(std::abs(moment.Share - last.Share), 0.06f) << person << " at " << time << " s";
                last = moment;
            }
        }
        EXPECT_GE(ways.size(), 4u);
        std::set<std::pair<LB::Pose, i32>> favourites;
        for (const auto& [person, counts] : often)
            favourites.insert(std::ranges::max_element(counts, {}, [](const auto& entry)
                                                       { return entry.second; })
                                  ->first);
        EXPECT_GE(favourites.size(), 3u) << "not everybody has the same one";
    }

    namespace
    {
        // A lift that loads as Lifts' Dispatch does when nobody misses a seat, a minute at a time.
        struct Drive
        {
            Lifts::Machine Machine;
            u32 Ride = 60;
            Lifts::Lift Lift;
            u64 Now = 3'600;

            void Tick()
            {
                const u64 phase = Lift.CarrierPhaseMs;
                const u64 total = phase + 60'000;
                for (u64 at = Machine.IntervalMs; at <= total; at += Machine.IntervalMs)
                {
                    const u64 pass = Now * 1'000 + at - phase;
                    for (u32 slot = 0; slot < Machine.CarrierCapacity && Lift.QueueLength() > 0; ++slot)
                    {
                        const auto front = Lift.Queue[static_cast<i32>(Lift.QueueHead)];
                        Lift.Line.Add({ front.Id, pass / 1'000 + Ride, front.Level });
                        ++Lift.QueueHead;
                        ++Lift.BoardedToday;
                    }
                }
                Lift.CarrierPhaseMs = static_cast<u32>(total % Machine.IntervalMs);
                Now += 60;
                while (Lift.OnLine() > 0 && Lift.Line[static_cast<i32>(Lift.LineHead)].Since <= Now)
                    ++Lift.LineHead;
            }
        };
    } // namespace

    // A tick takes who has boarded off the queue, and the forecast made then no longer knows
    // of the move of the row they caused a moment before. What people are doing in the queue
    // comes from the forecast, so nobody may begin in the middle of a scene because of that,
    // or drop out of one.
    TEST(LiftBoarding, ATickThatTakesWhoBoardedOffTheQueueStartsNobodyInTheMiddleOfAScene)
    {
        const auto isScene = [](LB::Pose pose)
        { return pose == LB::Pose::Wait || pose == LB::Pose::WaitCold || pose == LB::Pose::WaitTalk; };
        struct Type
        {
            LB::Kind Kind;
            u32 Seats;
            u32 IntervalMs;
            f32 HalfGauge;
        };
        for (const auto& type : { Type{ LB::Kind::TBar, 2, 8'000, 1.5f }, Type{ LB::Kind::Chair, 1, 7'500, 1.2f }, Type{ LB::Kind::Chair, 2, 8'182, 2.1f },
                                  Type{ LB::Kind::RopeTow, 1, 6'000, 0.9f } })
        {
            SCOPED_TRACE(std::to_string(type.IntervalMs) + " ms");
            Drive drive;
            drive.Machine = Machine(type.Kind, type.Seats);
            drive.Machine.IntervalMs = type.IntervalMs;
            drive.Now = 9 * 3'600;
            for (u64 id = 1; id <= 140; ++id)
                drive.Lift.Queue.Add({ id, 0, Lifts::Skill::Expert });
            const auto valley = LB::PlanValley(drive.Machine, type.HalfGauge);
            for (u32 slot = 0; slot < type.Seats; ++slot)
                EXPECT_GE(LB::LeadSeconds(valley, slot), LB::ForgottenAfterSeconds()) << "slot " << slot;
            std::map<u64, LB::Moment> last;
            const auto watch = [&](f64 from, f64 until)
            {
                for (f64 time = from; time < until; time += 0.05)
                {
                    const auto departures = LB::Forecast(drive.Lift, drive.Machine, valley, false, drive.Now, time, 5.0);
                    const std::span<const LB::Departure> all(departures.GetData(), static_cast<sizet>(departures.Num()));
                    std::map<u64, LB::Moment> now;
                    for (u32 i = 0; i < drive.Lift.QueueLength(); ++i)
                    {
                        const u64 id = drive.Lift.Queue[static_cast<i32>(drive.Lift.QueueHead + i)].Id;
                        now[id] = LB::Waiting(valley, all, i, drive.Lift.BoardedToday + i, id, time, { true, 0.0 });
                    }
                    for (const auto& [id, moment] : now)
                    {
                        const auto before = last.find(id);
                        if (before == last.end())
                            continue;
                        if (moment.Look == before->second.Look)
                        {
                            if (isScene(moment.Look))
                                EXPECT_LT(std::abs(moment.Share - before->second.Share), 0.06f) << id << " at " << time << " s";
                            continue;
                        }
                        for (const auto& either : { before->second, moment })
                        {
                            if (isScene(either.Look))
                                EXPECT_LT(std::abs(std::remainder(either.Share, 0.5f)), 0.06f) << id << " is in the middle of a scene at " << time << " s";
                        }
                    }
                    last = std::move(now);
                }
            };
            for (u32 minute = 0; minute < 8; ++minute)
            {
                last.clear();
                watch(static_cast<f64>(drive.Now) + 56.0, static_cast<f64>(drive.Now) + 60.0);
                drive.Tick();
                watch(static_cast<f64>(drive.Now), static_cast<f64>(drive.Now) + 4.0);
            }
            EXPECT_GT(drive.Lift.BoardedToday, 50u) << "control: people boarded";
        }
    }

    // Whoever is in front may have missed a seat before the tick the forecast is made at. The
    // lift says which (Lift::FrontOfferedMs), so that guest is by the mark and not in the
    // queue. That the lift says it, and that the forecast made anew is the one of a tick ago:
    // KestrelLiftTool.TheForecastIsWhatTheMachineThenDoes.
    TEST(LiftBoarding, WhoMissedASeatIsStillByTheMarkAfterTheTick)
    {
        const auto machine = Machine(LB::Kind::TBar, 2);
        const auto valley = LB::PlanValley(machine, 1.5f);
        Lifts::Lift lift;
        lift.Queue.Add({ 1, 1'100, Lifts::Skill::Beginner });
        lift.Queue.Add({ 2, 1'110, Lifts::Skill::Expert });
        lift.CarrierPhaseMs = 3'000; // the last carrier passed at 1197 s
        lift.LoadCredit = 60;
        auto departures = LB::Forecast(lift, machine, valley, true, 1'200, 1'200.0, 1.0e4);
        ASSERT_EQ(departures.Num(), 2);
        EXPECT_NEAR(departures[0].First, 1'205.0, 1e-6) << "offered none so far";
        lift.FrontOfferedMs = 1'197'000;
        lift.FrontOfferedSeat = 1;
        departures = LB::Forecast(lift, machine, valley, true, 1'200, 1'200.0, 1.0e4);
        ASSERT_EQ(departures.Num(), 2);
        EXPECT_NEAR(departures[0].First, 1'197.0, 1e-6);
        EXPECT_EQ(departures[0].Slot, 1u);
        EXPECT_NEAR(departures[0].Pass, 1'205.0, 1e-6);
        EXPECT_LT(departures[0].Leave, 1'200.0) << "it left its place in the queue before the tick";
        EXPECT_NEAR(departures[1].First, 1'205.0, 1e-6) << "the next one has missed nothing";
    }

    // Who is known to come is boarded as the machine will board them: behind the queue, on the
    // first carrier that passes after the second they join in, also inside a tick (#2191).
    TEST(LiftBoarding, ThoseWhoWillJoinAreForeseenBehindTheQueueOnTheNextCarrier)
    {
        const auto machine = Machine(LB::Kind::TBar, 2); // a carrier every 8 s
        const auto valley = LB::PlanValley(machine, 1.5f);
        Lifts::Lift lift;
        for (u64 id = 1; id <= 3; ++id)
            lift.Queue.Add({ id, 0, Lifts::Skill::Expert });
        const std::array<LB::Joiner, 5> joining{ { { 11, 1'205, Lifts::Skill::Expert },
                                                   { 12, 1'217, Lifts::Skill::Beginner },
                                                   { 13, 1'232, Lifts::Skill::Expert },
                                                   { 14, 1'233, Lifts::Skill::Expert },
                                                   { 15, 1'239, Lifts::Skill::Expert } } };
        const auto departures = LB::Forecast(lift, machine, valley, false, 1'200, 1'200.0, 1.0e4, joining);
        ASSERT_EQ(departures.Num(), 8);
        // The third in the queue shares with the first who joins; the one who joins at the very
        // second a carrier passes has the next one, with whoever joins before that goes.
        const std::array<f64, 8> passes{ 1'208.0, 1'208.0, 1'216.0, 1'216.0, 1'224.0, 1'240.0, 1'240.0, 1'248.0 };
        for (i32 i = 0; i < 8; ++i)
        {
            EXPECT_EQ(departures[i].Rider, static_cast<u64>(i < 3 ? i + 1 : i + 8));
            EXPECT_NEAR(departures[i].Pass, passes[static_cast<sizet>(i)], 1e-6) << i;
            EXPECT_NEAR(departures[i].First, passes[static_cast<sizet>(i)], 1e-6) << "no seat is missed that was not theirs to take";
        }
        // Without them the queue alone, as before.
        EXPECT_EQ(LB::Forecast(lift, machine, valley, false, 1'200, 1'200.0, 1.0e4).Num(), 3);
    }

    TEST(LiftBoarding, RidersLeaveTheTopAtTheRopesSpeedAndStopClearOfIt)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            for (const u32 seat : { 0u, valley.Seats - 1u })
            {
                const auto start = LB::Leaving(summit, valley.Seats, seat, 0.0);
                EXPECT_NEAR(start.Place.At.x, summit.HalfGauge + LB::SeatAcross(summit.Type, valley.Seats, seat), 1e-3f) << "where the carrier had it";
                EXPECT_NEAR(start.Place.At.z, summit.Release, 1e-3f);
                EXPECT_FLOAT_EQ(start.Share, 0.0f) << "still in the ride's pose";
                const auto soon = LB::Leaving(summit, valley.Seats, seat, 0.05);
                EXPECT_NEAR(glm::distance(start.Place.At, soon.Place.At) / 0.05f, summit.RopeSpeed, 0.1f * summit.RopeSpeed);
                const auto end = LB::Leaving(summit, valley.Seats, seat, 100.0);
                EXPECT_LT(Flat(end.Place.At, summit.Clear), 0.5f);
                EXPECT_GT(end.Place.At.x, summit.HalfGauge + 1.5f) << "to one side, off the carriers' way";
                EXPECT_EQ(end.Look, LB::Pose::Stand);
            }
            if (valley.Seats > 1)
            {
                const auto left = LB::ClearPlace(summit, valley.Seats, 0);
                const auto right = LB::ClearPlace(summit, valley.Seats, 1);
                EXPECT_NEAR(Flat(left.At, right.At), 0.92f, 0.02f) << "two who rode together do not end in one place";
                EXPECT_LT(Flat(left.At, LB::Leaving(summit, valley.Seats, 0, 100.0).Place.At), 1e-3f) << "where the way out ends";
            }
            EXPECT_LT(summit.ExitSeconds(), 6.0f) << "stopped before the next carrier's riders come";
        }
    }

    // The owner saw riders let go beside the wheel, past the notice (#2284). At the speeds the lifts
    // are sold with: the hand is open before the notice, which stands where the model has it, and
    // nothing of a rider or their skis comes near the wheel or the cord behind it.
    TEST(LiftBoarding, RidersHaveLetGoAtTheNoticeAndStayClearOfTheWheel)
    {
        struct Case
        {
            const char* Name;
            const char* Model;
            LB::Kind Type;
            u32 Seats;
            u32 SpeedMm;
            f32 HalfGauge;
        };
        for (const auto& lift : { Case{ "rope tow", "RopeTow/RopeTowReturn", LB::Kind::RopeTow, 1, 2'500, 0.9f }, Case{ "T-bar", "TBar/TBarTopStation", LB::Kind::TBar, 2, 3'000, 1.5f } })
        {
            SCOPED_TRACE(lift.Name);
            auto machine = Machine(lift.Type, lift.Seats);
            machine.RopeSpeedMm = lift.SpeedMm;
            const auto summit = LB::PlanSummit(machine, lift.HalfGauge);
            ASSERT_TRUE(summit.Notice);

            std::ifstream file(ProjectDirectory() / "Assets/Models/Lifts" / (std::string(lift.Model) + ".gltf"));
            ASSERT_TRUE(file);
            const auto model = nlohmann::json::parse(file);
            std::optional<f32> stands;
            for (const auto& mesh : model.at("meshes"))
            {
                for (const auto& part : mesh.at("primitives"))
                {
                    if (model.at("materials").at(part.at("material").get<sizet>()).at("name") == "TrimSigns")
                        stands = model.at("accessors").at(part.at("attributes").at("POSITION").get<sizet>()).at("min").at(2).get<f32>();
                }
            }
            ASSERT_TRUE(stands) << "the station has lost its notice";
            EXPECT_NEAR(*stands, *summit.Notice, 0.02f);

            for (const u32 seat : { 0u, lift.Seats - 1u })
            {
                EXPECT_LT(LB::Leaving(summit, lift.Seats, seat, LB::kHandOpenSeconds).Place.At.z, *summit.Notice) << "still holds on past the notice";
                EXPECT_LT(LB::Leaving(summit, lift.Seats, seat, 0.0).Place.At.z, *summit.Notice - 1.0f);
            }
        }

        // The rope tow's wheel lies at the height of the hips, the T-bar's five metres up.
        auto tow = Machine(LB::Kind::RopeTow, 1);
        tow.RopeSpeedMm = 2'500;
        const auto summit = LB::PlanSummit(tow, 0.9f);
        EXPECT_LT(summit.Release, *summit.Notice - 1.9f) << "1 m cannot be seen (#2284)";
        EXPECT_LT(std::abs(LB::Leaving(summit, 1, 0, LB::kHandOpenSeconds).Place.Yaw), glm::radians(3.0f)) << "turns while the hand still holds on";
        // The machine hands the rider over UnloadSeconds after the top (LiftTypes.olocontent). The reserve is for a
        // rope longer than the ride is counted from; on very uneven ground the last of the slide is after the handover.
        EXPECT_LT(summit.ExitSeconds(), 3.0f - summit.Release / summit.RopeSpeed - 0.75f) << "handed over while still sliding";
        constexpr f32 wheel = 0.99f, tips = 1.1f, tails = -0.85f;       // build_rope_tow.py; the skis from the boots
        constexpr glm::vec2 cord(1.72f, -0.80f), board(1.625f, 2.375f); // the cord's outer post; the notice from side to side
        for (f32 since = 0.0f; since < summit.ExitSeconds() + 1.0f; since += 0.02f)
        {
            const auto place = LB::Leaving(summit, 1, 0, since).Place;
            for (f32 along = tails; along <= tips; along += 0.05f)
            {
                const glm::vec2 ski(place.At.x + along * std::sin(place.Yaw), place.At.z + along * std::cos(place.Yaw));
                ASSERT_GT(glm::length(ski), wheel + 1.5f) << since << " s after letting go";
                ASSERT_TRUE(ski.y < cord.y - 0.35f || ski.x > cord.x + 0.35f) << "in the cord " << since << " s after letting go, at x " << ski.x;
                // The notice's post stands in the snow in the middle of its board.
                ASSERT_GT(glm::distance(ski, glm::vec2(0.5f * (board.x + board.y), *summit.Notice)), 0.4f) << "a ski at the notice's post";
            }
            // The board hangs at the height of the head.
            EXPECT_GT(glm::distance(glm::vec2(place.At.x, place.At.z), glm::vec2(std::clamp(place.At.x, board.x, board.y), *summit.Notice)), 0.4f) << "a shoulder in the notice";
        }
    }

    // Films showed riders whirled round by a quarter turn while they still sat, and then sliding
    // away as they would stand in a queue.
    TEST(LiftBoarding, RidersGetUpFirstThenTurnAndSlideOnBentKnees)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            const bool chair = summit.Type == LB::Kind::Chair;
            constexpr f64 frame = 1.0 / 60.0;
            auto last = LB::Leaving(summit, valley.Seats, 0, 0.0);
            f32 turned = 0.0f;
            for (f64 since = frame; since < summit.ExitSeconds() + 1.0; since += frame)
            {
                const auto now = LB::Leaving(summit, valley.Seats, 0, since);
                const f32 speed = glm::distance(now.Place.At, last.Place.At) / static_cast<f32>(frame);
                const f32 turn = std::abs(std::remainder(now.Place.Yaw - last.Place.Yaw, 6.2831853f)) / static_cast<f32>(frame);
                turned = std::max(turned, std::abs(now.Place.Yaw));
                // The outer one of two goes the longer way round.
                ASSERT_LT(speed, (valley.Seats > 1 ? 1.35f : 1.1f) * summit.RopeSpeed) << since << " s";
                ASSERT_LT(glm::degrees(turn), chair ? 170.0f : 260.0f) << since << " s";
                const bool gettingUp = now.Look == LB::Pose::GetOffBar || now.Look == LB::Pose::GetOffChair;
                if (chair && gettingUp && now.Share < 0.5f)
                    ASSERT_LT(glm::degrees(std::abs(now.Place.Yaw)), valley.Seats > 1 ? 13.0f : 5.0f) << "but for sliding apart, still sits after " << since << " s";
                if (speed > 0.6f)
                    ASSERT_NE(now.Look, LB::Pose::Stand) << "slides at " << speed << " m a second after " << since << " s";
                last = now;
            }
            EXPECT_GT(glm::degrees(turned), 60.0f) << "control: it does turn aside";
            EXPECT_EQ(last.Look, LB::Pose::Stand);
        }
    }

    // Whether one instant of the attendant's goes on into the next: inside one clip, or where both are at rest.
    static bool GoesOn(const LB::Duty& from, const LB::Duty& to)
    {
        using enum LB::Duty::Work;
        constexpr f32 scene = 1.0f / static_cast<f32>(LB::kDutyScenes);
        const auto off = [](const LB::Duty& duty, f32 share)
        { return std::abs(std::remainder(share, duty.What == Waits ? scene : 1.0f)); };
        return from.What == to.What ? off(to, to.Share - from.Share) < 0.01f : off(from, from.Share) < 0.01f && off(to, to.Share) < 0.01f;
    }

    TEST(LiftBoarding, TheAttendantHelpsWhenSomebodyBoardsAndIsNeverFrozenOtherwise)
    {
        using enum LB::Duty::Work;
        constexpr f64 frame = 0.01;
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            const auto help = valley.Type == LB::Kind::TBar ? HandsBar : Helps;
            // Somebody on every carrier, then gaps, and then nobody for two minutes; each known 9 s before.
            std::vector<f64> passes;
            for (f64 at = 10.0; at < 60.0; at += 8.0)
                passes.push_back(at);
            for (const f64 gap : { 6.0, 12.0, 15.3, 22.1, 27.9, 33.4, 120.0, 8.0 })
                passes.push_back(passes.back() + gap);
            LB::Duty last;
            f64 helped = 0.0, still = 0.0, stillest = 0.0;
            std::set<i32> scenes;
            for (f64 time = 0.0; time < passes.back() + 20.0; time += frame)
            {
                f64 since = 1.0e9, until = 1.0e9;
                u64 round = 0;
                for (const f64 pass : passes)
                {
                    if (pass <= time)
                    {
                        since = time - pass;
                        ++round;
                    }
                    else if (pass - time < 9.0)
                        until = std::min(until, pass - time);
                }
                if (since > 70.0)
                    since = 1.0e9; // that carrier's rider has left the lift
                const auto duty = LB::AttendantDuty(valley, since, until, time, round);
                ASSERT_TRUE(time < frame || GoesOn(last, duty)) << time << " s: from " << last.Share << " to " << duty.Share;
                ASSERT_TRUE(duty.What == Waits || duty.What == help) << time;
                helped += duty.What == help ? frame : 0.0;
                if (duty.What == Waits && duty.Share > 0.0f)
                    scenes.insert(std::min(static_cast<i32>(duty.Share * static_cast<f32>(LB::kDutyScenes)), static_cast<i32>(LB::kDutyScenes) - 1));
                still = duty.What == last.What && std::abs(duty.Share - last.Share) < 1e-7f ? still + frame : 0.0;
                stillest = std::max(stillest, still);
                last = duty;
            }
            EXPECT_NEAR(helped, 3.0 * static_cast<f64>(passes.size()), 0.5);
            EXPECT_EQ(scenes.size(), LB::kDutyScenes);
            EXPECT_LT(stillest, 2.6) << "no scene is that short";
        }
        // Somebody on every bar: no still moment at all.
        const auto valley = LB::PlanValley(Machine(LB::Kind::TBar, 2), 1.5f);
        f32 before = -1.0f;
        for (f64 time = 0.0; time < 80.0; time += frame)
        {
            const f64 since = std::fmod(time, 8.0);
            const f32 share = LB::AttendantDuty(valley, since, 8.0 - since, time, static_cast<u64>(time / 8.0)).Share;
            ASSERT_NE(share, before) << time;
            before = share;
        }
    }

    TEST(LiftBoarding, TheBarIsInTheHandOnTheWayItComes)
    {
        // The clip's hand is where the bar's end is, at any speed of the rope.
        for (const f32 speed : { 2.0f, 3.0f })
        {
            auto valley = LB::PlanValley(Machine(LB::Kind::TBar, 2), 1.5f);
            valley.RopeSpeed = speed;
            u32 held = 0;
            for (f32 along = 0.0f; along < 5.0f; along += 0.01f)
            {
                const auto duty = LB::AttendantDuty(valley, along / speed, 1.0e9, 0.0);
                if (duty.What != LB::Duty::Work::HandsBar)
                    continue;
                const auto hand = LB::BarInHand(duty.Share);
                if (hand.Weight < 0.999f)
                    continue;
                ++held;
                // The attendant looks across the rope: their left is down the line.
                EXPECT_NEAR(valley.Attendant.z - hand.End.x, along, 0.005f);
                EXPECT_NEAR(valley.Attendant.x + hand.End.z, valley.HalfGauge - LB::kBarEndAcross, 0.005f);
            }
            EXPECT_GT(held, 100u) << "a metre";
        }
        EXPECT_EQ(LB::BarInHand(0.0f).Weight, 0.0f);
        EXPECT_EQ(LB::BarInHand(1.0f).Weight, 0.0f);
    }

    TEST(LiftBoarding, PeopleWhoWaitStayOffTheGroundALiftNeeds)
    {
        for (const auto& [name, valley, summit] : Stations())
        {
            SCOPED_TRACE(name);
            const glm::vec2 node(120.0f, -40.0f);
            const glm::vec2 forward = glm::normalize(glm::vec2(1.0f, 2.0f));
            for (const bool top : { false, true })
            {
                TArray<LB::Area> areas;
                if (top)
                    LB::AddAreas(summit, node, forward, areas);
                else
                    LB::AddAreas(valley, node, forward, areas);
                const std::span<const LB::Area> kept(areas.GetData(), static_cast<sizet>(areas.Num()));
                u32 inside = 0;
                for (u64 guest = 1; guest <= 2'000; ++guest)
                {
                    const auto place = LB::PlaceBeside(guest, node, kept);
                    EXPECT_LE(glm::length(place.Offset), 13.0f + 1e-3f);
                    EXPECT_GE(glm::length(place.Offset), 5.0f - 1e-3f);
                    inside += std::ranges::any_of(kept, [&](const LB::Area& area)
                                                  { return area.Contains(node + place.Offset); });
                }
                EXPECT_LE(inside, 4u) << (top ? "top" : "valley");
                for (f32 at = 0.0f; top && at <= summit.Path.Length(); at += 0.1f)
                {
                    const auto place = summit.Path.At(at).At;
                    const glm::vec2 world = node + place.x * glm::vec2(forward.y, -forward.x) + place.z * forward;
                    EXPECT_TRUE(std::ranges::any_of(kept, [&](const LB::Area& area)
                                                    { return area.Contains(world); }))
                        << "somebody may wait on the way out, at " << place.x << ", " << place.z;
                }
            }
            // Nobody waits in the snow ramp of a way in.
            TArray<LB::Area> kept;
            LB::AddAreas(valley, glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), kept);
            const glm::vec4& ramp = valley.Ramp;
            for (const glm::vec2 at : { glm::vec2(ramp.x, ramp.y), glm::vec2(ramp.z, ramp.y), glm::vec2(ramp.z, ramp.w), glm::vec2(ramp.x, ramp.w) })
                EXPECT_TRUE(ramp.z <= ramp.x || std::ranges::any_of(kept, [&](const LB::Area& area)
                                                                    { return area.Contains(at); }))
                    << at.x << ", " << at.y;
            // The attendant is not in the way of the people it helps.
            EXPECT_GT(Flat(valley.Attendant, valley.Mark), 0.6f);
            EXPECT_GT(Flat(valley.Attendant, valley.Path.Points[valley.Path.Count - 1].At), 0.35f);
            EXPECT_FALSE(Inside(valley.Queue.Points[valley.Queue.Count - 2].At, valley.Footprint)) << "the queue leaves the station's walls";
        }
    }

    // The films showed the next rider of a single chair squatting on nothing for two seconds.
    TEST(LiftBoarding, NobodyBendsTheirKneesForAChairBeforeItsLastSecond)
    {
        for (const u32 seats : { 1u, 2u })
        {
            const auto plan = LB::PlanValley(Machine(LB::Kind::Chair, seats), 1.25f);
            const auto share = [&](f64 since)
            { return LB::Taking(plan, 0, since, static_cast<f32>(since * plan.RopeSpeed) + plan.CarrierForward).Share; };
            // When the chair reaches the rider and the take begins.
            const f64 comes = (plan.Mark.z - plan.TakeReach() - plan.CarrierForward) / plan.RopeSpeed;
            EXPECT_FLOAT_EQ(share(comes - 1.01), 0.0f) << seats << ": still standing";
            EXPECT_NEAR(share(comes - 0.6), 0.25f, 0.01f) << seats;
            EXPECT_NEAR(share(comes), 0.5f, 0.01f) << seats << ": ready as it comes";
            f32 last = 0.0f;
            for (f64 since = comes - 1.5; since < plan.TakenAfter(); since += 1.0 / 60.0)
            {
                const f32 now = share(since);
                EXPECT_GE(now, last) << seats << " at " << since;
                EXPECT_LT(now - last, 0.03f) << seats << " at " << since;
                last = now;
            }
            // Over a ridge the rope is longer than its line, and the chair comes sooner than the plan says.
            last = 0.0f;
            for (f64 since = comes - 1.5; since < plan.TakenAfter(); since += 1.0 / 60.0)
            {
                const f32 now = LB::Taking(plan, 0, since, static_cast<f32>(since * plan.RopeSpeed * 1.15) + plan.CarrierForward).Share;
                EXPECT_LT(now - last, 0.03f) << seats << " over a ridge at " << since;
                last = now;
            }
        }
    }

    // A queue lies beside a road or a piste, never on it, whatever the lift, and still has a place of its own for
    // everybody in it; one with too little room says so.
    TEST(LiftBoarding, AFullQueueStandsBesideRoadsAndPistes)
    {
        struct Site
        {
            const char* Name;
            std::vector<LB::KeepOut> Around;
            bool Cramped;
        };
        const std::vector<Site> sites{
            { "nothing near it", { { { -80.0f, 90.0f }, { 80.0f, 90.0f }, 5.0f, false, false, true } }, false },
            { "a road right behind it", { { { -80.0f, -18.0f }, { 80.0f, -18.0f }, 5.0f, false, false, true } }, false },
            { "a road farther back", { { { -80.0f, -46.0f }, { 80.0f, -40.0f }, 5.0f, false, false, true } }, false },
            // Another run begins at the station: its first metres are free, then it takes up all the ground behind.
            { "a piste going on from it", { { { 0.0f, -12.0f }, { 4.0f, -140.0f }, 12.0f, true, false, false } }, false },
            { "a piste going on, a road behind",
              { { { 0.0f, -12.0f }, { 4.0f, -140.0f }, 12.0f, true, false, false }, { { -80.0f, -70.0f }, { 80.0f, -70.0f }, 5.0f, false, false, true } },
              false },
            { "a road behind, pistes at both sides",
              { { { -90.0f, -26.0f }, { 90.0f, -26.0f }, 5.0f, false, false, true }, { { -13.0f, -60.0f }, { -13.0f, 90.0f }, 5.0f }, { { 18.0f, -60.0f }, { 18.0f, 90.0f }, 5.0f } },
              true },
        };
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 1u }, { LB::Kind::Chair, 2u } })
        {
            for (const auto& site : sites)
            {
                SCOPED_TRACE(std::string(site.Name) + ", lift " + std::to_string(static_cast<u32>(kind)) + " with " + std::to_string(seats));
                const auto plain = LB::PlanValley(Machine(kind, seats), 1.5f);
                auto plan = plain;
                LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, site.Around);
                EXPECT_EQ(plan.Cramped, site.Cramped);
                EXPECT_EQ(plan.Tightness < 1.0f, site.Cramped);
                std::vector<glm::vec2> places;
                u32 onIt = 0;
                f32 nearest = 1e9f, farthest = 0.0f;
                for (u32 i = 0; i < 200; ++i)
                {
                    const auto at = LB::QueuePlace(plan, i, static_cast<f32>(i), { LB::Unit(i, 21), LB::Unit(i, 22) }).At;
                    const glm::vec2 here(at.x, at.z);
                    if (!site.Cramped)
                        onIt += std::ranges::any_of(site.Around, [&](const LB::KeepOut& one)
                                                    { return one.Contains(here); });
                    else
                        onIt += std::ranges::any_of(site.Around, [&](const LB::KeepOut& one)
                                                    { return one.Road && one.Contains(here); });
                    for (const auto& other : places)
                        nearest = std::min(nearest, glm::distance(here, other));
                    if (!places.empty())
                        farthest = std::max(farthest, glm::distance(here, places.back()));
                    places.push_back(here);
                }
                EXPECT_EQ(onIt, 0u);
                // As close as in a straight queue, or by as much closer as it says; and all in one line.
                f32 usual = 1e9f;
                for (u32 i = 0; i < 40; ++i)
                {
                    for (u32 j = 0; j < i; ++j)
                        usual = std::min(usual, glm::distance(LB::QueuePlace(plain, i, static_cast<f32>(i), { LB::Unit(i, 21), LB::Unit(i, 22) }).At,
                                                              LB::QueuePlace(plain, j, static_cast<f32>(j), { LB::Unit(j, 21), LB::Unit(j, 22) }).At));
                }
                EXPECT_GT(nearest, 0.55f * usual * plan.Tightness);
                EXPECT_LT(farthest, 7.0f);
            }
        }
    }

    // A turning circle is a strip without length: a way through its middle crosses it all the same.
    TEST(LiftBoarding, AWayThroughACircleCrossesIt)
    {
        const LB::KeepOut circle{ { 0.0f, 0.0f }, { 0.0f, 0.0f }, 5.0f };
        EXPECT_TRUE(circle.Crosses({ -10.0f, 0.0f }, { 10.0f, 0.0f }));
        EXPECT_TRUE(circle.Crosses({ -10.0f, 4.0f }, { 10.0f, 4.0f }));
        EXPECT_FALSE(circle.Crosses({ -10.0f, 6.0f }, { 10.0f, 6.0f }));
        EXPECT_FALSE(circle.Crosses({ -10.0f, 0.0f }, { -6.0f, 0.0f }));
        EXPECT_TRUE(circle.Crosses({ 1.0f, 1.0f }, { 1.0f, 1.0f })) << "somebody in it";
        const LB::KeepOut strip{ { 0.0f, -20.0f }, { 0.0f, 20.0f }, 2.0f };
        EXPECT_TRUE(strip.Crosses({ -10.0f, -3.0f }, { 10.0f, 8.0f }));
        EXPECT_TRUE(strip.Crosses({ 1.0f, 30.0f }, { 1.0f, 10.0f }));
        EXPECT_FALSE(strip.Crosses({ 3.0f, -30.0f }, { 3.0f, 30.0f })) << "beside it";
        EXPECT_FALSE(strip.Crosses({ -10.0f, 23.0f }, { 10.0f, 23.0f }));
    }

    // Roads on all sides and more people than the lanes between them hold: nobody stands on the road.
    TEST(LiftBoarding, WhoFindsNoPlaceInABoxedInQueueStandsCloserAndNotOnTheRoad)
    {
        const auto road = [](glm::vec2 a, glm::vec2 b)
        { return LB::KeepOut{ a, b, 5.0f, false, false, true }; };
        const std::vector<LB::KeepOut> box{ road({ -60.0f, -24.0f }, { 60.0f, -24.0f }), road({ -14.0f, -60.0f }, { -14.0f, 60.0f }), road({ 18.0f, -60.0f }, { 18.0f, 60.0f }) };
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 2u } })
        {
            SCOPED_TRACE(static_cast<u32>(kind));
            auto plan = LB::PlanValley(Machine(kind, seats), 1.5f);
            LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, box);
            EXPECT_TRUE(plan.Cramped);
            EXPECT_LT(plan.Queue.Length(), LB::QueueDistance(plan, 400.0f)) << "control: more than it holds";
            f32 nearest = 1e9f;
            std::vector<glm::vec2> places;
            for (u32 i = 0; i < 400; ++i)
            {
                const auto at = LB::QueuePlace(plan, i, static_cast<f32>(i), { LB::Unit(i, 21), LB::Unit(i, 22) }).At;
                const glm::vec2 here(at.x, at.z);
                EXPECT_TRUE(std::ranges::none_of(box, [&](const LB::KeepOut& one)
                                                 { return one.Contains(here); }))
                    << i << " at " << here.x << ", " << here.y;
                if (LB::QueueDistance(plan, static_cast<f32>(i)) < 1.3f * plan.Queue.Length())
                {
                    for (const glm::vec2 other : places)
                        nearest = std::min(nearest, glm::distance(here, other));
                    places.push_back(here);
                }
            }
            EXPECT_GT(nearest, 0.03f) << "and nobody quite in another";
        }
    }

    // The same where hardly any room is left: nobody of those is on what is built at the station either.
    TEST(LiftBoarding, WhoFindsNoPlaceInABoxedInQueueKeepsOffTheStation)
    {
        const auto road = [](glm::vec2 a, glm::vec2 b)
        { return LB::KeepOut{ a, b, 5.0f, false, false, true }; };
        const std::vector<LB::KeepOut> box{ road({ -60.0f, -12.0f }, { 60.0f, -12.0f }), road({ -10.0f, -60.0f }, { -10.0f, 60.0f }), road({ 12.0f, -60.0f }, { 12.0f, 60.0f }) };
        u32 folded = 0;
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 1u }, { LB::Kind::Chair, 2u } })
        {
            SCOPED_TRACE(std::format("{} {}", static_cast<u32>(kind), seats));
            auto plan = LB::PlanValley(Machine(kind, seats), 1.2f);
            LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, box);
            if (plan.Head == 0)
                continue; // the station itself stands on the road
            ++folded;
            u32 beyond = 0;
            for (u32 i = 0; i < 400; ++i)
            {
                if (LB::QueueDistance(plan, static_cast<f32>(i)) < plan.Queue.Length() + 1.5f)
                    continue;
                ++beyond;
                const auto at = LB::QueuePlace(plan, i, static_cast<f32>(i), { LB::Unit(i, 21), LB::Unit(i, 22) }).At;
                for (const glm::vec4& built : { plan.Footprint, plan.Ramp })
                    EXPECT_FALSE(at.x > built.x && at.x < built.z && at.z > built.y && at.z < built.w) << i << " at " << at.x << ", " << at.z;
            }
            EXPECT_GT(beyond, 100u) << "control";
        }
        EXPECT_GT(folded, 0u) << "control";
    }

    // The corners of a folded queue hold few, so it is longer than one that goes straight. The lift beside it keeps off all of it.
    TEST(LiftBoarding, TheNextLiftKeepsOffAFoldedQueueToItsEnd)
    {
        const LB::KeepOut road{ { -150.0f, -18.0f }, { 150.0f, -18.0f }, 5.0f, false, false, true };
        const glm::vec2 ahead(0.0f, 1.0f);
        const std::array<glm::vec2, 2> foot{ glm::vec2(0.0f), glm::vec2(10.0f, 20.0f) };
        std::array<LB::Valley, 2> plans;
        std::array<std::vector<glm::vec2>, 2> places;
        for (const sizet i : { 0u, 1u })
        {
            plans[i] = LB::PlanValley(Machine(LB::Kind::TBar, 2), 1.5f);
            TArray<LB::KeepOut> around;
            around.Add(road);
            LB::AddKeepOuts(i == 0 ? LB::PlanValley(Machine(LB::Kind::TBar, 2), 1.5f) : plans[0], foot[1 - i], ahead, i == 1, around);
            LB::FitQueue(plans[i], foot[i], ahead, { around.GetData(), static_cast<sizet>(around.Num()) });
            for (u32 who = 0; who < 240; ++who)
            {
                const auto at = LB::QueuePlace(plans[i], who, static_cast<f32>(who), { LB::Unit(who, 21), LB::Unit(who, 22) }).At;
                places[i].push_back(foot[i] + glm::vec2(at.x, at.z));
            }
        }
        EXPECT_GT(plans[0].Queue.Length(), LB::kQueueRoom + 2.0f) << "control";
        f32 nearest = 1e9f;
        for (const glm::vec2 one : places[0])
        {
            for (const glm::vec2 other : places[1])
                nearest = std::min(nearest, glm::distance(one, other));
        }
        EXPECT_GT(nearest, 0.5f);
    }

    // Two lifts side by side with a road behind both: neither queue folds through the other one or its station.
    TEST(LiftBoarding, QueuesOfLiftsSideBySideKeepOffEachOther)
    {
        const std::vector<LB::KeepOut> road{ { { -150.0f, -22.0f }, { 150.0f, -22.0f }, 5.0f, false, false, true } };
        const glm::vec2 ahead(0.0f, 1.0f);
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 2u } })
        {
            for (const f32 aside : { -16.0f, 16.0f, 24.0f })
            {
                SCOPED_TRACE(std::format("lift {} with {} at {} m", static_cast<u32>(kind), seats, aside));
                const std::array<glm::vec2, 2> foot{ glm::vec2(0.0f), glm::vec2(aside, 0.0f) };
                const auto plain = LB::PlanValley(Machine(kind, seats), 1.5f);
                // How many of the one queue stand in the other's way, and how near two of them come.
                const auto lay = [&](bool minds)
                {
                    std::array<LB::Valley, 2> plans{ plain, plain };
                    u32 in = 0;
                    f32 nearest = 1e9f;
                    std::array<std::vector<glm::vec2>, 2> places;
                    for (const sizet i : { 0u, 1u })
                    {
                        TArray<LB::KeepOut> around;
                        around.Add(road[0]);
                        if (minds)
                            LB::AddKeepOuts(plans[1 - i], foot[1 - i], ahead, i == 1, around);
                        LB::FitQueue(plans[i], foot[i], ahead, { around.GetData(), static_cast<sizet>(around.Num()) });
                    }
                    for (const sizet i : { 0u, 1u })
                    {
                        EXPECT_FALSE(minds && plans[i].Cramped) << i;
                        TArray<LB::KeepOut> other;
                        LB::AddKeepOuts(plans[1 - i], foot[1 - i], ahead, true, other);
                        for (u32 who = 0; who < 200; ++who)
                        {
                            const auto at = LB::QueuePlace(plans[i], who, static_cast<f32>(who), { LB::Unit(who, 21), LB::Unit(who, 22) }).At;
                            const glm::vec2 here = foot[i] + glm::vec2(at.x, at.z);
                            places[i].push_back(here);
                            in += std::ranges::any_of(other, [&](const LB::KeepOut& one)
                                                      { return one.Contains(here, -0.3f); });
                            EXPECT_FALSE(road[0].Contains(here));
                            if (i == 1)
                            {
                                for (const glm::vec2 one : places[0])
                                    nearest = std::min(nearest, glm::distance(one, here));
                            }
                        }
                    }
                    return std::pair{ in, nearest };
                };
                const auto [in, nearest] = lay(true);
                EXPECT_EQ(in, 0u);
                EXPECT_GT(nearest, 0.5f);
                EXPECT_GT(lay(false).first, 20u) << "control: they would";
            }
        }
    }

    TEST(LiftBoarding, NobodyWaitsOrStopsOnAPisteBesideTheStation)
    {
        const auto bar = Machine(LB::Kind::TBar, 2);
        // Case 3: PlaceBeside and StopBefore also stay off roads and pistes.
        {
            const std::array<LB::KeepOut, 1> piste{ { { { 8.0f, -40.0f }, { 8.0f, 40.0f }, 5.0f } } };
            TArray<LB::Area> areas;
            const auto plan = LB::PlanValley(bar, 1.5f);
            LB::AddAreas(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, areas);
            const std::span<const LB::Area> areaSpan(areas.GetData(), static_cast<sizet>(areas.Num()));
            const glm::vec2 stop = LB::StopBefore(areaSpan, { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.5f, 0.0f }, piste);
            EXPECT_FALSE(piste[0].Contains(stop, 0.0f)) << "StopBefore stayed off the piste";
            for (u64 guest = 1; guest <= 40; ++guest)
            {
                const auto p = LB::PlaceBeside(guest, { 0.0f, 0.0f }, areaSpan, {}, piste);
                EXPECT_FALSE(piste[0].Contains(p.Offset, 0.0f)) << "guest " << guest << " stood on the piste";
            }
        }
    }
} // namespace Kestrel::Tests
