// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Economy (issue #1751): data-driven day and season pass pricing (E-03), G-03
// daily demand with the option not to visit (never reading any star rating),
// returning satisfied visitors, snow/weather/weekday/season modifiers, loans
// with exact monthly interest and repayment (E-08), sandbox financial distress
// handling (AUD-11), full ski-season ledger reconciliation, save/load and
// state-digest coverage.

#include "KestrelLedgerTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace E = Economy;
    namespace G = Guests;
    namespace L = Lifts;
    namespace N = PisteNetwork;

    namespace
    {
        constexpr u64 kTerrainId = 17510001;
        constexpr u64 kSiteId = 17510002;
        constexpr u64 kEconomyEntityId = 17510003;
        constexpr u64 kHour = 3'600;
        constexpr N::Id kHome = 1;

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
        void ExpectRefused(Scene& scene, std::string_view command, const T& payload, std::string_view reasonFragment)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, command, payload);
            EXPECT_FALSE(receipt.Accepted) << command;
            EXPECT_NE(receipt.Reason.find(reasonFragment), std::string::npos) << "Actual reason: " << receipt.Reason;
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

        void RunUntil(Scene& scene, u64 when, u32 stopMask = 0)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, stopMask, 0 });
            for (int i = 0; i < 200'000 && Clock::Find(scene)->Pacing.Advancing; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            if (stopMask == 0)
                ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        template<sizet Size>
        void CopyText(std::array<char, Size>& target, std::string_view text)
        {
            target.fill('\0');
            std::copy_n(text.data(), std::min(text.size(), Size - 1), target.data());
        }

        constexpr std::array<std::string_view, 4> kRatings = {
            "",
            "kestrel.piste_rule.eu_blue",
            "kestrel.piste_rule.eu_red",
            "kestrel.piste_rule.eu_black",
        };

        struct EconomyWorldConfig
        {
            i32 StartYear = 1958;
            u32 StartMonth = 1;
            u32 StartDay = 6; // Monday 6 Jan 1958
            u32 TickSeconds = 60;
            u32 LiftsOpenMinute = 8 * 60 + 30;
            u32 OpeningCapitalWhole = 100'000;
            u64 Seed = 1751;
            bool WithWeather = false;
            bool WithSnow = false;
            bool ResearchLifts = true;
        };

        void StartEconomyWorld(Scene& scene, const EconomyWorldConfig& cfg = {})
        {
            Entity terrain = scene.CreateEntityWithUUID(OloEngine::UUID(kTerrainId), "Parcel");
            auto& ground = terrain.AddComponent<TerrainComponent>();
            ground.m_WorldSizeX = 8192.0f;
            ground.m_WorldSizeZ = 8192.0f;
            if (cfg.WithWeather)
                terrain.AddComponent<KestrelWeatherComponent>();
            if (cfg.WithSnow)
                terrain.AddComponent<KestrelSnowpackComponent>();

            auto& site = scene.CreateEntityWithUUID(OloEngine::UUID(kSiteId), "Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = cfg.OpeningCapitalWhole;

            scene.CreateEntityWithUUID(OloEngine::UUID(kEconomyEntityId), "Resort Economy").AddComponent<KestrelEconomyComponent>();

            auto& clock = Clock::Ensure(scene);
            clock.StartYear = cfg.StartYear;
            clock.StartMonth = cfg.StartMonth;
            clock.StartDay = cfg.StartDay;
            clock.TickSeconds = cfg.TickSeconds;
            clock.LiftsOpenMinute = cfg.LiftsOpenMinute;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;

            GameNewWorldParams params;
            params.Seed = cfg.Seed;
            scene.PrepareNewGameWorld(params);

            auto& started = Clock::Ensure(scene);
            started.Pacing.Speed = 0;
            started.DriveTimeOfDay = false;
            started.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });

            if (cfg.ResearchLifts)
            {
                for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift" })
                    Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            }
            Apply(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
        }

        u64 BuildAndOpenLiftRecord(Scene& scene, u32 slot, std::string_view definition, u32 length)
        {
            const f32 x = 30.0f + 30.0f * static_cast<f32>(slot);
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, 20.0f }, glm::vec2{ x, 20.0f + static_cast<f32>(length) } };
            auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(definition), 0, line, kLiftCorridor);
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            Apply(scene, C::kPlace, command);
            const u64 object = C::Find(scene)->Records.Last().Id;
            Apply(scene, C::kTest, C::ObjectCommand{ object });
            const u64 tick = Clock::Find(scene)->TickSeconds;
            const u64 ready = Clock::Now(scene) + C::Find(scene)->TestDurationSeconds;
            RunUntil(scene, (ready + tick - 1) / tick * tick);
            Apply(scene, C::kOpen, C::ObjectCommand{ object });
            return object;
        }

        u64 BuildAndOpenHut(Scene& scene, f32 x, f32 z)
        {
            auto command = C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), ContentInteger("kestrel.building.hut", "Cost"), x, z);
            Apply(scene, C::kPlace, command);
            const u64 object = C::Find(scene)->Records.Last().Id;
            Apply(scene, C::kTest, C::ObjectCommand{ object });
            const u64 tick = Clock::Find(scene)->TickSeconds;
            const u64 ready = Clock::Now(scene) + C::Find(scene)->TestDurationSeconds;
            RunUntil(scene, (ready + tick - 1) / tick * tick);
            Apply(scene, C::kOpen, C::ObjectCommand{ object });
            return object;
        }

        void AddNode(Scene& scene, std::map<N::Id, N::Point>& points, N::Id id, i32 x, i32 z, N::NodeKind kind)
        {
            points[id] = { x, z };
            Apply(scene, N::kEditNode, N::Node{ id, { x, z }, kind });
        }

        void AddRun(Scene& scene, const std::map<N::Id, N::Point>& points, N::Id id, N::Id from, N::Id to, u32 travel, u32 rank)
        {
            N::CorridorEdit corridor;
            corridor.Edge = { id, from, to, travel, 250, 0 };
            corridor.SampleCount = 3;
            const N::Point a = points.at(from);
            const N::Point b = points.at(to);
            corridor.Samples[0] = { a, 100'000, 3'000 };
            corridor.Samples[1] = { { (a.X + b.X) / 2 + static_cast<i32>(id % 7) * 1'500, (a.Z + b.Z) / 2 }, 90'000, 3'000 };
            corridor.Samples[2] = { b, 80'000, 3'000 };
            Apply(scene, N::kEditCorridor, corridor);

            N::PisteEdit piste;
            piste.Key = id;
            piste.SegmentCount = 1;
            piste.Segments[0] = id;
            CopyText(piste.Name, std::format("Slope {}", id));
            CopyText(piste.Assessed, kRatings[rank]);
            CopyText(piste.Advertised, kRatings[rank]);
            CopyText(piste.Current, kRatings[rank]);
            Apply(scene, N::kEditPiste, piste);
        }

        // Builds a full three-tier resort (blue, red and black runs served by a T-bar and chairlift, plus a hut).
        void BuildThreeTierResort(Scene& scene, bool includeBlue = true, bool includeRed = true, bool includeBlack = true, bool includeHut = false)
        {
            std::map<N::Id, N::Point> points;
            AddNode(scene, points, kHome, 0, 0, N::NodeKind::Access);
            AddNode(scene, points, 10, 10'000, 10'000, N::NodeKind::LiftStation);
            AddNode(scene, points, 11, 10'000, 90'000, N::NodeKind::LiftStation);
            AddNode(scene, points, 20, 30'000, 10'000, N::NodeKind::LiftStation);
            AddNode(scene, points, 21, 30'000, 110'000, N::NodeKind::LiftStation);

            const u64 tBarObj = BuildAndOpenLiftRecord(scene, 0, "kestrel.lift.t_bar", 220);
            const u64 chairObj = BuildAndOpenLiftRecord(scene, 1, "kestrel.lift.single_chair", 320);
            if (includeHut)
                (void)BuildAndOpenHut(scene, 100.0f, 100.0f);

            Apply(scene, N::kEditLift, N::Link{ 501, 10, 11, 220, 200, tBarObj });
            Apply(scene, N::kEditLift, N::Link{ 502, 20, 21, 300, 300, chairObj });

            const u32 connectorRank = includeBlue ? 1u : (includeRed ? 2u : 3u);
            AddRun(scene, points, 601, kHome, 10, 45, connectorRank);
            AddRun(scene, points, 602, 10, kHome, 45, connectorRank);
            AddRun(scene, points, 603, kHome, 20, 60, connectorRank);
            AddRun(scene, points, 604, 20, kHome, 60, connectorRank);

            if (includeBlue)
                AddRun(scene, points, 611, 11, 10, 180, 1);
            if (includeRed)
                AddRun(scene, points, 612, 21, 20, 220, 2);
            if (includeBlack)
                AddRun(scene, points, 613, 21, 10, 190, 3);

            Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.t_bar"), tBarObj, 220, 0 });
            Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 502, ContentRef::FromId("kestrel.lift.single_chair"), chairObj, 320, 0 });
        }

        std::string ReadTextFile(const std::filesystem::path& path)
        {
            std::ifstream in(path);
            return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        }

        void WriteTextFile(const std::filesystem::path& path, std::string_view text)
        {
            std::ofstream out(path, std::ios::binary);
            out << text;
        }

        struct ScopedSyntheticProject
        {
            Ref<Project> PrevProject = Project::GetActive();
            Ref<AssetManagerBase> PrevAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;

            ~ScopedSyntheticProject()
            {
                Project::RestoreActive(PrevProject, PrevAssets);
            }
        };

        void LoadSyntheticProject(const std::filesystem::path& dir)
        {
            std::filesystem::create_directories(dir / "Assets");
            std::filesystem::copy(ProjectDirectory() / "Assets" / "Content", dir / "Assets" / "Content",
                                  std::filesystem::copy_options::recursive);
            WriteTextFile(dir / "Kestrel.oloproj",
                          "Project:\n  Name: KESTREL economy synthetic\n  StartScene: \"\"\n  AssetDirectory: Assets\n"
                          "  ScriptModulePath: \"\"\n  GameModule: Kestrel\n");
        }

        void ActivateSyntheticProject(const std::filesystem::path& dir)
        {
            ASSERT_TRUE(Project::Load(dir / "Kestrel.oloproj"));
            auto assets = Ref<EditorAssetManager>::Create();
            assets->Initialize(/*startFileWatcher=*/false);
            Project::SetAssetManager(assets);
        }
    } // namespace

    class KestrelEconomy : public KestrelSceneTest
    {
    };

    TEST_F(KestrelEconomy, PassPricesAndDemandRespondMonotonicallyToDayAndSeasonPassPricing)
    {
        struct Outcome
        {
            Ledger::Money DayPrice = 0;
            u64 Visitors = 0;
            u64 NonVisitors = 0;
            u32 Satisfaction = 0;
            u64 PriceComplaints = 0;
            Ledger::Money PassSalesRevenue = 0;
        };

        const std::array<Ledger::Money, 4> dayPrices = { 200, 500, 1'000, 1'800 };
        std::vector<Outcome> outcomes;

        for (const Ledger::Money price : dayPrices)
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world);
            BuildThreeTierResort(*world);

            // Command validation refusals leave state untouched.
            ExpectRefused(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.tech.t_bar"), 500 }, "pass product");
            ExpectRefused(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), -1 }, "between 0");
            ExpectRefused(*world, E::kSetPassPriceCommand,
                          E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), E::kMaxPassPrice + 1 }, "between 0");

            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), price });
            EXPECT_EQ(E::EffectivePassPrice(*world, "kestrel.pass.day_pass"), price);

            // Advance to end of the first operating day (18:00).
            const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, dayStart + 18 * kHour);

            const auto* economy = E::Find(*world);
            const auto* guests = G::Find(*world);
            const auto* ledger = Ledger::Find(*world);
            ASSERT_NE(economy, nullptr);
            ASSERT_NE(guests, nullptr);
            ASSERT_NE(ledger, nullptr);

            EXPECT_GT(economy->CandidatesToday, 0u);
            EXPECT_GT(economy->ChoseNotToVisitToday, 0u) << "G-03: regional skiers always retain a non-zero option not to visit";
            EXPECT_EQ(economy->CandidatesToday, economy->VisitingToday + economy->ChoseNotToVisitToday);

            const CalendarDate d = Calendar::DateOf(Clock::Now(*world), Clock::ConfigOf(*Clock::Find(*world)));
            outcomes.push_back({
                price,
                economy->VisitingToday,
                economy->ChoseNotToVisitToday,
                G::Satisfaction(*guests),
                guests->Day.Complaints[static_cast<u32>(G::Reason::Price)],
                Ledger::MonthSummary(*ledger, C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales),
            });
        }

        for (sizet i = 1; i < outcomes.size(); ++i)
        {
            EXPECT_LT(outcomes[i].Visitors, outcomes[i - 1].Visitors)
                << "Raising day-pass price from " << outcomes[i - 1].DayPrice << " to " << outcomes[i].DayPrice << " did not lower visitors";
            EXPECT_GT(outcomes[i].NonVisitors, outcomes[i - 1].NonVisitors);
            EXPECT_LT(outcomes[i].Satisfaction, outcomes[i - 1].Satisfaction)
                << "Raising day-pass price from " << outcomes[i - 1].DayPrice << " to " << outcomes[i].DayPrice << " did not lower satisfaction";
        }
        EXPECT_GT(outcomes.back().PriceComplaints, outcomes.front().PriceComplaints);
        EXPECT_GT(outcomes[1].PassSalesRevenue, 0);

        // Season-pass pricing response and multi-day holder visits without double-charging.
        auto cheapSeason = Scene::Create();
        auto expensiveSeason = Scene::Create();
        cheapSeason->SetRenderingEnabled(false);
        expensiveSeason->SetRenderingEnabled(false);
        StartEconomyWorld(*cheapSeason);
        StartEconomyWorld(*expensiveSeason);
        BuildThreeTierResort(*cheapSeason);
        BuildThreeTierResort(*expensiveSeason);

        Apply(*cheapSeason, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 3'000 });
        Apply(*expensiveSeason, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 15'000 });

        const u64 baseDay = Clock::Now(*cheapSeason) - Clock::Now(*cheapSeason) % kSecondsPerDay;
        RunUntil(*cheapSeason, baseDay + 2 * kSecondsPerDay + 15 * kHour);
        RunUntil(*expensiveSeason, baseDay + 2 * kSecondsPerDay + 15 * kHour);

        const auto* cheapEcon = E::Find(*cheapSeason);
        const auto* expensiveEcon = E::Find(*expensiveSeason);
        ASSERT_NE(cheapEcon, nullptr);
        ASSERT_NE(expensiveEcon, nullptr);
        EXPECT_GT(cheapEcon->ActiveSeasonPassHolders, expensiveEcon->ActiveSeasonPassHolders);
        EXPECT_GT(cheapEcon->SeasonPassVisitorsToday, 0u);
    }

    TEST_F(KestrelEconomy, DemandRespondsToTerrainPreferencesReturningGuestsSnowWeatherWeekdayAndSeasonWithoutStarRating)
    {
        // 1. Closed resort on a ski-season day: candidates exist, 100% choose not to visit.
        {
            auto closed = Scene::Create();
            closed->SetRenderingEnabled(false);
            StartEconomyWorld(*closed);
            RunUntil(*closed, 15 * kHour);
            const auto* econ = E::Find(*closed);
            ASSERT_NE(econ, nullptr);
            EXPECT_GT(econ->CandidatesToday, 0u);
            EXPECT_EQ(econ->VisitingToday, 0u);
            EXPECT_EQ(econ->ChoseNotToVisitToday, econ->CandidatesToday);
        }

        // 2. Terrain preferences across tiers: expert-only resort vs full three-tier resort.
        u64 expertOnlyVisitors = 0;
        u64 threeTierVisitors = 0;
        {
            auto blackOnly = Scene::Create();
            blackOnly->SetRenderingEnabled(false);
            StartEconomyWorld(*blackOnly);
            BuildThreeTierResort(*blackOnly, /*includeBlue=*/false, /*includeRed=*/false, /*includeBlack=*/true);
            const u64 d0 = Clock::Now(*blackOnly) - Clock::Now(*blackOnly) % kSecondsPerDay;
            RunUntil(*blackOnly, d0 + 15 * kHour);
            expertOnlyVisitors = E::Find(*blackOnly)->VisitingToday;
            EXPECT_GT(expertOnlyVisitors, 0u);
            // No beginner (band 0, skill < 300) may enter when only rank-3 black terrain is open.
            if (const auto* guests = G::Find(*blackOnly))
            {
                for (const G::Guest& g : guests->Present)
                {
                    if (g.Act != G::Activity::Departed)
                        EXPECT_GE(g.Skill, G::Tuning::kSkillBands[2]) << "Only expert-band skiers can ski a black-only resort";
                }
            }

            auto allTiers = Scene::Create();
            allTiers->SetRenderingEnabled(false);
            StartEconomyWorld(*allTiers);
            BuildThreeTierResort(*allTiers, true, true, true);
            const u64 dAll = Clock::Now(*allTiers) - Clock::Now(*allTiers) % kSecondsPerDay;
            RunUntil(*allTiers, dAll + 15 * kHour);
            threeTierVisitors = E::Find(*allTiers)->VisitingToday;
            EXPECT_GT(threeTierVisitors, expertOnlyVisitors);
        }

        // 3. Returning satisfied guests vs unsatisfied guests across midnight.
        {
            auto happy = Scene::Create();
            auto gouged = Scene::Create();
            happy->SetRenderingEnabled(false);
            gouged->SetRenderingEnabled(false);
            StartEconomyWorld(*happy);
            StartEconomyWorld(*gouged);
            BuildThreeTierResort(*happy, true, true, true, /*includeHut=*/true);
            BuildThreeTierResort(*gouged, true, true, true, /*includeHut=*/false);

            Apply(*happy, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 300 });
            Apply(*gouged, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 2'200 });

            const u64 day1Start = Clock::Now(*happy) - Clock::Now(*happy) % kSecondsPerDay;
            // Cross midnight into Day 2 morning, then restore both to identical Day 2 pass price to compare returning loyalty.
            RunUntil(*happy, day1Start + kSecondsPerDay + 60);
            RunUntil(*gouged, day1Start + kSecondsPerDay + 60);

            EXPECT_GT(E::Find(*happy)->ReturningPool, 0u);
            EXPECT_EQ(E::Find(*gouged)->ReturningPool, 0u);

            Apply(*happy, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 500 });
            Apply(*gouged, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 500 });
            // Clear season holders so Day 2 isolates returning day-visitor lift.
            E::Ensure(*happy).ActiveSeasonPassHolders = 0;
            E::Ensure(*gouged).ActiveSeasonPassHolders = 0;

            RunUntil(*happy, day1Start + kSecondsPerDay + 15 * kHour);
            RunUntil(*gouged, day1Start + kSecondsPerDay + 15 * kHour);
            EXPECT_GT(E::Find(*happy)->ReturningVisitorsToday, 0u);
            EXPECT_GT(E::Find(*happy)->VisitingToday, E::Find(*gouged)->VisitingToday);
        }

        // 4. Snowpack and Weather modifiers.
        {
            auto powderClear = Scene::Create();
            auto bareStorm = Scene::Create();
            powderClear->SetRenderingEnabled(false);
            bareStorm->SetRenderingEnabled(false);
            EconomyWorldConfig envCfg;
            envCfg.WithWeather = true;
            envCfg.WithSnow = true;
            StartEconomyWorld(*powderClear, envCfg);
            StartEconomyWorld(*bareStorm, envCfg);
            BuildThreeTierResort(*powderClear);
            BuildThreeTierResort(*bareStorm);

            const u64 morning = (Clock::Now(*powderClear) - Clock::Now(*powderClear) % kSecondsPerDay) + 8 * kHour;
            RunUntil(*powderClear, morning);
            RunUntil(*bareStorm, morning);

            // Seed deep snow + clear bluebird sky vs bare grass + storm rain.
            auto& goodSnow = powderClear->TryGetEntityWithUUID(OloEngine::UUID(kTerrainId))->GetComponent<KestrelSnowpackComponent>().Mountain;
            for (auto& cell : goodSnow.Grid.Cells())
                cell.Snow.Fresh = 180'000; // 180 mm SWE
            auto& goodWeather = *Weather::Find(*powderClear);
            goodWeather.DayStart = morning - 8 * kHour;
            goodWeather.Today.Station = { -4.0f, 0.0f, 2.0f, 0.5f, 0.1f, 0, 3.0f };
            goodWeather.Today.Summit = goodWeather.Today.Station;

            auto& badWeather = *Weather::Find(*bareStorm);
            badWeather.DayStart = morning - 8 * kHour;
            badWeather.Today.Station = { 5.0f, 18.0f, 14.0f, 0.95f, 1.0f, 2, 22.0f };
            badWeather.Today.Summit = badWeather.Today.Station;

            RunUntil(*powderClear, morning + 7 * kHour);
            RunUntil(*bareStorm, morning + 7 * kHour);

            EXPECT_GT(E::Find(*powderClear)->SnowModifierPoints, E::Find(*bareStorm)->SnowModifierPoints);
            EXPECT_GT(E::Find(*powderClear)->WeatherModifierPoints, E::Find(*bareStorm)->WeatherModifierPoints);
            EXPECT_GT(E::Find(*powderClear)->VisitingToday, E::Find(*bareStorm)->VisitingToday);
        }

        // 5. Weekday vs Weekend and Ski Season vs Off-Season.
        {
            auto monday = Scene::Create();
            auto saturday = Scene::Create();
            auto july = Scene::Create();
            monday->SetRenderingEnabled(false);
            saturday->SetRenderingEnabled(false);
            july->SetRenderingEnabled(false);

            StartEconomyWorld(*monday, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6 });    // Monday
            StartEconomyWorld(*saturday, { .StartYear = 1958, .StartMonth = 1, .StartDay = 11 }); // Saturday
            StartEconomyWorld(*july, { .StartYear = 1958, .StartMonth = 7, .StartDay = 12 });     // Off-season Saturday
            BuildThreeTierResort(*monday);
            BuildThreeTierResort(*saturday);
            BuildThreeTierResort(*july);

            RunUntil(*monday, (Clock::Now(*monday) - Clock::Now(*monday) % kSecondsPerDay) + 15 * kHour);
            RunUntil(*saturday, (Clock::Now(*saturday) - Clock::Now(*saturday) % kSecondsPerDay) + 15 * kHour);
            RunUntil(*july, (Clock::Now(*july) - Clock::Now(*july) % kSecondsPerDay) + 15 * kHour);

            EXPECT_GT(E::Find(*saturday)->WeekdayBasisPoints, E::Find(*monday)->WeekdayBasisPoints);
            EXPECT_GT(E::Find(*saturday)->VisitingToday, E::Find(*monday)->VisitingToday);
            EXPECT_EQ(E::Find(*july)->CandidatesToday, 0u);
            EXPECT_EQ(E::Find(*july)->VisitingToday, 0u);
        }

        // 6. Hard G-03 boundary rule: economy demand never defines or reads any star rating.
        const auto root = ProjectDirectory();
        for (const auto& rel : {
                 std::filesystem::path("Source/Kestrel/Economy/KestrelEconomy.h"),
                 std::filesystem::path("Source/Kestrel/Economy/KestrelEconomyComponent.h"),
                 std::filesystem::path("Source/Kestrel/Economy/KestrelEconomy.cpp"),
                 std::filesystem::path("Assets/Content/Economy.olocontent") })
        {
            const std::string text = ReadTextFile(root / rel);
            EXPECT_EQ(text.find("StarRating"), std::string::npos) << rel.string();
            EXPECT_EQ(text.find("ResortRating"), std::string::npos) << rel.string();
            EXPECT_EQ(text.find("Kestrel.Reputation"), std::string::npos) << rel.string();
        }
    }

    TEST_F(KestrelEconomy, FullSeededSkiSeasonReconcilesPassSalesRunningCostsDepreciationAndLoansInLedger)
    {
        // Start right before the ski season opens (12 December 1957) and run past
        // SkiSeasonClose (15 April 1958) into 1 May 1958, closing FY 1957 (May 1957 - April 1958).
        StartEconomyWorld(*m_Scene, { .StartYear = 1957, .StartMonth = 12, .StartDay = 12, .OpeningCapitalWhole = 80'000, .Seed = 19571215 });
        BuildThreeTierResort(*m_Scene, true, true, true, /*includeHut=*/true);

        Apply(*m_Scene, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 1'200'000 });
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 500 });
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 6'000 });

        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 2, 10, 12 * 3'600, cfg));
        Apply(*m_Scene, E::kRepayLoanCommand, E::RepayLoanCommand{ 1, 300'000 });

        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 5, 2, 0, cfg));
        RunFrames(2);

        const auto* ledger = Ledger::Find(*m_Scene);
        const auto* economy = E::Find(*m_Scene);
        ASSERT_NE(ledger, nullptr);
        ASSERT_NE(economy, nullptr);
        EXPECT_EQ(Ledger::CheckInvariants(*ledger), "");
        EXPECT_EQ(economy->ActiveSeasonPassHolders, 0u) << "SkiSeasonClose cleared active season-pass holders";

        const Ledger::PeriodSummary fy = Ledger::YearSummary(*ledger, C::kBook, 1957);
        EXPECT_GT(fy.Flow(Ledger::Account::PassSales), 0);
        EXPECT_GT(fy.Flow(Ledger::Account::FoodAndBeverage), 0);
        EXPECT_GT(fy.Flow(Ledger::Account::Energy), 0);
        EXPECT_GT(fy.Flow(Ledger::Account::Maintenance), 0);
        EXPECT_GT(fy.Interest, 0);
        EXPECT_GT(fy.Depreciation, 0);
        EXPECT_GT(fy.Capex, 0);
        EXPECT_EQ(fy.LoanDrawn, 1'200'000);
        EXPECT_EQ(fy.LoanRepaid, 300'000);

        // Profit vs cash-flow identity (E-09): NetCashFlow == NetProfit + Depreciation - Capex + LoanDrawn - LoanRepaid + OwnerContributions.
        EXPECT_EQ(fy.NetCashFlow,
                  fy.NetProfit + fy.Depreciation - fy.Capex + fy.LoanDrawn - fy.LoanRepaid + fy.OwnerContributions);

        // Sum of individual monthly summaries across FY 1957 (May 1957..Apr 1958) reconciles to YearSummary.
        Ledger::Money sumRevenue = 0;
        Ledger::Money sumOpEx = 0;
        Ledger::Money sumInterest = 0;
        Ledger::Money sumDep = 0;
        Ledger::Money sumNetProfit = 0;
        Ledger::Money sumNetCash = 0;
        for (i32 idx = Ledger::LedgerMonth{ 1957, 5 }.ToIndex(); idx <= Ledger::LedgerMonth{ 1958, 4 }.ToIndex(); ++idx)
        {
            const Ledger::PeriodSummary m = Ledger::MonthSummary(*ledger, C::kBook, Ledger::LedgerMonth::FromIndex(idx));
            sumRevenue += m.Revenue;
            sumOpEx += m.OperatingExpenses;
            sumInterest += m.Interest;
            sumDep += m.Depreciation;
            sumNetProfit += m.NetProfit;
            sumNetCash += m.NetCashFlow;
        }
        EXPECT_EQ(sumRevenue, fy.Revenue);
        EXPECT_EQ(sumOpEx, fy.OperatingExpenses);
        EXPECT_EQ(sumInterest, fy.Interest);
        EXPECT_EQ(sumDep, fy.Depreciation);
        EXPECT_EQ(sumNetProfit, fy.NetProfit);
        EXPECT_EQ(sumNetCash, fy.NetCashFlow);

        // Published Kestrel.LedgerPeriods matches YearSummary field for field with zero C# accounting.
        const auto& views = m_Scene->GetGameState().Views;
        const auto kinds = views.GetColumn<u32>(Ledger::kPeriodsView, Ledger::kColumnPeriodKind);
        const auto years = views.GetColumn<i32>(Ledger::kPeriodsView, Ledger::kColumnYear);
        const auto revenues = views.GetColumn<i64>(Ledger::kPeriodsView, Ledger::kColumnRevenue);
        const auto opProfits = views.GetColumn<i64>(Ledger::kPeriodsView, Ledger::kColumnOperatingProfit);
        const auto netProfits = views.GetColumn<i64>(Ledger::kPeriodsView, Ledger::kColumnNetProfit);
        const auto netCash = views.GetColumn<i64>(Ledger::kPeriodsView, Ledger::kColumnNetCashFlow);
        const auto interests = views.GetColumn<i64>(Ledger::kPeriodsView, Ledger::kColumnInterest);
        const auto depreciations = views.GetColumn<i64>(Ledger::kPeriodsView, Ledger::kColumnDepreciation);
        bool foundFy1957 = false;
        for (sizet r = 0; r < kinds.size(); ++r)
        {
            if (kinds[r] == static_cast<u32>(Ledger::PeriodKind::FinancialYear) && years[r] == 1957)
            {
                foundFy1957 = true;
                EXPECT_EQ(revenues[r], fy.Revenue);
                EXPECT_EQ(opProfits[r], fy.OperatingProfit);
                EXPECT_EQ(netProfits[r], fy.NetProfit);
                EXPECT_EQ(netCash[r], fy.NetCashFlow);
                EXPECT_EQ(interests[r], fy.Interest);
                EXPECT_EQ(depreciations[r], fy.Depreciation);
            }
        }
        EXPECT_TRUE(foundFy1957);
    }

    TEST_F(KestrelEconomy, LoansAccrueExactMonthlyInterestAllowRepaymentAndRespectSandboxDistressModes)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 99, .ResearchLifts = false });

        // Refusal checks on DrawLoan.
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 10'000 }, "at least"); // below 500 whole (50 000 minor)
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 3'000'000 }, "allows at most");
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 }, "illiquid or restructuring");

        // Draw 100 000 minor units (1 000 whole) at 5.00% annual (500 bp):
        // exact annual interest = 5 000 minor units (416.666... per month -> InterestRemainder carries exact thirds!).
        Apply(*m_Scene, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
        ASSERT_EQ(E::Find(*m_Scene)->Loans.Num(), 1);
        const u64 loanId = E::Find(*m_Scene)->Loans[0].LoanId;

        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));
        RunUntil(*m_Scene, Calendar::SecondsOf(1959, 5, 1, 0, cfg));

        const auto* ledger = Ledger::Find(*m_Scene);
        ASSERT_NE(ledger, nullptr);
        EXPECT_EQ(Ledger::YearSummary(*ledger, C::kBook, 1958).Interest, 5'000)
            << "12 monthly interest postings must sum to the exact annual rate with zero rounding drift";
        EXPECT_EQ(E::Find(*m_Scene)->Loans[0].MonthsElapsed, 12u);
        EXPECT_EQ(E::Find(*m_Scene)->Loans[0].InterestRemainder, 0);

        // Partial repayment, over-repayment refusal, and full repayment.
        ExpectRefused(*m_Scene, E::kRepayLoanCommand, E::RepayLoanCommand{ loanId, 100'001 }, "exceeds this loan");
        Apply(*m_Scene, E::kRepayLoanCommand, E::RepayLoanCommand{ loanId, 40'000 });
        EXPECT_EQ(E::Find(*m_Scene)->Loans[0].Principal, 60'000);
        Apply(*m_Scene, E::kRepayLoanCommand, E::RepayLoanCommand{ loanId, 60'000 });
        EXPECT_TRUE(E::Find(*m_Scene)->Loans.IsEmpty());

        // Sandbox financial distress (AUD-11): Off vs Soft, restructuring alert, standard loan freeze, and anti-bailout-farming cap.
        Apply(*m_Scene, E::kSetDistressModeCommand, E::SetDistressModeCommand{ 0, 0 }); // Off
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*m_Scene), C::kBook, { 1959, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 600'000)));
        RunUntil(*m_Scene, Calendar::SecondsOf(1959, 6, 1, 0, cfg));
        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Healthy) << "DistressMode::Off keeps sandbox unrestricted";
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 }, "set to Soft");

        // Switch to Soft: cash is deeply negative and equity is negative -> month close enters Restructuring and raises alert.
        Apply(*m_Scene, E::kSetDistressModeCommand, E::SetDistressModeCommand{ 1, 0 });
        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Illiquid);

        RunUntil(*m_Scene, Calendar::SecondsOf(1959, 7, 2, 0, cfg), ClockEventBit(ClockEventClass::Alert));
        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Restructuring);
        EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.LastStop.Code, E::kDistressRestructuringAlertCode);

        // While in Restructuring, new standard loans are frozen, whereas bounded emergency credit is offered.
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 }, "frozen while the resort is in restructuring");

        const Ledger::Money distressLimit = ContentInteger("kestrel.economy.slice_1950s", "SoftDistressCreditLimit");
        ASSERT_GT(distressLimit, 0);
        Apply(*m_Scene, E::kDrawLoanCommand,
              E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), distressLimit });
        const u64 distressLoanId = E::Find(*m_Scene)->Loans.Last().LoanId;

        // Attempting to draw beyond the active per-product facility cap is refused.
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 50'000 }, "remaining under its facility cap");

        // Restore solvency via revenue and repay emergency credit -> resort returns to Healthy and standard borrowing unfreezes.
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*m_Scene), C::kBook, { 1959, 7 },
                                                 Ledger::RevenueCategory::PassSales, 2'500'000)));
        Apply(*m_Scene, E::kRepayLoanCommand, E::RepayLoanCommand{ distressLoanId, distressLimit });
        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Healthy);

        // Lifetime distress assistance used stays recorded so emergency credit cannot be farmed repeatedly.
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*m_Scene), C::kBook, { 1959, 7 },
                                                 Ledger::ExpenseCategory::Maintenance, 3'000'000)));
        Apply(*m_Scene, E::kSetDistressModeCommand, E::SetDistressModeCommand{ 1, 0 });
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 50'000 }, "emergency restructuring credit limit");
    }

    TEST_F(KestrelEconomy, SaveGameRoundTripRefusesCorruptSavesAndEveryAuthoritativeFieldChangesTheDigest)
    {
        StartEconomyWorld(*m_Scene);
        BuildThreeTierResort(*m_Scene);

        Apply(*m_Scene, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 250'000 });
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 600 });
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 5'500 });

        const u64 dayStart = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, dayStart + 10 * kHour); // mid-arrival window!

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        const GameStateDigest midDigest = StateDigest::Compute(*m_Scene);

        // Run uninterrupted scene to Day 2 afternoon.
        const u64 target = dayStart + kSecondsPerDay + 15 * kHour;
        RunUntil(*m_Scene, target);
        const GameStateDigest uninterrupted = StateDigest::Compute(*m_Scene);

        // Restore into a brand-new scene and run to the same target -> bit-identical digest!
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), midDigest);
        RunUntil(*restored, target);
        EXPECT_EQ(StateDigest::Compute(*restored), uninterrupted);

        // Block-level save refusal tests: wrong version, oversized count before allocation, and broken invariant.
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelEconomyComponent");
        ASSERT_NE(info, nullptr);
        ASSERT_TRUE(static_cast<bool>(info->SerializeSaveGame));

        KestrelEconomyComponent sample = *E::Find(*m_Scene);
        sample.ReturningPool = 12;
        sample.Loans[0].InterestRemainder = 7'500;

        std::vector<u8> blockBytes;
        {
            FMemoryWriter writer(blockBytes);
            info->SerializeSaveGame(writer, &sample);
            ASSERT_FALSE(writer.IsError());
        }

        for (const u32 badVersion : { 0u, 2u })
        {
            auto wrongVer = blockBytes;
            std::memcpy(wrongVer.data(), &badVersion, sizeof(badVersion));
            FMemoryReader reader(wrongVer);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << "economy save version " << badVersion << " must be refused";
        }

        // Corrupt pass count at its exact byte offset -> refused before reading records.
        constexpr sizet kPassCountOffset =
            4 +                                     // version
            4 + 8 + 8 + 8 + 8 + 8 + 4 + 8 + 8 + 4 + // DistressSetting..DailyNoise
            6 * 3 * 8 +                             // 6 credit arrays x 3 u64
            8 * 5 + 4 + 4 + 4 + 4 +                 // CandidatesToday..SeasonBasisPoints
            1 + 4 + 8;                              // Stage, ConsecutiveDistressMonths, DistressAssistanceUsed
        ASSERT_LT(kPassCountOffset + sizeof(u32), blockBytes.size());
        u32 recordedPasses = 0;
        std::memcpy(&recordedPasses, blockBytes.data() + kPassCountOffset, sizeof(u32));
        ASSERT_EQ(recordedPasses, static_cast<u32>(sample.Passes.Num()));

        {
            auto oversized = blockBytes;
            const u32 badCount = 200; // <= kMaxPassOverrides (256), but exceeds remaining archive bytes
            std::memcpy(oversized.data() + kPassCountOffset, &badCount, sizeof(badCount));
            FMemoryReader reader(oversized);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError());
            EXPECT_EQ(reader.Tell(), static_cast<i64>(kPassCountOffset + sizeof(u32)))
                << "Oversized pass count must be refused before allocating or reading records";
        }

        {
            KestrelEconomyComponent broken = sample;
            broken.CandidatesToday += 1; // breaks VisitingToday + ChoseNotToVisitToday == CandidatesToday
            std::vector<u8> brokenBytes;
            FMemoryWriter writer(brokenBytes);
            info->SerializeSaveGame(writer, &broken);
            FMemoryReader reader(brokenBytes);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError());
        }

        // Digest perturbation check: every authoritative field changes the digest; publisher bookkeeping does not.
        auto& econ = E::Ensure(*m_Scene);
        if (econ.Passes.IsEmpty())
            econ.Passes.Add({ FString("kestrel.pass.day_pass"), 500, true, 1, 500 });
        if (econ.Loans.IsEmpty())
            econ.Loans.Add({ 1, FString("kestrel.loan.bank_credit"), 100'000, 100'000, 500, 36, 1, 23'400, 0, false });

        const auto rngBefore = Simulation::Find(*m_Scene)->Rng;
        const GameStateDigest base = StateDigest::Compute(*m_Scene);
        const auto expectChanges = [&](auto&& mutate)
        {
            const KestrelEconomyComponent copy = econ;
            mutate(econ);
            EXPECT_NE(StateDigest::Compute(*m_Scene), base);
            EXPECT_EQ(Simulation::Find(*m_Scene)->Rng, rngBefore);
            econ = copy;
            EXPECT_EQ(StateDigest::Compute(*m_Scene), base);
        };

        expectChanges([](KestrelEconomyComponent& c)
                      { c.DistressSetting ^= 1u; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.NextLoanId; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ActiveSeasonPassHolders; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningPool; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningCandidatesToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.UnpostedSeasonRevenue += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.UnpostedSeasonRevenueMonthIndex = 23'400; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.EvaluatedDayStart += 60; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.SeasonPassEvaluatedDayStart += 60; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.DailyNoise += 1; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.CandidateCredit[0]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.VisitCredit[1]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningCandidateCredit[0]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningVisitCredit[1]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.SeasonHolderCredit[2]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.SeasonVisitCredit[0]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.CandidatesToday; ++c.ChoseNotToVisitToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.CandidatesToday; ++c.VisitingToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningVisitorsToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.SeasonPassVisitorsToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.SnowModifierPoints += 1; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.WeatherModifierPoints -= 1; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.WeekdayBasisPoints += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.SeasonBasisPoints += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Stage = E::DistressStage::Illiquid; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ConsecutiveDistressMonths; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.DistressAssistanceUsed += 500; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Passes[0].Price += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Passes[0].HasCustomPrice = !c.Passes[0].HasCustomPrice; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Passes[0].SoldToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Passes[0].RevenueToday += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Loans[0].Principal += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Loans[0].OriginalPrincipal += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Loans[0].AnnualInterestBasisPoints += 25; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Loans[0].TermMonths; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Loans[0].MonthsElapsed; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Loans[0].OriginatedMonthIndex; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Loans[0].InterestRemainder; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Loans[0].DistressFacility = !c.Loans[0].DistressFacility; });

        // Negative control: publisher bookkeeping and routing cache never enter the state digest.
        econ.Revision += 77;
        econ.PublishedRevision = 123;
        econ.PublishedContent = 456;
        econ.RevenueErrorReported = !econ.RevenueErrorReported;
        econ.ViewErrorReported = !econ.ViewErrorReported;
        econ.Routing.Valid = !econ.Routing.Valid;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), base);
    }

    TEST_F(KestrelEconomy, ZeroMinSkiableSnowThresholdPreservesNoThinSnowPenaltyOnBareField)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyZeroSnowThreshold");
        LoadSyntheticProject(dir);

        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        bool edited = false;
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["MinSkiableSnowWaterMm"] = 0;
                def["ThinSnowPenalty"] = 14;
                edited = true;
            }
        }
        ASSERT_TRUE(edited);
        WriteTextFile(economyPath, YAML::Dump(doc));
        ActivateSyntheticProject(dir);

        auto world = Scene::Create();
        world->SetRenderingEnabled(false);
        StartEconomyWorld(*world, { .WithSnow = true });
        BuildThreeTierResort(*world);

        const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
        RunUntil(*world, dayStart + 9 * kHour);

        const auto* econ = E::Find(*world);
        ASSERT_NE(econ, nullptr);
        EXPECT_EQ(econ->SnowModifierPoints, 0)
            << "MinSkiableSnowWaterMm: 0 must not be clamped to 1 or apply ThinSnowPenalty on a zero-SWE field";
    }

    TEST_F(KestrelEconomy, InstantDistressTransitionIntoRestructuringRaisesAlertOnce)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 101, .ResearchLifts = false });
        Apply(*m_Scene, E::kSetDistressModeCommand, E::SetDistressModeCommand{ 0, 0 }); // Off
        Apply(*m_Scene, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });

        // Push cash and equity negative while distress is Off, then let the 36-month loan mature overdue.
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 300'000)));
        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));
        RunUntil(*m_Scene, Calendar::SecondsOf(1961, 5, 1, 0, cfg));
        ASSERT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Healthy);
        ASSERT_EQ(E::Find(*m_Scene)->Loans.Num(), 1);
        ASSERT_GE(E::Find(*m_Scene)->Loans[0].MonthsElapsed, E::Find(*m_Scene)->Loans[0].TermMonths);

        auto countQueuedAlerts = [](const ClockState& state)
        {
            u32 count = 0;
            for (const ClockEvent& ev : state.Queue.Events())
            {
                if (ev.Class == ClockEventClass::Alert && ev.Kind == E::kDistressRestructuringAlertCode)
                    ++count;
            }
            return count;
        };

        // Switching to Soft while an advance with the Alert stop mask is active enters Restructuring
        // immediately, queues alert 1751, and triggers the Alert stop condition on that tick.
        const auto advanceReceipt =
            Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Calendar::SecondsOf(1961, 5, 2, 0, cfg), ClockEventBit(ClockEventClass::Alert), 0 });
        ASSERT_TRUE(advanceReceipt.Accepted) << advanceReceipt.Reason;
        const auto modeReceipt = Submit(*m_Scene, E::kSetDistressModeCommand, E::SetDistressModeCommand{ 1, 0 });
        ASSERT_TRUE(modeReceipt.Accepted) << modeReceipt.Reason;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });

        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Restructuring);
        EXPECT_FALSE(Clock::Find(*m_Scene)->Pacing.Advancing);
        EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.LastStop.Reason, ClockStopReason::Event);
        EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.LastStop.Code, E::kDistressRestructuringAlertCode);
        EXPECT_EQ(Clock::Find(*m_Scene)->State.Delivered[static_cast<sizet>(ClockEventClass::Alert)], 1u);
        EXPECT_EQ(countQueuedAlerts(Clock::Find(*m_Scene)->State), 0u);

        // Re-applying Soft while already in Restructuring must not emit a duplicate alert.
        Apply(*m_Scene, E::kSetDistressModeCommand, E::SetDistressModeCommand{ 1, 0 });
        EXPECT_EQ(Clock::Find(*m_Scene)->State.Delivered[static_cast<sizet>(ClockEventClass::Alert)], 1u);
        EXPECT_EQ(countQueuedAlerts(Clock::Find(*m_Scene)->State), 0u);
    }

    TEST_F(KestrelEconomy, QueuedSeasonPassRevenueStaysInOriginalMonthAndRefreshesDemandViewOnRetry)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 1, .StartDay = 31, .OpeningCapitalWhole = 100'000, .Seed = 202 });
        BuildThreeTierResort(*m_Scene);

        const Ledger::LedgerMonth jan{ 1958, 1 };
        const Ledger::LedgerMonth feb{ 1958, 2 };
        auto& ledger = Ledger::Ensure(*m_Scene);
        const auto cleanJanLedger = ledger;

        // Fill January's Cash debit total near i64::max() while keeping Cash balance modest,
        // so the season-pass sale's PassSales posting overflows January's Cash debits.
        constexpr Ledger::Money kBig = 4'600'000'000'000'000'000;
        const auto saturateJanCashDebits = [&](KestrelLedgerComponent& targetLedger)
        {
            const Ledger::Money existingDebits =
                Ledger::MonthSummary(targetLedger, C::kBook, jan).Debits[static_cast<sizet>(Ledger::Account::Cash)];
            const Ledger::Money extra = std::numeric_limits<Ledger::Money>::max() - existingDebits - 2 * kBig - 500;
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(targetLedger, C::kBook, jan, Ledger::RevenueCategory::Lodging, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordExpense(targetLedger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(targetLedger, C::kBook, jan, Ledger::RevenueCategory::Lodging, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordExpense(targetLedger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(targetLedger, C::kBook, jan, Ledger::RevenueCategory::Lodging, extra)));
            ASSERT_TRUE(Posted(Ledger::RecordExpense(targetLedger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, extra)));
        };
        saturateJanCashDebits(ledger);

        // Advance past morning arrival window into 14:00 (outside arrival window).
        const u64 jan31Start = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, jan31Start + 14 * kHour);
        RunFrames(1);

        const auto* econ = E::Find(*m_Scene);
        ASSERT_NE(econ, nullptr);
        ASSERT_GT(econ->UnpostedSeasonRevenue, 0) << "Season-pass revenue should stay queued when January Cash debits overflow";
        const Ledger::Money queuedAmount = econ->UnpostedSeasonRevenue;

        const auto unpostedView = m_Scene->GetGameState().Views.GetColumn<i64>(E::kDemandView, "UnpostedSeasonRevenue");
        ASSERT_EQ(unpostedView.size(), 1u);
        EXPECT_EQ(unpostedView[0], queuedAmount);

        // Attempting to cross into February while January's season revenue is unposted must NOT close January or post into February.
        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));
        const u64 feb1Noon = Calendar::SecondsOf(1958, 2, 1, 12 * 3'600, cfg);
        Apply(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ feb1Noon, 0, 0 });
        for (int i = 0; i < 200'000 && Clock::Find(*m_Scene)->Pacing.Advancing; ++i)
            m_Scene->OnUpdateRuntime(Timestep{ 1.0f });
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.LastStop.Reason, ClockStopReason::MonthCloseFailed);
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, feb).Flow(Ledger::Account::PassSales), 0)
            << "January season-pass revenue must never spill into February";

        // Repair January's ledger so the queued sale fits and close across the boundary:
        // SettleMonthClose must post the queued sale into January before sealing it.
        if (G::Find(*m_Scene))
        {
            auto& writableGuests = G::Ensure(*m_Scene);
            writableGuests.UnpostedRevenue = 0;
            writableGuests.UnpostedFood = 0;
        }
        const Ledger::Money cleanJanPassSales = Ledger::MonthSummary(cleanJanLedger, C::kBook, jan).Flow(Ledger::Account::PassSales);
        ledger = cleanJanLedger;
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 2, 1, 60, cfg));
        EXPECT_EQ(E::Find(*m_Scene)->UnpostedSeasonRevenue, 0);
        EXPECT_EQ(Ledger::FindBook(*Ledger::Find(*m_Scene), C::kBook)->ClosedThrough, jan.ToIndex());
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, jan).Flow(Ledger::Account::PassSales),
                  cleanJanPassSales + queuedAmount);
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, feb).Flow(Ledger::Account::PassSales), 0);

        // Now test retry outside the arrival window on a fresh scene where January can later accept the posting.
        auto retryScene = Scene::Create();
        retryScene->SetRenderingEnabled(false);
        StartEconomyWorld(*retryScene, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .OpeningCapitalWhole = 100'000, .Seed = 203 });
        BuildThreeTierResort(*retryScene);
        auto& retryLedger = Ledger::Ensure(*retryScene);
        const auto savedLedger = retryLedger;
        saturateJanCashDebits(retryLedger);

        const u64 jan6Start = Clock::Now(*retryScene) - Clock::Now(*retryScene) % kSecondsPerDay;
        RunUntil(*retryScene, jan6Start + 14 * kHour);
        retryScene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_GT(E::Find(*retryScene)->UnpostedSeasonRevenue, 0);
        ASSERT_GT(retryScene->GetGameState().Views.GetColumn<i64>(E::kDemandView, "UnpostedSeasonRevenue")[0], 0);

        // Restore non-overflowing ledger and advance 1 tick outside the arrival window (14:00 -> 14:01).
        retryLedger = savedLedger;
        RunUntil(*retryScene, jan6Start + 14 * kHour + 60);
        retryScene->OnUpdateRuntime(Timestep{ 0.0f });

        EXPECT_EQ(E::Find(*retryScene)->UnpostedSeasonRevenue, 0);
        EXPECT_EQ(retryScene->GetGameState().Views.GetColumn<i64>(E::kDemandView, "UnpostedSeasonRevenue")[0], 0)
            << "Demand view must refresh when a revenue retry clears UnpostedSeasonRevenue outside the arrival window";
    }

    TEST_F(KestrelEconomy, PassOverridesReserveCapacityForPrimarySalesWithinSaveLimit)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyPassLimit");
        LoadSyntheticProject(dir);

        // Add 256 secondary pass products alongside the primary day and season passes.
        std::string extraYaml = "Definitions:\n";
        for (u32 i = 0; i < E::kMaxPassOverrides; ++i)
        {
            extraYaml += std::format(
                "  - Type: PassProduct\n"
                "    Id: kestrel.pass.z_extra_{:03}\n"
                "    SchemaVersion: 1\n"
                "    Name: Extra pass {:03}\n"
                "    Kind: Day\n"
                "    DefaultPrice: 5\n"
                "    ReferencePrice: 5\n"
                "    ExpectedVisitsPerSeason: 1\n"
                "    ElasticityBasisPoints: 1600\n",
                i, i);
        }
        WriteTextFile(dir / "Assets" / "Content" / "ExtraPasses.olocontent", extraYaml);
        ActivateSyntheticProject(dir);

        auto world = Scene::Create();
        world->SetRenderingEnabled(false);
        StartEconomyWorld(*world);
        BuildThreeTierResort(*world);

        // Reserve 2 slots for the primary day and season passes: 254 secondary overrides fit.
        for (u32 i = 0; i < E::kMaxPassOverrides - 2; ++i)
        {
            const std::string id = std::format("kestrel.pass.z_extra_{:03}", i);
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId(id), 700 });
        }

        // Adding another secondary override past the reserved slots must be refused.
        ExpectRefused(*world, E::kSetPassPriceCommand,
                      E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.z_extra_254"), 700 }, "maximum number");

        // Editing an existing override at the limit must still succeed.
        Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.z_extra_000"), 800 });
        EXPECT_EQ(E::EffectivePassPrice(*world, "kestrel.pass.z_extra_000"), 800);

        // Run a full operating morning so both primary day and season passes sell and create their records.
        const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
        RunUntil(*world, dayStart + 12 * kHour);

        const auto* econ = E::Find(*world);
        ASSERT_NE(econ, nullptr);
        EXPECT_LE(static_cast<u32>(econ->Passes.Num()), E::kMaxPassOverrides);

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*world);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save))
            << "Save with primary pass sales alongside maxed secondary overrides must load cleanly";
    }

    TEST_F(KestrelEconomy, UnalignedLiftsOpenTimeSchedulesContainingFirstTick)
    {
        StartEconomyWorld(*m_Scene, { .TickSeconds = 300, .LiftsOpenMinute = 8 * 60 + 31 }); // 08:31 inside [08:30, 08:35)
        BuildThreeTierResort(*m_Scene);

        const u64 dayStart = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        // Advance to 08:35 (end of the containing tick [08:30, 08:35)).
        RunUntil(*m_Scene, dayStart + 8 * kHour + 35 * 60);

        const auto* econ = E::Find(*m_Scene);
        ASSERT_NE(econ, nullptr);
        EXPECT_EQ(econ->EvaluatedDayStart, dayStart);
        EXPECT_GT(econ->CandidatesToday, 0u) << "The partial first tick [08:31, 08:35) must contribute demand candidates";
    }

    TEST_F(KestrelEconomy, LegacySetDayPassPriceSharesAuthorityInEconomyWorldsAndPreservesManualArrivals)
    {
        // 1. Economy-enabled world without manual arrivals: legacy command updates primary day pass authority.
        StartEconomyWorld(*m_Scene);
        BuildThreeTierResort(*m_Scene);

        Apply(*m_Scene, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ 900 });
        EXPECT_EQ(E::EffectivePassPrice(*m_Scene, "kestrel.pass.day_pass"), 900);
        ASSERT_NE(G::Find(*m_Scene), nullptr);
        EXPECT_EQ(G::Find(*m_Scene)->DayPassPrice, 900);

        const u64 dayStart = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, dayStart + 12 * kHour);
        EXPECT_EQ(G::Find(*m_Scene)->DayPassPrice, 900)
            << "Admissions must not overwrite the price set through Kestrel.SetDayPassPrice back to the default";

        // 2. Manual arrivals mode: legacy command continues to update Guests.DayPassPrice directly.
        auto manualWorld = Scene::Create();
        manualWorld->SetRenderingEnabled(false);
        StartEconomyWorld(*manualWorld);
        BuildThreeTierResort(*manualWorld);

        Apply(*manualWorld, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, 40, 35, 40 });
        Apply(*manualWorld, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ 1'200 });
        EXPECT_EQ(G::Find(*manualWorld)->DayPassPrice, 1'200);
        EXPECT_EQ(E::EffectivePassPrice(*manualWorld, "kestrel.pass.day_pass"), 500);
    }

    TEST_F(KestrelEconomy, SeasonPassSalesRunWhenFirstViableLiftOpensAfterFirstSlice)
    {
        StartEconomyWorld(*m_Scene);

        // Build network and place one lift in Testing (NOT opened yet before 08:30).
        std::map<N::Id, N::Point> points;
        AddNode(*m_Scene, points, kHome, 0, 0, N::NodeKind::Access);
        AddNode(*m_Scene, points, 10, 10'000, 10'000, N::NodeKind::LiftStation);
        AddNode(*m_Scene, points, 11, 10'000, 90'000, N::NodeKind::LiftStation);
        const std::array<glm::vec2, 2> line{ glm::vec2{ 30.0f, 20.0f }, glm::vec2{ 30.0f, 240.0f } };
        auto cmd = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.t_bar"), 0, line, kLiftCorridor);
        cmd.QuotedCost = C::QuotePlacement(*m_Scene, cmd).Cost;
        Apply(*m_Scene, C::kPlace, cmd);
        const u64 liftObj = C::Find(*m_Scene)->Records.Last().Id;
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ liftObj });

        Apply(*m_Scene, N::kEditLift, N::Link{ 501, 10, 11, 220, 200, liftObj });
        AddRun(*m_Scene, points, 601, kHome, 10, 45, 1);
        AddRun(*m_Scene, points, 602, 10, kHome, 45, 1);
        AddRun(*m_Scene, points, 611, 11, 10, 180, 1);
        Apply(*m_Scene, L::kRegisterCommand, L::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.t_bar"), liftObj, 220, 0 });

        // Advance past 08:30 to 09:00 while lift is still not open.
        const u64 dayStart = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, dayStart + 9 * kHour);
        ASSERT_EQ(E::Find(*m_Scene)->EvaluatedDayStart, dayStart);
        ASSERT_EQ(E::Find(*m_Scene)->ActiveSeasonPassHolders, 0u);

        // Open the lift at 09:00 and advance through the rest of the morning window.
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ liftObj });
        RunUntil(*m_Scene, dayStart + 10 * kHour);
        const u64 holdersAfterOpen = E::Find(*m_Scene)->ActiveSeasonPassHolders;
        EXPECT_GT(holdersAfterOpen, 0u) << "Opening the first viable lift after 08:30 must allow today's season-pass sales";

        // Remaining slices of the same day must not evaluate season-pass sales a second time.
        RunUntil(*m_Scene, dayStart + 12 * kHour);
        EXPECT_EQ(E::Find(*m_Scene)->ActiveSeasonPassHolders, holdersAfterOpen);
    }

    TEST_F(KestrelEconomy, SeasonPassHolderCapPreventsOverchargingAndOverRecordingSales)
    {
        constexpr u64 kHolderCap = E::kMaxSeasonHolders;

        // 1. Already at cap: zero holders added, zero sales recorded, zero revenue charged.
        {
            auto atCap = Scene::Create();
            atCap->SetRenderingEnabled(false);
            StartEconomyWorld(*atCap);
            BuildThreeTierResort(*atCap);
            E::Ensure(*atCap).ActiveSeasonPassHolders = kHolderCap;

            const u64 dayStart = Clock::Now(*atCap) - Clock::Now(*atCap) % kSecondsPerDay;
            RunUntil(*atCap, dayStart + 9 * kHour);

            const auto* econ = E::Find(*atCap);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->ActiveSeasonPassHolders, kHolderCap);
            u64 seasonSold = 0;
            Ledger::Money seasonRev = 0;
            for (const auto& pass : econ->Passes)
            {
                if (pass.ProductId.ToView() == "kestrel.pass.season_pass")
                {
                    seasonSold = pass.SoldToday;
                    seasonRev = pass.RevenueToday;
                }
            }
            EXPECT_EQ(seasonSold, 0u);
            EXPECT_EQ(seasonRev, 0);
        }

        // 2. One slot below cap: exactly one holder issued, one sale recorded, one pass price charged.
        {
            auto oneSlot = Scene::Create();
            oneSlot->SetRenderingEnabled(false);
            StartEconomyWorld(*oneSlot);
            BuildThreeTierResort(*oneSlot);
            E::Ensure(*oneSlot).ActiveSeasonPassHolders = kHolderCap - 1;
            const Ledger::Money seasonPrice = E::EffectivePassPrice(*oneSlot, "kestrel.pass.season_pass");
            ASSERT_GT(seasonPrice, 0);

            const u64 dayStart = Clock::Now(*oneSlot) - Clock::Now(*oneSlot) % kSecondsPerDay;
            RunUntil(*oneSlot, dayStart + 9 * kHour);

            const auto* econ = E::Find(*oneSlot);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->ActiveSeasonPassHolders, kHolderCap);
            u64 seasonSold = 0;
            Ledger::Money seasonRev = 0;
            for (const auto& pass : econ->Passes)
            {
                if (pass.ProductId.ToView() == "kestrel.pass.season_pass")
                {
                    seasonSold = pass.SoldToday;
                    seasonRev = pass.RevenueToday;
                }
            }
            EXPECT_EQ(seasonSold, 1u);
            EXPECT_EQ(seasonRev, seasonPrice);
        }
    }

    TEST_F(KestrelEconomy, RestructuringKeepsStandardBorrowingFrozenUntilFullRecovery)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 303, .ResearchLifts = false });
        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));

        // Month 1 (May 1958): cash drops to -300 000 (below -200 000 threshold) and equity is negative -> enters Restructuring on close.
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 400'000)));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 6, 1, 0, cfg));
        ASSERT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Restructuring);
        ASSERT_EQ(E::Find(*m_Scene)->ConsecutiveDistressMonths, 1u);

        // Month 2 (June 1958): cash improves to -100 000 (above -200 000 threshold), equity remains negative, no overdue loan.
        // ConsecutiveDistressMonths becomes 2 (<= grace 2), so naive re-evaluation would drop to Illiquid.
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 6 },
                                                 Ledger::RevenueCategory::PassSales, 200'000)));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 7, 1, 0, cfg));

        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Restructuring)
            << "A resort in Restructuring must not drop to Illiquid before satisfying the restructuring recovery predicate";
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                      "frozen while the resort is in restructuring");

        // Full recovery (cash >= 0 and equity >= 0) restores Healthy and unfreezes standard borrowing.
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 7 },
                                                 Ledger::RevenueCategory::PassSales, 250'000)));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 8, 1, 0, cfg));
        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Healthy);
        Apply(*m_Scene, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
    }
} // namespace Kestrel::Tests
