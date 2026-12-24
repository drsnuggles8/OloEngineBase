// How often a guest starts something new (issue #1928): the number that decides
// between sending the crowd renderer a movement record per started activity and
// a pose per guest per frame (docs/analysis/kestrel-crowd-input-1928.md).
//
// The busy world of the KestrelStress benchmark (20,000 guests, from 11:30) runs
// the same simulated two hours at speeds 1 to 5, in frames of 1/60 s, and every
// frame's guests are compared with the last frame's. Opt-in, because five busy
// worlds take minutes in Debug. It counts and does not time, so other load on
// the machine does not matter:
//
//     set OLO_KESTREL_GUEST_RECORD_RATE=1
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=GuestRecordRate.*
//
// Counted per frame, by what the guest does afterwards:
//   - changed records: what a movement record is made of differs (the activity,
//     where, its start and end second, a pending injury, the seat on a lift);
//   - queue moves: guests who only stand further forward in the same queue,
//     which a record that stores its place would have to write as well.
// A frame can hold several ticks (six at speed 5), so a guest can start two
// things in it and show as one change. "Started" counts every start, from the
// simulation's own counters, and is the same at every speed (G-17). The step
// budget is off: these are the rates the speeds ask for, not what a saturated
// frame reaches.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameFixture.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <fstream>
#include <numeric>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kFrame = 1.0f / 60.0f;
        // One record of either input (kestrel-crowd-input-1928.md, "The record").
        constexpr u64 kRecordBytes = 64;

        // What the screen shows a guest doing: WithLift is a queue or a seat.
        enum class Shown : u8
        {
            Deciding,
            Skiing,
            Queued,
            Riding,
            Resting,
            Learning,
            Count
        };
        constexpr sizet kShown = static_cast<sizet>(Shown::Count);
        constexpr std::array<std::string_view, kShown> kShownNames{ "deciding", "skiing", "queued", "riding", "resting", "learning" };
        using PerShown = std::array<u64, kShown>;

        constexpr sizet Index(Shown shown)
        {
            return static_cast<sizet>(shown);
        }

        struct Row
        {
            u64 Id = 0;
            u64 Where = 0;
            u64 Destination = 0;
            u64 Since = 0;
            u64 WakeAt = 0;
            u64 Arrival = 0; // riding: the second it is clear of the top station
            u32 Place = 0;   // queued: from the head; not part of the record
            u8 Injured = 0;
            Shown What = Shown::Deciding;
        };

        bool SameRecord(const Row& a, const Row& b)
        {
            return a.What == b.What && a.Where == b.Where && a.Destination == b.Destination && a.Since == b.Since &&
                   a.WakeAt == b.WakeAt && a.Arrival == b.Arrival && a.Injured == b.Injured;
        }

        // Every guest on the mountain, by ID (the order Present keeps).
        std::vector<Row> Observe(const Scene& scene)
        {
            struct Seat
            {
                u64 Rider = 0;
                u64 Arrival = 0;
                u32 Place = 0;
                bool OnLine = false;
            };
            std::vector<Seat> seats;
            for (const auto& lift : Lifts::Find(scene)->Operated)
            {
                for (u32 i = lift.QueueHead; i < static_cast<u32>(lift.Queue.Num()); ++i)
                    seats.push_back({ lift.Queue[static_cast<i32>(i)].Id, 0, i - lift.QueueHead, false });
                for (u32 i = lift.LineHead; i < static_cast<u32>(lift.Line.Num()); ++i)
                    seats.push_back({ lift.Line[static_cast<i32>(i)].Id, lift.Line[static_cast<i32>(i)].Since, 0, true });
            }
            std::ranges::sort(seats, {}, &Seat::Rider);

            std::vector<Row> rows;
            const auto& present = Guests::Find(scene)->Present;
            rows.reserve(static_cast<sizet>(present.Num()));
            for (const auto& guest : present)
            {
                if (guest.Act == Guests::Activity::Departed)
                    continue;
                Row row;
                row.Id = guest.Id;
                row.Where = guest.Where;
                row.Destination = guest.Destination;
                row.Since = guest.Since;
                row.WakeAt = guest.WakeAt;
                row.Injured = guest.Day.Injured;
                switch (guest.Act)
                {
                    case Guests::Activity::Skiing:
                        row.What = Shown::Skiing;
                        break;
                    case Guests::Activity::Resting:
                        row.What = Shown::Resting;
                        break;
                    case Guests::Activity::Learning:
                        row.What = Shown::Learning; // outdoors, in a ski class
                        break;
                    case Guests::Activity::WithLift:
                    {
                        const auto seat = std::ranges::lower_bound(seats, guest.Id, {}, &Seat::Rider);
                        if (seat == seats.end() || seat->Rider != guest.Id)
                        {
                            ADD_FAILURE() << "guest " << guest.Id << " is with lift " << guest.Where << ", which does not hold it";
                            break;
                        }
                        row.What = seat->OnLine ? Shown::Riding : Shown::Queued;
                        row.Arrival = seat->Arrival;
                        row.Place = seat->Place;
                        break;
                    }
                    case Guests::Activity::Deciding:
                    case Guests::Activity::Departed:
                        break;
                }
                rows.push_back(row);
            }
            return rows;
        }

        PerShown CountShown(const std::vector<Row>& rows)
        {
            PerShown counts{};
            for (const Row& row : rows)
                ++counts[Index(row.What)];
            return counts;
        }

        struct Changes
        {
            PerShown Entered{}; // changed or new records, by what the guest does now
            PerShown Exited{};  // changed or dropped records, by what it did before
            u64 Gone = 0;       // dropped: the guest went home
            u64 QueueMoved = 0; // the same record, further forward in its queue

            [[nodiscard]] u64 Records() const
            {
                return std::accumulate(Entered.begin(), Entered.end(), Gone);
            }
        };

        // Both by ID.
        Changes Compare(const std::vector<Row>& before, const std::vector<Row>& after)
        {
            Changes out;
            auto old = before.begin();
            const auto drop = [&out](const Row& row)
            {
                ++out.Exited[Index(row.What)];
                ++out.Gone;
            };
            for (const Row& row : after)
            {
                for (; old != before.end() && old->Id < row.Id; ++old)
                    drop(*old);
                if (old == before.end() || old->Id != row.Id)
                {
                    ++out.Entered[Index(row.What)];
                    continue;
                }
                if (!SameRecord(*old, row))
                {
                    ++out.Exited[Index(old->What)];
                    ++out.Entered[Index(row.What)];
                }
                else if (old->Place != row.Place)
                    ++out.QueueMoved;
                ++old;
            }
            for (; old != before.end(); ++old)
                drop(*old);
            return out;
        }

        // The simulation's own counters, since 00:00.
        struct Totals
        {
            u64 RunsEnded = 0;
            u64 Boarded = 0;
            u64 TurnedAway = 0;
        };

        Totals TotalsOf(const Scene& scene)
        {
            Totals out;
            const auto& guests = *Guests::Find(scene);
            // An injured skier's run ends with the patrol and is not a finished run.
            out.RunsEnded = guests.RunsToday + guests.LeftToday[static_cast<sizet>(Guests::Departure::Injured)];
            out.TurnedAway = guests.TurnedAwayToday;
            for (const auto& lift : Lifts::Find(scene)->Operated)
                out.Boarded += lift.BoardedToday;
            return out;
        }

        // Every start in the window, however many fall into one frame.
        struct Started
        {
            u64 Runs = 0;
            u64 Queues = 0;
            u64 Rides = 0;
        };

        struct Result
        {
            u64 Frames = 0;
            u64 Ticks = 0;
            u64 MostTicksPerFrame = 0;
            PerShown First{};
            PerShown Last{};
            PerShown Entered{};
            PerShown Exited{};
            u64 Gone = 0;
            Started All;
            std::vector<u64> Records;    // per frame
            std::vector<u64> QueueMoves; // per frame
        };

        // Runs `world`, whose speed is set, for `seconds` simulated seconds.
        Result Run(Scene& world, u64 seconds)
        {
            Result out;
            auto* clock = Clock::Find(world);
            clock->StepBudgetMicroseconds = 0; // every tick the speed asks for
            const u64 tick = Clock::ConfigOf(*clock).TickSeconds;
            const u64 target = Clock::Now(world) + seconds;
            clock->Rate.DriveLimit = target;

            const Totals started = TotalsOf(world);
            std::vector<Row> before = Observe(world);
            out.First = CountShown(before);
            bool checkedTicklessFrame = false;
            const u64 mostFrames = seconds * 2; // speed 1 needs one per simulated second
            while (Clock::Now(world) < target && out.Frames < mostFrames)
            {
                const u64 now = Clock::Now(world);
                world.OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
                ++out.Frames;
                const u64 ticks = (Clock::Now(world) - now) / tick;
                if (ticks == 0)
                {
                    // Nothing happens between ticks: look once, then trust it.
                    if (!checkedTicklessFrame)
                    {
                        const Changes none = Compare(before, Observe(world));
                        EXPECT_EQ(none.Records() + none.QueueMoved, 0u) << "a frame without a tick changed a guest";
                        checkedTicklessFrame = true;
                    }
                    out.Records.push_back(0);
                    out.QueueMoves.push_back(0);
                    continue;
                }
                out.Ticks += ticks;
                out.MostTicksPerFrame = std::max(out.MostTicksPerFrame, ticks);
                std::vector<Row> after = Observe(world);
                const Changes changes = Compare(before, after);
                for (sizet i = 0; i < kShown; ++i)
                {
                    out.Entered[i] += changes.Entered[i];
                    out.Exited[i] += changes.Exited[i];
                }
                out.Gone += changes.Gone;
                out.Records.push_back(changes.Records());
                out.QueueMoves.push_back(changes.QueueMoved);
                before = std::move(after);
            }
            EXPECT_EQ(Clock::Now(world), target) << "the world did not reach the end of the window";
            out.Last = CountShown(before);

            // A start is an end plus the change in how many are at it.
            const Totals ended = TotalsOf(world);
            const auto grown = [&out](Shown shown)
            { return out.Last[Index(shown)] - out.First[Index(shown)]; }; // modulo 2^64; the sums below are not negative
            out.All.Rides = ended.Boarded - started.Boarded;
            out.All.Runs = ended.RunsEnded - started.RunsEnded + grown(Shown::Skiing);
            out.All.Queues = out.All.Rides + ended.TurnedAway - started.TurnedAway + grown(Shown::Queued);
            return out;
        }

        // What must hold for any window of any world, or the counts mean nothing.
        void Check(const Result& result, const std::optional<Started>& slower)
        {
            for (sizet i = 0; i < kShown; ++i)
                EXPECT_EQ(result.First[i] + result.Entered[i], result.Last[i] + result.Exited[i]) << kShownNames[i];
            EXPECT_LE(result.Entered[Index(Shown::Skiing)], result.All.Runs);
            EXPECT_LE(result.Entered[Index(Shown::Queued)], result.All.Queues);
            // Every fixture ride is longer than a tick, so no boarding hides in one.
            const u64 boarded = result.Entered[Index(Shown::Riding)];
            EXPECT_LE(boarded, result.All.Rides);
            if (result.MostTicksPerFrame == 1)
            {
                EXPECT_EQ(boarded, result.All.Rides);
            }
            if (slower)
            {
                EXPECT_EQ(result.All.Runs, slower->Runs) << "the speed changed what the guests do (G-17)";
                EXPECT_EQ(result.All.Queues, slower->Queues);
                EXPECT_EQ(result.All.Rides, slower->Rides);
            }
        }

        struct Spread
        {
            f64 Mean = 0.0;
            u64 P95 = 0;
            u64 Most = 0;
        };

        Spread SpreadOf(std::vector<u64> values)
        {
            if (values.empty())
                return {};
            std::ranges::sort(values);
            const u64 total = std::accumulate(values.begin(), values.end(), u64{ 0 });
            return { static_cast<f64>(total) / static_cast<f64>(values.size()), values[(values.size() - 1) * 95 / 100], values.back() };
        }

        void Print(u32 speed, const Result& result, u64 seconds)
        {
            const f64 simulated = static_cast<f64>(seconds);
            const f64 real = static_cast<f64>(result.Frames) * static_cast<f64>(kFrame);
            const u64 present = std::accumulate(result.Last.begin(), result.Last.end(), u64{ 0 });
            const u64 drawn = present - result.Last[Index(Shown::Resting)];
            const u64 changed = std::accumulate(result.Records.begin(), result.Records.end(), u64{ 0 });
            const Spread records = SpreadOf(result.Records);
            const Spread moves = SpreadOf(result.QueueMoves);
            std::printf("[GuestRecordRate] speed %u: %llu frames, %llu ticks, at most %llu a frame; %llu guests drawn at the end\n", speed,
                        static_cast<unsigned long long>(result.Frames), static_cast<unsigned long long>(result.Ticks),
                        static_cast<unsigned long long>(result.MostTicksPerFrame), static_cast<unsigned long long>(drawn));
            std::printf("  changed records: %.2f per simulated second, %.0f per real second; per frame mean %.1f, p95 %llu, most %llu (%.1f %% of the drawn)\n",
                        static_cast<f64>(changed) / simulated, static_cast<f64>(changed) / real, records.Mean,
                        static_cast<unsigned long long>(records.P95), static_cast<unsigned long long>(records.Most),
                        drawn > 0 ? 100.0 * static_cast<f64>(records.Most) / static_cast<f64>(drawn) : 0.0);
            for (sizet i = 0; i < kShown; ++i)
                std::printf("    into %-9s %8.3f per simulated second, %8.0f per real second\n", kShownNames[i].data(),
                            static_cast<f64>(result.Entered[i]) / simulated, static_cast<f64>(result.Entered[i]) / real);
            std::printf("    gone home      %8.3f per simulated second, %8.0f per real second\n", static_cast<f64>(result.Gone) / simulated,
                        static_cast<f64>(result.Gone) / real);
            std::printf("  started: runs %.3f, queues %.3f, rides %.3f per simulated second\n", static_cast<f64>(result.All.Runs) / simulated,
                        static_cast<f64>(result.All.Queues) / simulated, static_cast<f64>(result.All.Rides) / simulated);
            std::printf("  queue moves: per frame mean %.1f, p95 %llu, most %llu\n", moves.Mean, static_cast<unsigned long long>(moves.P95),
                        static_cast<unsigned long long>(moves.Most));
            std::printf("  upload per frame: movement records mean %.1f KB, most %.1f KB; a pose per guest %.1f KB\n",
                        records.Mean * static_cast<f64>(kRecordBytes) / 1'000.0, static_cast<f64>(records.Most * kRecordBytes) / 1'000.0,
                        static_cast<f64>(drawn * kRecordBytes) / 1'000.0);
            ::testing::Test::RecordProperty(std::format("speed{}_changed_per_simulated_second", speed),
                                            std::format("{:.3f}", static_cast<f64>(changed) / simulated));
            ::testing::Test::RecordProperty(std::format("speed{}_most_changed_in_a_frame", speed), std::to_string(records.Most));
        }
    } // namespace

    // CI: the counts balance and agree with the simulation's own, on the 1k rung, at
    // one tick in sixty frames, one a frame and six a frame (speeds 1, 4 and 5).
    TEST(GuestRecordRate, CountsBalanceAndTheSpeedChangesOnlyHowTheyFallIntoFrames)
    {
        constexpr u64 kSeconds = 30 * 60;
        const auto read = [](const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return nlohmann::json::parse(input);
        };
        const auto fixture = read("cp1-guests.json");
        const auto rung = read("cp1-guests-ladder.json").at("configurations").at(0);
        std::optional<Started> slower;
        for (const u32 speed : { 1u, 4u, 5u })
        {
            SCOPED_TRACE(speed);
            auto configuration = rung;
            configuration["data"]["speed"] = speed;
            configuration["data"]["warm_to_minute"] = 690u;
            auto world = PrepareGameFixtureScene(fixture, configuration, Stress::Seed);
            const Result result = Run(*world, kSeconds);
            EXPECT_EQ(result.Ticks, kSeconds / 60);
            EXPECT_EQ(result.MostTicksPerFrame, speed == 5 ? 6u : 1u);
            EXPECT_GT(result.All.Runs, 0u);
            EXPECT_GT(result.All.Queues, 0u);
            EXPECT_GT(result.All.Rides, 0u);
            EXPECT_GT(SpreadOf(result.QueueMoves).Most, 0u) << "a queue moved up";
            Check(result, slower);
            slower = result.All;
        }
    }

    TEST(GuestRecordRate, TwentyThousandGuestsAtEverySpeed)
    {
        if (!Env::Get("OLO_KESTREL_GUEST_RECORD_RATE"))
            GTEST_SKIP() << "five busy worlds; set OLO_KESTREL_GUEST_RECORD_RATE=1";
        constexpr u64 kSeconds = 2 * 3'600;
        std::optional<Started> slower;
        for (u32 speed = 1; speed <= Clock::kMaxSpeed; ++speed)
        {
            SCOPED_TRACE(speed);
            auto world = Stress::BusyWorld(speed);
            EXPECT_GE(Stress::Observe(*world).Active(), 20'000u);
            const Result result = Run(*world, kSeconds);
            EXPECT_GE(Stress::Observe(*world).Active(), 20'000u) << "still busy at the end of the window";
            Check(result, slower);
            slower = result.All;
            Print(speed, result, kSeconds);
        }
    }
} // namespace Kestrel::Tests
