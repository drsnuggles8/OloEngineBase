// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

// Runs need snow (#2169): a run opens and closes by the snow at its thinnest place,
// guests can use it only while it is open, and the state survives a save.

#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Snow/KestrelFairWinter.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace ConstructionFixture;
        using namespace OloEngine;
        using Snow::RunCover;

        constexpr u64 kHour = 3600;

        void StartMountain(Scene& scene)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Mountain");
            terrain.AddComponent<TerrainComponent>().m_WorldSizeX = 256.0f;
            terrain.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 1400.0f, 180.0f, true, {} });
            terrain.AddComponent<KestrelWeatherComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 100'000;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            clock.DriveTimeOfDay = false;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NE(Snow::Find(scene), nullptr);
        }

        // Dry, windless frost: the snow changes only when a test changes it.
        void Freeze(Scene& scene)
        {
            auto& day = Weather::Find(scene)->Today;
            day.Station = day.Summit = { -12.0f, 0.0f, 0.0f, 0.95f, 0.95f, 0, 0.0f };
            day.PrecipitationHours = 1;
        }

        void Trail(Scene& scene)
        {
            Apply(scene, C::kPlace, Shaped(scene, C::Kind::Trail, "kestrel.work.trail", { { 60, 30 }, { 60, 60 } }, 3.0f));
            Apply(scene, C::kOpen, C::ObjectCommand{ 1 });
        }

        const Snow::Operation& RunRow(const Scene& scene)
        {
            return Snow::Find(scene)->Operations[0];
        }
    } // namespace

    using KestrelRunSnow = KestrelSceneTest;

    TEST(KestrelRunSnowRules, ARunOpensDeepClosesThinAndOnlyBareGroundClosesItDuringTheDay)
    {
        const Snow::RunNeed need{ 300, 150 };
        // A run nobody has measured opens like a closed one.
        for (const auto closed : { RunCover::Unmeasured, RunCover::Thin })
        {
            EXPECT_EQ(Snow::Judge(closed, 299, need, true), RunCover::Thin);
            EXPECT_EQ(Snow::Judge(closed, 300, need, false), RunCover::Open);
        }
        EXPECT_EQ(Snow::Judge(RunCover::Open, 150, need, true), RunCover::Open);
        EXPECT_EQ(Snow::Judge(RunCover::Open, 149, need, true), RunCover::Thin);
        EXPECT_EQ(Snow::Judge(RunCover::Open, 149, need, false), RunCover::Open);
        EXPECT_EQ(Snow::Judge(RunCover::Open, Snow::kBareRunMm - 1, need, false), RunCover::Thin);
    }

    TEST(KestrelRunSnowRules, PackingARunTakesNoneOfItsSnow)
    {
        Snowpack::Column powder;
        powder.Fresh = Snow::kPackedBase;
        powder.FreshDensity = 110;
        auto packed = powder;
        packed.FreshDensity = 450;
        EXPECT_GT(powder.DepthMm(), 3 * packed.DepthMm());
        EXPECT_EQ(Snow::PackedMm(powder), 300);
        EXPECT_EQ(Snow::PackedMm(packed), 300);
        // Skiers alone never close a run, whatever its class.
        const auto& content = GameModuleHost::GetActiveContent()->Database;
        for (const auto rule : { "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red", "kestrel.piste_rule.eu_black" })
            EXPECT_GE(Snow::kPackedBase / Snow::kPackedDensity, Snow::NeedOf(content.Raw(), rule).CloseMm) << rule;
    }

    TEST(KestrelRunSnowRules, TheNeedIsContentAndASteeperClassNeedsMore)
    {
        const auto& content = GameModuleHost::GetActiveContent()->Database;
        const auto blue = Snow::NeedOf(content.Raw(), "kestrel.piste_rule.eu_blue");
        const auto red = Snow::NeedOf(content.Raw(), "kestrel.piste_rule.eu_red");
        const auto black = Snow::NeedOf(content.Raw(), "kestrel.piste_rule.eu_black");
        EXPECT_EQ(blue, (Snow::RunNeed{ 200, 100 }));
        EXPECT_LT(blue.OpenMm, red.OpenMm);
        EXPECT_LT(red.OpenMm, black.OpenMm);
        EXPECT_EQ(Snow::NeedOf(content.Raw(), "kestrel.piste_rule.unknown"), Snow::RunNeed{});
    }

    TEST(KestrelRunSnowRules, TheUsualWeatherOpensAHighRunFirstAndDrawsNothing)
    {
        const auto normals = Weather::ReadSliceNormals(*GameModuleHost::GetActiveContent()->Database);
        ASSERT_TRUE(normals);
        const CalendarConfig config;
        const CalendarDate november{ 1950, 11, 1, 305, 0 };
        const Snow::RunNeed need{ 300, 150 };
        const auto high = Snow::UsualDaysUntil(*normals, 2'000.0f, {}, need, november, config);
        const auto low = Snow::UsualDaysUntil(*normals, 1'000.0f, {}, need, november, config);
        ASSERT_TRUE(high);
        ASSERT_TRUE(low);
        EXPECT_LT(*high, *low);
        EXPECT_LT(*low, 120) << "the valley opens before March in the usual winter";
        // The middle of 131 simulated winters (OloEditor/KestrelProject/docs/validation/first-winter.md): a blue run
        // on the valley floor opens around 30 January and one at 2 050 m in mid-December.
        const Snow::RunNeed blue{ 200, 100 };
        const auto floor = Snow::UsualDaysUntil(*normals, 845.0f, {}, blue, november, config);
        const auto top = Snow::UsualDaysUntil(*normals, 2'050.0f, {}, blue, november, config);
        ASSERT_TRUE(floor && top);
        EXPECT_NEAR(*floor, 90, 10);
        EXPECT_NEAR(*top, 45, 10);
        // Half the snow already there at midwinter brings it closer.
        const CalendarDate january{ 1951, 1, 2, 2, 0 };
        Snowpack::Column half;
        half.OldDensity = Snow::kPackedDensity;
        half.Old = Snow::kPackedDensity * 100;
        const Snow::RunNeed easy{ 200, 100 };
        const auto bare = Snow::UsualDaysUntil(*normals, 1'000.0f, {}, easy, january, config);
        const auto begun = Snow::UsualDaysUntil(*normals, 1'000.0f, half, easy, january, config);
        ASSERT_TRUE(bare && begun);
        EXPECT_LT(*begun, *bare);
        // Too late: the season ends first.
        const CalendarDate april{ 1951, 4, 10, 100, 0 };
        EXPECT_FALSE(Snow::UsualDaysUntil(*normals, 1'000.0f, {}, need, april, config));
    }

    // The rule for a new game's first winter against the full simulation of the same seeds
    // (Fixtures/run_headless.py --first-winter, OloEditor/KestrelProject/docs/validation/first-winter.md): every winter
    // it ran whose first run opened after New Year, never, or for fewer than 60 days.
    TEST(KestrelRunSnowRules, NoWinterThatIsBadInTheFullSimulationIsOfferedAsAGoodOne)
    {
        const auto content = GameModuleHost::GetActiveContent();
        const auto normals = Weather::ReadSliceNormals(*content->Database);
        ASSERT_TRUE(normals);
        const auto need = Snow::NeedOf(content->Database.get(), "kestrel.piste_rule.eu_blue");
        const auto good = [&](u64 seed)
        { return Snow::IsGoodFirstWinter(*normals, seed, FirstDescent::kBaseAltitudeMetres, need); };
        for (const u64 bad : { 1735, 1737, 1740, 1741, 1744, 1745, 1747, 1748, 1749, 1752, 1755, 1763, 1901, 1902, 1903, 1904, 1905, 1906, 1909, 1912, 1916, 1917, 1921, 1922, 1923, 1927, 1929, 1931, 1932, 1937, 1940, 1944, 1946, 1948, 1950, 1951, 1954, 1956, 1959, 1962, 1963, 1965, 1966, 1967, 1968, 1969, 1971, 1972, 1973, 1974, 1980, 1981, 1982, 1984, 1985, 1988, 1989, 1991, 1993, 1994, 1996, 1998 })
            EXPECT_FALSE(good(bad)) << "winter " << bad;
        for (const u64 open : { 300001, 300002, 300005, 300008, 300012, 300026, 300041, 300046, 300049, 300054, 300056, 300059 })
            EXPECT_TRUE(good(open)) << "winter " << open;
        // Enough snow by New Year, but the run opened up to twelve days into the season.
        for (const u64 late : { 145800, 300022, 300024, 300037 })
            EXPECT_FALSE(good(late)) << "winter " << late;
        u32 count = 0;
        for (u64 seed = 1; seed <= 300; ++seed)
            count += good(seed) ? 1 : 0;
        EXPECT_GT(count, 40u) << "a menu page tries a few numbers, not dozens";
        EXPECT_LT(count, 100u);
        // Higher up it is never worse.
        const auto low = Snow::PreviewFirstWinter(*normals, 1950, 1'000.0f, need);
        const auto high = Snow::PreviewFirstWinter(*normals, 1950, 1'800.0f, need);
        EXPECT_GT(high.OpenDays, low.OpenDays);
    }

    TEST_F(KestrelRunSnow, AThinRunClosesBeforeTheMorningAndReopensByItself)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 500);
        Trail(*scene);
        // The clock has not moved: opening the run measures it.
        ASSERT_EQ(Snow::Find(*scene)->Operations.Num(), 1);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Open);
        EXPECT_NEAR(RunRow(*scene).SnowMm, 500, 1);
        EXPECT_FALSE(Snow::IsRunClosedForSnow(*scene, 1));
        const auto open = Snow::RunCoverKey(*scene);

        // Thin at midday: open until the next morning.
        AdvanceTo(*scene, 12 * kHour);
        CoverWithSnow(*scene, 140);
        AdvanceTo(*scene, 13 * kHour);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Open);
        AdvanceTo(*scene, kSecondsPerDay);
        Freeze(*scene);
        AdvanceTo(*scene, kSecondsPerDay + kHour);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Thin);
        EXPECT_TRUE(Snow::IsRunClosedForSnow(*scene, 1));
        EXPECT_GT(RunRow(*scene).OpensInDays, 0) << "January usually brings a run at 1 400 m its snow";
        EXPECT_NE(Snow::RunCoverKey(*scene), open) << "the guests' routes must be built again";
        // The piste and the list say so, and when it usually opens (#2177).
        const auto told = Problems::About(*scene, 1);
        ASSERT_FALSE(told.IsEmpty());
        EXPECT_EQ(told[0].Cause, Problems::Cause::NoSnow);
        EXPECT_EQ(told[0].Level, Problems::Level::Warning);
        EXPECT_EQ(told[0].Why.ToView(), Snow::DescribeCover(RunCover::Thin, RunRow(*scene).SnowMm, 300));
        EXPECT_EQ(told[0].Outlook.ToView(), Snow::DescribeOpening(RunRow(*scene).OpensInDays, Calendar::DateOf(Clock::Now(*scene), Clock::ConfigOf(*Clock::Find(*scene))))) << "nobody has researched snow guns";
        EXPECT_TRUE(told[0].Helps.IsEmpty()) << "so there is nothing to do but wait";
        const auto list = Problems::Collect(*scene);
        ASSERT_EQ(list.Num(), 1);
        EXPECT_EQ(list[0].Why, told[0].Why);
        // The player's own state is untouched: snow alone opens it again.
        EXPECT_TRUE(Construction::QueryAvailability(*scene, 1)->AcceptsOrdinaryGuests());

        CoverWithSnow(*scene, 250);
        AdvanceTo(*scene, kSecondsPerDay + 2 * kHour);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Thin) << "between the two depths nothing changes";
        CoverWithSnow(*scene, 310);
        AdvanceTo(*scene, kSecondsPerDay + 3 * kHour);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Open);
        EXPECT_EQ(RunRow(*scene).OpensInDays, 0);
        EXPECT_EQ(Snow::RunCoverKey(*scene), open);
        for (const auto& problem : Problems::About(*scene, 1))
            EXPECT_NE(problem.Cause, Problems::Cause::NoSnow) << "it has its snow again";
    }

    // A poor winter keeps many runs shut, each with its own depth and date: one row says it for all.
    TEST_F(KestrelRunSnow, RunsWithoutSnowAreOneRowOfTheListOfProblems)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 140);
        Trail(*scene);
        Apply(*scene, C::kPlace, Shaped(*scene, C::Kind::Trail, "kestrel.work.trail", { { 100, 30 }, { 100, 60 } }, 3.0f));
        Apply(*scene, C::kOpen, C::ObjectCommand{ 2 });
        auto& runs = Snow::Find(*scene)->Operations;
        ASSERT_EQ(runs.Num(), 2);
        ASSERT_EQ(runs[0].Cover, RunCover::Thin);
        ASSERT_EQ(runs[1].Cover, RunCover::Thin);
        runs[1].SnowMm = 20;
        runs[1].OpensInDays = runs[0].OpensInDays + 30;
        ASSERT_NE(Problems::About(*scene, 1)[0].Why, Problems::About(*scene, 2)[0].Why);
        const auto list = Problems::Collect(*scene);
        ASSERT_EQ(list.Num(), 1);
        EXPECT_EQ(list[0].Cause, Problems::Cause::NoSnow);
        EXPECT_EQ(list[0].Things.Num(), 2);
        EXPECT_EQ(list[0].Why.ToView(), "There is less packed snow than a piste needs.");
    }

    // An advance that looks for the first run stops when it opens by day. Snow that comes when nobody can ski, or
    // for a second run, stops nothing.
    TEST_F(KestrelRunSnow, TheFirstRunToOpenByDayStopsAnAdvance)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 140);
        Trail(*scene);
        const auto advance = [&]
        {
            const u32 stops = ClockEventBit(ClockEventClass::LiftsOpen) | ClockEventBit(ClockEventClass::Alert);
            Apply(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 0, stops, 0 });
            for (u32 i = 0; i < 10'000 && Clock::Find(*scene)->Pacing.Advancing; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_FALSE(Clock::Find(*scene)->Pacing.Advancing);
        };
        const auto& stopped = Clock::Find(*scene)->Pacing.LastStop;
        AdvanceTo(*scene, 11 * kHour);
        ASSERT_EQ(RunRow(*scene).Cover, RunCover::Thin);
        EXPECT_EQ(Snow::AnyOpenRun(*scene), 0u);

        CoverWithSnow(*scene, 500);
        ASSERT_NO_FATAL_FAILURE(advance());
        EXPECT_EQ(Clock::Now(*scene), 12 * kHour);
        EXPECT_EQ(stopped.EventClass, ClockEventClass::Alert);
        EXPECT_EQ(stopped.Code, Snow::kFirstRunOpenAlertCode);
        EXPECT_EQ(Snow::AnyOpenRun(*scene), 1u);

        // Bare and white again in the evening: the advance stands in the morning, for the lifts.
        AdvanceTo(*scene, 20 * kHour);
        CoverWithSnow(*scene, 0);
        AdvanceTo(*scene, 21 * kHour);
        ASSERT_EQ(Snow::AnyOpenRun(*scene), 0u);
        CoverWithSnow(*scene, 500);
        ASSERT_NO_FATAL_FAILURE(advance());
        EXPECT_EQ(stopped.EventClass, ClockEventClass::LiftsOpen);
        EXPECT_EQ(Snow::AnyOpenRun(*scene), 1u);
    }

    // Snow is measured on the hour. Where the lifts open on the hour too, a run that opens with them counts.
    TEST_F(KestrelRunSnow, ARunThatOpensWithTheLiftsStopsAnAdvance)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 140);
        Trail(*scene);
        auto& clock = *Clock::Find(*scene);
        clock.LiftsOpenMinute = 9 * 60;
        AdvanceTo(*scene, 8 * kHour);
        CoverWithSnow(*scene, 500);
        Apply(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 5 * kSecondsPerDay, ClockEventBit(ClockEventClass::Alert), 0 });
        for (u32 i = 0; i < 10'000 && clock.Pacing.Advancing; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_EQ(Clock::Now(*scene), 9 * kHour);
        EXPECT_EQ(clock.Pacing.LastStop.Code, Snow::kFirstRunOpenAlertCode);
    }

    // A run with snow that the player opens during an advance stops it. One opened while the game is paused leaves
    // nothing behind: the next advance goes its whole way.
    TEST_F(KestrelRunSnow, ARunThePlayerOpensStopsOnlyAnAdvanceThatRuns)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 500);
        Trail(*scene);
        auto& clock = *Clock::Find(*scene);
        const auto run = [&]
        {
            for (u32 i = 0; i < 10'000 && clock.Pacing.Advancing; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_FALSE(clock.Pacing.Advancing);
        };
        const u32 alert = ClockEventBit(ClockEventClass::Alert);
        AdvanceTo(*scene, 10 * kHour);
        for (const u32 way : { 0u, 1u }) // closed by the player, and for the weather
        {
            SCOPED_TRACE(way);
            const auto shut = [&](bool closed)
            {
                if (way == 1)
                    Apply(*scene, C::kSetClosures, C::ClosuresCommand{ 1, closed ? static_cast<u32>(C::Closure::Weather) : 0u });
                else if (closed)
                    Apply(*scene, C::kClose, C::ObjectCommand{ 1 });
                else
                    Apply(*scene, C::kOpen, C::ObjectCommand{ 1 });
            };
            shut(true);
            ASSERT_EQ(Snow::AnyOpenRun(*scene), 0u);
            shut(false); // paused
            ASSERT_EQ(Snow::AnyOpenRun(*scene), 1u);
            const u64 target = Clock::Now(*scene) + 1800;
            Apply(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, alert, 0 });
            ASSERT_NO_FATAL_FAILURE(run());
            EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Target);
            EXPECT_EQ(Clock::Now(*scene), target);

            shut(true);
            clock.ElementaryTicks = true;
            clock.MaxInstantsPerStep = 1; // so that the advance is still under way when the run opens
            Apply(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target + 2 * kSecondsPerDay, alert, 0 });
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_TRUE(clock.Pacing.Advancing);
            shut(false);
            clock.ElementaryTicks = false;
            clock.MaxInstantsPerStep = KestrelClockComponent{}.MaxInstantsPerStep;
            ASSERT_NO_FATAL_FAILURE(run());
            EXPECT_EQ(clock.Pacing.LastStop.Code, Snow::kFirstRunOpenAlertCode);
            EXPECT_LT(Clock::Now(*scene), target + kHour);
        }
    }

    TEST_F(KestrelRunSnow, ARunThatGoesBareClosesWithinTheHour)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 500);
        Trail(*scene);
        AdvanceTo(*scene, 12 * kHour);
        ASSERT_EQ(RunRow(*scene).Cover, RunCover::Open);
        CoverWithSnow(*scene, Snow::kBareRunMm - 5);
        AdvanceTo(*scene, 13 * kHour);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Thin);
    }

    // Skiers turn the surface to ice, but only the weather takes the run's last snow:
    // a busy day must not close a run under the guests who need it to get home.
    TEST_F(KestrelRunSnow, ABusyDayWearsTheSurfaceButDoesNotCloseTheRun)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene);
        Trail(*scene);
        AdvanceTo(*scene, 9 * kHour);
        const auto uv = Weather::TerrainUV(*Weather::Find(*scene)->Microclimate, { 60.0f, 45.0f });
        ASSERT_TRUE(uv);
        const i32 x = static_cast<i32>(uv->x * Snow::kResolution);
        const i32 z = static_cast<i32>(uv->y * Snow::kResolution);
        for (i32 skier = 0; skier < 5'000; ++skier)
            ASSERT_TRUE(Snow::RecordTraffic(*scene, { x, z, 1, 6, (skier & 1) ? 1 : -1 }));
        AdvanceTo(*scene, 10 * kHour);
        EXPECT_EQ(RunRow(*scene).Cover, RunCover::Open);
        EXPECT_LT(RunRow(*scene).SnowMm, 500) << "traffic still thins the run";
        EXPECT_GE(RunRow(*scene).SnowMm, 300);
        const auto* field = Snow::Find(*scene);
        const i32 cell = field->Grid.Index(x, z);
        EXPECT_EQ(Snow::Classify(field->Grid[cell].Snow, field->Wear[cell]), Snow::Quality::Ice);
    }

    TEST_F(KestrelRunSnow, AClosedRunSurvivesASave)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartMountain(*scene);
        Freeze(*scene);
        CoverWithSnow(*scene, 40);
        Trail(*scene);
        AdvanceTo(*scene, kHour);
        ASSERT_EQ(RunRow(*scene).Cover, RunCover::Thin);
        const auto saved = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(saved.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, saved));
        EXPECT_EQ(RunRow(*restored).Cover, RunCover::Thin);
        EXPECT_EQ(RunRow(*restored).SnowMm, RunRow(*scene).SnowMm);
        EXPECT_EQ(RunRow(*restored).OpensInDays, RunRow(*scene).OpensInDays);
        EXPECT_TRUE(Snow::IsRunClosedForSnow(*restored, 1));
        EXPECT_EQ(StateDigest::Compute(*restored).Value, StateDigest::Compute(*scene).Value);
    }

    TEST(KestrelRunSnowRules, WorseSnowIsSlowerRiskierAndLessFun)
    {
        namespace T = Guests::Tuning;
        const auto at = [](Snow::Quality quality)
        { return static_cast<sizet>(quality); };
        for (const auto bad : { Snow::Quality::Crud, Snow::Quality::Ice, Snow::Quality::Slush, Snow::Quality::Wet })
        {
            EXPECT_GT(T::kSurfaceTravel[at(bad)], T::kSurfaceTravel[at(Snow::Quality::Packed)]);
            EXPECT_GT(T::kSurfaceRisk[at(bad)], T::kSurfaceRisk[at(Snow::Quality::Packed)]);
            EXPECT_LT(T::kSurfaceMood[at(bad)], T::kSurfaceMood[at(Snow::Quality::Packed)]);
        }
        EXPECT_GT(T::kSurfaceMood[at(Snow::Quality::Powder)], 0);
    }
} // namespace Kestrel::Tests
