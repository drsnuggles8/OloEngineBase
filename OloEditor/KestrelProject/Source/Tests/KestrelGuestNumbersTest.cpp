// OLO_TEST_LAYER: Functional
//
// How many guests come to a new resort, and what they do about a queue (#2293): the balance
// the owner asked for on the first days, held over several of the winters a new game offers.
// Demand has no limit by what the lifts carry. What keeps the first day small is that few
// know the resort yet; what the guests tell at home decides how that goes on.

#include "OloEnginePCH.h"

#include "KestrelOpeningResort.h"
#include "KestrelSceneSession.h"

#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Reputation/KestrelReputationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace G = Guests;

    namespace
    {
        constexpr sizet kWinters = 5;
        constexpr i64 kPlenty = 4'000'000; // money for everything these resorts build

        template<typename T>
        T Median(std::vector<T> values)
        {
            std::ranges::sort(values);
            return values.empty() ? T{} : values[values.size() / 2];
        }

        struct DayAtTheTow
        {
            u64 Visitors = 0;
            f64 NoonMinutes = 0.0;
        };

        // From where the resort stands on to the next day `wanted` takes, that day lived through to the evening.
        template<typename Wanted>
        DayAtTheTow LiveUntil(OpeningResort& resort, Wanted&& wanted)
        {
            while (!wanted(resort.Weekday()))
                ++resort.Day;
            resort.AdvanceToHour(12);
            DayAtTheTow day{ 0, resort.LongestWait() / 60.0 };
            resort.AdvanceToHour(18);
            day.Visitors = resort.Business().VisitingToday;
            ++resort.Day;
            return day;
        }

        // From the first open day to the end of its first weekend: the worst day of each.
        struct Lunches
        {
            u64 Missed = 0; // guests who found no seat
            u64 Hungry = 0; // and who went home hungry
            u32 Seated = 0; // at once
        };
        Lunches FirstWeekend(u64 winter, u32 lifts, const std::vector<std::string_view>& kitchens)
        {
            OpeningResort resort(winter, lifts, lifts > 1 || kitchens.size() > 1 ? kPlenty : 0);
            for (const auto kitchen : kitchens)
                resort.OpenRestaurant(kitchen);
            resort.AdvanceToFirstOpenDay();
            Lunches worst;
            for (bool sunday = false; !sunday; ++resort.Day)
            {
                sunday = resort.Weekday() == 0;
                for (u64 minutes = 9 * 60; minutes <= 17 * 60; minutes += 10)
                {
                    resort.AdvanceTo(resort.Day * kSecondsPerDay + minutes * 60);
                    worst.Seated = std::max(worst.Seated, G::CensusOf(resort.Visitors()).Resting);
                    if (minutes % 60 == 0 && minutes >= 11 * 60 && minutes <= 15 * 60)
                    {
                        const auto& present = resort.Visitors().Present;
                        const auto forQueue = std::ranges::count_if(present, [](const G::Guest& guest)
                                                                    { return guest.Act == G::Activity::Resting && guest.Day.Standing == G::Halt::Queue; });
                        std::cout << "[Guest numbers]   day " << resort.Day << ", " << minutes / 60 << ":00: " << G::CensusOf(resort.Visitors()).Resting << " seated, "
                                  << forQueue << " of them for a queue";
                        for (const auto& place : resort.Visitors().FoodPlaces)
                        {
                            const auto now = G::SeatingOf(*resort.Valley, place.Building).value();
                            std::cout << "; " << now.InsideTaken << " in, " << now.TerraceTaken << " out, terrace " << static_cast<u32>(now.Outdoors) << ", " << now.Missed << " missed";
                        }
                        std::cout << ", " << resort.Visitors().ArrivedToday << " came\n";
                    }
                }
                u64 missed = 0;
                for (const auto& place : resort.Visitors().FoodPlaces)
                    missed = std::max<u64>(missed, place.Missed);
                worst.Missed = std::max(worst.Missed, missed);
                worst.Hungry = std::max(worst.Hungry, resort.Visitors().Day.Complaints[static_cast<sizet>(G::Reason::Hunger)]);
            }
            return worst;
        }

        constexpr auto kWorkday = [](u32 day)
        { return day >= 1 && day <= 5; };
        constexpr auto kSaturday = [](u32 day)
        { return day == 6; };
    } // namespace

    // The first open weekday and the first Saturday, with one tow and with two.
    TEST(KestrelGuestNumbers, TheFirstDaysHaveAQueueAndNoChaosAndASecondTowShortensIt)
    {
        std::map<u32, std::vector<f64>> workdays, saturdays;
        std::map<u32, std::vector<u64>> came, cameOnSaturday;
        for (const u64 winter : OfferedWinters(9))
        {
            for (const u32 lifts : { 1u, 2u })
            {
                SCOPED_TRACE(testing::Message() << "winter " << winter << ", tows " << lifts);
                OpeningResort resort(winter, lifts, lifts > 1 ? kPlenty : 0);
                resort.AdvanceToFirstOpenDay();
                const auto workday = LiveUntil(resort, kWorkday);
                const auto saturday = LiveUntil(resort, kSaturday);
                std::cout << "[Guest numbers] winter " << winter << ", tows " << lifts << ": weekday " << workday.Visitors << " guests, " << workday.NoonMinutes
                          << " min at noon; Saturday " << saturday.Visitors << ", " << saturday.NoonMinutes << " min\n";
                workdays[lifts].push_back(workday.NoonMinutes);
                saturdays[lifts].push_back(saturday.NoonMinutes);
                came[lifts].push_back(workday.Visitors);
                cameOnSaturday[lifts].push_back(saturday.Visitors);
            }
        }
        EXPECT_GE(Median(workdays[1]), 8.0);
        // 12 until #2358: nearly everybody then stood at the top for four and a half minutes after every ride, and was not
        // in the queue meanwhile. Now most ski on at once, and the longer queue stays (owner decision, 2027-01-01).
        // The middle of nine winters is 15.0, of 45 it is 15.3, and single winters lie between 5 and 17: the middle
        // of five falls on either side of 15 by chance. In the same 28 winters the snow of #2442 adds 0.1 minutes.
        EXPECT_LE(Median(workdays[1]), 16.0);
        EXPECT_GE(Median(saturdays[1]), 15.0);
        EXPECT_LE(Median(saturdays[1]), 20.0);
        // The waits above say how much busier it feels. How many come varies more from winter to winter.
        EXPECT_GE(Median(cameOnSaturday[1]) * 10, Median(came[1]) * 12) << "a weekend is clearly busier";
        EXPECT_GT(Median(came[2]), Median(came[1])) << "a second tow brings more guests";
        EXPECT_LT(Median(workdays[2]), Median(workdays[1])) << "and a shorter queue";
        EXPECT_LT(Median(saturdays[2]), Median(saturdays[1]));
    }

    // The owner, 2026-12-26 (#2318): one hut is enough for the first weekend with one tow. With more lifts it is full
    // at noon, and a second hut or a restaurant helps.
    TEST(KestrelGuestNumbers, OneHutFeedsTheFirstWeekendAndIsFullWithMoreLifts)
    {
        constexpr std::string_view kHut = "kestrel.building.hut", kRestaurant = "kestrel.building.restaurant";
        struct Case
        {
            const char* Name;
            u32 Lifts;
            std::vector<std::string_view> Kitchens;
        };
        const std::array cases{ Case{ "one tow, a hut", 1, { kHut } }, Case{ "two tows, a hut", 2, { kHut } },
                                Case{ "two tows, two huts", 2, { kHut, kHut } }, Case{ "two tows, a restaurant", 2, { kRestaurant } } };
        std::array<std::vector<u64>, cases.size()> missed, hungry;
        for (const u64 winter : OfferedWinters(kWinters))
        {
            for (sizet i = 0; i < cases.size(); ++i)
            {
                SCOPED_TRACE(testing::Message() << "winter " << winter << ", " << cases[i].Name);
                const Lunches worst = FirstWeekend(winter, cases[i].Lifts, cases[i].Kitchens);
                std::cout << "[Guest numbers] winter " << winter << ", " << cases[i].Name << ": " << worst.Seated << " seated at once, " << worst.Missed
                          << " found no seat, " << worst.Hungry << " went hungry\n";
                missed[i].push_back(worst.Missed);
                hungry[i].push_back(worst.Hungry);
            }
        }
        EXPECT_LT(Median(missed[0]), Problems::Tuning::kManyWithoutSeat);
        EXPECT_GE(Median(missed[1]), Problems::Tuning::kManyWithoutSeat) << "the list of problems says so";
        for (const sizet better : { 2, 3 })
        {
            EXPECT_LT(Median(missed[better]), Median(missed[1]));
            EXPECT_LE(Median(hungry[better]), Median(hungry[1]) + 5) << "who goes hungry passes no hut in time";
        }
    }

    // Neither always nor never: over five of the offered winters the terrace was open on 28 of 100 middays.
    TEST(KestrelGuestNumbers, TheTerraceIsOpenOnAFairShareOfTheWintersMiddays)
    {
        for (const u64 winter : OfferedWinters(2))
        {
            OpeningResort resort(winter);
            resort.OpenRestaurant("kestrel.building.hut");
            const u64 hut = Construction::Find(*resort.Valley)->Records.Last().Id;
            u32 days = 0, open = 0;
            for (; resort.Day < 44 + 90; ++resort.Day, ++days)
            {
                resort.AdvanceToHour(12);
                open += G::SeatingOf(*resort.Valley, hut)->Outdoors == G::TerraceState::Open ? 1u : 0u;
            }
            std::cout << "[Guest numbers] winter " << winter << ": terrace open on " << open << " of " << days << " middays\n";
            EXPECT_GE(open * 100, days * 12) << "winter " << winter;
            EXPECT_LE(open * 100, days * 55) << "winter " << winter;
        }
    }

    // The owner's pace: about one good week from the first guests to the next small lift.
    TEST(KestrelGuestNumbers, TheNextTowIsPaidForAfterAboutOneGoodWeek)
    {
        std::vector<u32> days;
        for (const u64 winter : OfferedWinters(kWinters))
        {
            SCOPED_TRACE(winter);
            OpeningResort resort(winter);
            resort.AdvanceToFirstOpenDay();
            const auto price = resort.SecondTow().QuotedCost;
            ASSERT_GT(price, 0);
            EXPECT_GT(resort.Cash(), 0) << "the opening money lasts until the first guests";
            u32 open = 0;
            for (; open < 40 && resort.Cash() < price; ++resort.Day)
            {
                ++open;
                resort.AdvanceToHour(18);
            }
            std::cout << "[Guest numbers] winter " << winter << ": a tow for " << price << " after " << open << " open days\n";
            days.push_back(open);
        }
        EXPECT_GE(Median(days), 5u);
        EXPECT_LE(Median(days), 9u);
    }

    // No cap (owner, 2026-12-25): everybody knows this resort, and far more come than its one
    // tow keeps moving. They look at the queue before they join it, and the evening is no worse for the
    // lift than the most patient guest puts up with. If nothing is built, word gets round.
    TEST(KestrelGuestNumbers, AFamousResortDrawsMoreThanItsTowCarriesAndLosesItsNameIfNothingIsBuilt)
    {
        std::vector<u32> known;
        u32 named = 0;
        for (const u64 winter : OfferedWinters(3))
        {
            SCOPED_TRACE(winter);
            OpeningResort resort(winter);
            resort.Business().KnownBasisPoints = 10'000;
            resort.AdvanceToFirstOpenDay();
            while (resort.Weekday() != 6)
                ++resort.Day;
            u32 longest = 0;
            for (u64 hour = 9; hour <= 16; ++hour)
            {
                resort.AdvanceToHour(hour);
                longest = std::max(longest, resort.LongestWait());
            }
            const auto& guests = resort.Visitors();
            const auto places = resort.Business().Ahead.GuestsADay;
            ASSERT_GT(places, 0u);
            EXPECT_GT(resort.Business().VisitingToday, 3 * places) << "nothing holds them back but the way and the price";
            EXPECT_LE(longest, G::Tuning::kQueueLimitMax + 60) << "nobody joins a longer queue";
            EXPECT_GT(guests.QueueBreaksToday, 0u);
            EXPECT_GT(guests.LeftToday[static_cast<sizet>(G::Departure::Queue)], 0u);
            // The lift is named as the bottleneck once its average wait is one that guests mind: in a storm many leave early.
            const auto& tow = Lifts::Find(*resort.Valley)->Operated[0];
            const bool minded = Lifts::AverageWaitSecondsToday(tow) > G::Tuning::kToleratedWaitSeconds;
            EXPECT_EQ(resort.Business().Ahead.BottleneckLift, minded ? tow.Id : 0u);
            named += minded ? 1u : 0u;
            // Whoever waits for the queue to get shorter says so.
            EXPECT_TRUE(std::ranges::all_of(guests.Present, [](const G::Guest& guest)
                                            { return guest.Day.Standing != G::Halt::Queue || guest.Day.QueueLift != 0; }));

            for (u32 week = 1; week <= 6; ++week)
            {
                resort.Day += 7;
                resort.AdvanceToHour(18);
                std::cout << "[Guest numbers] winter " << winter << ", week " << week << ": known " << resort.Business().KnownBasisPoints << ", came "
                          << resort.Business().VisitingToday << "\n";
            }
            known.push_back(resort.Business().KnownBasisPoints);
            EXPECT_GT(resort.Business().VisitingToday, 50u) << "never for good";
        }
        EXPECT_LT(Median(known), 8'000u);
        EXPECT_GT(named, 0u);
    }

    // A resort with a bad name, whatever gave it that, wins it back when its guests are content.
    TEST(KestrelGuestNumbers, ABadNameIsWonBackByContentGuests)
    {
        for (const u64 winter : OfferedWinters(2))
        {
            SCOPED_TRACE(winter);
            OpeningResort resort(winter, 2, kPlenty);
            resort.OpenRestaurant();
            resort.Business().KnownBasisPoints = 1'500;
            resort.AdvanceToFirstOpenDay();
            const u32 before = resort.Business().KnownBasisPoints;
            resort.AdvanceToHour(18);
            const u64 first = resort.Business().VisitingToday;
            EXPECT_GT(first, 0u);
            resort.Day += 28; // the same day of the week
            resort.AdvanceToHour(18);
            std::cout << "[Guest numbers] winter " << winter << ": known " << before << " to " << resort.Business().KnownBasisPoints << ", came " << first << ", then "
                      << resort.Business().VisitingToday << "\n";
            EXPECT_GT(resort.Business().KnownBasisPoints, before + 1'000);
            EXPECT_GT(resort.Business().VisitingToday, first);
        }
    }

    // Left alone for a whole season, word of mouth settles between its ends.
    TEST(KestrelGuestNumbers, AWholeSeasonSettlesNeitherAtNothingNorAtEverybody)
    {
        for (const u64 winter : OfferedWinters(3))
        {
            SCOPED_TRACE(winter);
            OpeningResort resort(winter);
            resort.AdvanceToFirstOpenDay();
            u32 least = 10'000, most = 0;
            for (const u64 last = 44 + 106; resort.Day < last; resort.Day += 7) // to the end of March
            {
                resort.AdvanceToHour(18);
                const u32 known = resort.Business().KnownBasisPoints;
                least = std::min(least, known);
                most = std::max(most, known);
            }
            std::cout << "[Guest numbers] winter " << winter << ": known between " << least << " and " << most << ", at the end " << resort.Business().KnownBasisPoints << "\n";
            EXPECT_GT(least, 2'000u);
            EXPECT_LT(most, 9'500u);
        }
    }

    // What the game says of tomorrow in the evening holds on most days.
    TEST(KestrelGuestNumbers, TomorrowsGuestsLieInTheRangeOnMostDays)
    {
        u32 days = 0, held = 0;
        for (const u64 winter : OfferedWinters(3))
        {
            SCOPED_TRACE(winter);
            OpeningResort resort(winter);
            resort.AdvanceToFirstOpenDay();
            for (u32 i = 0; i < 14; ++i)
            {
                resort.AdvanceToHour(18);
                const auto expected = resort.Business().Ahead.Tomorrow;
                EXPECT_LT(expected.Low, expected.High);
                ++resort.Day;
                resort.AdvanceToHour(18);
                const u64 came = resort.Business().VisitingToday;
                ++days;
                held += came >= expected.Low && came <= expected.High ? 1u : 0u;
                std::cout << "[Guest numbers] winter " << winter << ": expected " << expected.Low << " to " << expected.High << ", came " << came << "\n";
            }
        }
        EXPECT_GE(held * 10, days * 8) << held << " of " << days;
    }

    // Saved while some look round, wait for a queue to get shorter or sit it out, a day goes on as it would have.
    TEST(KestrelGuestNumbers, ASaveInTheMiddleOfABusyDayGoesOnTheSame)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        resort.Business().KnownBasisPoints = 10'000;
        resort.AdvanceToFirstOpenDay();
        const auto standing = [&](G::Halt why)
        { return std::ranges::count_if(resort.Visitors().Present, [&](const G::Guest& guest)
                                       { return guest.Act != G::Activity::Departed && guest.Day.Standing == why; }); };
        // The first moment after eleven with guests in both kinds of break: which one that is moves with the balance.
        for (u64 at = resort.Day * kSecondsPerDay + 11 * 3'600; at <= resort.Day * kSecondsPerDay + 15 * 3'600; at += 600)
        {
            resort.AdvanceTo(at);
            if (standing(G::Halt::Looking) > 0 && standing(G::Halt::Queue) > 0)
                break;
        }
        EXPECT_GT(standing(G::Halt::Looking), 0);
        EXPECT_GT(standing(G::Halt::Queue), 0);
        const auto digest = StateDigest::Compute(*resort.Valley);
        const auto save = SaveGameSerializer::CaptureSceneState(*resort.Valley);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
        const SceneSession session(*loaded);
        ASSERT_EQ(StateDigest::Compute(*loaded), digest);
        const u64 evening = resort.Day * kSecondsPerDay + 17 * 3'600;
        resort.AdvanceTo(evening);
        ASSERT_TRUE(loaded->GetGameState().Commands.Submit(*loaded, Clock::kAdvanceToCommand, AdvanceToCommand{ evening, 0, 0 }).Accepted);
        for (u32 i = 0; i < 10'000 && Clock::Now(*loaded) < evening; ++i)
            loaded->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*resort.Valley));
    }

    // Every point clicked while drawing splits a piste into another segment, and each of them once
    // counted as a run: guests got more out of a piste with more points, and fell on it more often.
    TEST(KestrelGuestNumbers, APisteDrawnWithMorePointsIsTheSamePiste)
    {
        struct Outcome
        {
            u64 Rides = 0;
            u64 Runs = 0;
            u64 Judged = 0;
            u64 Crashes = 0;
            u32 Satisfaction = 0;
        };
        const auto play = [](u32 pieces)
        {
            Outcome sum;
            const auto winters = OfferedWinters(3);
            for (const u64 winter : winters)
            {
                OpeningResort resort(winter);
                if (pieces > 1)
                {
                    const Construction::ObjectCommand run{ resort.Runs[0] };
                    resort.Apply(Construction::kClose, run);
                    resort.Apply(PisteNetwork::kBuildTrail, resort.Redrawn(run.Id, pieces));
                    resort.Apply(Construction::kOpen, run);
                }
                EXPECT_EQ(std::ranges::count_if(PisteNetwork::Find(*resort.Valley)->GetGraph().Segments, [&](const auto& entry)
                                                { return entry.second.Kind == PisteNetwork::SegmentKind::Ski && entry.second.ConstructionObject == resort.Runs[0]; }),
                          3 * pieces);
                resort.AdvanceToFirstOpenDay();
                resort.AdvanceToHour(20);
                const auto& guests = *Guests::Find(*resort.Valley);
                EXPECT_GT(guests.RidesToday, 500u);
                sum.Rides += guests.RidesToday;
                sum.Runs += guests.RunsToday;
                sum.Judged += Reputation::Find(*resort.Valley)->Today.Runs;
                sum.Crashes += guests.Day.Crashes;
                sum.Satisfaction += Guests::Satisfaction(guests) / static_cast<u32>(winters.size());
            }
            std::cout << "[Guest numbers] a run of " << 3 * pieces << " sections: " << sum.Rides << " rides, " << sum.Runs << " runs, " << sum.Judged
                      << " judged, " << sum.Crashes << " falls, satisfaction " << sum.Satisfaction << "\n";
            return sum;
        };
        const auto plain = play(1);
        const auto many = play(5);
        for (const Outcome& outcome : { plain, many })
        {
            EXPECT_NEAR(static_cast<f64>(outcome.Runs), static_cast<f64>(outcome.Rides), 0.02 * static_cast<f64>(outcome.Rides));
            EXPECT_NEAR(static_cast<f64>(outcome.Judged), static_cast<f64>(outcome.Runs), 0.02 * static_cast<f64>(outcome.Runs));
        }
        EXPECT_NEAR(static_cast<f64>(many.Satisfaction), static_cast<f64>(plain.Satisfaction), 40.0);
        const f64 fallsPlain = static_cast<f64>(plain.Crashes) / static_cast<f64>(plain.Runs);
        const f64 fallsMany = static_cast<f64>(many.Crashes) / static_cast<f64>(many.Runs);
        EXPECT_LT(fallsMany, 1.6 * fallsPlain);
        EXPECT_GT(fallsMany, fallsPlain / 1.6);
    }

    // Where on a piste guests judge it goes by length. A segment's travel time is rounded up to whole
    // seconds, so by that a section of many short segments took more than its share.
    TEST(KestrelGuestNumbers, ASectionCutIntoShortPiecesIsJudgedAsOftenAsBefore)
    {
        struct Section
        {
            f64 Share = 0.0;  // of the judgments
            f64 Length = 0.0; // of the piste's length
            u32 Segments = 0;
        };
        OpeningResort resort(OfferedWinters(1).at(0));
        const Construction::ObjectCommand run{ resort.Runs[0] };
        const auto points = std::ranges::find(Construction::Find(*resort.Valley)->Records, run.Id, &Construction::Record::Id)->Shape.Points;
        ASSERT_EQ(points.Num(), 4);
        resort.AdvanceToFirstOpenDay(); // closed runs, for want of snow too, are on no route
        // The middle section: what starts on the line from its first point to its last, but not at the last.
        const auto starts = [head = glm::dvec2(points[1]), foot = glm::dvec2(points[2])](glm::dvec2 at)
        { return glm::distance(at, head) + glm::distance(at, foot) < glm::distance(head, foot) + 0.1 && glm::distance(at, foot) > 1.0; };
        const auto middle = [&]()
        {
            G::RoutingCache routes;
            G::RefreshRouting(*resort.Valley, routes, Clock::Now(*resort.Valley), true);
            Section section;
            f64 all = 0.0;
            u64 covered = 0;
            const auto& network = *PisteNetwork::Find(*resort.Valley);
            for (const G::RoutingSegment& segment : routes.Segments)
            {
                if (segment.Piste != run.Id)
                    continue;
                f64 length = 0.0;
                const auto& samples = network.GetCorridors().at(segment.Id).Samples;
                const auto metres = [&](i32 i)
                { return glm::dvec2(samples[i].Position.X, samples[i].Position.Z) / 100.0; };
                for (i32 i = 1; i < samples.Num(); ++i)
                    length += glm::distance(metres(i - 1), metres(i));
                all += length;
                covered += segment.PartTo - segment.PartFrom;
                if (!starts(metres(0)))
                    continue;
                section.Share += static_cast<f64>(segment.PartTo - segment.PartFrom) / G::kWholePiste;
                section.Length += length;
                ++section.Segments;
            }
            EXPECT_EQ(covered, G::kWholePiste) << "no gap and no overlap";
            section.Length /= all;
            return section;
        };
        const Section whole = middle();
        ASSERT_EQ(whole.Segments, 1u);
        EXPECT_NEAR(whole.Share, whole.Length, 0.001);
        std::cout << "[Guest numbers] the middle section: " << whole.Length << " of the piste, judged " << whole.Share;

        constexpr u32 pieces = 12;
        resort.Apply(Construction::kClose, run);
        resort.Apply(PisteNetwork::kBuildTrail, resort.Redrawn(run.Id, pieces, 0, 1));
        resort.Apply(Construction::kOpen, run);
        const Section cut = middle();
        std::cout << "; cut into " << cut.Segments << ": " << cut.Length << ", judged " << cut.Share << "\n";
        ASSERT_EQ(cut.Segments, pieces);
        EXPECT_NEAR(cut.Share, cut.Length, 0.001);
        // A smooth run bends a little differently through more points.
        EXPECT_NEAR(cut.Share, whole.Share, 0.005);
    }
} // namespace Kestrel::Tests
