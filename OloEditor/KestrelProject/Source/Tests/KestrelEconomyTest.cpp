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
#include <limits>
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
        [[nodiscard]] bool ApplyChecked(Scene& scene, std::string_view command, const T& payload)
        {
            const auto receipt = Submit(scene, command, payload);
            EXPECT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            if (!receipt.Accepted)
                return false;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            EXPECT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
            return outcome.Status == GameCommandStatus::Applied;
        }

        template<typename T>
        void Apply(Scene& scene, std::string_view command, const T& payload)
        {
            ASSERT_TRUE(ApplyChecked(scene, command, payload));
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
            u32 LiftsCloseMinute = 16 * 60 + 30;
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
            clock.LiftsCloseMinute = cfg.LiftsCloseMinute;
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

        template<typename T>
        [[nodiscard]] std::optional<u64> PlaceConstructionObject(Scene& scene, const T& command)
        {
            const auto* siteBefore = C::Find(scene);
            const i32 countBefore = siteBefore ? siteBefore->Records.Num() : 0;
            if (!ApplyChecked(scene, C::kPlace, command))
                return std::nullopt;
            const auto* siteAfter = C::Find(scene);
            EXPECT_TRUE(siteAfter != nullptr && siteAfter->Records.Num() > countBefore)
                << "Placement command succeeded without creating a new construction record";
            if (!siteAfter || siteAfter->Records.Num() <= countBefore)
                return std::nullopt;
            return siteAfter->Records.Last().Id;
        }

        [[nodiscard]] std::optional<u64> BuildAndOpenLiftRecord(Scene& scene, u32 slot, std::string_view definition, u32 length)
        {
            const f32 x = 30.0f + 30.0f * static_cast<f32>(slot);
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, 20.0f }, glm::vec2{ x, 20.0f + static_cast<f32>(length) } };
            auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(definition), 0, line, kLiftCorridor);
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            const auto object = PlaceConstructionObject(scene, command);
            if (!object)
                return std::nullopt;
            if (!ApplyChecked(scene, C::kTest, C::ObjectCommand{ *object }))
                return std::nullopt;
            const u64 tick = Clock::Find(scene)->TickSeconds;
            const u64 ready = Clock::Now(scene) + C::Find(scene)->TestDurationSeconds;
            RunUntil(scene, (ready + tick - 1) / tick * tick);
            if (!ApplyChecked(scene, C::kOpen, C::ObjectCommand{ *object }))
                return std::nullopt;
            return object;
        }

        [[nodiscard]] std::optional<u64> BuildAndOpenHut(Scene& scene, f32 x, f32 z)
        {
            auto command = C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), ContentInteger("kestrel.building.hut", "Cost"), x, z);
            const auto object = PlaceConstructionObject(scene, command);
            if (!object)
                return std::nullopt;
            if (!ApplyChecked(scene, C::kTest, C::ObjectCommand{ *object }))
                return std::nullopt;
            const u64 tick = Clock::Find(scene)->TickSeconds;
            const u64 ready = Clock::Now(scene) + C::Find(scene)->TestDurationSeconds;
            RunUntil(scene, (ready + tick - 1) / tick * tick);
            if (!ApplyChecked(scene, C::kOpen, C::ObjectCommand{ *object }))
                return std::nullopt;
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

            const auto tBarObj = BuildAndOpenLiftRecord(scene, 0, "kestrel.lift.t_bar", 220);
            ASSERT_TRUE(tBarObj.has_value());
            const auto chairObj = BuildAndOpenLiftRecord(scene, 1, "kestrel.lift.single_chair", 320);
            ASSERT_TRUE(chairObj.has_value());
            if (includeHut)
                ASSERT_TRUE(BuildAndOpenHut(scene, 100.0f, 100.0f).has_value());

            Apply(scene, N::kEditLift, N::Link{ 501, 10, 11, 220, 200, *tBarObj });
            Apply(scene, N::kEditLift, N::Link{ 502, 20, 21, 300, 300, *chairObj });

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

            Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.t_bar"), *tBarObj, 220, 0 });
            Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 502, ContentRef::FromId("kestrel.lift.single_chair"), *chairObj, 320, 0 });
        }

        std::optional<std::string> ReadTextFile(const std::filesystem::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open())
                return std::nullopt;
            std::string content{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
            if (in.bad())
                return std::nullopt;
            return content;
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
        }

        [[nodiscard]] bool ActivateSyntheticProject(const std::filesystem::path& dir)
        {
            ProjectConfig config;
            config.Name = "KESTREL economy synthetic";
            config.AssetDirectory = "Assets";
            config.GameModule = "Kestrel";
            if (!Project::NewInMemory(dir, config))
                return false;
            auto assets = Ref<EditorAssetManager>::Create();
            assets->Initialize(/*startFileWatcher=*/false);
            Project::SetAssetManager(assets);
            return true;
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
            // From 200 to 500 almost nobody minds the price, and fewer visitors wait less.
            if (i > 1)
                EXPECT_LT(outcomes[i].Satisfaction, outcomes[i - 1].Satisfaction)
                    << "Raising day-pass price from " << outcomes[i - 1].DayPrice << " to " << outcomes[i].DayPrice << " did not lower satisfaction";
        }
        EXPECT_GT(outcomes.back().PriceComplaints * outcomes.front().Visitors, outcomes.front().PriceComplaints * outcomes.back().Visitors)
            << "more of those who come mind a dear pass";
        EXPECT_GT(outcomes[1].PassSalesRevenue, 0);

        // Season-pass pricing response and multi-day holder visits without double-charging.
        // Suppress ordinary day-pass demand in synthetic content while keeping day_pass
        // priced positively and affordably so any erroneous day-pass charge on repeat
        // season-pass holder visits would show up in PassSales.
        {
            const ScopedSyntheticProject restore;
            const std::filesystem::path dir = FreshTempDir("EconomySeasonPassNoDoubleCharge");
            LoadSyntheticProject(dir);

            const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
            YAML::Node doc = YAML::LoadFile(economyPath.string());
            for (YAML::Node def : doc["Definitions"])
            {
                if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
                {
                    def["BaseDailyCandidates"] = 0;
                    def["ReturnRateBasisPoints"] = 0;
                }
            }
            WriteTextFile(economyPath, YAML::Dump(doc));
            ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

            auto cheapSeason = Scene::Create();
            auto expensiveSeason = Scene::Create();
            cheapSeason->SetRenderingEnabled(false);
            expensiveSeason->SetRenderingEnabled(false);
            StartEconomyWorld(*cheapSeason);
            StartEconomyWorld(*expensiveSeason);
            BuildThreeTierResort(*cheapSeason);
            BuildThreeTierResort(*expensiveSeason);

            const Ledger::Money dayPrice = E::EffectivePassPrice(*cheapSeason, "kestrel.pass.day_pass");
            ASSERT_GT(dayPrice, 0) << "Day-pass price must stay positive to detect erroneous charges on repeat holder visits";
            constexpr Ledger::Money kCheapSeasonPrice = 3'000;
            Apply(*cheapSeason, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), kCheapSeasonPrice });
            Apply(*expensiveSeason, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 15'000 });

            const u64 baseDay = Clock::Now(*cheapSeason) - Clock::Now(*cheapSeason) % kSecondsPerDay;
            RunUntil(*cheapSeason, baseDay + 15 * kHour);
            RunUntil(*expensiveSeason, baseDay + 15 * kHour);

            const CalendarDate day1Date = Calendar::DateOf(Clock::Now(*cheapSeason), Clock::ConfigOf(*Clock::Find(*cheapSeason)));
            const Ledger::LedgerMonth saleMonth{ day1Date.Year, day1Date.Month };
            const Ledger::Money cheapPassSalesDay1 =
                Ledger::MonthSummary(*Ledger::Find(*cheapSeason), C::kBook, saleMonth).Flow(Ledger::Account::PassSales);
            const u64 cheapHoldersDay1 = E::Find(*cheapSeason)->ActiveSeasonPassHolders;

            RunUntil(*cheapSeason, baseDay + 2 * kSecondsPerDay + 15 * kHour);
            RunUntil(*expensiveSeason, baseDay + 2 * kSecondsPerDay + 15 * kHour);

            const auto* cheapEcon = E::Find(*cheapSeason);
            const auto* expensiveEcon = E::Find(*expensiveSeason);
            ASSERT_NE(cheapEcon, nullptr);
            ASSERT_NE(expensiveEcon, nullptr);
            EXPECT_GT(cheapEcon->ActiveSeasonPassHolders, expensiveEcon->ActiveSeasonPassHolders);
            EXPECT_GT(cheapEcon->SeasonPassVisitorsToday, 0u);
            const Ledger::Money cheapPassSalesDay3 =
                Ledger::MonthSummary(*Ledger::Find(*cheapSeason), C::kBook, saleMonth).Flow(Ledger::Account::PassSales);
            const u64 newHoldersDays2And3 = cheapEcon->ActiveSeasonPassHolders - cheapHoldersDay1;
            EXPECT_EQ(cheapPassSalesDay3 - cheapPassSalesDay1, static_cast<Ledger::Money>(newHoldersDays2And3) * kCheapSeasonPrice)
                << "Multi-day season-pass holder visits must not post extra PassSales charges even with a positive day-pass price";
        }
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
            // Only tier-3 skiers (Guests::TierOf(skill) == 3) may enter when only rank-3 black terrain is open.
            if (const auto* guests = G::Find(*blackOnly))
            {
                for (const G::Guest& g : guests->Present)
                {
                    if (g.Act != G::Activity::Departed)
                        EXPECT_EQ(G::TierOf(g.Skill), 3u) << "Only tier-3 skiers can ski a black-only resort";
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
            const std::filesystem::path fullPath = root / rel;
            const auto text = ReadTextFile(fullPath);
            ASSERT_TRUE(text.has_value()) << "Failed to read required source file: " << fullPath.string();
            ASSERT_FALSE(text->empty()) << "Required source file is empty: " << fullPath.string();
            EXPECT_EQ(text->find("StarRating"), std::string::npos) << rel.string();
            EXPECT_EQ(text->find("ResortRating"), std::string::npos) << rel.string();
            EXPECT_EQ(text->find("Kestrel.Reputation"), std::string::npos) << rel.string();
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
        ASSERT_EQ(years.size(), kinds.size());
        ASSERT_EQ(revenues.size(), kinds.size());
        ASSERT_EQ(opProfits.size(), kinds.size());
        ASSERT_EQ(netProfits.size(), kinds.size());
        ASSERT_EQ(netCash.size(), kinds.size());
        ASSERT_EQ(interests.size(), kinds.size());
        ASSERT_EQ(depreciations.size(), kinds.size());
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
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 3'000'000 }, "lends at most 25000");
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
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 }, "no emergency restructuring credit");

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
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 50'000 }, "0 of it is left");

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

        for (const u32 badVersion : { 0u, 2u, 4u })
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
            4 +                         // version
            4 + 8 + 8 + 8 + 8 + 8 + 8 + // DistressSetting..ReturningCandidatesToday
            6 * 3 * 8 +                 // 3 daily tier arrays (u64) + 3 tier credit arrays (i64)
            8 + 4 + 8 + 8 + 4 +         // UnpostedSeasonRevenue..DailyNoise
            6 * 3 * 8 +                 // 6 credit arrays x 3 u64
            8 * 5 + 4 + 4 + 4 + 4 +     // CandidatesToday..SeasonBasisPoints
            1 + 4 + 8;                  // Stage, ConsecutiveDistressMonths, DistressAssistanceUsed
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

        {
            KestrelEconomyComponent broken = sample;
            broken.SeasonHolderParticipationCredit = 10'000;
            std::vector<u8> brokenBytes;
            FMemoryWriter writer(brokenBytes);
            info->SerializeSaveGame(writer, &broken);
            FMemoryReader reader(brokenBytes);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError());
        }

        {
            KestrelEconomyComponent broken = sample;
            broken.SeasonPassPurchaseCredit = 1'000'000'000'000ull;
            std::vector<u8> brokenBytes;
            FMemoryWriter writer(brokenBytes);
            info->SerializeSaveGame(writer, &broken);
            FMemoryReader reader(brokenBytes);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError());
        }

        {
            KestrelEconomyComponent broken = sample;
            broken.RegionalTierCredit = { 1, 0, 0 }; // not zero-sum
            std::vector<u8> brokenBytes;
            FMemoryWriter writer(brokenBytes);
            info->SerializeSaveGame(writer, &broken);
            FMemoryReader reader(brokenBytes);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError());
        }

        // The business day log (#1866): a day out of order, a day the clock has not
        // closed, or a figure no day can have refuses the whole block.
        ASSERT_GE(sample.Days.Num(), 1);
        const auto refusesDays = [&](auto&& breakIt, std::string_view what)
        {
            KestrelEconomyComponent broken = sample;
            breakIt(broken);
            std::vector<u8> brokenBytes;
            FMemoryWriter writer(brokenBytes);
            info->SerializeSaveGame(writer, &broken);
            FMemoryReader reader(brokenBytes);
            KestrelEconomyComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << what;
        };
        refusesDays([](KestrelEconomyComponent& c)
                    {
                        const E::BusinessDay last = c.Days.Last(); // Add may move the array first
                        c.Days.Add(last); }, "the same day twice");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.Days.Last().DayStart = c.DayOpeningStart; }, "the day in progress as a closed one");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.Days.Last().DayStart += 60; }, "a day that starts after midnight");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.DayOpeningStart = E::kNoBusinessDay; }, "closed days without a day in progress");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.Days.Last().Satisfaction = 1'001; }, "satisfaction above its scale");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.Days.Last().SeasonPassVisitors = c.Days.Last().Visitors + 1; }, "more pass holders than visitors");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.MarketPercent = E::kMaxMarketPercent + 1; }, "a market past its range");
        ASSERT_GT(sample.DayPassAskedToday, 0u) << "saved after the first arrivals";
        refusesDays([](KestrelEconomyComponent& c)
                    { c.DayPassAskedToday = c.CandidatesToday + 1; }, "more people asked than decided");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.DayPassAskedToday = 0; }, "prices nobody was asked");
        refusesDays([](KestrelEconomyComponent& c)
                    { c.DayPassAskedSum = static_cast<Ledger::Money>(c.DayPassAskedToday) * E::kMaxPassPrice + 1; }, "an average past the dearest price");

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
                      { ++c.SeasonHolderParticipationCredit; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.SeasonPassPurchaseCredit; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningPool; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningCandidatesToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.RegionalCandidatesByTier[0]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningCandidatesByTier[1]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.SeasonHolderCandidatesByTier[2]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.RegionalTierCredit[0]; --c.RegionalTierCredit[1]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.ReturningTierCredit[1]; --c.ReturningTierCredit[2]; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.SeasonHolderTierCredit[0]; --c.SeasonHolderTierCredit[2]; });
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
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.MarketPercent; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.DayPassAskedToday; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.DayPassAskedSum; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.DayOpeningStart += kSecondsPerDay; });
        // `auto`: MSVC refuses `Ledger::Money Ledger::OperatingLines::*` here (C2510), clang-cl does not.
        for (auto line :
             { &Ledger::OperatingLines::Passes, &Ledger::OperatingLines::Food, &Ledger::OperatingLines::OtherIncome, &Ledger::OperatingLines::Wages,
               &Ledger::OperatingLines::Lifts, &Ledger::OperatingLines::Snow, &Ledger::OperatingLines::OtherCosts })
        {
            expectChanges([line](KestrelEconomyComponent& c)
                          { ++(c.DayOpening.*line); });
            expectChanges([line](KestrelEconomyComponent& c)
                          { ++(c.Days[0].Flows.*line); });
        }
        for (auto count :
             { &E::BusinessDay::DayStart, &E::BusinessDay::Candidates, &E::BusinessDay::Visitors, &E::BusinessDay::SeasonPassVisitors,
               &E::BusinessDay::DayPassesSold, &E::BusinessDay::SeasonPassesSold, &E::BusinessDay::Meals, &E::BusinessDay::TopComplaintGuests })
            expectChanges([count](KestrelEconomyComponent& c)
                          { ++(c.Days[0].*count); });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Days[0].DayPassPrice += 100; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Days[0].Satisfaction; });
        expectChanges([](KestrelEconomyComponent& c)
                      { ++c.Days[0].TopComplaint; });
        expectChanges([](KestrelEconomyComponent& c)
                      { c.Days.RemoveAt(0); });

        // Negative control: publisher bookkeeping and routing cache never enter the state digest.
        econ.Revision += 77;
        econ.PublishedRevision = 123;
        econ.PublishedContent = 456;
        econ.PublishedDays.fill(7);
        econ.RevenueErrorReported = !econ.RevenueErrorReported;
        econ.ViewErrorReported = !econ.ViewErrorReported;
        econ.Routing.Valid = !econ.Routing.Valid;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), base);
    }

    // The log (#1866) keeps a bounded number of days and drops the oldest, and its
    // view ends with the day in progress.
    TEST_F(KestrelEconomy, TheBusinessDayLogDropsItsOldestDayAndPublishesTheNewest)
    {
        StartEconomyWorld(*m_Scene);
        BuildThreeTierResort(*m_Scene);
        const u64 midnight = (Clock::Now(*m_Scene) / kSecondsPerDay + 1) * kSecondsPerDay;
        RunUntil(*m_Scene, midnight + 60);
        ASSERT_EQ(E::Find(*m_Scene)->Days.Num(), 1);
        const E::BusinessDay first = E::Find(*m_Scene)->Days[0];
        EXPECT_EQ(first.DayStart, midnight - kSecondsPerDay);
        EXPECT_GT(first.DayPassesSold, 0u);
        EXPECT_EQ(first.Visitors, first.DayPassesSold + first.SeasonPassVisitors);

        auto& economy = E::Ensure(*m_Scene);
        economy.Days.Empty();
        for (i32 i = 0; i < E::kMaxBusinessDays; ++i)
            economy.Days.Add({ .DayStart = static_cast<u64>(i) });
        RunUntil(*m_Scene, midnight + kSecondsPerDay + 60);
        ASSERT_EQ(economy.Days.Num(), E::kMaxBusinessDays);
        EXPECT_EQ(economy.Days[0].DayStart, 1u) << "the oldest day made room";
        EXPECT_EQ(economy.Days.Last().DayStart, midnight);

        const auto& views = m_Scene->GetGameState().Views;
        const auto closed = views.GetColumn<u32>(E::kBusinessDaysView, "Closed");
        const auto starts = views.GetColumn<u64>(E::kBusinessDaysView, "DayStart");
        const auto results = views.GetColumn<i64>(E::kBusinessDaysView, "Result");
        ASSERT_EQ(closed.size(), static_cast<sizet>(E::kPublishedBusinessDays) + 1);
        ASSERT_EQ(starts.size(), closed.size());
        ASSERT_EQ(results.size(), closed.size());
        EXPECT_EQ(closed.back(), 0u) << "the last row is today";
        EXPECT_EQ(starts.back(), midnight + kSecondsPerDay);
        EXPECT_EQ(closed[closed.size() - 2], 1u);
        EXPECT_EQ(starts[starts.size() - 2], midnight);
        EXPECT_EQ(results[results.size() - 2], economy.Days.Last().Flows.Result());
    }

    // A day is logged at the price its visitors decided on, so the before and after of
    // a price change compares the right days.
    TEST_F(KestrelEconomy, ADayIsLoggedAtThePriceItsVisitorsWereAsked)
    {
        StartEconomyWorld(*m_Scene);
        BuildThreeTierResort(*m_Scene);
        const auto price = [&](Ledger::Money minor)
        { Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), minor }); };
        const auto today = [&]
        { return E::CurrentBusinessDay(*m_Scene).value_or(E::BusinessDay{}); };
        const u64 first = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;

        // Raised after the arrivals: the day keeps the price that was paid.
        price(500);
        RunUntil(*m_Scene, first + 18 * kHour);
        ASSERT_GT(today().DayPassesSold, 0u);
        price(600);
        EXPECT_EQ(today().DayPassPrice, 500);
        RunUntil(*m_Scene, first + kSecondsPerDay + 60);
        const E::BusinessDay closed = E::Find(*m_Scene)->Days.Last();
        EXPECT_EQ(closed.DayPassPrice, 500);
        EXPECT_EQ(closed.Flows.Passes - static_cast<Ledger::Money>(closed.SeasonPassesSold) * E::EffectivePassPrice(*m_Scene, "kestrel.pass.season_pass"),
                  static_cast<Ledger::Money>(closed.DayPassesSold) * 500);
        EXPECT_EQ(today().DayPassPrice, 600) << "nobody was asked yet: the price that waits for them";

        // Raised while they arrive: the average of what they were asked.
        RunUntil(*m_Scene, first + kSecondsPerDay + 10 * kHour);
        EXPECT_EQ(today().DayPassPrice, 600);
        price(1'000);
        RunUntil(*m_Scene, first + kSecondsPerDay + 18 * kHour);
        EXPECT_NEAR(static_cast<f64>(today().DayPassPrice), 800.0, 5.0) << "half the arrival window at each price";

        // So dear that nobody buys, then cheap again in the evening: the day nobody
        // came is not put down to the evening's price.
        const u64 third = first + 2 * kSecondsPerDay;
        RunUntil(*m_Scene, third + kHour);
        price(E::kMaxPassPrice);
        RunUntil(*m_Scene, third + 18 * kHour);
        price(500);
        EXPECT_EQ(today().DayPassesSold, 0u);
        EXPECT_EQ(today().DayPassPrice, E::kMaxPassPrice);
    }

    // The largest market the content and the map may ask for, through the longest tick:
    // every candidate is counted.
    TEST_F(KestrelEconomy, ALongTickCountsEveryCandidateOfTheLargestMarket)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyLargestMarket");
        LoadSyntheticProject(dir);
        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 1'000'000;
                def["WeekdayDemandBp"] = 50'000;
                def["PeakSeasonDemandBp"] = 50'000;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        auto world = Scene::Create();
        world->SetRenderingEnabled(false);
        StartEconomyWorld(*world, { .TickSeconds = 43'200 });
        E::Ensure(*world).MarketPercent = E::kMaxMarketPercent;
        RunUntil(*world, 43'200);
        constexpr u64 kEveryone = 25'000'000'000ull;
        const auto* economy = E::Find(*world);
        EXPECT_EQ(economy->CandidatesToday, kEveryone);
        EXPECT_EQ(economy->ChoseNotToVisitToday, kEveryone) << "no lift is open";
        RunUntil(*world, kSecondsPerDay);
        ASSERT_EQ(economy->Days.Num(), 1);
        EXPECT_EQ(economy->Days[0].Candidates, kEveryone);
        EXPECT_EQ(economy->Days[0].DayPassPrice, 500);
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
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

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
        constexpr Ledger::Money kQueuedSeasonAmount = 12'000;
        {
            auto& writableEcon = E::Ensure(*m_Scene);
            writableEcon.UnpostedSeasonRevenue = kQueuedSeasonAmount;
            writableEcon.UnpostedSeasonRevenueMonthIndex = jan.ToIndex();
            ++writableEcon.Revision;
        }

        // Advance past morning arrival window into 14:00 (outside arrival window).
        const u64 jan31Start = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, jan31Start + 14 * kHour);
        RunFrames(1);

        const auto* econ = E::Find(*m_Scene);
        ASSERT_NE(econ, nullptr);
        ASSERT_EQ(econ->UnpostedSeasonRevenue, kQueuedSeasonAmount)
            << "Queued season-pass revenue should stay queued when January Cash debits overflow";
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
        {
            auto& retryEcon = E::Ensure(*retryScene);
            retryEcon.UnpostedSeasonRevenue = kQueuedSeasonAmount;
            retryEcon.UnpostedSeasonRevenueMonthIndex = jan.ToIndex();
            ++retryEcon.Revision;
        }

        const u64 jan6Start = Clock::Now(*retryScene) - Clock::Now(*retryScene) % kSecondsPerDay;
        RunUntil(*retryScene, jan6Start + 14 * kHour);
        retryScene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_EQ(E::Find(*retryScene)->UnpostedSeasonRevenue, kQueuedSeasonAmount);
        const auto retryQueuedView = retryScene->GetGameState().Views.GetColumn<i64>(E::kDemandView, "UnpostedSeasonRevenue");
        ASSERT_EQ(retryQueuedView.size(), 1u);
        ASSERT_GT(retryQueuedView[0], 0);

        // Restore non-overflowing ledger and advance 1 tick outside the arrival window (14:00 -> 14:01).
        retryLedger = savedLedger;
        RunUntil(*retryScene, jan6Start + 14 * kHour + 60);
        retryScene->OnUpdateRuntime(Timestep{ 0.0f });

        EXPECT_EQ(E::Find(*retryScene)->UnpostedSeasonRevenue, 0);
        const auto retryClearedView = retryScene->GetGameState().Views.GetColumn<i64>(E::kDemandView, "UnpostedSeasonRevenue");
        ASSERT_EQ(retryClearedView.size(), 1u);
        EXPECT_EQ(retryClearedView[0], 0)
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
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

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
        EXPECT_EQ(static_cast<u32>(econ->Passes.Num()), E::kMaxPassOverrides);
        auto findPassRecord = [](const KestrelEconomyComponent& component, std::string_view productId) -> const E::PassPriceRecord*
        {
            for (const auto& pass : component.Passes)
            {
                if (pass.ProductId.ToView() == productId)
                    return &pass;
            }
            return nullptr;
        };
        const auto* dayBefore = findPassRecord(*econ, "kestrel.pass.day_pass");
        const auto* seasonBefore = findPassRecord(*econ, "kestrel.pass.season_pass");
        ASSERT_NE(dayBefore, nullptr) << "Reserved slot must hold primary day-pass sales record";
        ASSERT_NE(seasonBefore, nullptr) << "Reserved slot must hold primary season-pass sales record";
        ASSERT_GT(dayBefore->SoldToday, 0u);
        ASSERT_GT(seasonBefore->SoldToday, 0u);
        const u64 expectedDaySold = dayBefore->SoldToday;
        const Ledger::Money expectedDayRevenue = dayBefore->RevenueToday;
        const u64 expectedSeasonSold = seasonBefore->SoldToday;
        const Ledger::Money expectedSeasonRevenue = seasonBefore->RevenueToday;

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*world);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save))
            << "Save with primary pass sales alongside maxed secondary overrides must load cleanly";
        const auto* restoredEcon = E::Find(*restored);
        ASSERT_NE(restoredEcon, nullptr);
        EXPECT_EQ(static_cast<u32>(restoredEcon->Passes.Num()), E::kMaxPassOverrides);
        const auto* dayAfter = findPassRecord(*restoredEcon, "kestrel.pass.day_pass");
        const auto* seasonAfter = findPassRecord(*restoredEcon, "kestrel.pass.season_pass");
        ASSERT_NE(dayAfter, nullptr);
        ASSERT_NE(seasonAfter, nullptr);
        EXPECT_EQ(dayAfter->SoldToday, expectedDaySold);
        EXPECT_EQ(dayAfter->RevenueToday, expectedDayRevenue);
        EXPECT_EQ(seasonAfter->SoldToday, expectedSeasonSold);
        EXPECT_EQ(seasonAfter->RevenueToday, expectedSeasonRevenue);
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
        const auto liftObjOpt = PlaceConstructionObject(*m_Scene, cmd);
        ASSERT_TRUE(liftObjOpt.has_value());
        const u64 liftObj = *liftObjOpt;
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
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyHolderCapNonZeroDayPass");
        LoadSyntheticProject(dir);

        // Suppress ordinary day-pass demand while keeping day_pass positively priced so
        // PassSales increases isolate season-pass sales and also catch any accidental
        // day-pass charges on visiting season-pass holders.
        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 0;
                def["ReturnRateBasisPoints"] = 0;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        // 1. Already at cap: zero holders added, zero sales recorded, zero revenue charged
        // even while active holders visit with a positive day-pass price.
        {
            auto atCap = Scene::Create();
            atCap->SetRenderingEnabled(false);
            StartEconomyWorld(*atCap);
            BuildThreeTierResort(*atCap);
            ASSERT_GT(E::EffectivePassPrice(*atCap, "kestrel.pass.day_pass"), 0);
            E::Ensure(*atCap).ActiveSeasonPassHolders = kHolderCap;
            const CalendarDate d = Calendar::DateOf(Clock::Now(*atCap), Clock::ConfigOf(*Clock::Find(*atCap)));
            const Ledger::Money passSalesBefore =
                Ledger::MonthSummary(*Ledger::Find(*atCap), C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales);

            const u64 dayStart = Clock::Now(*atCap) - Clock::Now(*atCap) % kSecondsPerDay;
            RunUntil(*atCap, dayStart + 9 * kHour);

            const auto* econ = E::Find(*atCap);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->ActiveSeasonPassHolders, kHolderCap);
            EXPECT_GT(econ->SeasonPassVisitorsToday, 0u) << "Active holders must visit so zero-charge behavior is actually exercised";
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
            const Ledger::Money passSalesAfter =
                Ledger::MonthSummary(*Ledger::Find(*atCap), C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales);
            EXPECT_EQ(passSalesAfter - passSalesBefore, 0)
                << "Already-at-cap season pass must post zero PassSales into the ledger even with a positive day-pass price";
        }

        // 2. One slot below cap: exactly one holder issued, one sale recorded, one pass price charged
        // even while active holders visit with a positive day-pass price.
        {
            auto oneSlot = Scene::Create();
            oneSlot->SetRenderingEnabled(false);
            StartEconomyWorld(*oneSlot);
            BuildThreeTierResort(*oneSlot);
            ASSERT_GT(E::EffectivePassPrice(*oneSlot, "kestrel.pass.day_pass"), 0);
            E::Ensure(*oneSlot).ActiveSeasonPassHolders = kHolderCap - 1;
            const Ledger::Money seasonPrice = E::EffectivePassPrice(*oneSlot, "kestrel.pass.season_pass");
            ASSERT_GT(seasonPrice, 0);
            const CalendarDate d = Calendar::DateOf(Clock::Now(*oneSlot), Clock::ConfigOf(*Clock::Find(*oneSlot)));
            const Ledger::Money passSalesBefore =
                Ledger::MonthSummary(*Ledger::Find(*oneSlot), C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales);

            const u64 dayStart = Clock::Now(*oneSlot) - Clock::Now(*oneSlot) % kSecondsPerDay;
            RunUntil(*oneSlot, dayStart + 9 * kHour);

            const auto* econ = E::Find(*oneSlot);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->ActiveSeasonPassHolders, kHolderCap);
            EXPECT_GT(econ->SeasonPassVisitorsToday, 0u) << "Active holders must visit so zero-charge behavior is actually exercised";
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
            const Ledger::Money passSalesAfter =
                Ledger::MonthSummary(*Ledger::Find(*oneSlot), C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales);
            EXPECT_EQ(passSalesAfter - passSalesBefore, seasonPrice)
                << "One remaining season-pass slot must post exactly one season-pass fee into the ledger";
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

    TEST_F(KestrelEconomy, LargeReferencePriceUsesFullRelativeDiscountWithoutTruncation)
    {
        auto runFreeDayWithReferencePrice = [](i64 referencePriceWhole, std::string_view dirTag, u64& outVisitors)
        {
            const ScopedSyntheticProject restore;
            const std::filesystem::path dir = FreshTempDir(dirTag);
            LoadSyntheticProject(dir);

            const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
            YAML::Node doc = YAML::LoadFile(economyPath.string());
            for (YAML::Node def : doc["Definitions"])
            {
                const std::string id = def["Id"].as<std::string>();
                if (id == "kestrel.pass.day_pass")
                {
                    def["DefaultPrice"] = 0;
                    def["ReferencePrice"] = referencePriceWhole;
                    def["ElasticityBasisPoints"] = 1600;
                }
                else if (id == "kestrel.economy.slice_1950s")
                {
                    def["BaseDailyCandidates"] = 400;
                    def["SeasonPassCandidates"] = 0;
                    def["DailyNoisePoints"] = 0;
                    def["BaseVisitUtility"] = 0;
                    def["NoVisitUtility"] = 12;
                    def["MatchedTerrainUtility"] = 0;
                    def["CapacityUtilityMax"] = 0;
                    def["WeekdayDemandBp"] = 10000;
                    def["PeakSeasonDemandBp"] = 10000;
                }
            }
            WriteTextFile(economyPath, YAML::Dump(doc));
            ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world);
            BuildThreeTierResort(*world);
            const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, dayStart + 15 * kHour);
            const auto* econ = E::Find(*world);
            ASSERT_NE(econ, nullptr);
            outVisitors = econ->VisitingToday;
        };

        u64 modestRefVisitors = 0;
        u64 hugeRefVisitors = 0;
        ASSERT_NO_FATAL_FAILURE(runFreeDayWithReferencePrice(500, "EconomyRefModest", modestRefVisitors));
        ASSERT_NO_FATAL_FAILURE(runFreeDayWithReferencePrice(20'000'000, "EconomyRefHuge", hugeRefVisitors));

        EXPECT_GT(modestRefVisitors, 0u);
        EXPECT_EQ(hugeRefVisitors, modestRefVisitors)
            << "A 100% discount off ReferencePrice: 20000000 must add the same +16 utility points as off ReferencePrice: 500";
        EXPECT_EQ(E::PriceUtilityDelta(0, 2'000'000'000, 1'600), 16);
        EXPECT_EQ(E::PriceUtilityDelta(2'000'000'000, 2'000'000'000, 1'600), 0);
        EXPECT_EQ(E::PriceUtilityDelta(50'000'000'000'000, 100'000'000'000'000, 1'600), 8);
        EXPECT_EQ(E::PriceUtilityDelta(100'000'000, 100, 100'000), -200);
    }

    TEST_F(KestrelEconomy, DemandUsesGuestsTierMappingSoCapableBeginnersSkiRankTwoWhileLowerSkillsStayExcluded)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyBeginnerTierTwo");
        LoadSyntheticProject(dir);

        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 600;
                def["SeasonPassCandidates"] = 0;
                def["BeginnerSharePercent"] = 100;
                def["IntermediateSharePercent"] = 0;
                def["DailyNoisePoints"] = 0;
                def["WeekdayDemandBp"] = 10000;
                def["PeakSeasonDemandBp"] = 10000;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        auto world = Scene::Create();
        world->SetRenderingEnabled(false);
        StartEconomyWorld(*world);

        // Single lift serving a rank-2 (red) return piste only — no rank-1 (blue) terrain.
        std::map<N::Id, N::Point> points;
        AddNode(*world, points, kHome, 0, 0, N::NodeKind::Access);
        AddNode(*world, points, 10, 10'000, 10'000, N::NodeKind::LiftStation);
        AddNode(*world, points, 11, 10'000, 90'000, N::NodeKind::LiftStation);
        const auto liftObj = BuildAndOpenLiftRecord(*world, 0, "kestrel.lift.t_bar", 220);
        ASSERT_TRUE(liftObj.has_value());
        Apply(*world, N::kEditLift, N::Link{ 501, 10, 11, 220, 200, *liftObj });
        AddRun(*world, points, 601, kHome, 10, 45, 2);
        AddRun(*world, points, 602, 10, kHome, 45, 2);
        AddRun(*world, points, 612, 11, 10, 200, 2);
        Apply(*world, L::kRegisterCommand, L::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.t_bar"), *liftObj, 220, 0 });

        const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
        RunUntil(*world, dayStart + 12 * kHour);

        const auto* econ = E::Find(*world);
        const auto* guests = G::Find(*world);
        ASSERT_NE(econ, nullptr);
        ASSERT_NE(guests, nullptr);
        EXPECT_GT(econ->VisitingToday, 0u)
            << "Beginners with skill 250..299 map to tier 2 under Guests::TierOf and must generate demand on a rank-2 hill";
        EXPECT_GT(econ->ChoseNotToVisitToday, 0u)
            << "Beginners with skill 0..249 map to tier 1 and must remain excluded";
        for (const G::Guest& guest : guests->Present)
        {
            EXPECT_GE(guest.Skill, 250u) << "Beginners below the rank-2 skill threshold must stay excluded";
            EXPECT_LT(guest.Skill, G::Tuning::kSkillBands[1]) << "100% beginner mix must not generate intermediate or expert guests";
            EXPECT_EQ(G::TierOf(guest.Skill), 2u);
        }
    }

    TEST_F(KestrelEconomy, OfferFeasibilityIncludesSkiTravelToLiftAndAdmissionTimeBeforeClose)
    {
        auto buildSingleLiftHill = [&](Scene& scene, u32 connectorTravelSeconds)
        {
            StartEconomyWorld(scene, { .LiftsOpenMinute = 8 * 60 + 30, .LiftsCloseMinute = 9 * 60 + 30 });
            std::map<N::Id, N::Point> points;
            AddNode(scene, points, kHome, 0, 0, N::NodeKind::Access);
            AddNode(scene, points, 10, 10'000, 10'000, N::NodeKind::LiftStation);
            AddNode(scene, points, 11, 10'000, 90'000, N::NodeKind::LiftStation);
            const auto liftObj = BuildAndOpenLiftRecord(scene, 0, "kestrel.lift.t_bar", 220);
            ASSERT_TRUE(liftObj.has_value());
            Apply(scene, N::kEditLift, N::Link{ 501, 10, 11, 220, 200, *liftObj });
            AddRun(scene, points, 601, kHome, 10, connectorTravelSeconds, 1);
            AddRun(scene, points, 602, 10, kHome, 45, 1);
            AddRun(scene, points, 611, 11, 10, 180, 1);
            Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.t_bar"), *liftObj, 220, 0 });
        };

        // 1. Connector takes 4 000 s (> 3 600 s open window): no guest can reach the lift before 09:30 close.
        {
            auto tooFar = Scene::Create();
            tooFar->SetRenderingEnabled(false);
            ASSERT_NO_FATAL_FAILURE(buildSingleLiftHill(*tooFar, 4'000));
            const u64 dayStart = Clock::Now(*tooFar) - Clock::Now(*tooFar) % kSecondsPerDay;
            RunUntil(*tooFar, dayStart + 10 * kHour);

            const auto* econ = E::Find(*tooFar);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->VisitingToday, 0u)
                << "A lift beyond a connector longer than the remaining open time must not admit and charge visitors";
            const CalendarDate d = Calendar::DateOf(Clock::Now(*tooFar), Clock::ConfigOf(*Clock::Find(*tooFar)));
            EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*tooFar), C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales), 0);
        }

        // 2. Connector takes 600 s (fits well before 09:30 close): visitors are admitted and ride the lift.
        {
            auto fits = Scene::Create();
            fits->SetRenderingEnabled(false);
            ASSERT_NO_FATAL_FAILURE(buildSingleLiftHill(*fits, 600));
            const u64 dayStart = Clock::Now(*fits) - Clock::Now(*fits) % kSecondsPerDay;
            // Check at 09:24 (after the last feasible arrival has already closed and before top-of-lift
            // riders run out of time for a second lap) that zero admitted guests bounced home immediately.
            RunUntil(*fits, dayStart + 9 * kHour + 24 * 60);
            const auto* econMid = E::Find(*fits);
            const auto* guestsMid = G::Find(*fits);
            ASSERT_NE(econMid, nullptr);
            ASSERT_NE(guestsMid, nullptr);
            EXPECT_GT(econMid->VisitingToday, 0u);
            EXPECT_EQ(guestsMid->LeftToday[static_cast<u32>(G::Departure::NoTerrain)], 0u)
                << "Guests admitted within the feasible window must reach the lift rather than immediately leaving with NoTerrain";

            RunUntil(*fits, dayStart + 10 * kHour);
            const auto* econ = E::Find(*fits);
            const auto* guests = G::Find(*fits);
            ASSERT_NE(econ, nullptr);
            ASSERT_NE(guests, nullptr);
            EXPECT_GE(guests->RidesToday, econ->VisitingToday)
                << "Every visitor admitted within the feasible window must reach and ride the lift before closing";
        }
    }

    TEST_F(KestrelEconomy, SmallPoolCarriesFractionalVisitCreditAcrossDaysAndKeepsZeroShareNonVisitors)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyVisitCreditCarry");
        LoadSyntheticProject(dir);

        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            const std::string id = def["Id"].as<std::string>();
            if (id == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 1;
                def["SeasonPassCandidates"] = 0;
                def["DailyNoisePoints"] = 0;
                def["NoVisitUtility"] = 18;
                def["BaseVisitUtility"] = 18;
                def["MatchedTerrainUtility"] = 0;
                def["CapacityUtilityMax"] = 0;
                def["ReturnRateBasisPoints"] = 0;
                def["SeasonPassDailyVisitBasisPoints"] = 10000;
                def["WeekdayDemandBp"] = 10000;
                def["FridayDemandBp"] = 10000;
                def["SaturdayDemandBp"] = 10000;
                def["SundayDemandBp"] = 10000;
                def["EarlySeasonDemandBp"] = 10000;
                def["PeakSeasonDemandBp"] = 10000;
                def["SpringSeasonDemandBp"] = 10000;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        // 1. Open resort with 1 regional candidate/day and 1 holder/day at 50% (5000 bp) share:
        // fractional visit credit must carry across ordinary days and produce visits.
        {
            auto open = Scene::Create();
            open->SetRenderingEnabled(false);
            StartEconomyWorld(*open);
            BuildThreeTierResort(*open);
            E::Ensure(*open).ActiveSeasonPassHolders = 1;

            const u64 day0 = Clock::Now(*open) - Clock::Now(*open) % kSecondsPerDay;
            u64 totalRegionalVisits = 0;
            u64 totalHolderVisits = 0;
            for (u64 day = 0; day < 4; ++day)
            {
                RunUntil(*open, day0 + day * kSecondsPerDay + 15 * kHour);
                const auto* econ = E::Find(*open);
                ASSERT_NE(econ, nullptr);
                EXPECT_EQ(econ->CandidatesToday, 2u) << "Both the single regional candidate and single holder must be evaluated each day";
                totalHolderVisits += econ->SeasonPassVisitorsToday;
                totalRegionalVisits += (econ->VisitingToday - econ->SeasonPassVisitorsToday);
            }
            EXPECT_GT(totalRegionalVisits, 0u) << "Regional fractional visit credit must carry across days";
            EXPECT_GT(totalHolderVisits, 0u) << "Holder fractional visit credit must carry across days";
        }

        // 2. Zero-share closed resort: even with existing fractional VisitCredit, zero candidates visit.
        {
            auto closed = Scene::Create();
            closed->SetRenderingEnabled(false);
            StartEconomyWorld(*closed);
            E::Ensure(*closed).VisitCredit = { 5'000, 5'000, 5'000 };

            const u64 day0 = Clock::Now(*closed) - Clock::Now(*closed) % kSecondsPerDay;
            RunUntil(*closed, day0 + 15 * kHour);
            const auto* econ = E::Find(*closed);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->CandidatesToday, 1u);
            EXPECT_EQ(econ->VisitingToday, 0u);
            EXPECT_EQ(econ->ChoseNotToVisitToday, 1u);
        }
    }

    TEST_F(KestrelEconomy, CandidateApportionmentConservesSmallPoolsAndSkipsZeroShareBands)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyApportionment");
        LoadSyntheticProject(dir);

        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 1;
                def["SeasonPassCandidates"] = 0;
                def["BeginnerSharePercent"] = 50;
                def["IntermediateSharePercent"] = 0; // 50 / 0 / 50 split!
                def["DailyNoisePoints"] = 0;
                def["NoVisitUtility"] = 0;
                def["BaseVisitUtility"] = 130;
                def["ReturnDailyVisitBasisPoints"] = 10000;
                def["SeasonPassDailyVisitBasisPoints"] = 10000;
                def["WeekdayDemandBp"] = 10000;
                def["PeakSeasonDemandBp"] = 10000;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        auto world = Scene::Create();
        world->SetRenderingEnabled(false);
        StartEconomyWorld(*world);
        BuildThreeTierResort(*world);
        Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 0 });
        auto& econState = E::Ensure(*world);
        econState.ReturningPool = 1;
        econState.ActiveSeasonPassHolders = 1;

        const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
        RunUntil(*world, dayStart + 15 * kHour);

        const auto* econ = E::Find(*world);
        const auto* guests = G::Find(*world);
        ASSERT_NE(econ, nullptr);
        ASSERT_NE(guests, nullptr);
        EXPECT_EQ(econ->CandidatesToday, 3u)
            << "Apportionment must conserve the lone regional, returning, and season-holder candidates";
        EXPECT_EQ(econ->VisitingToday, 3u);
        for (const G::Guest& guest : guests->Present)
        {
            const bool isIntermediateBand = guest.Skill >= G::Tuning::kSkillBands[1] && guest.Skill < G::Tuning::kSkillBands[2];
            EXPECT_FALSE(isIntermediateBand)
                << "A 50/0/50 ability mix must never assign a lone candidate to the 0%-share intermediate band";
        }
    }

    TEST_F(KestrelEconomy, SatisfiedSeasonPassVisitorsDoNotBecomePaidDayPassReturners)
    {
        StartEconomyWorld(*m_Scene);
        BuildThreeTierResort(*m_Scene, true, true, true, /*includeHut=*/true);

        // Price both day and season passes prohibitively high so Day 1 has zero day-pass arrivals and zero
        // new season-pass purchases; only pre-existing season-pass holders ski today.
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), E::kMaxPassPrice });
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), E::kMaxPassPrice });
        E::Ensure(*m_Scene).ActiveSeasonPassHolders = 250;

        const u64 day1Start = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, day1Start + 15 * kHour);
        ASSERT_GT(E::Find(*m_Scene)->SeasonPassVisitorsToday, 0u);
        ASSERT_EQ(E::Find(*m_Scene)->VisitingToday, E::Find(*m_Scene)->SeasonPassVisitorsToday);

        // Cross midnight into Day 2: satisfied season-pass holders must NOT enter ReturningPool.
        RunUntil(*m_Scene, day1Start + kSecondsPerDay + 60);
        EXPECT_EQ(E::Find(*m_Scene)->ReturningPool, 0u)
            << "Satisfied season-pass visitors must not be harvested into the paid day-pass ReturningPool";

        // Even if day passes are reasonably priced on Day 2, no paid returning visitors come from Day 1's holders.
        RunUntil(*m_Scene, day1Start + kSecondsPerDay + 15 * kHour);
        EXPECT_EQ(E::Find(*m_Scene)->ReturningVisitorsToday, 0u);
        EXPECT_GT(E::Find(*m_Scene)->SeasonPassVisitorsToday, 0u);
        const CalendarDate d = Calendar::DateOf(Clock::Now(*m_Scene), Clock::ConfigOf(*Clock::Find(*m_Scene)));
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, { d.Year, d.Month }).Flow(Ledger::Account::PassSales), 0);
    }

    TEST_F(KestrelEconomy, SetPassPriceAlignsGuestsDayPassPriceViewBeforeFirstArrivalAndRespectsManualSources)
    {
        // 1. Before any guest component exists, SetPassPrice on the primary day pass aligns both views.
        StartEconomyWorld(*m_Scene);
        ASSERT_EQ(G::Find(*m_Scene), nullptr);

        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 900 });
        RunFrames(1);

        const auto& views = m_Scene->GetGameState().Views;
        const auto guestPrices = views.GetColumn<i64>(G::kView, "DayPassPrice");
        ASSERT_EQ(guestPrices.size(), 1u);
        EXPECT_EQ(guestPrices[0], 900)
            << "Kestrel.Guests.DayPassPrice must reflect the economy's primary day pass before any guest arrives";

        // 2. When manual arrival sources are active, SetPassPrice must not overwrite the manual guest price.
        auto manualWorld = Scene::Create();
        manualWorld->SetRenderingEnabled(false);
        StartEconomyWorld(*manualWorld);
        BuildThreeTierResort(*manualWorld);

        Apply(*manualWorld, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, 40, 35, 40 });
        Apply(*manualWorld, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ 1'200 });
        Apply(*manualWorld, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 700 });
        manualWorld->OnUpdateRuntime(Timestep{ 0.0f });

        EXPECT_EQ(E::EffectivePassPrice(*manualWorld, "kestrel.pass.day_pass"), 700);
        ASSERT_NE(G::Find(*manualWorld), nullptr);
        EXPECT_EQ(G::Find(*manualWorld)->DayPassPrice, 1'200);
        const auto manualPrices = manualWorld->GetGameState().Views.GetColumn<i64>(G::kView, "DayPassPrice");
        ASSERT_EQ(manualPrices.size(), 1u);
        EXPECT_EQ(manualPrices[0], 1'200);
    }

    TEST_F(KestrelEconomy, StandardLoanValidationUsesLiveRecoveryConditionAfterRevenueRestoresSolvency)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 404, .ResearchLifts = false });
        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));

        // Enter Restructuring at Month 1 close (Cash = -300 000, TotalEquity = -300 000).
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 400'000)));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 6, 1, 0, cfg));
        ASSERT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Restructuring);

        // Still insolvent -> standard loan remains frozen.
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                      "frozen while the resort is in restructuring");

        // Pass revenue restores Cash >= 0 and TotalEquity >= 0 directly in the ledger without reapplying Soft mode.
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 6 },
                                                 Ledger::RevenueCategory::PassSales, 500'000)));
        Apply(*m_Scene, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
        EXPECT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Healthy);

        // Negative control: with an overdue loan in Restructuring, even positive cash/equity must keep the freeze.
        auto overdueWorld = Scene::Create();
        overdueWorld->SetRenderingEnabled(false);
        StartEconomyWorld(*overdueWorld, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 405, .ResearchLifts = false });
        Apply(*overdueWorld, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*overdueWorld), C::kBook, { 1958, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 400'000)));
        RunUntil(*overdueWorld, Calendar::SecondsOf(1961, 6, 1, 0, cfg));
        ASSERT_EQ(E::Find(*overdueWorld)->Stage, E::DistressStage::Restructuring);
        ASSERT_EQ(E::Find(*overdueWorld)->Loans.Num(), 1);
        ASSERT_GE(E::Find(*overdueWorld)->Loans[0].MonthsElapsed, E::Find(*overdueWorld)->Loans[0].TermMonths);

        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*overdueWorld), C::kBook, { 1961, 6 },
                                                 Ledger::RevenueCategory::PassSales, 1'000'000)));
        ExpectRefused(*overdueWorld, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                      "frozen while the resort is in restructuring");
    }

    TEST_F(KestrelEconomy, DemandDrivenDayPassRevenueCannotSpillIntoNextMonthAfterRefusedPosting)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 1, .StartDay = 31, .OpeningCapitalWhole = 100'000, .Seed = 505 });
        BuildThreeTierResort(*m_Scene);
        // Make season pass free so only demand-driven day-pass revenue competes for January's Cash debit headroom.
        Apply(*m_Scene, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 0 });
        const Ledger::Money dayPrice = E::EffectivePassPrice(*m_Scene, "kestrel.pass.day_pass");
        ASSERT_GT(dayPrice, 0);

        const Ledger::LedgerMonth jan{ 1958, 1 };
        const Ledger::LedgerMonth feb{ 1958, 2 };
        auto& ledger = Ledger::Ensure(*m_Scene);
        constexpr Ledger::Money kBig = 4'600'000'000'000'000'000;
        const Ledger::Money existingDebits = Ledger::MonthSummary(ledger, C::kBook, jan).Debits[static_cast<sizet>(Ledger::Account::Cash)];
        // Leave exact headroom for 2 day passes (2 * dayPrice + 100), so further paid admissions overflow January.
        const Ledger::Money headroom = 2 * dayPrice + 100;
        const Ledger::Money extra = std::numeric_limits<Ledger::Money>::max() - existingDebits - 2 * kBig - headroom;
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(ledger, C::kBook, jan, Ledger::RevenueCategory::Lodging, kBig)));
        ASSERT_TRUE(Posted(Ledger::RecordExpense(ledger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, kBig)));
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(ledger, C::kBook, jan, Ledger::RevenueCategory::Lodging, kBig)));
        ASSERT_TRUE(Posted(Ledger::RecordExpense(ledger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, kBig)));
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(ledger, C::kBook, jan, Ledger::RevenueCategory::Lodging, extra)));
        ASSERT_TRUE(Posted(Ledger::RecordExpense(ledger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, extra)));
        const Ledger::Money janPassSalesBefore = Ledger::MonthSummary(ledger, C::kBook, jan).Flow(Ledger::Account::PassSales);

        const u64 jan31Start = Clock::Now(*m_Scene) - Clock::Now(*m_Scene) % kSecondsPerDay;
        RunUntil(*m_Scene, jan31Start + 14 * kHour);
        const auto* guestsJan = G::Find(*m_Scene);
        ASSERT_NE(guestsJan, nullptr);
        EXPECT_EQ(guestsJan->UnpostedRevenue, 0)
            << "Demand-driven paid admissions must not leave undated UnpostedRevenue when January's posting is refused";
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, jan).Flow(Ledger::Account::PassSales) - janPassSalesBefore,
                  2 * dayPrice)
            << "Only the 2 paid admissions that fit in January's ledger may commit into January";

        // Cross into February 00:05 (before February's lifts open): zero January day-pass revenue may spill into February.
        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 2, 1, 5 * 60, cfg));
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, feb).Flow(Ledger::Account::PassSales), 0)
            << "Refused January day-pass revenue must never be posted into February";
    }

    TEST_F(KestrelEconomy, MonthCloseEvaluatesDistressAfterClosingDepreciation)
    {
        auto runCloseWithMonthlyDepreciation = [&](Ledger::Money monthlyDepreciation, bool expectRecovery)
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 606, .ResearchLifts = false });
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            // Draw a 100 000 non-overdue loan (5% -> 416 interest in May, 417 in June), then trigger Restructuring at May close.
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 5 },
                                                     Ledger::ExpenseCategory::Maintenance, 450'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 6, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);

            // Capitalize an asset awaiting opening and place it in service in June so June's close
            // posts exactly `monthlyDepreciation` of closing depreciation.
            auto& ledger = Ledger::Ensure(*world);
            const auto assetId = Ledger::AllocateAssetId(ledger);
            ASSERT_TRUE(assetId.has_value());
            ASSERT_TRUE(Posted(Ledger::Capitalize(ledger, C::kBook, { 1958, 6 }, *assetId, monthlyDepreciation * 12,
                                                  Ledger::DepreciationPolicy{ Ledger::DepreciationMethod::StraightLine, 0, 12, 0, 0 },
                                                  Ledger::AssetService::AwaitingOpening)));
            ASSERT_TRUE(Posted(Ledger::PlaceInService(ledger, C::kBook, { 1958, 6 }, *assetId)));

            // Post exact June revenue so that AFTER June's loan interest (417) but BEFORE closing depreciation,
            // TotalEquity == +1 000 and Cash >= 10 000.
            const Ledger::BalanceSheet beforeRevenue = Ledger::GetBalanceSheet(*Ledger::FindBook(ledger, C::kBook));
            const Ledger::Money targetEquityBeforeDep = 1'000;
            const Ledger::Money juneInterest = 417;
            const Ledger::Money neededRevenue = targetEquityBeforeDep + juneInterest - beforeRevenue.TotalEquity;
            ASSERT_GT(neededRevenue, 0);
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(ledger, C::kBook, { 1958, 6 },
                                                     Ledger::RevenueCategory::PassSales, neededRevenue)));

            // Close June 1958.
            RunUntil(*world, Calendar::SecondsOf(1958, 7, 1, 0, cfg));
            const Ledger::BalanceSheet afterClose = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook));
            EXPECT_EQ(afterClose.TotalEquity, targetEquityBeforeDep - monthlyDepreciation);

            if (expectRecovery)
            {
                EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Healthy);
                Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
            }
            else
            {
                EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring)
                    << "Closing depreciation that drives equity negative must keep the resort in Restructuring";
                ExpectRefused(*world, E::kDrawLoanCommand,
                              E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                              "frozen while the resort is in restructuring");
            }
        };

        // 2 000 depreciation drops equity from +1 000 to -1 000 -> must stay in Restructuring.
        ASSERT_NO_FATAL_FAILURE(runCloseWithMonthlyDepreciation(2'000, /*expectRecovery=*/false));
        // 500 depreciation leaves equity at +500 >= 0 -> valid recovery to Healthy.
        ASSERT_NO_FATAL_FAILURE(runCloseWithMonthlyDepreciation(500, /*expectRecovery=*/true));
    }

    TEST_F(KestrelEconomy, SeasonPassSalePostsBeforeIssuingPassesAndNeverBlocksMonthClose)
    {
        constexpr Ledger::Money kBig = 4'600'000'000'000'000'000;
        const auto saturateJanHeadroom = [](KestrelLedgerComponent& targetLedger, const Ledger::LedgerMonth& jan, Ledger::Money headroom)
        {
            const Ledger::Money existingDebits =
                Ledger::MonthSummary(targetLedger, C::kBook, jan).Debits[static_cast<sizet>(Ledger::Account::Cash)];
            const Ledger::Money extra = std::numeric_limits<Ledger::Money>::max() - existingDebits - 2 * kBig - headroom;
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(targetLedger, C::kBook, jan, Ledger::RevenueCategory::Lodging, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordExpense(targetLedger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(targetLedger, C::kBook, jan, Ledger::RevenueCategory::Lodging, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordExpense(targetLedger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, kBig)));
            ASSERT_TRUE(Posted(Ledger::RecordRevenue(targetLedger, C::kBook, jan, Ledger::RevenueCategory::Lodging, extra)));
            ASSERT_TRUE(Posted(Ledger::RecordExpense(targetLedger, C::kBook, jan, Ledger::ExpenseCategory::Maintenance, extra)));
        };

        const Ledger::LedgerMonth jan{ 1958, 1 };
        const Ledger::LedgerMonth feb{ 1958, 2 };

        // 1. Zero season-pass headroom (500 minor units < 6 000 season pass price):
        // zero holders committed, zero sales counters recorded, zero UnpostedSeasonRevenue, and January closes cleanly.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 31, .OpeningCapitalWhole = 100'000, .Seed = 701 });
            BuildThreeTierResort(*world);
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 0 });
            const Ledger::Money janPassSalesBefore = Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, jan).Flow(Ledger::Account::PassSales);
            ASSERT_NO_FATAL_FAILURE(saturateJanHeadroom(Ledger::Ensure(*world), jan, 500));

            const u64 jan31Start = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, jan31Start + 14 * kHour);
            const auto* econ = E::Find(*world);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->ActiveSeasonPassHolders, 0u) << "Refused season-pass posting must not issue holders";
            EXPECT_EQ(econ->UnpostedSeasonRevenue, 0) << "Refused season-pass sale must not queue unpostable revenue";
            for (const auto& pass : econ->Passes)
            {
                if (pass.ProductId.ToView() == "kestrel.pass.season_pass")
                {
                    EXPECT_EQ(pass.SoldToday, 0u);
                    EXPECT_EQ(pass.RevenueToday, 0);
                }
            }
            EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, jan).Flow(Ledger::Account::PassSales) - janPassSalesBefore, 0);

            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));
            RunUntil(*world, Calendar::SecondsOf(1958, 2, 1, 5 * 60, cfg));
            EXPECT_EQ(Ledger::FindBook(*Ledger::Find(*world), C::kBook)->ClosedThrough, jan.ToIndex());
            EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, feb).Flow(Ledger::Account::PassSales), 0);
        }

        // 2. Partial headroom (fits exactly 2 season passes):
        // commits exactly 2 holders, 2 SoldToday, 2 * seasonPrice RevenueToday and PassSales, and closes January cleanly.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 31, .OpeningCapitalWhole = 100'000, .Seed = 702 });
            BuildThreeTierResort(*world);
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 0 });
            const Ledger::Money seasonPrice = E::EffectivePassPrice(*world, "kestrel.pass.season_pass");
            ASSERT_GT(seasonPrice, 0);
            const Ledger::Money janPassSalesBefore = Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, jan).Flow(Ledger::Account::PassSales);
            ASSERT_NO_FATAL_FAILURE(saturateJanHeadroom(Ledger::Ensure(*world), jan, 2 * seasonPrice + 100));

            const u64 jan31Start = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, jan31Start + 14 * kHour);
            const auto* econ = E::Find(*world);
            ASSERT_NE(econ, nullptr);
            EXPECT_EQ(econ->ActiveSeasonPassHolders, 2u) << "Only the 2 season passes accepted by the ledger may be issued";
            EXPECT_EQ(econ->UnpostedSeasonRevenue, 0);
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
            EXPECT_EQ(seasonSold, 2u);
            EXPECT_EQ(seasonRev, 2 * seasonPrice);
            EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, jan).Flow(Ledger::Account::PassSales) - janPassSalesBefore,
                      2 * seasonPrice);

            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));
            RunUntil(*world, Calendar::SecondsOf(1958, 2, 1, 5 * 60, cfg));
            EXPECT_EQ(Ledger::FindBook(*Ledger::Find(*world), C::kBook)->ClosedThrough, jan.ToIndex());
            EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, feb).Flow(Ledger::Account::PassSales), 0);
        }

        // 3. Free season passes still commit without a ledger posting even with zero debit headroom.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 31, .OpeningCapitalWhole = 100'000, .Seed = 703 });
            BuildThreeTierResort(*world);
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 0 });
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 0 });
            ASSERT_NO_FATAL_FAILURE(saturateJanHeadroom(Ledger::Ensure(*world), jan, 0));

            const u64 jan31Start = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, jan31Start + 14 * kHour);
            EXPECT_GT(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            EXPECT_EQ(E::Find(*world)->UnpostedSeasonRevenue, 0);
        }
    }

    TEST_F(KestrelEconomy, SingleSeasonPassHolderCarriesParticipationRemainderAcrossDaysSavesAndClearsOnSeasonClose)
    {
        auto loadModel = [&](u32 visitBp, std::string_view dirTag)
        {
            const std::filesystem::path dir = FreshTempDir(dirTag);
            LoadSyntheticProject(dir);
            const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
            YAML::Node doc = YAML::LoadFile(economyPath.string());
            for (YAML::Node def : doc["Definitions"])
            {
                if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
                {
                    def["BaseDailyCandidates"] = 0;
                    def["SeasonPassCandidates"] = 0;
                    def["DailyNoisePoints"] = 0;
                    def["NoVisitUtility"] = 0;
                    def["BaseVisitUtility"] = 130;
                    def["MatchedTerrainUtility"] = 0;
                    def["CapacityUtilityMax"] = 0;
                    def["ReturnRateBasisPoints"] = 0;
                    def["SeasonPassDailyVisitBasisPoints"] = visitBp;
                    def["WeekdayDemandBp"] = 10000;
                    def["FridayDemandBp"] = 10000;
                    def["SaturdayDemandBp"] = 10000;
                    def["SundayDemandBp"] = 10000;
                    def["EarlySeasonDemandBp"] = 10000;
                    def["PeakSeasonDemandBp"] = 10000;
                    def["SpringSeasonDemandBp"] = 10000;
                }
            }
            WriteTextFile(economyPath, YAML::Dump(doc));
            ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();
        };

        // 1. Shipped 1 200 bp rate with 1 holder: carries remainder across days (hits 10 800 on day 9),
        // and a mid-season save/restore preserves the exact visit day and final digest.
        {
            const ScopedSyntheticProject restore;
            ASSERT_NO_FATAL_FAILURE(loadModel(1'200, "EconomyHolderParticipationCarry"));

            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 710 });
            BuildThreeTierResort(*world);
            E::Ensure(*world).ActiveSeasonPassHolders = 1;

            const u64 day0 = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            std::vector<u8> midSave;
            u64 totalVisits = 0;
            for (u64 day = 0; day < 10; ++day)
            {
                RunUntil(*world, day0 + day * kSecondsPerDay + 15 * kHour);
                totalVisits += E::Find(*world)->SeasonPassVisitorsToday;
                if (day == 4)
                    midSave = SaveGameSerializer::CaptureSceneState(*world);
            }
            EXPECT_EQ(totalVisits, 1u)
                << "A lone holder at 1 200 bp must accumulate fractional participation and visit on day 9";
            ASSERT_FALSE(midSave.empty());
            const GameStateDigest uninterrupted = StateDigest::Compute(*world);

            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, midSave));
            u64 restoredVisits = 0;
            for (u64 day = 5; day < 10; ++day)
            {
                RunUntil(*restored, day0 + day * kSecondsPerDay + 15 * kHour);
                restoredVisits += E::Find(*restored)->SeasonPassVisitorsToday;
            }
            EXPECT_EQ(restoredVisits, 1u) << "Restored mid-season save must preserve carried holder participation remainder";
            EXPECT_EQ(StateDigest::Compute(*restored), uninterrupted);

            // 2. SkiSeasonClose clears the remainder so a fresh holder next season starts clean (no visit on day 1).
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));
            RunUntil(*world, Calendar::SecondsOf(1958, 4, 14, 23 * 3'600, cfg));
            ASSERT_EQ(E::Find(*world)->ActiveSeasonPassHolders, 1u);
            ASSERT_GT(E::Find(*world)->SeasonHolderParticipationCredit, 0u)
                << "Choose a stop point before SkiSeasonClose with a nonzero carried participation remainder";

            RunUntil(*world, Calendar::SecondsOf(1958, 4, 15, 1 * 3'600, cfg));
            EXPECT_EQ(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            EXPECT_EQ(E::Find(*world)->SeasonHolderParticipationCredit, 0u)
                << "SkiSeasonClose must clear carried holder participation remainder";

            RunUntil(*world, Calendar::SecondsOf(1958, 12, 15, 7 * 3'600, cfg));
            ASSERT_EQ(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            E::Ensure(*world).ActiveSeasonPassHolders = 1;
            const u64 dec15Start = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, dec15Start + 15 * kHour);
            EXPECT_EQ(E::Find(*world)->SeasonPassVisitorsToday, 0u)
                << "Fresh next-season holder must not inherit prior season's participation credit";
            EXPECT_EQ(E::Find(*world)->SeasonHolderParticipationCredit, 1'200u);
        }

        // 3. Configured rate of 0 bp always yields zero candidates and zero visits.
        {
            const ScopedSyntheticProject restore;
            ASSERT_NO_FATAL_FAILURE(loadModel(0, "EconomyHolderParticipationZero"));

            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 711 });
            BuildThreeTierResort(*world);
            E::Ensure(*world).ActiveSeasonPassHolders = 10;

            const u64 day0 = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            u64 totalCandidates = 0;
            for (u64 day = 0; day < 10; ++day)
            {
                RunUntil(*world, day0 + day * kSecondsPerDay + 15 * kHour);
                totalCandidates += E::Find(*world)->CandidatesToday;
            }
            EXPECT_EQ(totalCandidates, 0u) << "Zero SeasonPassDailyVisitBasisPoints must produce zero holder candidates";
        }
    }

    TEST_F(KestrelEconomy, TierAllocationCreditRotatesSingleCandidateAcrossTiersForAllThreePools)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyTierRotation");
        LoadSyntheticProject(dir);

        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 1;
                def["SeasonPassCandidates"] = 0;
                def["BeginnerSharePercent"] = 100;
                def["IntermediateSharePercent"] = 0; // TierWeightsFromBandShares => {5, 1, 0}
                def["DailyNoisePoints"] = 0;
                def["NoVisitUtility"] = 0;
                def["BaseVisitUtility"] = 130;
                def["MatchedTerrainUtility"] = 0;
                def["CapacityUtilityMax"] = 0;
                def["ReturnRateBasisPoints"] = 0;
                def["ReturnDailyVisitBasisPoints"] = 10000;
                def["SeasonPassDailyVisitBasisPoints"] = 10000;
                def["WeekdayDemandBp"] = 10000;
                def["FridayDemandBp"] = 10000;
                def["SaturdayDemandBp"] = 10000;
                def["SundayDemandBp"] = 10000;
                def["EarlySeasonDemandBp"] = 10000;
                def["PeakSeasonDemandBp"] = 10000;
                def["SpringSeasonDemandBp"] = 10000;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        auto buildSingleRankResort = [&](Scene& scene, u32 rank)
        {
            std::map<N::Id, N::Point> points;
            AddNode(scene, points, kHome, 0, 0, N::NodeKind::Access);
            AddNode(scene, points, 10, 10'000, 10'000, N::NodeKind::LiftStation);
            AddNode(scene, points, 11, 10'000, 90'000, N::NodeKind::LiftStation);
            const auto liftObj = BuildAndOpenLiftRecord(scene, 0, "kestrel.lift.t_bar", 220);
            ASSERT_TRUE(liftObj.has_value());
            Apply(scene, N::kEditLift, N::Link{ 501, 10, 11, 220, 200, *liftObj });
            AddRun(scene, points, 601, kHome, 10, 45, rank);
            AddRun(scene, points, 602, 10, kHome, 45, rank);
            AddRun(scene, points, 612, 11, 10, 200, rank);
            Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.t_bar"), *liftObj, 220, 0 });
        };

        // 1. Rank-2-only resort with 100% beginner mix ({5, 1, 0}): over 6 days, each of the
        // 3 pools (regional, returning, holder) rotates 1 of its 6 single-candidate days into tier 2.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 720 });
            ASSERT_NO_FATAL_FAILURE(buildSingleRankResort(*world, 2));
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 0 });
            E::Ensure(*world).ActiveSeasonPassHolders = 1;

            const u64 day0 = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            u64 totalRegionalVisits = 0;
            u64 totalReturningVisits = 0;
            u64 totalHolderVisits = 0;
            for (u64 day = 0; day < 6; ++day)
            {
                if (day > 0)
                    RunUntil(*world, day0 + day * kSecondsPerDay + 60);
                E::Ensure(*world).ReturningPool = 1;
                RunUntil(*world, day0 + day * kSecondsPerDay + 15 * kHour);

                const auto* econ = E::Find(*world);
                const auto* guests = G::Find(*world);
                ASSERT_NE(econ, nullptr);
                EXPECT_EQ(econ->CandidatesToday, 3u) << "Daily candidate count must stay exact";
                totalReturningVisits += econ->ReturningVisitorsToday;
                totalHolderVisits += econ->SeasonPassVisitorsToday;
                totalRegionalVisits += (econ->VisitingToday - econ->ReturningVisitorsToday - econ->SeasonPassVisitorsToday);
                if (guests)
                {
                    for (const G::Guest& guest : guests->Present)
                    {
                        EXPECT_GE(guest.Skill, 250u);
                        EXPECT_LT(guest.Skill, G::Tuning::kSkillBands[1]);
                        EXPECT_EQ(G::TierOf(guest.Skill), 2u);
                    }
                }
            }
            EXPECT_EQ(totalRegionalVisits, 1u) << "1/6 of beginner regional candidates must rotate into tier 2 over 6 days";
            EXPECT_EQ(totalReturningVisits, 1u) << "1/6 of beginner returning candidates must rotate into tier 2 over 6 days";
            EXPECT_EQ(totalHolderVisits, 1u) << "1/6 of beginner holder candidates must rotate into tier 2 over 6 days";
        }

        // 2. Zero-weight tier (rank-3-only resort with 100% beginner mix) must stay strictly empty.
        {
            auto blackOnly = Scene::Create();
            blackOnly->SetRenderingEnabled(false);
            StartEconomyWorld(*blackOnly, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 721 });
            ASSERT_NO_FATAL_FAILURE(buildSingleRankResort(*blackOnly, 3));
            Apply(*blackOnly, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 0 });
            E::Ensure(*blackOnly).ActiveSeasonPassHolders = 1;

            const u64 day0 = Clock::Now(*blackOnly) - Clock::Now(*blackOnly) % kSecondsPerDay;
            u64 visits = 0;
            for (u64 day = 0; day < 8; ++day)
            {
                if (day > 0)
                    RunUntil(*blackOnly, day0 + day * kSecondsPerDay + 60);
                E::Ensure(*blackOnly).ReturningPool = 1;
                RunUntil(*blackOnly, day0 + day * kSecondsPerDay + 15 * kHour);
                visits += E::Find(*blackOnly)->VisitingToday;
            }
            EXPECT_EQ(visits, 0u) << "Zero-weight tier 3 must never receive candidates under a 100% beginner mix";
        }
    }

    TEST_F(KestrelEconomy, EmergencyCreditRefusedAfterIlliquidResortRecoversWhileInsolventRestructuringStillQualifies)
    {
        StartEconomyWorld(*m_Scene, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 730, .ResearchLifts = false });
        const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*m_Scene));

        // 1. Small May shortfall -> closes into Illiquid (Cash = -50 000, above -200 000 threshold, no overdue loan).
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 150'000)));
        RunUntil(*m_Scene, Calendar::SecondsOf(1958, 6, 1, 0, cfg));
        ASSERT_EQ(E::Find(*m_Scene)->Stage, E::DistressStage::Illiquid);

        // June revenue restores Cash to exact 0 without reapplying Soft -> emergency credit must be refused.
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 6 },
                                                 Ledger::RevenueCategory::PassSales, 50'000)));
        ASSERT_EQ(Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*m_Scene), C::kBook)).Cash, 0);
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 },
                      "only offered when the resort is illiquid or restructuring");
        EXPECT_EQ(E::Find(*m_Scene)->DistressAssistanceUsed, 0);

        // Positive cash also stays ineligible for emergency credit.
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*m_Scene), C::kBook, { 1958, 6 },
                                                 Ledger::RevenueCategory::PassSales, 50'000)));
        ExpectRefused(*m_Scene, E::kDrawLoanCommand,
                      E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 },
                      "only offered when the resort is illiquid or restructuring");

        // 2. Negative control: Restructuring with nonnegative cash, negative equity, and an outstanding loan
        // has NOT satisfied RecoveredFromRestructuring and must still qualify for emergency credit.
        auto restruct = Scene::Create();
        restruct->SetRenderingEnabled(false);
        StartEconomyWorld(*restruct, { .StartYear = 1958, .StartMonth = 5, .StartDay = 1, .OpeningCapitalWhole = 1'000, .Seed = 731, .ResearchLifts = false });
        Apply(*restruct, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 200'000 });
        ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*restruct), C::kBook, { 1958, 5 },
                                                 Ledger::ExpenseCategory::Maintenance, 600'000)));
        RunUntil(*restruct, Calendar::SecondsOf(1958, 6, 1, 0, cfg));
        ASSERT_EQ(E::Find(*restruct)->Stage, E::DistressStage::Restructuring);

        // Bring Cash >= 0 while TotalEquity remains negative (Loans > 0).
        ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*restruct), C::kBook, { 1958, 6 },
                                                 Ledger::RevenueCategory::PassSales, 350'000)));
        const Ledger::BalanceSheet sheet = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*restruct), C::kBook));
        ASSERT_GE(sheet.Cash, 0);
        ASSERT_LT(sheet.TotalEquity, 0);
        ASSERT_GT(sheet.Loans, 0);
        Apply(*restruct, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 });
        EXPECT_EQ(E::Find(*restruct)->DistressAssistanceUsed, 100'000);
    }

    TEST_F(KestrelEconomy, AdmitDemandVisitorsBoundsWorkAndSkipsRngOnceAtCapacity)
    {
        auto makeScene = [](u64 seed)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            StartEconomyWorld(*scene, { .Seed = seed });
            BuildThreeTierResort(*scene);
            return scene;
        };

        auto makeBatch = [](u64 count, u32 maxActive, bool seasonHolder, i64 dayPrice)
        {
            G::DemandArrivalBatch batch;
            batch.AccessNode = kHome;
            batch.Tier = 1;
            batch.BandSharesPercent = { 35, 40, 25 };
            batch.Count = count;
            batch.SeasonPassHolder = seasonHolder;
            batch.DayPassPrice = dayPrice;
            batch.ReferenceDayPrice = 500;
            batch.WindowFrom = 8 * kHour + 30 * 60;
            batch.WindowTo = 8 * kHour + 31 * 60;
            batch.AccountingMonthIndex = Ledger::LedgerMonth{ 1958, 1 }.ToIndex();
            batch.MaxActiveGuests = maxActive;
            return batch;
        };

        // 1. Already at capacity: declines full batch with zero guest construction and zero RNG advancement.
        {
            auto world = makeScene(740);
            KestrelRng rng = KestrelRng::FromSeed(740, 1);
            const auto fill = G::AdmitDemandVisitors(*world, rng, makeBatch(3, 3, /*seasonHolder=*/true, 500));
            ASSERT_EQ(fill.Admitted, 3u);

            const KestrelRng rngBefore = rng;
            const u64 declinedBefore = G::Find(*world)->DeclinedToday;
            const auto overflow = G::AdmitDemandVisitors(*world, rng, makeBatch(500, 3, /*seasonHolder=*/false, 500));
            EXPECT_EQ(overflow.Admitted, 0u);
            EXPECT_EQ(overflow.DeclinedBudget, 0u);
            EXPECT_EQ(G::Find(*world)->DeclinedToday, declinedBefore + 500u);
            constexpr u64 kHuge = (1ull << 32) + 7;
            EXPECT_EQ(G::AdmitDemandVisitors(*world, rng, makeBatch(kHuge, 3, /*seasonHolder=*/false, 500)).Admitted, 0u);
            EXPECT_EQ(G::Find(*world)->DeclinedToday, declinedBefore + 500u + kHuge) << "a batch past 32 bits is counted whole";
            EXPECT_EQ(rng, rngBefore) << "Full-capacity fast path must not advance the guest RNG";
        }

        // 2. Partial remaining capacity: admits up to remaining slots, declines the rest, and leaves
        // the RNG in the exact same state as a batch sized to the remaining capacity.
        {
            auto capped = makeScene(741);
            auto exact = makeScene(741);
            KestrelRng rngCapped = KestrelRng::FromSeed(741, 2);
            KestrelRng rngExact = KestrelRng::FromSeed(741, 2);

            const auto resCapped = G::AdmitDemandVisitors(*capped, rngCapped, makeBatch(500, 3, /*seasonHolder=*/true, 500));
            const auto resExact = G::AdmitDemandVisitors(*exact, rngExact, makeBatch(3, 3, /*seasonHolder=*/true, 500));
            EXPECT_EQ(resCapped.Admitted, 3u);
            EXPECT_EQ(resExact.Admitted, 3u);
            EXPECT_EQ(G::Find(*capped)->DeclinedToday, 497u);
            EXPECT_EQ(rngCapped, rngExact)
                << "Stopping guest construction at capacity must advance the RNG identically to an exact-capacity batch";
        }

        // 3. Budget declines before capacity fills keep drawing until slots fill, then stop early.
        {
            auto capped = makeScene(742);
            auto uncapped = makeScene(742);
            KestrelRng rngCapped = KestrelRng::FromSeed(742, 3);
            KestrelRng rngUncapped = KestrelRng::FromSeed(742, 3);

            const auto resCapped = G::AdmitDemandVisitors(*capped, rngCapped, makeBatch(100, 2, /*seasonHolder=*/false, 2'000));
            const auto resUncapped = G::AdmitDemandVisitors(*uncapped, rngUncapped, makeBatch(100, 100, /*seasonHolder=*/false, 2'000));
            EXPECT_EQ(resCapped.Admitted, 2u);
            EXPECT_GT(resUncapped.Admitted, 2u);
            EXPECT_EQ(G::Find(*capped)->DeclinedToday, 98u);
            EXPECT_NE(rngCapped, rngUncapped)
                << "Once 2 paid guests fill capacity, the remaining candidates must not continue drawing from the RNG";
        }

        // 4. A price above every budget fills no slot, so capacity never ends the loop: the
        // batch is declined whole. At the top budget itself, each candidate still draws.
        {
            auto world = makeScene(743);
            KestrelRng rng = KestrelRng::FromSeed(743, 4);
            const KestrelRng rngBefore = rng;
            const auto refused = G::AdmitDemandVisitors(*world, rng, makeBatch(500, 100, /*seasonHolder=*/false, G::Tuning::kBudgetMax + 1));
            EXPECT_EQ(refused.Admitted, 0u);
            EXPECT_EQ(refused.DeclinedBudget, 500u);
            EXPECT_EQ(G::Find(*world)->DeclinedToday, 500u);
            EXPECT_EQ(G::Find(*world)->DayPassPrice, G::Tuning::kBudgetMax + 1) << "the price is still what the gate shows";
            ASSERT_EQ(rng, rngBefore) << "drawing for each candidate would not end in time below";
            constexpr u64 kHuge = 25'000'000'000;
            EXPECT_EQ(G::AdmitDemandVisitors(*world, rng, makeBatch(kHuge, 100, /*seasonHolder=*/false, G::Tuning::kBudgetMax + 1)).DeclinedBudget, kHuge);
            EXPECT_EQ(G::Find(*world)->DeclinedToday, 500u + kHuge);

            const auto dearest = G::AdmitDemandVisitors(*world, rng, makeBatch(20'000, 100, /*seasonHolder=*/false, G::Tuning::kBudgetMax));
            EXPECT_NE(rng, rngBefore);
            EXPECT_GT(dearest.Admitted, 0u) << "one budget in 2,701 covers it";
            EXPECT_EQ(dearest.Admitted + dearest.DeclinedBudget, 20'000u);
            EXPECT_GT(G::AdmitDemandVisitors(*world, rng, makeBatch(10, 100, /*seasonHolder=*/true, G::Tuning::kBudgetMax + 1)).Admitted, 0u)
                << "a season pass holder pays nothing at the gate";
        }
    }

    TEST_F(KestrelEconomy, NoDayPassProductAdmitsNoDayVisitorsAndPostsNoUnattributedRevenue)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyNoDayPassProduct");
        LoadSyntheticProject(dir);

        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        YAML::Node filtered(YAML::NodeType::Sequence);
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
                def["SeasonPassCandidates"] = 100; // enough holders for a visit the next day
            if (def["Id"].as<std::string>() != "kestrel.pass.day_pass")
                filtered.push_back(def);
        }
        doc["Definitions"] = filtered;
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        auto world = Scene::Create();
        world->SetRenderingEnabled(false);
        StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 750 });
        BuildThreeTierResort(*world);

        ExpectRefused(*world, G::kSetDayPassPriceCommand, G::SetDayPassPriceCommand{ 900 }, "no primary day pass");

        const u64 day0 = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
        RunUntil(*world, day0 + 15 * kHour);

        const auto* econ = E::Find(*world);
        ASSERT_NE(econ, nullptr);
        EXPECT_GT(econ->CandidatesToday, 0u);
        EXPECT_EQ(econ->VisitingToday, econ->SeasonPassVisitorsToday)
            << "Without a Day PassProduct, no day-pass visitors may be admitted at a hardcoded fallback price";
        EXPECT_EQ(econ->VisitingToday + econ->ChoseNotToVisitToday, econ->CandidatesToday);
        EXPECT_GT(econ->ChoseNotToVisitToday, 0u);

        const auto& views = world->GetGameState().Views;
        const auto guestRevenue = views.GetColumn<i64>(G::kView, "RevenueToday");
        ASSERT_EQ(guestRevenue.size(), 1u);
        EXPECT_EQ(guestRevenue[0], 0) << "No unattributed day-pass revenue may be collected without a Day PassProduct";

        const auto kinds = views.GetColumn<u32>(E::kPassProductsView, "Kind");
        const auto revenues = views.GetColumn<i64>(E::kPassProductsView, "RevenueToday");
        ASSERT_EQ(kinds.size(), 1u);
        EXPECT_EQ(kinds[0], static_cast<u32>(E::PassKind::Season));
        const Ledger::LedgerMonth jan{ 1958, 1 };
        const Ledger::Money day1SeasonRevenue = revenues[0];
        EXPECT_GT(day1SeasonRevenue, 0);
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, jan).Flow(Ledger::Account::PassSales), day1SeasonRevenue)
            << "Every ledger PassSales posting must be attributed to an authored PassProduct";

        // Day 2: season-pass holders from Day 1 still visit without a Day PassProduct, while day-pass sales remain 0.
        RunUntil(*world, day0 + kSecondsPerDay + 15 * kHour);
        EXPECT_GT(econ->SeasonPassVisitorsToday, 0u);
        EXPECT_EQ(econ->VisitingToday, econ->SeasonPassVisitorsToday);
        const auto* guests = G::Find(*world);
        ASSERT_NE(guests, nullptr);
        EXPECT_EQ(guests->RevenueToday, 0);
        const auto day2Revenues = views.GetColumn<i64>(E::kPassProductsView, "RevenueToday");
        ASSERT_EQ(day2Revenues.size(), 1u);
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*world), C::kBook, jan).Flow(Ledger::Account::PassSales),
                  day1SeasonRevenue + day2Revenues[0]);
    }

    TEST_F(KestrelEconomy, SeasonPassPurchasesCarryFractionalRemainderAcrossDaysSavesAndClearsOnSeasonClose)
    {
        auto loadModel = [&](u32 candidates, i32 noVisitUtility, std::string_view dirTag)
        {
            const std::filesystem::path dir = FreshTempDir(dirTag);
            LoadSyntheticProject(dir);
            const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
            YAML::Node doc = YAML::LoadFile(economyPath.string());
            for (YAML::Node def : doc["Definitions"])
            {
                if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
                {
                    def["BaseDailyCandidates"] = 0;
                    def["SeasonPassCandidates"] = candidates;
                    def["DailyNoisePoints"] = 0;
                    def["NoVisitUtility"] = noVisitUtility;
                    def["BaseVisitUtility"] = 20;
                    def["MatchedTerrainUtility"] = 0;
                    def["CapacityUtilityMax"] = 0;
                    def["ReturnRateBasisPoints"] = 0;
                    def["SeasonPassDailyVisitBasisPoints"] = 0;
                    def["WeekdayDemandBp"] = 7500;
                    def["FridayDemandBp"] = 7500;
                    def["SaturdayDemandBp"] = 7500;
                    def["SundayDemandBp"] = 7500;
                    def["EarlySeasonDemandBp"] = 8000;
                    def["PeakSeasonDemandBp"] = 8000;
                    def["SpringSeasonDemandBp"] = 8000;
                }
            }
            WriteTextFile(economyPath, YAML::Dump(doc));
            ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();
        };

        // 1. 1 candidate x 7500/10000 x 8000/10000 x 5000/10000 = 0.30 passes/day -> exactly 3 passes over 10 days.
        {
            const ScopedSyntheticProject restore;
            ASSERT_NO_FATAL_FAILURE(loadModel(1, 20, "EconomySeasonPassPurchaseCarry"));

            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 751 });
            BuildThreeTierResort(*world);

            const u64 day0 = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            std::vector<u8> midSave;
            for (u64 day = 0; day < 10; ++day)
            {
                RunUntil(*world, day0 + day * kSecondsPerDay + 15 * kHour);
                if (day == 0)
                    EXPECT_EQ(E::Find(*world)->SeasonPassPurchaseCredit, 300'000'000'000ull);
                if (day == 1)
                    midSave = SaveGameSerializer::CaptureSceneState(*world);
            }
            EXPECT_EQ(E::Find(*world)->ActiveSeasonPassHolders, 3u)
                << "Fractional season-pass purchase demand (0.30/day) must accumulate to 3 sales over 10 days";
            EXPECT_EQ(E::Find(*world)->SeasonPassPurchaseCredit, 0ull);
            ASSERT_FALSE(midSave.empty());
            const GameStateDigest uninterrupted = StateDigest::Compute(*world);

            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, midSave));
            EXPECT_EQ(E::Find(*restored)->SeasonPassPurchaseCredit, 600'000'000'000ull);
            for (u64 day = 2; day < 10; ++day)
                RunUntil(*restored, day0 + day * kSecondsPerDay + 15 * kHour);
            EXPECT_EQ(E::Find(*restored)->ActiveSeasonPassHolders, 3u);
            EXPECT_EQ(StateDigest::Compute(*restored), uninterrupted);

            // 2. SkiSeasonClose clears SeasonPassPurchaseCredit (stop before close when nonzero, then cross close).
            // Jan 6..Apr 14 = 99 days x 0.30 = 29.70 -> credit = 700 000 000 000 > 0 before close.
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));
            RunUntil(*world, Calendar::SecondsOf(1958, 4, 14, 23 * 3'600, cfg));
            ASSERT_GT(E::Find(*world)->SeasonPassPurchaseCredit, 0ull);
            RunUntil(*world, Calendar::SecondsOf(1958, 4, 15, 1 * 3'600, cfg));
            EXPECT_EQ(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            EXPECT_EQ(E::Find(*world)->SeasonPassPurchaseCredit, 0ull)
                << "SkiSeasonClose must clear carried season-pass purchase remainder";

            // 3. When the ledger refuses a paid season-pass posting, holders stay 0 and purchase credit is not corrupted.
            auto refusedWorld = Scene::Create();
            refusedWorld->SetRenderingEnabled(false);
            StartEconomyWorld(*refusedWorld, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 755 });
            BuildThreeTierResort(*refusedWorld);
            E::Ensure(*refusedWorld).SeasonPassPurchaseCredit = 800'000'000'000ull; // + 0.30 -> 1.10 desired
            // Seal Jan 1958 so RecordRevenue returns ClosedMonth and refuses the paid pass.
            ASSERT_TRUE(Posted(Ledger::CloseThrough(Ledger::Ensure(*refusedWorld), { 1958, 1 })));
            const u64 refusedDay0 = Clock::Now(*refusedWorld) - Clock::Now(*refusedWorld) % kSecondsPerDay;
            RunUntil(*refusedWorld, refusedDay0 + 15 * kHour);
            EXPECT_EQ(E::Find(*refusedWorld)->ActiveSeasonPassHolders, 0u);
            EXPECT_EQ(E::Find(*refusedWorld)->SeasonPassPurchaseCredit, 800'000'000'000ull)
                << "A refused ledger posting must not consume or corrupt carried purchase credit";
        }

        // 4. buyShareBp == 0 must not advance SeasonPassPurchaseCredit.
        {
            const ScopedSyntheticProject restore;
            ASSERT_NO_FATAL_FAILURE(loadModel(1, 200, "EconomySeasonPassPurchaseZeroShare"));

            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 1, .StartDay = 6, .Seed = 756 });
            BuildThreeTierResort(*world);
            E::Ensure(*world).SeasonPassPurchaseCredit = 420'000'000'000ull;

            const u64 day0 = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            for (u64 day = 0; day < 5; ++day)
                RunUntil(*world, day0 + day * kSecondsPerDay + 15 * kHour);
            EXPECT_EQ(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            EXPECT_EQ(E::Find(*world)->SeasonPassPurchaseCredit, 420'000'000'000ull)
                << "Zero buyShareBp must neither sell passes nor advance purchase carry";
        }
    }

    TEST_F(KestrelEconomy, CommittedSeasonPassRevenueRefreshesPublishedDistressStageAndAgreesWithLoanValidation)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomySeasonPassDistressRefresh");
        LoadSyntheticProject(dir);
        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 0;
                def["SeasonPassCandidates"] = 60;
                def["DailyNoisePoints"] = 0;
                def["NoVisitUtility"] = 0;
                def["BaseVisitUtility"] = 40;
                def["MatchedTerrainUtility"] = 0;
                def["CapacityUtilityMax"] = 0;
                def["SeasonPassDailyVisitBasisPoints"] = 0;
                def["WeekdayDemandBp"] = 10000;
                def["FridayDemandBp"] = 10000;
                def["SaturdayDemandBp"] = 10000;
                def["SundayDemandBp"] = 10000;
                def["EarlySeasonDemandBp"] = 10000;
                def["PeakSeasonDemandBp"] = 10000;
                def["SpringSeasonDemandBp"] = 10000;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        // 1. Illiquid resort recovers via committed season-pass sales: stored stage, published view, and loan validation agree.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 11, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 752 });
            BuildThreeTierResort(*world);
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            const Ledger::Money cashNow = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 11 },
                                                     Ledger::ExpenseCategory::Maintenance, cashNow + 50'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Illiquid);
            ASSERT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Illiquid));

            // Dec 15 (SkiSeasonOpen) operating day sells ~58 season passes at 6 000 = ~348 000 > 50 000 shortfall.
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 15, 15 * 3'600, cfg));
            ASSERT_GT(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            ASSERT_GE(Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash, 0);
            EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Healthy);
            EXPECT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 0u);
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Healthy))
                << "Kestrel.Demand DistressStage must refresh to Healthy after committed season-pass revenue";
            ExpectRefused(*world, E::kDrawLoanCommand,
                          E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 },
                          "only offered when the resort is illiquid or restructuring");
        }

        // 2. Restructuring resort recovers to Healthy via season-pass sales when RecoveredFromRestructuring succeeds.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 10, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 753 });
            BuildThreeTierResort(*world);
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            // Two consecutive months at Cash = -250 000 (<= -200 000 threshold, grace = 2) enters Restructuring on Nov close,
            // with Loans == 0 and positive TotalEquity so restoring Cash >= 0 satisfies RecoveredFromRestructuring.
            const Ledger::Money cashNow = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 10 },
                                                     Ledger::ExpenseCategory::Maintenance, cashNow + 250'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);
            ASSERT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Restructuring));

            RunUntil(*world, Calendar::SecondsOf(1958, 12, 15, 15 * 3'600, cfg));
            ASSERT_GT(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            ASSERT_GE(Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash, 0);
            EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Healthy);
            EXPECT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 0u);
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Healthy));
            ExpectRefused(*world, E::kDrawLoanCommand,
                          E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 },
                          "only offered when the resort is illiquid or restructuring");
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
        }

        // 3. Restructuring resort stays Restructuring after season-pass sales bring Cash >= 0 while TotalEquity < 0 and Loans > 0.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 11, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 754 });
            BuildThreeTierResort(*world);
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            // Draw loans exceeding fixed-asset book value, then record a Nov expense leaving Cash = -220 000 and TotalEquity < 0.
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.mountain_development"), 6'000'000 });
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 1'500'000 });
            const Ledger::BalanceSheet beforeDrain = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook));
            ASSERT_GT(beforeDrain.Loans, beforeDrain.NetFixedAssets + 500'000);
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 11 },
                                                     Ledger::ExpenseCategory::Maintenance, beforeDrain.Cash + 220'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);

            RunUntil(*world, Calendar::SecondsOf(1958, 12, 15, 15 * 3'600, cfg));
            const Ledger::BalanceSheet afterSales = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook));
            ASSERT_GT(E::Find(*world)->ActiveSeasonPassHolders, 0u);
            ASSERT_GE(afterSales.Cash, 0);
            ASSERT_LT(afterSales.TotalEquity, 0);
            ASSERT_GT(afterSales.Loans, 0);
            EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Restructuring));
            ExpectRefused(*world, E::kDrawLoanCommand,
                          E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                          "frozen while the resort is in restructuring");
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.distress_restructuring"), 100'000 });
        }
    }

    TEST_F(KestrelEconomy, MissingReferencePriceFallsBackToDefaultPriceNotPlayerPrice)
    {
        // Build a valid ContentDatabase whose PassProduct schema omits ReferencePrice,
        // so day and season PassProduct definitions carry DefaultPrice and
        // ElasticityBasisPoints without ReferencePrice.
        TArray<ContentTypeSchema> schemas = Content::MakeSchemas();
        bool removedRefField = false;
        for (ContentTypeSchema& schema : schemas)
        {
            if (schema.Type.ToView() != Content::kPassProduct)
                continue;
            for (i32 i = 0; i < schema.Fields.Num(); ++i)
            {
                if (schema.Fields[i].Name.ToView() == "ReferencePrice")
                {
                    schema.Fields.RemoveAt(i, 1, EAllowShrinking::No);
                    removedRefField = true;
                    break;
                }
            }
        }
        ASSERT_TRUE(removedRefField);

        std::vector<ContentSource> sources;
        const std::filesystem::path contentDir = ProjectDirectory() / "Assets" / "Content";
        for (const auto& entry : std::filesystem::recursive_directory_iterator(contentDir))
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".olocontent")
                continue;
            const auto text = ReadTextFile(entry.path());
            ASSERT_TRUE(text.has_value()) << entry.path().string();
            std::string body = *text;
            if (entry.path().filename() == "Economy.olocontent")
            {
                YAML::Node doc = YAML::Load(body);
                for (YAML::Node def : doc["Definitions"])
                {
                    const std::string type = def["Type"].as<std::string>();
                    if (type == "PassProduct")
                    {
                        def.remove("ReferencePrice");
                    }
                    else if (type == "EconomyModel")
                    {
                        def["DailyNoisePoints"] = 0;
                        def["BaseDailyCandidates"] = 200;
                        def["SeasonPassCandidates"] = 60;
                        def["NoVisitUtility"] = 12;
                        def["BaseVisitUtility"] = 18;
                        def["MatchedTerrainUtility"] = 10;
                        def["CapacityUtilityMax"] = 16;
                        def["WeekdayDemandBp"] = 10000;
                        def["FridayDemandBp"] = 10000;
                        def["SaturdayDemandBp"] = 10000;
                        def["SundayDemandBp"] = 10000;
                        def["EarlySeasonDemandBp"] = 10000;
                        def["PeakSeasonDemandBp"] = 10000;
                        def["SpringSeasonDemandBp"] = 10000;
                    }
                }
                body = YAML::Dump(doc);
            }
            sources.push_back(ContentSource{
                FString(std::filesystem::relative(entry.path(), ProjectDirectory()).generic_string()),
                FString(body),
            });
        }

        const auto built = ContentDatabase::Build(
            Content::kScheme,
            std::span<const ContentTypeSchema>(schemas.GetData(), static_cast<sizet>(schemas.Num())),
            sources);
        ASSERT_TRUE(built.Succeeded()) << (built.Errors.IsEmpty() ? std::string("unknown error") : built.Errors[0].Format());
        const ContentDefinition* dayDef = built.Database->Find("kestrel.pass.day_pass");
        const ContentDefinition* seasonDef = built.Database->Find("kestrel.pass.season_pass");
        ASSERT_NE(dayDef, nullptr);
        ASSERT_NE(seasonDef, nullptr);
        ASSERT_FALSE(dayDef->GetInteger("ReferencePrice").has_value());
        ASSERT_FALSE(seasonDef->GetInteger("ReferencePrice").has_value());
        const Ledger::Money dayDefault = dayDef->GetInteger("DefaultPrice").value_or(0);
        const Ledger::Money seasonDefault = seasonDef->GetInteger("DefaultPrice").value_or(0);
        ASSERT_GT(dayDefault, 0);
        ASSERT_GT(seasonDefault, 0);
        ASSERT_GT(dayDef->GetInteger("ElasticityBasisPoints").value_or(0), 0);
        ASSERT_GT(seasonDef->GetInteger("ElasticityBasisPoints").value_or(0), 0);

        struct Outcome
        {
            u64 DayVisitors = 0;
            u64 DayDemandTravelers = 0;
            u64 DeclinedToday = 0;
            u64 SeasonPassesSold = 0;
            Ledger::Money PublishedDayRef = -1;
            Ledger::Money PublishedSeasonRef = -1;
        };

        auto runDay = [&](Ledger::Money dayPrice, Ledger::Money seasonPrice, Outcome& out)
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 12, .StartDay = 15, .Seed = 1759 });
            BuildThreeTierResort(*world);

            auto contentState = Ref<GameContentState>::Create();
            contentState->Database = built.Database;
            contentState->SourceCount = static_cast<u32>(sources.size());
            contentState->Revision = 1;
            world->GetGameState().Content = contentState;

            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), dayPrice });
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), seasonPrice });

            const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, dayStart + 18 * kHour);

            const auto* economy = E::Find(*world);
            const auto* guests = G::Find(*world);
            ASSERT_NE(economy, nullptr);
            ASSERT_NE(guests, nullptr);
            out.DayVisitors = economy->VisitingToday - economy->SeasonPassVisitorsToday;
            out.DeclinedToday = guests->DeclinedToday;
            // Admitted day visitors plus gate budget declines equals the exact traveler count
            // selected by Economy's demand curve before individual guest budget filtering.
            out.DayDemandTravelers = out.DayVisitors + out.DeclinedToday;
            out.SeasonPassesSold = economy->ActiveSeasonPassHolders;

            const auto& views = world->GetGameState().Views;
            const auto keys = views.GetColumn<u64>(E::kPassProductsView, "ProductKey");
            const auto refs = views.GetColumn<i64>(E::kPassProductsView, "ReferencePrice");
            ASSERT_EQ(keys.size(), refs.size());
            const u64 dayKey = ContentRef::FromId("kestrel.pass.day_pass").Value;
            const u64 seasonKey = ContentRef::FromId("kestrel.pass.season_pass").Value;
            for (sizet i = 0; i < keys.size(); ++i)
            {
                if (keys[i] == dayKey)
                    out.PublishedDayRef = refs[i];
                else if (keys[i] == seasonKey)
                    out.PublishedSeasonRef = refs[i];
            }
        };

        Outcome atDefault;
        Outcome atHighPrice;
        ASSERT_NO_FATAL_FAILURE(runDay(dayDefault, seasonDefault, atDefault));
        ASSERT_NO_FATAL_FAILURE(runDay(dayDefault * 2, seasonDefault * 100, atHighPrice));

        EXPECT_EQ(atDefault.PublishedDayRef, dayDefault);
        EXPECT_EQ(atHighPrice.PublishedDayRef, dayDefault);
        EXPECT_EQ(atDefault.PublishedSeasonRef, seasonDefault);
        EXPECT_EQ(atHighPrice.PublishedSeasonRef, seasonDefault);

        EXPECT_GT(atDefault.DayDemandTravelers, 0u);
        EXPECT_LT(atHighPrice.DayDemandTravelers, atDefault.DayDemandTravelers)
            << "Missing ReferencePrice on day PassProduct must fall back to DefaultPrice so raising the player price reduces day demand";
        EXPECT_GT(atDefault.SeasonPassesSold, 0u);
        EXPECT_LT(atHighPrice.SeasonPassesSold, atDefault.SeasonPassesSold)
            << "Missing ReferencePrice on season PassProduct must fall back to DefaultPrice so raising the player price reduces season-pass sales";
    }

    TEST_F(KestrelEconomy, ZeroReferencePriceIsNeutralAtZeroAndPenalizesPositivePrices)
    {
        // Direct contract checks: equal prices always return zero, even at zero or negative
        // reference prices; positive prices above a zero reference apply a negative utility delta;
        // positive reference calculations remain unchanged.
        EXPECT_EQ(E::PriceUtilityDelta(0, 0, 1'600), 0);
        EXPECT_EQ(E::PriceUtilityDelta(0, 0, 100'000), 0);
        EXPECT_EQ(E::PriceUtilityDelta(1, 0, 1'600), -16);
        EXPECT_EQ(E::PriceUtilityDelta(500, 0, 1'600), -200);
        EXPECT_EQ(E::PriceUtilityDelta(-1, -1, 1'600), 0);
        EXPECT_EQ(E::PriceUtilityDelta(0, -5, 1'600), -80);
        EXPECT_EQ(E::PriceUtilityDelta(std::numeric_limits<i64>::min(), std::numeric_limits<i64>::min(), 1'600), 0);
        EXPECT_EQ(E::PriceUtilityDelta(std::numeric_limits<i64>::min(), std::numeric_limits<i64>::max(), 1'600), 32);
        EXPECT_EQ(E::PriceUtilityDelta(std::numeric_limits<i64>::max(), std::numeric_limits<i64>::min(), 1'600), -200);
        EXPECT_EQ(E::PriceUtilityDelta(0, 500, 1'600), 16);
        EXPECT_EQ(E::PriceUtilityDelta(500, 500, 1'600), 0);
        EXPECT_EQ(E::PriceUtilityDelta(250, 500, 1'600), 8);
        EXPECT_EQ(E::PriceUtilityDelta(1'000, 500, 1'600), -16);
        EXPECT_EQ(E::PriceUtilityDelta(100, 500, 0), 0);

        // Integration check: an alternate schema omitting ReferencePrice with free-by-default
        // passes (DefaultPrice == 0) must produce identical baseline demand at ElasticityBasisPoints
        // 1600 vs 1 (neutral baseline, delta 0), and raising prices above 0 must reduce both day
        // demand and season-pass sales.
        TArray<ContentTypeSchema> schemas = Content::MakeSchemas();
        bool removedRefField = false;
        for (ContentTypeSchema& schema : schemas)
        {
            if (schema.Type.ToView() != Content::kPassProduct)
                continue;
            for (i32 i = 0; i < schema.Fields.Num(); ++i)
            {
                if (schema.Fields[i].Name.ToView() == "ReferencePrice")
                {
                    schema.Fields.RemoveAt(i, 1, EAllowShrinking::No);
                    removedRefField = true;
                    break;
                }
            }
        }
        ASSERT_TRUE(removedRefField);

        auto buildFreePassContent = [&](i64 elasticityBp, Ref<GameContentState>& outState)
        {
            std::vector<ContentSource> sources;
            const std::filesystem::path contentDir = ProjectDirectory() / "Assets" / "Content";
            for (const auto& entry : std::filesystem::recursive_directory_iterator(contentDir))
            {
                if (!entry.is_regular_file() || entry.path().extension() != ".olocontent")
                    continue;
                const auto text = ReadTextFile(entry.path());
                ASSERT_TRUE(text.has_value()) << entry.path().string();
                std::string body = *text;
                if (entry.path().filename() == "Economy.olocontent")
                {
                    YAML::Node doc = YAML::Load(body);
                    for (YAML::Node def : doc["Definitions"])
                    {
                        const std::string type = def["Type"].as<std::string>();
                        if (type == "PassProduct")
                        {
                            def.remove("ReferencePrice");
                            def["DefaultPrice"] = 0;
                            def["ElasticityBasisPoints"] = elasticityBp;
                        }
                        else if (type == "EconomyModel")
                        {
                            def["DailyNoisePoints"] = 0;
                            def["BaseDailyCandidates"] = 400;
                            def["SeasonPassCandidates"] = 100;
                            def["NoVisitUtility"] = 18;
                            def["BaseVisitUtility"] = 18;
                            def["MatchedTerrainUtility"] = 0;
                            def["CapacityUtilityMax"] = 0;
                            def["WeekdayDemandBp"] = 10000;
                            def["FridayDemandBp"] = 10000;
                            def["SaturdayDemandBp"] = 10000;
                            def["SundayDemandBp"] = 10000;
                            def["EarlySeasonDemandBp"] = 10000;
                            def["PeakSeasonDemandBp"] = 10000;
                            def["SpringSeasonDemandBp"] = 10000;
                        }
                    }
                    body = YAML::Dump(doc);
                }
                sources.push_back(ContentSource{
                    FString(std::filesystem::relative(entry.path(), ProjectDirectory()).generic_string()),
                    FString(body),
                });
            }

            const auto built = ContentDatabase::Build(
                Content::kScheme,
                std::span<const ContentTypeSchema>(schemas.GetData(), static_cast<sizet>(schemas.Num())),
                sources);
            ASSERT_TRUE(built.Succeeded()) << (built.Errors.IsEmpty() ? std::string("unknown error") : built.Errors[0].Format());
            const ContentDefinition* dayDef = built.Database->Find("kestrel.pass.day_pass");
            const ContentDefinition* seasonDef = built.Database->Find("kestrel.pass.season_pass");
            ASSERT_NE(dayDef, nullptr);
            ASSERT_NE(seasonDef, nullptr);
            ASSERT_FALSE(dayDef->GetInteger("ReferencePrice").has_value());
            ASSERT_FALSE(seasonDef->GetInteger("ReferencePrice").has_value());
            ASSERT_EQ(dayDef->GetInteger("DefaultPrice").value_or(-1), 0);
            ASSERT_EQ(seasonDef->GetInteger("DefaultPrice").value_or(-1), 0);

            outState = Ref<GameContentState>::Create();
            outState->Database = built.Database;
            outState->SourceCount = static_cast<u32>(sources.size());
            outState->Revision = 1;
        };

        Ref<GameContentState> neutralElasticityContent;
        Ref<GameContentState> elasticContent;
        ASSERT_NO_FATAL_FAILURE(buildFreePassContent(1, neutralElasticityContent));
        ASSERT_NO_FATAL_FAILURE(buildFreePassContent(1600, elasticContent));

        struct Outcome
        {
            u64 DayDemandTravelers = 0;
            u64 SeasonPassesSold = 0;
        };

        auto runDay = [&](const Ref<GameContentState>& contentState, Ledger::Money dayPrice, Ledger::Money seasonPrice, Outcome& out)
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 12, .StartDay = 15, .Seed = 1760 });
            BuildThreeTierResort(*world);
            world->GetGameState().Content = contentState;

            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), dayPrice });
            Apply(*world, E::kSetPassPriceCommand, E::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), seasonPrice });

            const u64 dayStart = Clock::Now(*world) - Clock::Now(*world) % kSecondsPerDay;
            RunUntil(*world, dayStart + 18 * kHour);

            const auto* economy = E::Find(*world);
            const auto* guests = G::Find(*world);
            ASSERT_NE(economy, nullptr);
            ASSERT_NE(guests, nullptr);
            out.DayDemandTravelers = (economy->VisitingToday - economy->SeasonPassVisitorsToday) + guests->DeclinedToday;
            out.SeasonPassesSold = economy->ActiveSeasonPassHolders;
        };

        Outcome neutralBaseline;
        Outcome elasticBaseline;
        Outcome elasticPaid;
        ASSERT_NO_FATAL_FAILURE(runDay(neutralElasticityContent, 0, 0, neutralBaseline));
        ASSERT_NO_FATAL_FAILURE(runDay(elasticContent, 0, 0, elasticBaseline));
        ASSERT_NO_FATAL_FAILURE(runDay(elasticContent, 1, 1, elasticPaid));

        EXPECT_GT(neutralBaseline.DayDemandTravelers, 0u);
        EXPECT_GT(neutralBaseline.SeasonPassesSold, 0u);
        EXPECT_EQ(elasticBaseline.DayDemandTravelers, neutralBaseline.DayDemandTravelers)
            << "A free-by-default pass at price 0 must be neutral (delta 0), not discounted off a clamped denominator";
        EXPECT_EQ(elasticBaseline.SeasonPassesSold, neutralBaseline.SeasonPassesSold)
            << "A free-by-default season pass at price 0 must be neutral (delta 0), not discounted off a clamped denominator";
        EXPECT_LT(elasticPaid.DayDemandTravelers, elasticBaseline.DayDemandTravelers)
            << "Charging above a zero reference price must apply a negative price utility delta to day demand";
        EXPECT_LT(elasticPaid.SeasonPassesSold, elasticBaseline.SeasonPassesSold)
            << "Charging above a zero reference price must apply a negative price utility delta to season-pass sales";
    }

    TEST_F(KestrelEconomy, NonPassCashRecoverySyncsPublishedDistressMonthsAndPreventsRestructuringSnapback)
    {
        const ScopedSyntheticProject restore;
        const std::filesystem::path dir = FreshTempDir("EconomyNonPassDistressRecovery");
        LoadSyntheticProject(dir);
        const std::filesystem::path economyPath = dir / "Assets" / "Content" / "Economy.olocontent";
        YAML::Node doc = YAML::LoadFile(economyPath.string());
        for (YAML::Node def : doc["Definitions"])
        {
            if (def["Id"].as<std::string>() == "kestrel.economy.slice_1950s")
            {
                def["BaseDailyCandidates"] = 0;
                def["SeasonPassCandidates"] = 0;
            }
        }
        WriteTextFile(economyPath, YAML::Dump(doc));
        ASSERT_TRUE(ActivateSyntheticProject(dir)) << Project::GetLastLoadError();

        // 1. Direct ledger cash recovery (bypassing pass sales): published DistressStage and ConsecutiveDistressMonths must agree.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 11, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 761 });
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            const Ledger::Money cashNow = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 11 },
                                                     Ledger::ExpenseCategory::Maintenance, cashNow + 50'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Illiquid);
            ASSERT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 1u);
            ASSERT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Illiquid));
            ASSERT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 1u);

            ASSERT_TRUE(Posted(Ledger::RecordRevenue(Ledger::Ensure(*world), C::kBook, { 1958, 12 },
                                                     Ledger::RevenueCategory::FoodAndBeverage, 100'000)));
            world->OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Healthy));
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 0u)
                << "Published ConsecutiveDistressMonths must be 0 whenever published DistressStage is Healthy";
        }

        // 2. Food revenue posted via KestrelGuests clears Restructuring/ConsecutiveDistressMonths so a later cash dip enters Illiquid, not Restructuring.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 10, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 762 });
            BuildThreeTierResort(*world);
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            const Ledger::Money cashNow = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 10 },
                                                     Ledger::ExpenseCategory::Maintenance, cashNow + 250'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);
            ASSERT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 2u);
            ASSERT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Restructuring));
            ASSERT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 2u);

            // Guests::PostRevenue commits FoodAndBeverage on the next clock tick, restoring Cash >= 0 with Loans == 0 and TotalEquity > 0.
            G::Ensure(*world).UnpostedFood = 300'000;
            RunUntil(*world, Clock::Now(*world) + cfg.TickSeconds);
            ASSERT_EQ(G::Find(*world)->UnpostedFood, 0);
            ASSERT_GE(Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash, 0);
            EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Healthy);
            EXPECT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 0u);
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Healthy));
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 0u);

            // A subsequent dip to Cash == -1 before month-close must enter Illiquid (0 months), NOT snap back to Restructuring.
            const Ledger::Money cashAfterFood = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 12 },
                                                     Ledger::ExpenseCategory::Maintenance, cashAfterFood + 1)));
            world->OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Illiquid))
                << "After food-revenue recovery from Restructuring, a minor cash dip must enter Illiquid, not snap back to Restructuring";
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 0u);
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
        }

        // 3. Construction demolition refund clears Restructuring/ConsecutiveDistressMonths and prevents Restructuring snap-back.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 9, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 763 });
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            // Configure a zero-cost demolition with 50% salvage recovery and build + open a hut.
            auto siteView = world->GetAllEntitiesWith<KestrelConstructionComponent>();
            ASSERT_FALSE(siteView.empty());
            auto& site = siteView.get<KestrelConstructionComponent>(*siteView.begin());
            site.DemolitionCost = 0;
            site.RecoveryBasisPoints = 5'000;
            const auto hut = BuildAndOpenHut(*world, 120.0f, 120.0f);
            ASSERT_TRUE(hut.has_value());
            const Ledger::Money hutCost = ContentInteger("kestrel.building.hut", "Cost");
            const Ledger::Money salvage = hutCost / 2;
            ASSERT_GT(salvage, 5'000);

            // Three consecutive negative-cash months (Sep, Oct, Nov; > DistressGraceMonths = 2) enter
            // Restructuring with Cash = -5 000 (< salvage), Loans == 0, TotalEquity > 0.
            const Ledger::Money cashNow = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 9 },
                                                     Ledger::ExpenseCategory::Maintenance, cashNow + 5'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);
            ASSERT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 3u);
            ExpectRefused(*world, E::kDrawLoanCommand,
                          E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                          "frozen while the resort is in restructuring");

            // Demolish the hut to recover salvage proceeds and restore Cash >= 0.
            Apply(*world, C::kDemolish, C::ObjectCommand{ *hut });
            ASSERT_GE(Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash, 0);
            EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Healthy);
            EXPECT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 0u);
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Healthy));
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 0u);

            // A subsequent dip to Cash == -1 must enter Illiquid (0 months), NOT snap back to Restructuring.
            const Ledger::Money cashAfterDemo = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook)).Cash;
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 12 },
                                                     Ledger::ExpenseCategory::Maintenance, cashAfterDemo + 1)));
            world->OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Illiquid))
                << "After demolition-refund recovery from Restructuring, a minor cash dip must enter Illiquid, not snap back to Restructuring";
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 0u);
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 });
        }

        // 4. Negative control: food revenue bringing Cash >= 0 while TotalEquity < 0 and Loans > 0 must keep Restructuring and its month count.
        {
            auto world = Scene::Create();
            world->SetRenderingEnabled(false);
            StartEconomyWorld(*world, { .StartYear = 1958, .StartMonth = 11, .StartDay = 25, .OpeningCapitalWhole = 100'000, .Seed = 764 });
            BuildThreeTierResort(*world);
            const CalendarConfig cfg = Clock::ConfigOf(*Clock::Find(*world));

            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.mountain_development"), 6'000'000 });
            Apply(*world, E::kDrawLoanCommand, E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 1'500'000 });
            const Ledger::BalanceSheet beforeDrain = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook));
            ASSERT_GT(beforeDrain.Loans, beforeDrain.NetFixedAssets + 500'000);
            ASSERT_TRUE(Posted(Ledger::RecordExpense(Ledger::Ensure(*world), C::kBook, { 1958, 11 },
                                                     Ledger::ExpenseCategory::Maintenance, beforeDrain.Cash + 220'000)));
            RunUntil(*world, Calendar::SecondsOf(1958, 12, 1, 0, cfg));
            ASSERT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);
            ASSERT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 1u);

            G::Ensure(*world).UnpostedFood = 250'000;
            RunUntil(*world, Clock::Now(*world) + cfg.TickSeconds);
            const Ledger::BalanceSheet afterFood = Ledger::GetBalanceSheet(*Ledger::FindBook(*Ledger::Find(*world), C::kBook));
            ASSERT_GE(afterFood.Cash, 0);
            ASSERT_LT(afterFood.TotalEquity, 0);
            ASSERT_GT(afterFood.Loans, 0);
            EXPECT_EQ(E::Find(*world)->Stage, E::DistressStage::Restructuring);
            EXPECT_EQ(E::Find(*world)->ConsecutiveDistressMonths, 1u);
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "DistressStage")[0],
                      static_cast<u32>(E::DistressStage::Restructuring));
            EXPECT_EQ(world->GetGameState().Views.GetColumn<u32>(E::kDemandView, "ConsecutiveDistressMonths")[0], 1u);
            ExpectRefused(*world, E::kDrawLoanCommand,
                          E::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 100'000 },
                          "frozen while the resort is in restructuring");
        }
    }
} // namespace Kestrel::Tests
