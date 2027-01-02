// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Research and the 1950s tech tree (issue #1752): the year gate, unlocks reaching
// the build tools, the tree as data, the ledger posting, save/load and the digest.
// The replay of research commands is a scenario of the invariance suite in
// KestrelReplayTest.cpp.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace R = Research;

    namespace
    {
        constexpr u64 kTerrainId = 18521001;
        constexpr u64 kSiteId = 18521002;
        constexpr u64 kSecondsPerDay = 86'400;

        struct StartDate
        {
            i32 Year = 1950;
            u32 Month = 1;
            u32 Day = 1;
        };

        // A construction site (its book is the one research pays from) in a world
        // whose calendar starts on `start`, with `capital` whole currency units.
        KestrelConstructionComponent& StartWorld(Scene& scene, StartDate start = {}, u32 capital = 100'000)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            terrain.AddComponent<TerrainComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = capital;
            auto& clock = Clock::Ensure(scene);
            clock.StartYear = start.Year;
            clock.StartMonth = start.Month;
            clock.StartDay = start.Day;
            scene.PrepareNewGameWorld({});
            auto& started = Clock::Ensure(scene);
            started.Pacing.Speed = 0;
            started.Speed1Rate = 60;
            started.Speed5Rate = 240;
            started.State.Now = 0;
            started.DriveTimeOfDay = false;
            started.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            return *const_cast<KestrelConstructionComponent*>(C::Find(scene));
        }

        R::ResearchCommand Request(std::string_view id)
        {
            R::ResearchCommand command;
            command.Node = ContentRef::FromId(id);
            const auto content = GameModuleHost::GetActiveContent();
            const auto* node = content && content->Database ? content->Database->Find(command.Node) : nullptr;
            EXPECT_NE(node, nullptr) << id;
            if (node)
                command.QuotedCost = node->GetInteger("ResearchCost").value();
            return command;
        }

        C::PlacementCommand Building(std::string_view id, f32 x)
        {
            C::PlacementCommand command = C::BuildingAt(ContentRef::FromId(id), 0, x, 30.0f);
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(command.Definition) : nullptr;
            EXPECT_NE(definition, nullptr) << id;
            if (definition)
                command.QuotedCost = definition->GetInteger("Cost").value();
            return command;
        }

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

        // A refusal at submission: nothing changes, and the reason says why in words.
        template<typename T>
        void ExpectRefused(Scene& scene, std::string_view command, const T& payload, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, command, payload);
            EXPECT_FALSE(receipt.Accepted) << command;
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        void AdvanceTo(Scene& scene, u64 when)
        {
            // Speed 0: as fast as the step budget allows (none in these worlds).
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 200 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        Ledger::Money Balance(const Scene& scene, Ledger::Account account)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, C::kBook) : nullptr;
            EXPECT_NE(book, nullptr);
            return book ? Ledger::Balance(*book, account) : -1;
        }

        R::NodeStatus Status(const Scene& scene, std::string_view node)
        {
            const auto content = Content::ForScene(scene);
            EXPECT_TRUE(content);
            return content ? R::StatusOf(*content, R::Find(scene), node, R::TechYear(scene)) : R::NodeStatus::NeedsPrerequisite;
        }

        // The published row of one key in a view's key column, or -1.
        i32 RowOf(Scene& scene, std::string_view view, std::string_view keyColumn, std::string_view id)
        {
            const auto keys = scene.GetGameState().Views.GetColumn<u64>(view, keyColumn);
            for (sizet row = 0; row < keys.size(); ++row)
            {
                if (keys[row] == ContentRef::FromId(id).Value)
                    return static_cast<i32>(row);
            }
            return -1;
        }

        u32 PublishedStatus(Scene& scene, std::string_view node)
        {
            const i32 row = RowOf(scene, R::kNodesView, "NodeKey", node);
            EXPECT_GE(row, 0) << node;
            return row < 0 ? ~0u : scene.GetGameState().Views.GetColumn<u32>(R::kNodesView, "Status")[row];
        }

        bool PublishedAvailable(Scene& scene, std::string_view definition)
        {
            const i32 row = RowOf(scene, R::kUnlocksView, "DefinitionKey", definition);
            EXPECT_GE(row, 0) << definition;
            return row >= 0 && scene.GetGameState().Views.GetColumn<u32>(R::kUnlocksView, "Available")[row] == 1;
        }
    } // namespace

    using KestrelResearch = KestrelSceneTest;

    // Acceptance: a node gated to 1958 cannot be researched in October 1957, even with
    // every prerequisite met; on 1 November 1957, before that winter, the same command is applied.
    TEST_F(KestrelResearch, ANodeGatedTo1958ComesOnTheFirstOfNovember1957AndNotADayEarlier)
    {
        StartWorld(*m_Scene, { 1957, 10, 31 });
        ASSERT_EQ(R::TechYear(*m_Scene), 1957);
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.chairlift"));
        ASSERT_EQ(Status(*m_Scene, "kestrel.tech.chairlift"), R::NodeStatus::Unlocked) << "the prerequisite is met";

        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.double_chairlift"), R::NodeStatus::NeedsYear);
        EXPECT_EQ(PublishedStatus(*m_Scene, "kestrel.tech.double_chairlift"), static_cast<u32>(R::NodeStatus::NeedsYear));
        ExpectRefused(*m_Scene, R::kResearchCommand, Request("kestrel.tech.double_chairlift"),
                      "Double chairlifts becomes available on 1 November 1957.");
        // A command queued the day before is checked again when it is applied.
        const auto* validator = GameModuleHost::GetActive()->FindCommand(R::kResearchCommand);
        ASSERT_NE(validator, nullptr);
        const auto early = Request("kestrel.tech.double_chairlift");
        EXPECT_FALSE(validator->Validate(*m_Scene, &early).Accepted);

        AdvanceTo(*m_Scene, kSecondsPerDay);
        ASSERT_EQ(R::TechYear(*m_Scene), 1958);
        EXPECT_EQ(PublishedStatus(*m_Scene, "kestrel.tech.double_chairlift"), static_cast<u32>(R::NodeStatus::Available))
            << "the view is published again on the day";
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.double_chairlift"));
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.double_chairlift"), R::NodeStatus::Unlocked);
        EXPECT_TRUE(PublishedAvailable(*m_Scene, "kestrel.lift.double_chair"));
    }

    // A game saved the day before and loaded gets the technology on the day, and an advance over years finds
    // everything those years brought. Every technology keeps the day it comes on, whenever it is looked at.
    TEST_F(KestrelResearch, ASavedGameGetsNewTechnologyOnItsDayAndAnAdvanceSkipsNone)
    {
        StartWorld(*m_Scene, { 1951, 10, 31 });
        const auto firstDay = [](Scene& scene, std::string_view node)
        {
            const i32 row = RowOf(scene, R::kNodesView, "NodeKey", node);
            return row < 0 ? 0 : scene.GetGameState().Views.GetColumn<i32>(R::kNodesView, "FirstDay")[row];
        };
        EXPECT_EQ(firstDay(*m_Scene, "kestrel.tech.roller_packing"), 19511101);
        EXPECT_EQ(firstDay(*m_Scene, "kestrel.tech.snow_guns"), 19621101);
        EXPECT_EQ(firstDay(*m_Scene, "kestrel.tech.t_bar"), 19511031) << "not before the world began";
        AdvanceTo(*m_Scene, kSecondsPerDay - 60);
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.roller_packing"), R::NodeStatus::NeedsYear);

        const auto payload = SaveGameSerializer::CaptureSceneState(*m_Scene);
        Ref<Scene> loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, payload));
        loaded->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(PublishedStatus(*loaded, "kestrel.tech.roller_packing"), static_cast<u32>(R::NodeStatus::NeedsYear));
        AdvanceTo(*loaded, kSecondsPerDay);
        EXPECT_EQ(PublishedStatus(*loaded, "kestrel.tech.roller_packing"), static_cast<u32>(R::NodeStatus::Available));
        EXPECT_EQ(firstDay(*loaded, "kestrel.tech.roller_packing"), 19511101);

        AdvanceTo(*loaded, 366 * kSecondsPerDay * 4); // into November 1955
        EXPECT_EQ(Status(*loaded, "kestrel.tech.chairlift"), R::NodeStatus::NeedsPrerequisite) << "its year has come";
        EXPECT_EQ(Status(*loaded, "kestrel.tech.double_chairlift"), R::NodeStatus::NeedsYear);
    }

    // The first winter is as it was: a new game begins on 1 November 1950 with what it always had.
    TEST_F(KestrelResearch, ANewGameBeginsWithWhatItAlwaysHad)
    {
        StartWorld(*m_Scene, { 1950, 11, 1 });
        const auto content = Content::ForScene(*m_Scene);
        ASSERT_TRUE(content);
        for (const auto* node : content->GetDefinitions(Content::kTechNode))
        {
            const bool here = Status(*m_Scene, node->Id.ToView()) != R::NodeStatus::NeedsYear;
            EXPECT_EQ(here, node->GetInteger("Year").value() == 1950) << node->Id.ToView();
        }
    }

    // The year gate binds with or without prerequisites: a node whose year has
    // not come reports the year first, and one whose prerequisite is missing
    // names it.
    TEST_F(KestrelResearch, EveryRefusalSaysWhyInWordsAndChangesNothing)
    {
        StartWorld(*m_Scene, {}, 1000); // first aid (800) is affordable, the T-bar (5,000) is not
        ExpectRefused(*m_Scene, R::kResearchCommand, Request("kestrel.tech.chairlift"), "Single chairlifts becomes available on 1 November 1954.");
        ExpectRefused(*m_Scene, R::kResearchCommand, Request("kestrel.tech.rope_tow"), "Rope tows is already known; it needs no research.");
        ExpectRefused(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"), "Insufficient funds in the resort ledger for T-bar lifts.");
        auto stale = Request("kestrel.tech.first_aid");
        stale.QuotedCost += 1;
        ExpectRefused(*m_Scene, R::kResearchCommand, stale, "The research cost changed.");
        R::ResearchCommand unknown;
        unknown.Node = ContentRef::FromId("kestrel.tech.teleporter");
        ExpectRefused(*m_Scene, R::kResearchCommand, unknown, "not in this world's content");
        R::ResearchCommand building;
        building.Node = ContentRef::FromId("kestrel.building.hut");
        ExpectRefused(*m_Scene, R::kResearchCommand, building, "not in this world's content");

        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.first_aid"));
        ExpectRefused(*m_Scene, R::kResearchCommand, Request("kestrel.tech.first_aid"), "Mountain first aid is already researched.");

        // Grooming: rollers come in 1952 and need boot packing, which is known.
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.boot_packing"), R::NodeStatus::Unlocked);
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.roller_packing"), R::NodeStatus::NeedsYear);
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.machine_grooming"), R::NodeStatus::NeedsYear);
    }

    // A prerequisite that is missing is named; the year comes first when both are
    // missing.
    TEST_F(KestrelResearch, AMissingPrerequisiteIsNamedOnceTheYearHasCome)
    {
        StartWorld(*m_Scene, { 1956, 1, 1 });
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.chairlift"), R::NodeStatus::NeedsPrerequisite);
        ExpectRefused(*m_Scene, R::kResearchCommand, Request("kestrel.tech.chairlift"), "Single chairlifts needs T-bar lifts researched first.");
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.double_chairlift"), R::NodeStatus::NeedsYear);
        const i32 row = RowOf(*m_Scene, R::kNodesView, "NodeKey", "kestrel.tech.chairlift");
        ASSERT_GE(row, 0);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(R::kNodesView, "MissingPrerequisite")[row], ContentRef::FromId("kestrel.tech.t_bar").Value);
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.chairlift"), R::NodeStatus::Available);
    }

    // Acceptance (native half): researching a technology makes what needs it
    // available at once: the Kestrel.Unlocks row the lift tools read turns on, and
    // construction accepts the building it refused.
    TEST_F(KestrelResearch, ResearchUnlocksTheLiftTypeAndTheBuildingThatNeedIt)
    {
        StartWorld(*m_Scene);
        EXPECT_TRUE(PublishedAvailable(*m_Scene, "kestrel.lift.rope_tow")) << "rope tows are known in 1950";
        EXPECT_FALSE(PublishedAvailable(*m_Scene, "kestrel.lift.t_bar"));
        EXPECT_TRUE(PublishedAvailable(*m_Scene, "kestrel.building.hut"));
        EXPECT_FALSE(PublishedAvailable(*m_Scene, "kestrel.building.ski_school"));
        const i32 tBarRow = RowOf(*m_Scene, R::kUnlocksView, "DefinitionKey", "kestrel.lift.t_bar");
        ASSERT_GE(tBarRow, 0);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(R::kUnlocksView, "MissingTech")[tBarRow], ContentRef::FromId("kestrel.tech.t_bar").Value);

        ExpectRefused(*m_Scene, C::kPlace, Building("kestrel.building.ski_school", 30.0f),
                      "Needs research: Ski school has not been researched yet.");

        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        EXPECT_TRUE(PublishedAvailable(*m_Scene, "kestrel.lift.t_bar"));
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(R::kUnlocksView, "MissingTech")[tBarRow], 0u);
        EXPECT_FALSE(PublishedAvailable(*m_Scene, "kestrel.lift.single_chair")) << "chairlifts wait for 1955";

        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.ski_school"));
        EXPECT_TRUE(PublishedAvailable(*m_Scene, "kestrel.building.ski_school"));
        Apply(*m_Scene, C::kPlace, Building("kestrel.building.ski_school", 30.0f));
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 1));
    }

    // Research costs post to the ledger: one balanced Research expense per node,
    // paid from cash, in the month it was researched.
    TEST_F(KestrelResearch, ResearchPostsOneBalancedResearchExpenseToTheResortBook)
    {
        StartWorld(*m_Scene);
        const Ledger::Money cash = Balance(*m_Scene, Ledger::Account::Cash);
        const u64 postings = Ledger::Find(*m_Scene)->PostingCount;
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.ski_school"));
        EXPECT_EQ(Ledger::Find(*m_Scene)->PostingCount, postings + 2);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Research), 500'000 + 150'000);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Cash), cash - 650'000);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
        const auto month = Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, { 1950, 1 });
        EXPECT_EQ(month.Flow(Ledger::Account::Research), 650'000);
        EXPECT_EQ(month.OperatingExpenses, 650'000) << "research is an operating expense, not capex";
        EXPECT_EQ(month.Capex, 0);
        const auto* research = R::Find(*m_Scene);
        ASSERT_NE(research, nullptr);
        ASSERT_EQ(research->Researched.Num(), 2);
        EXPECT_EQ(research->Researched[0].Node.ToView(), "kestrel.tech.ski_school") << "sorted by node ID";
        EXPECT_EQ(research->Researched[0].Paid, 150'000);
        EXPECT_EQ(research->Researched[1].Paid, 500'000);
    }

    // Saves round-trip unlock state and research progress: the restored world has
    // the same digest, the same unlocks, and continues to the same state.
    TEST_F(KestrelResearch, SaveRestoresResearchAndContinuesWithTheSameDigest)
    {
        StartWorld(*m_Scene);
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        AdvanceTo(*m_Scene, 3 * kSecondsPerDay);
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.first_aid"));
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        const auto* research = R::Find(*restored);
        ASSERT_NE(research, nullptr);
        ASSERT_EQ(research->Researched.Num(), 2);
        EXPECT_EQ(research->Researched[0].Node.ToView(), "kestrel.tech.first_aid");
        EXPECT_EQ(research->Researched[0].ResearchedAt, 3 * kSecondsPerDay);
        EXPECT_EQ(research->Researched[1].Node.ToView(), "kestrel.tech.t_bar");
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_TRUE(PublishedAvailable(*restored, "kestrel.lift.t_bar")) << "the restored world publishes its unlocks";
        EXPECT_TRUE(PublishedAvailable(*restored, "kestrel.building.first_aid_hut"));

        for (auto scene : { m_Scene, restored })
        {
            Apply(*scene, R::kResearchCommand, Request("kestrel.tech.ski_school"));
            AdvanceTo(*scene, 40 * kSecondsPerDay);
        }
        EXPECT_NE(StateDigest::Compute(*restored), before);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    // A save from another research format, or a list this module could not have
    // written, is refused with the whole load and an error naming the reason.
    TEST_F(KestrelResearch, AnOldOrInconsistentResearchSaveIsRefusedLoudly)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelResearchComponent");
        ASSERT_NE(info, nullptr);
        KestrelResearchComponent research;
        research.Researched.Add({ FString("kestrel.tech.first_aid"), 10, 80'000 });
        research.Researched.Add({ FString("kestrel.tech.t_bar"), 20, 500'000 });
        std::vector<u8> bytes;
        {
            FMemoryWriter writer(bytes);
            info->SerializeSaveGame(writer, &research);
        }
        {
            KestrelResearchComponent loaded;
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &loaded);
            ASSERT_FALSE(reader.IsError());
            ASSERT_EQ(loaded.Researched.Num(), 2);
            EXPECT_EQ(loaded.Researched[1].Node.ToView(), "kestrel.tech.t_bar");
            EXPECT_EQ(loaded.Researched[1].ResearchedAt, 20u);
            EXPECT_EQ(loaded.Researched[1].Paid, 500'000);
        }

        u32 savedVersion = 0;
        std::memcpy(&savedVersion, bytes.data(), sizeof(u32));
        ASSERT_EQ(savedVersion, 1u) << "the format version leads the block";
        for (const u32 other : { 0u, 2u })
        {
            auto foreign = bytes;
            std::memcpy(foreign.data(), &other, sizeof(other));
            KestrelResearchComponent loaded;
            FMemoryReader reader(foreign);
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << "format " << other << " is refused";
            EXPECT_EQ(loaded.Researched.Num(), 0) << "and leaves nothing behind";
        }

        // Out of order: written by nothing this module does.
        KestrelResearchComponent unordered;
        unordered.Researched.Add({ FString("kestrel.tech.t_bar"), 20, 500'000 });
        unordered.Researched.Add({ FString("kestrel.tech.first_aid"), 10, 80'000 });
        std::vector<u8> unorderedBytes;
        {
            FMemoryWriter writer(unorderedBytes);
            info->SerializeSaveGame(writer, &unordered);
        }
        KestrelResearchComponent loaded;
        FMemoryReader reader(unorderedBytes);
        info->SerializeSaveGame(reader, &loaded);
        EXPECT_TRUE(reader.IsError()) << "an unsorted list is refused";
        EXPECT_EQ(loaded.Researched.Num(), 0);

        // And a scene save holding it is refused as a whole.
        StartWorld(*m_Scene);
        Apply(*m_Scene, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        const_cast<KestrelResearchComponent*>(R::Find(*m_Scene))->Researched[0].Paid = -1;
        const auto corrupt = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto fresh = Scene::Create();
        fresh->SetRenderingEnabled(false);
        EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(*fresh, corrupt));
    }

    // An archive that cannot report its size (TotalSize is INDEX_NONE) cannot bound
    // a record count by the bytes left; the research and construction blocks then
    // load on the count limit alone instead of refusing every save.
    TEST_F(KestrelResearch, SaveBlocksLoadFromAnArchiveThatDoesNotKnowItsSize)
    {
        struct UnsizedReader : FMemoryReader
        {
            using FMemoryReader::FMemoryReader;
            [[nodiscard]] i64 TotalSize() override
            {
                return INDEX_NONE;
            }
        };
        const auto roundTrip = [](std::string_view component, void* written, void* loaded)
        {
            const GameComponentInfo* info = GameModuleHost::FindActiveComponent(component);
            ASSERT_NE(info, nullptr) << component;
            std::vector<u8> bytes;
            {
                FMemoryWriter writer(bytes);
                info->SerializeSaveGame(writer, written);
            }
            UnsizedReader reader(bytes);
            info->SerializeSaveGame(reader, loaded);
            EXPECT_FALSE(reader.IsError()) << component;
        };
        KestrelResearchComponent research;
        research.Researched.Add({ FString("kestrel.tech.t_bar"), 20, 500'000 });
        KestrelResearchComponent researchLoaded;
        roundTrip("KestrelResearchComponent", &research, &researchLoaded);
        ASSERT_EQ(researchLoaded.Researched.Num(), 1);
        EXPECT_EQ(researchLoaded.Researched[0].Paid, 500'000);

        KestrelConstructionComponent site;
        site.Parcel = kTerrainId;
        KestrelConstructionComponent siteLoaded;
        roundTrip("KestrelConstructionComponent", &site, &siteLoaded);
        EXPECT_EQ(siteLoaded.Parcel, kTerrainId);
    }

    // Unlock state is part of the state digest: two worlds that differ only in one
    // research record digest differently, and the parts name Kestrel.Research.
    // The control: the same two worlds without that record digest the same.
    TEST_F(KestrelResearch, UnlockStateChangesTheDigestAndOnlyItsSection)
    {
        StartWorld(*m_Scene);
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        other->PinGameContent();
        StartWorld(*other);
        ASSERT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*other)) << "control: equal worlds digest equal";

        auto& record = R::Ensure(*other);
        record.Researched.Add({ FString("kestrel.tech.t_bar"), 0, 500'000 });
        ++record.Revision;
        EXPECT_NE(StateDigest::Compute(*m_Scene), StateDigest::Compute(*other));
        const auto parts = StateDigest::ComputeParts(*m_Scene);
        const auto otherParts = StateDigest::ComputeParts(*other);
        ASSERT_EQ(parts.size(), otherParts.size());
        std::vector<std::string> differing;
        for (sizet i = 0; i < parts.size(); ++i)
        {
            if (parts[i].Value != otherParts[i].Value)
                differing.push_back(parts[i].Name);
        }
        EXPECT_EQ(differing, std::vector<std::string>{ "Kestrel.Research" });

        // A world without the component digests as one with an empty list.
        auto& empty = R::Ensure(*m_Scene);
        ASSERT_TRUE(empty.Researched.IsEmpty());
        const auto withEmpty = StateDigest::Compute(*m_Scene);
        Simulation::WorldEntity(*m_Scene).RemoveComponent<KestrelResearchComponent>();
        EXPECT_EQ(R::Find(*m_Scene), nullptr);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), withEmpty);
    }

    // The tree is data: an edited year and a new node change research in a new
    // world with no code change, and the shipped tree's nodes keep their links.
    TEST_F(KestrelResearch, TheTreeIsDataAnEditedYearAndANewNodeNeedNoCodeChange)
    {
        const auto temp = FreshTempDir("ResearchTree");
        std::filesystem::create_directories(temp / "Assets");
        std::ofstream(temp / "Kestrel.oloproj") << "Project:\n  Name: Kestrel test\n  GameModule: Kestrel\n  AssetDirectory: Assets\n"
                                                   "  StartScene: \"\"\n  ScriptModulePath: \"\"\n";
        struct RestoreProject
        {
            Ref<Project> Active = Project::GetActive();
            Ref<AssetManagerBase> Assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ~RestoreProject()
            {
                Project::RestoreActive(Active, Assets);
            }
        } restore;
        ASSERT_TRUE(Project::Load(temp / "Kestrel.oloproj"));
        // Each edit changes the file's size, so the host sees it even within one timestamp tick.
        const auto write = [&](i64 tBarYear, std::string_view note)
        {
            std::ofstream(temp / "Assets" / "Tree.olocontent")
                << "# " << note << "\nDefinitions:\n"
                                   "  - Type: TechNode\n    Id: kestrel.tech.rope_tow\n    SchemaVersion: 2\n    Name: Rope tows\n    Year: 1950\n    ResearchCost: 0\n"
                                   "  - Type: TechNode\n    Id: kestrel.tech.t_bar\n    SchemaVersion: 2\n    Name: T-bar lifts\n    Year: "
                << tBarYear
                << "\n    ResearchCost: 5000\n    Prerequisites: [kestrel.tech.rope_tow]\n"
                   "  - Type: TechNode\n    Id: kestrel.tech.funicular\n    SchemaVersion: 2\n    Name: Funiculars\n    Year: 1950\n"
                   "    ResearchCost: 700\n    Prerequisites: [kestrel.tech.t_bar]\n"
                   "  - Type: LiftType\n    Id: kestrel.lift.funicular\n    SchemaVersion: 6\n    Name: Funicular\n    Kind: Surface\n"
                   "    CarrierCapacity: 40\n    RopeSpeed: 3\n    CarrierSpacing: 300\n    RatedCapacity: 1440\n"
                   "    BeginnerLoading: 100\n    IntermediateLoading: 100\n    ExpertLoading: 100\n"
                   "    UnloadSeconds: 5\n    PowerKilowatts: 200\n"
                   "    EnergyCostPerHour: 1\n    MaintenanceCostPerHour: 1\n    WindSlowKmh: 60\n    WindStopKmh: 80\n    WindSlowPercent: 50\n"
                   "    BaseCost: 10\n    CostPerMetre: 1\n"
                   "    MaxGradientPercent: 50\n    MinSpanMetres: 10\n    MaxSpanMetres: 150\n    StationRopeHeightMetres: 5\n"
                   "    MinTowerHeightMetres: 5\n    MaxTowerHeightMetres: 10\n    MinRopeClearanceMetres: 1\n    MaxRopeClearanceMetres: 12\n"
                   "    CatenaryMetres: 1000\n    CarrierDropMetres: 2\n    SwingDegrees: 0\n    CrossingClearanceMetres: 3\n"
                   "    MaxTowerSlopePercent: 100\n    CorridorHalfWidthMetres: 2\n    CostPerTower: 0\n"
                   "    StationPadWidthMetres: 4\n    StationPadLengthMetres: 4\n    MaxStationSlopePercent: 50\n"
                   "    BottomClearDownhillMetres: 3\n    BottomClearUphillMetres: 3\n    BottomClearLeftMetres: 3\n    BottomClearRightMetres: 3\n"
                   "    TopClearDownhillMetres: 3\n    TopClearUphillMetres: 3\n    TopClearLeftMetres: 3\n    TopClearRightMetres: 3\n"
                   "    RequiresTech: [kestrel.tech.funicular]\n";
        };

        write(1951, "gated");
        auto gated = Scene::Create();
        gated->SetRenderingEnabled(false);
        StartWorld(*gated);
        ExpectRefused(*gated, R::kResearchCommand, Request("kestrel.tech.t_bar"), "T-bar lifts becomes available on 1 November 1950.");
        EXPECT_EQ(Status(*gated, "kestrel.tech.funicular"), R::NodeStatus::NeedsPrerequisite);

        write(1950, "the T-bar year edited");
        auto open = Scene::Create();
        open->SetRenderingEnabled(false);
        StartWorld(*open);
        Apply(*open, R::kResearchCommand, Request("kestrel.tech.t_bar"));
        EXPECT_FALSE(PublishedAvailable(*open, "kestrel.lift.funicular"));
        Apply(*open, R::kResearchCommand, Request("kestrel.tech.funicular"));
        EXPECT_TRUE(PublishedAvailable(*open, "kestrel.lift.funicular")) << "a node added as data unlocks a lift added as data";
        EXPECT_EQ(Status(*gated, "kestrel.tech.t_bar"), R::NodeStatus::NeedsYear) << "the running world keeps the content it pinned (D-1)";
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    using KestrelResearchScript = KestrelScriptTest;

    // Acceptance (player's side): the C# build tools and lift availability, as the
    // build mode and the build menu read them, before and after the T-bar and the
    // ski school are researched through the panel's command.
    TEST_F(KestrelResearchScript, UnlockingTheTBarAndTheSkiSchoolReachesTheBuildTools)
    {
        ScriptClass checks("Kestrel", "ResearchChecks");
        const auto run = [&](const char* name, const char* argument = nullptr)
        {
            MonoMethod* method = checks.GetMethod(name, argument ? 1 : 0);
            ASSERT_NE(method, nullptr) << name;
            bool threw = false;
            if (argument)
            {
                void* args[] = { ScriptEngine::CreateString(argument) };
                (void)checks.InvokeMethod(nullptr, method, args, &threw);
            }
            else
                (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
            EXPECT_FALSE(threw) << name << (argument ? std::string(" ") + argument : "");
        };
        run("Text");
        // The live editor's first frame: build mode loads its tools before the world's first step.
        run("BeforePublish");
        StartWorld(*m_Scene);
        RunFrames(1, 0.0f);
        run("BeforeResearch");
        run("Submit", "kestrel.tech.t_bar");
        run("Submit", "kestrel.tech.ski_school");
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 2u);
        RunFrames(1, 0.0f);
        EXPECT_EQ(Status(*m_Scene, "kestrel.tech.t_bar"), R::NodeStatus::Unlocked);
        run("AfterResearch");
    }
#endif
} // namespace Kestrel::Tests
