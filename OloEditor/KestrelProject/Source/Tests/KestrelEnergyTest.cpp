// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// What rides, runs and rests do to a guest's energy (#2358, KestrelEnergy.h): the order of the lifts, the limits, that it
// comes out the same at every speed, and who stops at the top of what on a whole day.

#include "KestrelOpeningResort.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace G = Guests;
    namespace E = Guests::Energy;

    namespace
    {
        constexpr std::string_view kRopeTow = "kestrel.lift.rope_tow", kTBar = "kestrel.lift.t_bar", kChair = "kestrel.lift.double_chair",
                                   kGondola = "kestrel.lift.gondola";
        constexpr std::array<u64, 4> kRides{ 60, 180, 360, 600 };
        constexpr u32 kAverage = 500; // skill

        // Strength used up after a ride of `seconds` at `slope` per cent, for a guest whose day has just begun.
        u32 After(std::string_view type, u32 spent, u64 seconds, u32 slope, u32 skill = kAverage)
        {
            return E::Ride(*E::EffortOf(type), spent, 0, skill, 1'000, slope * 10, seconds);
        }

        // Percent left, as the owner reads it.
        u32 Left(u32 spent)
        {
            return (E::kFull - spent + E::kFull / 200) / (E::kFull / 100);
        }

        // Of a guest on the mountain: does it take a break now, inside or out?
        bool TakesABreak(const G::Guest& guest)
        {
            return guest.Act == G::Activity::Resting || guest.Day.Standing == G::Halt::Looking || guest.Day.Standing == G::Halt::Queue || guest.Day.Standing == G::Halt::Breather;
        }
        bool OnTheMountain(const G::Guest& guest)
        {
            return guest.Act == G::Activity::Deciding || guest.Act == G::Activity::Skiing || guest.Act == G::Activity::WithLift || guest.Act == G::Activity::Resting;
        }

        struct Tally
        {
            u64 Of = 0;
            u64 Did = 0;

            void Add(bool did)
            {
                ++Of;
                Did += did ? 1 : 0;
            }
            [[nodiscard]] f64 Percent() const
            {
                return Of ? 100.0 * static_cast<f64>(Did) / static_cast<f64>(Of) : 0.0;
            }
        };

        // A day minute by minute: who stops right after a ride, on what lift, and how many take a break.
        struct Watched
        {
            std::map<u64, Tally> AfterLift; // by lift
            std::map<u64, Tally> ByHour;    // after any ride
            std::map<u64, Tally> Break;     // guests on the mountain, by hour
            std::map<u64, Tally> Free;      // the same without those who stand in a queue: they rest too
            Tally FirstRide;
            std::map<u64, u32> Rides; // by guest

            [[nodiscard]] static Tally Midday(const std::map<u64, Tally>& hours)
            {
                Tally sum;
                for (const auto& [hour, tally] : hours)
                {
                    if (hour >= 10 && hour < 16)
                    {
                        sum.Of += tally.Of;
                        sum.Did += tally.Did;
                    }
                }
                return sum;
            }

            void Look(const Scene& scene)
            {
                const u64 hour = Clock::Now(scene) % kSecondsPerDay / 3'600;
                const Tally before = Break[hour];
                for (const G::Guest& guest : G::Find(scene)->Present)
                {
                    if (guest.Act == G::Activity::Departed)
                        continue;
                    auto& rides = Rides[guest.Id];
                    if (guest.Rides > rides && rides == 0 && guest.Rides > 1)
                        rides = guest.Rides; // it was here before anybody looked
                    if (guest.Rides > rides)
                    {
                        // A stop is longer than the minute between two looks.
                        const bool stops = guest.Day.Standing == G::Halt::Looking;
                        AfterLift[guest.Recent[0]].Add(stops);
                        ByHour[hour].Add(stops);
                        if (rides == 0)
                            FirstRide.Add(stops);
                        rides = guest.Rides;
                    }
                    if (OnTheMountain(guest))
                        Break[hour].Add(TakesABreak(guest));
                }
                u64 queued = 0;
                for (const auto& lift : Lifts::Find(scene)->Operated)
                    queued += static_cast<u32>(lift.Queue.Num()) - lift.QueueHead;
                const Tally& now = Break[hour];
                Free[hour].Of += now.Of - before.Of - std::min(queued, now.Of - before.Of);
                Free[hour].Did += now.Did - before.Did;
            }

            void Print(const Scene& scene, std::string_view where) const
            {
                for (const auto& [id, tally] : AfterLift)
                {
                    const auto* lift = Lifts::FindLift(*Lifts::Find(scene), id);
                    if (lift)
                        std::cout << std::format("[Energy] {}: off the {}, {} m long, {} m up: {:.0f} % of {} stop\n", where, lift->Type.ToView(), lift->LengthMetres, lift->RiseMetres, tally.Percent(), tally.Of);
                }
                for (const auto& [hour, tally] : ByHour)
                    std::cout << std::format("[Energy] {}: {}:00: {:.0f} % of {} stop after a ride, {:.0f} % take a break, {:.0f} % of those in no queue\n", where, hour, tally.Percent(), tally.Of,
                                             Break.contains(hour) ? Break.at(hour).Percent() : 0.0, Free.contains(hour) ? Free.at(hour).Percent() : 0.0);
                std::cout << std::format("[Energy] {}: {:.1f} % take a break between ten and four, {:.1f} % of those in no queue; {:.0f} % of {} stop after their first ride\n", where,
                                         Midday(Break).Percent(), Midday(Free).Percent(), FirstRide.Percent(), FirstRide.Of);
            }
        };

        void Minutes(OpeningResort& resort, u64 from, u64 to, Watched& watched)
        {
            for (u64 minute = from * 60; minute <= to * 60; ++minute)
            {
                resort.AdvanceTo(resort.Day * kSecondsPerDay + minute * 60);
                watched.Look(*resort.Valley);
            }
        }
    } // namespace

    // Rope tow, T-bar, chair, gondola: the first two tire, the chair does not, the gondola gives back most.
    TEST(KestrelEnergy, WhatIsHeldOnToTiresAndWhatIsSatInRests)
    {
        for (const u64 seconds : kRides)
        {
            SCOPED_TRACE(seconds);
            for (const u32 slope : { 10u, 25u, 40u })
            {
                SCOPED_TRACE(slope);
                EXPECT_GT(After(kRopeTow, 0, seconds, slope), After(kTBar, 0, seconds, slope));
                EXPECT_GT(After(kTBar, 0, seconds, slope), 0u);
                EXPECT_EQ(After(kChair, 0, seconds, slope), 0u);
                EXPECT_LT(After(kChair, 2'400, seconds, slope), 2'400u) << "a rest";
                EXPECT_LT(After(kGondola, 2'400, seconds, slope), After(kChair, 2'400, seconds, slope));
                EXPECT_EQ(After(kChair, 2'400, seconds, slope), After("kestrel.lift.single_chair", 2'400, seconds, slope));
            }
        }
    }

    TEST(KestrelEnergy, LongerAndSteeperNeverCostsLessAndNeitherDoesSkiingWorse)
    {
        for (const auto type : { kRopeTow, kTBar })
        {
            for (const u32 spent : { 0u, 2'400u, 6'000u, E::kFull })
            {
                for (u32 slope = 0; slope <= 100; slope += 5)
                {
                    u32 shorter = 0;
                    for (const u64 seconds : { 0ull, 1ull, 60ull, 180ull, 360ull, 600ull, 3'600ull, 86'400ull })
                    {
                        const u32 now = After(type, spent, seconds, slope);
                        ASSERT_LE(now, E::kFull);
                        ASSERT_GE(now, spent) << "nobody recovers by holding on";
                        ASSERT_GE(now, shorter);
                        ASSERT_LE(now, After(type, spent, seconds, slope + 5));
                        ASSERT_LE(now, After(type, spent, seconds, slope, 200)) << "a weaker skier";
                        ASSERT_GE(now, After(type, spent, seconds, slope, 900)) << "a stronger one";
                        shorter = now;
                    }
                }
            }
        }
        EXPECT_GT(After(kRopeTow, 0, 360, 40), 2 * After(kRopeTow, 0, 360, 10)) << "clearly";
        EXPECT_GT(After(kTBar, 0, 600, 25), 2 * After(kTBar, 0, 180, 25));
    }

    TEST(KestrelEnergy, RestStopsAtWhatTheDayHasTakenAndNothingOverflows)
    {
        constexpr u32 kStamina = G::Tuning::kStaminaMin;
        EXPECT_EQ(E::Floor(0, kStamina), 0u);
        EXPECT_EQ(E::Floor(E::kDayOfStamina * kStamina, kStamina), E::kFull * 2 / 5);
        EXPECT_EQ(E::Floor(5 * kSecondsPerDay, 1), E::kFull * 2 / 5) << "as much as a save can hold";
        const u32 floor = E::Floor(3 * kStamina, kStamina);
        EXPECT_EQ(E::Rest(E::kFull, floor, kSecondsPerDay, E::kInsideHalf), floor);
        EXPECT_EQ(E::Rest(floor / 2, floor, kSecondsPerDay, E::kInsideHalf), floor / 2) << "and nobody gets tired by it";
        EXPECT_EQ(E::Rest(6'000, 0, 300, 300), 3'000u);
        EXPECT_EQ(E::RunLevel(1'000, 0), 2'000u);
        EXPECT_EQ(E::RunLevel(0, 1'000), 7'200u);
        EXPECT_EQ(E::StopPermille(0), 150u);
        EXPECT_EQ(E::StopPermille(2'400), 150u);
        EXPECT_EQ(E::StopPermille(4'400), 425u);
        EXPECT_EQ(E::StopPermille(E::kFull), 700u);
        EXPECT_EQ(E::StopSeconds(E::kFull, 150), E::kStopLongest);
    }

    // The owner's table (OloEditor/KestrelProject/docs/gameplay/guests.md): percent left after a ride of one, three, six and ten minutes.
    TEST(KestrelEnergy, TheRidesOfTheTable)
    {
        struct Row
        {
            std::string_view Type;
            u32 Slope;
            u32 Before;
            std::array<u32, 4> After;
        };
        for (const Row& row : {
                 Row{ kRopeTow, 10, 70, { 68, 64, 60, 57 } },
                 Row{ kRopeTow, 40, 70, { 56, 34, 11, 0 } },
                 Row{ kTBar, 10, 70, { 70, 70, 70, 70 } },
                 Row{ kTBar, 50, 70, { 63, 51, 38, 27 } },
                 Row{ kChair, 10, 70, { 74, 80, 87, 92 } },
                 Row{ kChair, 50, 70, { 74, 80, 87, 92 } },
                 Row{ kGondola, 50, 70, { 75, 83, 91, 96 } },
                 Row{ kRopeTow, 10, 100, { 94, 84, 74, 65 } },
                 Row{ kRopeTow, 40, 100, { 82, 54, 23, 0 } },
                 Row{ kTBar, 10, 100, { 96, 91, 84, 79 } },
                 Row{ kTBar, 50, 100, { 89, 70, 51, 34 } },
                 Row{ kChair, 50, 100, { 100, 100, 100, 100 } },
             })
        {
            for (sizet i = 0; i < kRides.size(); ++i)
                EXPECT_NEAR(Left(After(row.Type, (100 - row.Before) * E::kFull / 100, kRides[i], row.Slope)), row.After[i], 1)
                    << row.Type << " at " << row.Slope << " %, from " << row.Before << ", " << kRides[i] / 60 << " min";
        }
    }

    TEST(KestrelEnergy, EveryLiftHasARow)
    {
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto types = content->Database->GetDefinitions(Content::kLiftType);
        EXPECT_GE(types.Num(), 4);
        for (const ContentDefinition* type : types)
        {
            const auto* row = E::EffortOf(type->Id.ToView());
            ASSERT_NE(row, nullptr) << type->Id.ToView();
            // Who hangs from the rope sits; who is dragged over the snow holds on.
            const auto machine = Lifts::MachineOf(*type);
            ASSERT_TRUE(machine);
            EXPECT_EQ(machine->Aerial, row->RestHalfSeconds != 0) << type->Id.ToView();
        }
        EXPECT_EQ(E::EffortOf("kestrel.lift.escalator"), nullptr);
    }

    // The same morning at every speed, and gone on with after a save in the middle of rides, runs and stops.
    TEST(KestrelEnergy, AMorningComesOutTheSameAtEverySpeedAndThroughASave)
    {
        const auto guestsOf = [](const Scene& scene)
        {
            for (const auto& part : StateDigest::ComputeParts(scene))
            {
                if (part.Name == "Kestrel.Guests")
                    return part.Value;
            }
            ADD_FAILURE() << "no guests in the digest";
            return decltype(StateDigest::ComputeParts(scene)[0].Value){};
        };
        const u64 winter = OfferedWinters(1).at(0);
        const auto morning = [&](u32 speed)
        {
            OpeningResort resort(winter);
            resort.AdvanceToFirstOpenDay();
            const u64 from = resort.Day * kSecondsPerDay + 10 * 3'600, to = from + 1'800;
            resort.AdvanceTo(from);
            if (speed)
            {
                resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                for (u32 i = 0; i < 200'000 && Clock::Now(*resort.Valley) < to; ++i)
                    resort.Valley->OnUpdateRuntime(Timestep{ 0.1f });
                resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            }
            else
                resort.AdvanceTo(to);
            const u64 now = Clock::Now(*resort.Valley);
            // On to the same second, wherever the last frame ended.
            resort.AdvanceTo(from + 3'600);
            EXPECT_GE(now, to);
            EXPECT_LT(now, from + 3'600);
            const auto& guests = resort.Visitors().Present;
            EXPECT_GT(std::ranges::count_if(guests, [](const G::Guest& guest)
                                            { return guest.Day.Spent > 1'000; }),
                      10)
                << "control: some are tired";
            return guestsOf(*resort.Valley);
        };
        const auto expected = morning(0);
        for (u32 speed = 1; speed <= Clock::kWatchSpeed; ++speed)
            EXPECT_EQ(morning(speed), expected) << "speed " << speed;

        OpeningResort resort(winter);
        resort.AdvanceToFirstOpenDay();
        const u64 from = resort.Day * kSecondsPerDay + 10 * 3'600;
        resort.AdvanceTo(from + 1'800);
        std::map<G::Activity, u32> doing;
        for (const auto& guest : resort.Visitors().Present)
            ++doing[guest.Act];
        EXPECT_GT(doing[G::Activity::WithLift], 0u);
        EXPECT_GT(doing[G::Activity::Skiing], 0u);
        EXPECT_GT(doing[G::Activity::Deciding], 0u) << "somebody stops";
        const auto save = SaveGameSerializer::CaptureSceneState(*resort.Valley);
        resort.AdvanceTo(from + 2'400);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*resort.Valley, save));
        ASSERT_EQ(Clock::Now(*resort.Valley), from + 1'800);
        resort.AdvanceTo(from + 3'600);
        EXPECT_EQ(guestsOf(*resort.Valley), expected) << "after a load";
    }

    // The first open day of a new resort with its one short tow: nobody is worn out by it, and its queue is a rest. Most ski
    // on at once, and of those who are not in the queue about one in five takes a break.
    TEST(KestrelEnergy, OnANewResortFewStopAndSomeTakeABreak)
    {
        Tally first, early, rides, all;
        for (const u64 winter : OfferedWinters(4))
        {
            OpeningResort resort(winter);
            resort.AdvanceToFirstOpenDay();
            Watched day;
            Minutes(resort, 8, 17, day);
            day.Print(*resort.Valley, std::format("winter {}", winter));
            const auto add = [](Tally& sum, const Tally& part)
            {
                sum.Of += part.Of;
                sum.Did += part.Did;
            };
            for (const auto& [hour, tally] : day.ByHour)
            {
                add(rides, tally);
                if (hour < 10)
                    add(early, tally);
            }
            add(first, day.FirstRide);
            add(all, Watched::Midday(day.Free));
        }
        ASSERT_GT(first.Of, 200u);
        std::cout << std::format("[Energy] new resorts: {:.1f} % stop after their first ride, {:.1f} % before ten, {:.1f} % all day; {:.1f} % of those in no queue take a break\n", first.Percent(), early.Percent(),
                                 rides.Percent(), all.Percent());
        EXPECT_LE(first.Percent(), 20.0);
        EXPECT_LE(early.Percent(), 25.0);
        EXPECT_GE(rides.Percent(), 10.0);
        EXPECT_LE(rides.Percent(), 30.0);
        EXPECT_GE(all.Percent(), 15.0);
        EXPECT_LE(all.Percent(), 30.0);
    }

    // The numbers behind the balance, for a report: every day of a season on a new resort, or on a copy of a save
    // (OLO_KESTREL_ENERGY_SAVE) that is played on. OLO_KESTREL_ENERGY_SEASON=<days>.
    TEST(KestrelEnergy, ReportOfASeason)
    {
        const auto wanted = Env::Get("OLO_KESTREL_ENERGY_SEASON");
        if (!wanted)
            GTEST_SKIP() << "set OLO_KESTREL_ENERGY_SEASON to a number of days";
        const u64 days = std::stoull(*wanted);
        const auto play = [&](OpeningResort& resort, const std::string& name)
        {
            struct Sum
            {
                u64 Guests = 0, Rides = 0, Wait = 0, Boarded = 0, Mood = 0, MoodDays = 0, NoSeat = 0;
                i64 Tickets = 0, Food = 0;
                std::array<u64, G::kReasons> Complaints{};
                std::array<u64, G::kDepartureCount> Left{};
            } sum;
            const i64 before = resort.Cash();
            Watched day;
            for (u64 i = 0; i < days; ++i, ++resort.Day)
            {
                // Closely on every seventh day.
                if (i % 7 == 3)
                    Minutes(resort, 8, 17, day);
                resort.AdvanceToHour(20);
                const auto& guests = resort.Visitors();
                sum.Guests += guests.ArrivedToday;
                sum.Rides += guests.RidesToday;
                sum.Tickets += guests.RevenueToday;
                sum.Food += guests.Day.FoodRevenue;
                if (guests.ArrivedToday)
                {
                    sum.Mood += G::Satisfaction(guests) * guests.ArrivedToday;
                    sum.MoodDays += guests.ArrivedToday;
                }
                for (u32 one = 0; one < G::kReasons; ++one)
                    sum.Complaints[one] += guests.Day.Complaints[one];
                for (u32 one = 0; one < G::kDepartureCount; ++one)
                    sum.Left[one] += guests.LeftToday[one];
                for (const auto& place : guests.FoodPlaces)
                    sum.NoSeat += place.Missed;
                for (const auto& lift : Lifts::Find(*resort.Valley)->Operated)
                {
                    sum.Wait += lift.WaitSecondsToday;
                    sum.Boarded += lift.BoardedToday;
                }
            }
            day.Print(*resort.Valley, name);
            std::cout << std::format("[Season] {}: {} days, {} guests, {:.1f} rides each, {:.0f} s in the queue, tickets {}, food {}, cash {:+}, satisfaction {:.1f}, known {}, without a seat {}\n", name, days,
                                     sum.Guests, static_cast<f64>(sum.Rides) / static_cast<f64>(std::max<u64>(sum.Guests, 1)), static_cast<f64>(sum.Wait) / static_cast<f64>(std::max<u64>(sum.Boarded, 1)),
                                     sum.Tickets, sum.Food, resort.Cash() - before, static_cast<f64>(sum.Mood) / static_cast<f64>(std::max<u64>(sum.MoodDays, 1)), resort.Business().KnownBasisPoints, sum.NoSeat);
            constexpr std::array<std::string_view, G::kReasons> kWhy{ "queue", "run", "crowding", "crash", "price", "weather", "hunger", "cold", "fatigue" };
            std::cout << "[Season] " << name << ": complaints per 1,000 guests:";
            for (u32 one = 0; one < G::kReasons; ++one)
                std::cout << std::format(" {} {:.0f}", kWhy[one], 1'000.0 * static_cast<f64>(sum.Complaints[one]) / static_cast<f64>(std::max<u64>(sum.Guests, 1)));
            constexpr std::array<std::string_view, G::kDepartureCount> kLeft{ "none", "tired", "unhappy", "closing", "no terrain", "recovered", "injured", "queue" };
            std::cout << "\n[Season] " << name << ": left per 1,000 guests:";
            for (u32 one = 1; one < G::kDepartureCount; ++one)
                std::cout << std::format(" {} {:.0f}", kLeft[one], 1'000.0 * static_cast<f64>(sum.Left[one]) / static_cast<f64>(std::max<u64>(sum.Guests, 1)));
            std::cout << "\n";
        };
        if (const auto source = Env::Get("OLO_KESTREL_ENERGY_SAVE"))
        {
            const auto copy = FreshTempDir("energy-save") / "copy.olosave";
            std::filesystem::copy_file(*source, copy);
            std::vector<u8> bytes;
            ASSERT_TRUE(SaveGameFile::ReadPayload(copy, bytes));
            OpeningResort resort(OfferedWinters(1).at(0)); // for its helpers: the save replaces all of it
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*resort.Valley, bytes));
            resort.Day = Clock::Now(*resort.Valley) / kSecondsPerDay + 1;
            for (const auto& lift : Lifts::Find(*resort.Valley)->Operated)
                std::cout << std::format("[Season] save: {} {} m, {} m up\n", lift.Type.ToView(), lift.LengthMetres, lift.RiseMetres);
            play(resort, "save");
            return;
        }
        for (const u64 winter : OfferedWinters(3))
        {
            OpeningResort resort(winter);
            resort.OpenRestaurant("kestrel.building.hut");
            resort.AdvanceToFirstOpenDay();
            play(resort, std::format("winter {}", winter));
        }
    }
} // namespace Kestrel::Tests
