// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Which lifts and runs guests take in a resort of several lifts (playtest of 1 January 2027).

#include "KestrelOpeningResort.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Simulation/KestrelSimulation.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace G = Guests;

    // The numbers behind the choice, for a report, on a copy of a save: OLO_KESTREL_CHOICE_SAVE=<file>,
    // OLO_KESTREL_CHOICE_DAYS=<days>.
    TEST(KestrelLiftChoice, ReportOfASave)
    {
        const auto source = Env::Get("OLO_KESTREL_CHOICE_SAVE");
        if (!source)
            GTEST_SKIP() << "set OLO_KESTREL_CHOICE_SAVE to a save";
        const u64 days = std::stoull(Env::Get("OLO_KESTREL_CHOICE_DAYS").value_or("1"));
        const auto copy = FreshTempDir("choice-save") / "copy.olosave";
        std::filesystem::copy_file(*source, copy);
        std::vector<u8> bytes;
        ASSERT_TRUE(SaveGameFile::ReadPayload(copy, bytes));
        OpeningResort resort(OfferedWinters(1).at(0)); // for its helpers: the save replaces all of it
        auto& scene = *resort.Valley;
        const auto load = [&]
        {
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(scene, bytes));
            resort.Day = Clock::Now(scene) / kSecondsPerDay + 1;
        };
        ASSERT_NO_FATAL_FAILURE(load());
        std::cout << std::format("[Choice] saved at day {} second {}\n", resort.Day - 1, Clock::Now(scene) % kSecondsPerDay);
        const auto prepare = [&]
        {
            if (const auto from = Env::Get("OLO_KESTREL_CHOICE_FROM"))
                resort.Day = std::max<u64>(resort.Day, std::stoull(*from));
            // At least so much snow everywhere, for a look at the resort with all of its pistes open.
            if (const auto more = Env::Get("OLO_KESTREL_CHOICE_SNOW_MM"); more && Snow::Find(scene))
            {
                auto& grid = Snow::Find(scene)->Grid;
                for (i32 i = 0; i < Snow::kResolution * Snow::kResolution; ++i)
                {
                    auto& snow = grid[grid.Index(i % Snow::kResolution, i / Snow::kResolution)].Snow; // a cell can cover several
                    snow.Old = std::max(snow.Old, std::stoi(*more) * snow.OldDensity);
                }
            }
        };
        prepare();
        resort.AdvanceToHour(11);
        {
            const auto& network = *PisteNetwork::Find(scene);
            const auto& cache = resort.Visitors().Routing;
            for (i32 i = 0; i < cache.NodeIds.Num(); ++i)
            {
                const auto& node = network.GetNodes().at(cache.NodeIds[i]);
                std::cout << std::format("[Node] {} id {} kind {} at {:.0f},{:.0f}{}", i, node.Key, static_cast<u32>(node.Kind), node.Position.X / 100.0, node.Position.Z / 100.0,
                                         G::IsHomeNode(cache, static_cast<u32>(i)) ? " HOME" : "");
                for (u32 tier = 1; tier <= 3; ++tier)
                {
                    std::cout << std::format(" | tier {}:", tier);
                    const auto row = static_cast<i32>((tier - 1) * static_cast<u32>(cache.NodeIds.Num())) + i;
                    for (u32 j = cache.ReachStart[row]; j < cache.ReachStart[row + 1]; ++j)
                        std::cout << ' ' << cache.Lifts[static_cast<i32>(cache.ReachLifts[static_cast<i32>(j)])].Id << '/' << G::SkiToLift(cache, tier, cache.ReachLifts[static_cast<i32>(j)], static_cast<u32>(i));
                    std::cout << (G::HomeSlackOf(cache, tier, 0, static_cast<u32>(i)) == G::kNoWayHome ? " nohome" : "");
                }
                std::cout << '\n';
            }
            for (const auto& link : cache.FootLinks)
                std::cout << std::format("[Foot] {}->{} {} s{}{}\n", G::NodeIndex(cache, link.From), G::NodeIndex(cache, link.To), link.Seconds, link.Cleared ? " in the valley" : "", G::IsTooDeep(scene, link) ? " too deep" : "");
            for (const auto& segment : cache.Segments)
                std::cout << std::format("[Segment] {} {} {}->{} {} s rank {}/{} capacity {} piste {}\n", segment.Id, segment.Ski ? "ski" : "lift", segment.From, segment.To, segment.Travel, segment.Rank,
                                         segment.AssessedRank, segment.Capacity, segment.Piste);
            for (const auto& [id, segment] : network.GetGraph().Segments)
            {
                if (!std::ranges::contains(cache.Segments, id, &G::RoutingSegment::Id))
                {
                    const auto& records = Construction::Find(scene)->Records;
                    const auto record = std::ranges::find(records, segment.ConstructionObject, &Construction::Record::Id);
                    std::cout << std::format("[Closed] {} object {} {}->{} light {} present {} snow {}\n", id, segment.ConstructionObject, G::NodeIndex(cache, segment.From), G::NodeIndex(cache, segment.To),
                                             record != records.end() ? static_cast<i32>(record->Status) : -1, record != records.end() && record->Present,
                                             Snow::IsRunClosedForSnow(scene, segment.ConstructionObject) ? "thin" : Patrol::Find(scene) && Patrol::HoldsRun(*Patrol::Find(scene), id) ? "enough, held by the patrol"
                                                                                                                                                                                      : "enough");
                }
            }
            for (const auto& lift : Lifts::Find(scene)->Operated)
            {
                const auto found = std::ranges::find(cache.Lifts, lift.Id, &G::RoutingLift::Id);
                std::cout << std::format("[Lift] {} {} {} m, {} m up, {} an hour", lift.Id, lift.Type.ToView(), lift.LengthMetres, lift.RiseMetres, Lifts::RatedPerHour(scene, lift));
                if (found != cache.Lifts.end())
                    std::cout << std::format(", {}->{} ride {} s, terrain {} {} {}, beyond {} {} {}", found->Bottom, found->Top, found->Ride, found->TopRanks[0], found->TopRanks[1], found->TopRanks[2], static_cast<i32>(found->Beyond[2][1]), static_cast<i32>(found->Beyond[2][2]), static_cast<i32>(found->Beyond[2][3]));
                else
                    std::cout << " not running";
                std::cout << '\n';
            }
        }
        // The look at eleven took the morning of the first day: that day counts from its beginning, too.
        ASSERT_NO_FATAL_FAILURE(load());
        prepare();
        const auto& network = *PisteNetwork::Find(scene);
        const auto& cache = resort.Visitors().Routing;

        resort.AdvanceToHour(0); // the rest of the day it was saved on is nobody's
        for (u64 day = 0; day < days; ++day, ++resort.Day)
        {
            std::map<u64, std::array<u64, 4>> runs; // by piste: the three tiers, and falls
            std::map<u64, std::array<u64, 3>> rides;
            std::map<u64, std::array<u32, 3>> queues; // at 10, 12 and 14
            auto& guests = G::Ensure(scene);
            guests.RecordActs = true;
            guests.Acts.Reset();
            std::map<std::pair<u64, u64>, u64> ways;
            u64 seen = 0, walks = 0;
            f64 kilometres = 0.0, climbed = 0.0;
            const auto began = std::chrono::steady_clock::now();
            // So many more guests from the stop, for the cost of their choices.
            if (const auto crowd = Env::Get("OLO_KESTREL_CHOICE_CROWD"))
            {
                resort.AdvanceToHour(8);
                u64 station = 0;
                for (const u32 home : cache.Homes)
                    station = station == 0 ? cache.NodeIds[static_cast<i32>(home)] : station;
                for (u32 tier = 1; tier <= 3; ++tier)
                {
                    G::DemandArrivalBatch batch;
                    batch.AccessNode = station;
                    batch.Tier = tier;
                    batch.Count = static_cast<u32>(std::stoul(*crowd)) / 3;
                    batch.DayPassPrice = 1;
                    batch.Stations = &cache;
                    batch.WindowFrom = Clock::Now(scene) + 600;
                    batch.WindowTo = batch.WindowFrom + 3'600;
                    std::cout << std::format("[Crowd] tier {}: {} more\n", tier, G::AdmitDemandVisitors(scene, Simulation::Rng(scene, RngDomain::Guests), batch).Admitted);
                }
            }
            for (u32 hour = 8; hour <= 18; ++hour)
            {
                resort.AdvanceToHour(hour);
                for (const auto& lift : Lifts::Find(scene)->Operated)
                {
                    if (hour == 10 || hour == 12 || hour == 14)
                        queues[lift.Id][hour / 2 - 5] = lift.QueueLength();
                }
                for (const auto& act : guests.Acts)
                {
                    const auto tier = G::TierOf(act.After.Skill) - 1;
                    // Who stops for a breather and goes on is still on the same run.
                    if (act.After.Act == G::Activity::Skiing && act.At == act.After.Since && act.After.Day.Standing != G::Halt::Breather && act.After.Day.Standing != G::Halt::AfterBreather)
                    {
                        const auto& graph = network.GetGraph().Segments;
                        const auto segment = graph.find(act.After.Where);
                        ++runs[segment != graph.end() ? segment->first : 0][tier];
                        runs[segment != graph.end() ? segment->first : 0][3] += act.After.Day.Injured != 0;
                        if (segment != graph.end())
                        {
                            const auto& samples = network.GetCorridors().at(segment->first).Samples;
                            for (i32 i = 1; i < samples.Num(); ++i)
                                kilometres += std::hypot(samples[i].Position.X - samples[i - 1].Position.X, samples[i].Position.Z - samples[i - 1].Position.Z) / 1e5;
                        }
                    }
                    if (act.After.Act == G::Activity::WithLift && act.At == act.After.Since)
                    {
                        ++rides[act.After.Where][tier];
                        if (const auto* lift = Lifts::FindLift(*Lifts::Find(scene), act.After.Where))
                            climbed += lift->RiseMetres;
                    }
                    if (act.After.About == G::Errand::Across && act.At == act.After.Since)
                    {
                        ++walks;
                        ++ways[{ act.After.Where, act.After.Destination }];
                    }
                    ++seen;
                }
                guests.Acts.Reset();
            }
            resort.AdvanceToHour(20);
            guests.RecordActs = false;
            std::cout << std::format("[Time] {} ms for the day\n", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
            u32 thin = 0, pistes = 0;
            for (const auto& record : Construction::Find(scene)->Records)
            {
                if (record.Present && record.Kind == Construction::Kind::Trail && record.Status == Construction::Lifecycle::Green)
                {
                    ++pistes;
                    thin += Snow::IsRunClosedForSnow(scene, record.Id) ? 1 : 0;
                }
            }
            std::cout << std::format("[Distance] {:.1f} km on skis, {:.0f} m up, {:.1f} ways on foot a guest; {} guests, {} put off by the price\n", kilometres / std::max<f64>(1.0, static_cast<f64>(guests.ArrivedToday)),
                                     climbed / std::max<f64>(1.0, static_cast<f64>(guests.ArrivedToday)), static_cast<f64>(walks) / std::max<f64>(1.0, static_cast<f64>(guests.ArrivedToday)), guests.ArrivedToday,
                                     guests.DeclinedToday);
            std::cout << std::format("[Snow] {} of {} pistes wait for snow\n", thin, pistes);
            std::cout << std::format("[Day] {}: {} guests, {} rides, {} runs, {} crashes, {} injured, satisfaction {}, diverted {}, queue breaks {}, left: tired {} unhappy {} closing {} no terrain {} recovered {} queue {}, crash complaints {}, acts {}, cash {}, rating {}\n",
                                     resort.Day, guests.ArrivedToday, guests.RidesToday, guests.RunsToday, guests.Day.Crashes, guests.LeftToday[6], G::Satisfaction(guests), guests.DivertedToday,
                                     guests.QueueBreaksToday, guests.LeftToday[1], guests.LeftToday[2], guests.LeftToday[3], guests.LeftToday[4], guests.LeftToday[5], guests.LeftToday[7],
                                     guests.Day.Complaints[static_cast<u32>(G::Reason::Crash)], seen, resort.Cash() / 100,
                                     Reputation::Find(scene) ? Reputation::Assess(Reputation::Find(scene)->Memory).Rating : 0);
            for (const auto& lift : Lifts::Find(scene)->Operated)
                std::cout << std::format("[Rides] lift {}: {} boarded, tiers {} {} {}, wait {} s, queue at 10/12/14: {} {} {}\n", lift.Id, lift.BoardedToday, rides[lift.Id][0], rides[lift.Id][1], rides[lift.Id][2],
                                         Lifts::AverageWaitSecondsToday(lift), queues[lift.Id][0], queues[lift.Id][1], queues[lift.Id][2]);
            for (const auto& [way, count] : ways)
            {
                const auto &from = network.GetNodes().at(way.first).Position, &to = network.GetNodes().at(way.second).Position;
                std::cout << std::format("[Walks] {:.0f},{:.0f} to {:.0f},{:.0f}: {}\n", from.X / 100.0, from.Z / 100.0, to.X / 100.0, to.Z / 100.0, count);
            }
            for (const auto& [segment, tiers] : runs)
                std::cout << std::format("[Runs] segment {} piste {}: tiers {} {} {}, hurt {}\n", segment, network.GetGraph().Segments.contains(segment) ? network.GetGraph().Segments.at(segment).ConstructionObject : 0, tiers[0], tiers[1],
                                         tiers[2], tiers[3]);
        }
    }
} // namespace Kestrel::Tests
