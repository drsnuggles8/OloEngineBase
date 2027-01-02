#include "OloEnginePCH.h"

#include "Kestrel/Research/KestrelResearch.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <unordered_map>
#include <utility>

namespace Kestrel::Research
{
    using namespace OloEngine;

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Component = KestrelResearchComponent;

        // The book research pays from: the resort's, the one construction uses.
        constexpr Ledger::BookKey kBook = Construction::kBook;

        // 1: the researched list (#1752).
        constexpr u32 kSaveVersion = 1;
        constexpr u32 kMaxRecords = 1u << 16;
        // Fixed-width fields, plus the minimum FString length prefix.
        constexpr u32 kMinRecordBytes = 4 + 8 + 8;

        constexpr std::string_view kMonthClosePending = "Research waits until the ledger closes the previous month.";

        Component* FindWritable(Scene& scene)
        {
            return const_cast<Component*>(Find(std::as_const(scene)));
        }

        const ResearchRecord* FindRecord(const Component& research, std::string_view node)
        {
            const auto it = std::lower_bound(research.Researched.begin(), research.Researched.end(), node,
                                             [](const ResearchRecord& record, std::string_view key)
                                             { return record.Node.ToView() < key; });
            return it != research.Researched.end() && it->Node.ToView() == node ? &*it : nullptr;
        }

        Ledger::LedgerMonth Month(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            const CalendarDate date = Calendar::DateOf(clock ? clock->State.Now : 0, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
            return { date.Year, date.Month };
        }

        // The day a node of `year` comes.
        struct Arrival
        {
            i32 Year;
            u32 Month = kArrivalMonth;
            u32 Day = kArrivalDay;
        };
        Arrival ArrivalOf(const ContentDefinition& node)
        {
            return { static_cast<i32>(node.GetInteger("Year").value()) - 1 };
        }

        std::string Words(i32 year, u32 month, u32 day)
        {
            static constexpr std::array kMonths{ "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
            return std::format("{} {} {}", day, kMonths[month - 1], year);
        }

        bool MonthClosePending(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            return clock && Clock::PendingMonthEnd(clock->State, Clock::ConfigOf(*clock)) != Clock::kNever;
        }

        std::string NameOf(const ContentDefinition& definition)
        {
            return std::string(definition.GetString("Name").value_or(definition.Id.ToView()));
        }

        // Statuses of every node, memoised: prerequisites are acyclic (the schema
        // checks), so the recursion ends, and each node is decided once.
        class Statuses
        {
          public:
            Statuses(const ContentDatabase& content, const Component* research, i32 year)
                : m_Content(content), m_Research(research), m_Year(year)
            {
            }

            NodeStatus Of(std::string_view id)
            {
                if (const auto it = m_Memo.find(std::string(id)); it != m_Memo.end())
                    return it->second;
                const NodeStatus status = Decide(id);
                m_Memo.emplace(std::string(id), status);
                return status;
            }

            // The ID of the first prerequisite of `node` that is not unlocked (an ID
            // this content does not hold counts as not unlocked), or null.
            const FString* MissingPrerequisite(const ContentDefinition& node)
            {
                for (const FString& prerequisite : node.GetReferences("Prerequisites"))
                {
                    if (Of(prerequisite.ToView()) != NodeStatus::Unlocked)
                        return &prerequisite;
                }
                return nullptr;
            }

            [[nodiscard]] const ContentDatabase& Content() const
            {
                return m_Content;
            }

          private:
            NodeStatus Decide(std::string_view id)
            {
                const ContentDefinition* node = m_Content.Find(id);
                if (!node || node->Type.ToView() != Content::kTechNode)
                    return NodeStatus::NeedsPrerequisite;
                if (m_Research && FindRecord(*m_Research, id))
                    return NodeStatus::Unlocked;
                if (m_Year < node->GetInteger("Year").value())
                    return NodeStatus::NeedsYear;
                if (MissingPrerequisite(*node))
                    return NodeStatus::NeedsPrerequisite;
                return node->GetInteger("ResearchCost").value() == 0 ? NodeStatus::Unlocked : NodeStatus::Available;
            }

            const ContentDatabase& m_Content;
            const Component* m_Research;
            i32 m_Year;
            std::unordered_map<std::string, NodeStatus> m_Memo;
        };

        // Why `node` cannot be researched or used yet, in words for the player.
        std::string Explain(Statuses& statuses, const ContentDefinition& node, NodeStatus status)
        {
            switch (status)
            {
                case NodeStatus::NeedsYear:
                {
                    const Arrival arrival = ArrivalOf(node);
                    return std::format("{} becomes available on {}.", NameOf(node), Words(arrival.Year, arrival.Month, arrival.Day));
                }
                case NodeStatus::NeedsPrerequisite:
                    if (const FString* missing = statuses.MissingPrerequisite(node))
                    {
                        if (const ContentDefinition* prerequisite = statuses.Content().Find(missing->ToView()))
                            return std::format("{} needs {} researched first.", NameOf(node), NameOf(*prerequisite));
                        return std::format("{} needs '{}', which is not in this world's content.", NameOf(node), missing->ToView());
                    }
                    return std::format("{} needs a technology that is not in this world's content.", NameOf(node));
                case NodeStatus::Available:
                    return std::format("{} has not been researched yet.", NameOf(node));
                case NodeStatus::Unlocked:
                    break;
            }
            return {};
        }

        void SerializeSave(FArchive& ar, Component& research)
        {
            u32 version = kSaveVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveVersion)
            {
                OLO_ERROR("[Kestrel.Research] The save's research is format {}; this build reads format {}. The load is refused "
                          "rather than misreading which technologies the resort owns: load a save made by this build, or start "
                          "a new game.",
                          version, kSaveVersion);
                research = {};
                ar.SetError();
                return;
            }
            u32 count = static_cast<u32>(research.Researched.Num());
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || count > kMaxRecords || !CountFitsRemainingBytes(ar, static_cast<u64>(count) * kMinRecordBytes))
                {
                    OLO_ERROR("[Kestrel.Research] The save's research list is truncated or too long ({} records); the load is refused.", count);
                    research = {};
                    ar.SetError();
                    return;
                }
                research.Researched.SetNum(static_cast<i32>(count));
            }
            for (ResearchRecord& record : research.Researched)
            {
                ar << record.Node << record.ResearchedAt << record.Paid;
                if (ar.IsError())
                    break;
            }
            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                research = {};
                return;
            }
            // A save is a file from outside the process: refuse a list this module
            // could not have produced.
            for (i32 i = 0; i < research.Researched.Num(); ++i)
            {
                const ResearchRecord& record = research.Researched[i];
                const bool ordered = i == 0 || research.Researched[i - 1].Node.ToView() < record.Node.ToView();
                if (!ordered || record.Paid < 0 || !record.Node.ToView().starts_with("kestrel.tech."))
                {
                    OLO_ERROR("[Kestrel.Research] The save's research list is inconsistent at record {} ('{}'); the load is refused.",
                              i, record.Node.ToView());
                    research = {};
                    ar.SetError();
                    return;
                }
            }
            ++research.Revision;
        }

        bool PublishNodes(GameStateViewStore& views, const ContentDatabase& content, const Component& research, Statuses& statuses, const CalendarConfig& calendar)
        {
            const auto nodes = content.GetDefinitions(Content::kTechNode);
            auto rows = views.BeginPublish(kNodesView, static_cast<u32>(nodes.Num()));
            if (!rows.IsValid())
                return false;
            const auto keys = rows.Column<u64>("NodeKey");
            const auto status = rows.Column<u32>("Status");
            const auto firstDays = rows.Column<i32>("FirstDay");
            const auto costs = rows.Column<i64>("Cost");
            const auto researchedAt = rows.Column<u64>("ResearchedAt");
            const auto blocking = rows.Column<u64>("MissingPrerequisite");
            for (i32 row = 0; row < nodes.Num(); ++row)
            {
                const ContentDefinition& node = *nodes[row];
                const ResearchRecord* record = FindRecord(research, node.Id.ToView());
                keys[row] = ContentRef::FromId(node.Id.ToView()).Value;
                status[row] = static_cast<u32>(statuses.Of(node.Id.ToView()));
                // No day is earlier than the world: SecondsOf gives its first second for one.
                const Arrival arrival = ArrivalOf(node);
                const CalendarDate first = Calendar::DateOf(Calendar::SecondsOf(arrival.Year, arrival.Month, arrival.Day, 0, calendar), calendar);
                firstDays[row] = first.Year * 10'000 + static_cast<i32>(first.Month * 100 + first.Day);
                costs[row] = node.GetInteger("ResearchCost").value();
                researchedAt[row] = record ? record->ResearchedAt : 0;
                const FString* missingPrerequisite = statuses.MissingPrerequisite(node);
                blocking[row] = missingPrerequisite ? ContentRef::FromId(missingPrerequisite->ToView()).Value : 0;
            }
            return true;
        }

        bool PublishUnlocks(GameStateViewStore& views, const ContentDatabase& content, Statuses& statuses)
        {
            TArray<const ContentDefinition*> gated;
            for (const ContentDefinition& definition : content.GetAllDefinitions())
            {
                if (definition.FindValue(kRequiresTechField))
                    gated.Add(&definition);
            }
            auto rows = views.BeginPublish(kUnlocksView, static_cast<u32>(gated.Num()));
            if (!rows.IsValid())
                return false;
            const auto definitionKeys = rows.Column<u64>("DefinitionKey");
            const auto available = rows.Column<u32>("Available");
            const auto missing = rows.Column<u64>("MissingTech");
            for (i32 row = 0; row < gated.Num(); ++row)
            {
                const ContentDefinition& definition = *gated[row];
                u64 firstMissing = 0;
                for (const FString& required : definition.GetReferences(kRequiresTechField))
                {
                    if (statuses.Of(required.ToView()) != NodeStatus::Unlocked)
                    {
                        firstMissing = ContentRef::FromId(required.ToView()).Value;
                        break;
                    }
                }
                definitionKeys[row] = ContentRef::FromId(definition.Id.ToView()).Value;
                available[row] = firstMissing == 0 ? 1u : 0u;
                missing[row] = firstMissing;
            }
            return true;
        }

        void Publish(Scene& scene, Timestep)
        {
            Component* research = FindWritable(scene);
            if (!research)
                return;
            const auto content = Content::ForScene(scene);
            if (!content)
                return;
            auto& views = scene.GetGameState().Views;
            const i32 year = TechYear(scene);
            if (research->PublishedRevision == research->Revision && research->PublishedYear == year && views.GetVersion(kNodesView) != 0)
                return;

            // Each view is written by its own writer, which publishes when it ends:
            // a view that cannot be published never leaves the other half-filled.
            Statuses statuses(*content, research, year);
            const auto* clock = Clock::Find(scene);
            const bool nodes = PublishNodes(views, *content, *research, statuses, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
            const bool unlocks = PublishUnlocks(views, *content, statuses);
            if (!nodes || !unlocks)
            {
                static bool s_Reported = false;
                if (!std::exchange(s_Reported, true))
                    OLO_ERROR("[Kestrel.Research] The active module does not declare the {} view; research cannot be shown.",
                              nodes ? kUnlocksView : kNodesView);
                return; // kept unpublished: GetVersion stays 0 and readers report research as unavailable
            }
            research->PublishedRevision = research->Revision;
            research->PublishedYear = year;
        }
    } // namespace

    const KestrelResearchComponent* Find(const Scene& scene)
    {
        const Component* found = nullptr;
        u64 foundId = 0;
        auto view = scene.GetAllEntitiesWith<IDComponent, Component>();
        for (const auto entity : view)
        {
            const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
            if (!found || id < foundId)
            {
                found = &view.get<Component>(entity);
                foundId = id;
            }
        }
        return found;
    }

    KestrelResearchComponent& Ensure(Scene& scene)
    {
        if (Component* existing = FindWritable(scene))
            return *existing;
        // On the world entity: a fixed id, the same in every run of the scene.
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    i32 TechYear(const Scene& scene)
    {
        const auto* clock = Clock::Find(scene);
        const CalendarDate date = Calendar::DateOf(clock ? clock->State.Now : 0, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
        return date.Year + (date.Month > kArrivalMonth || (date.Month == kArrivalMonth && date.Day >= kArrivalDay) ? 1 : 0);
    }

    NodeStatus StatusOf(const ContentDatabase& content, const KestrelResearchComponent* research, std::string_view nodeId, i32 year)
    {
        Statuses statuses(content, research, year);
        return statuses.Of(nodeId);
    }

    bool AreUnlocked(const Scene& scene, const ContentDatabase& content, std::span<const FString> requiredTech, std::string* outReason)
    {
        if (requiredTech.empty())
            return true;
        const i32 year = TechYear(scene);
        Statuses statuses(content, Find(scene), year);
        for (const FString& required : requiredTech)
        {
            const NodeStatus status = statuses.Of(required.ToView());
            if (status == NodeStatus::Unlocked)
                continue;
            if (outReason)
            {
                const ContentDefinition* node = content.Find(required.ToView());
                *outReason = node ? std::format("Needs research: {}", Explain(statuses, *node, status))
                                  : std::format("Needs research: '{}' is not in this world's content.", required.ToView());
            }
            return false;
        }
        return true;
    }

    GameCommandVerdict Validate(const Scene& scene, const ResearchCommand& command)
    {
        std::string reason;
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return Verdict::Refuse(std::move(reason));
        const ContentDefinition* node = content->Find(command.Node);
        if (!node || node->Type.ToView() != Content::kTechNode)
            return Verdict::Refuse("This technology is not in this world's content.");
        const Ledger::Money cost = node->GetInteger("ResearchCost").value();
        if (cost != command.QuotedCost)
            return Verdict::Refuse("The research cost changed. Refresh the research panel and try again.");

        const i32 year = TechYear(scene);
        const Component* research = Find(scene);
        Statuses statuses(*content, research, year);
        const NodeStatus status = statuses.Of(node->Id.ToView());
        if (status == NodeStatus::Unlocked)
        {
            return Verdict::Refuse(research && FindRecord(*research, node->Id.ToView())
                                       ? std::format("{} is already researched.", NameOf(*node))
                                       : std::format("{} is already known; it needs no research.", NameOf(*node)));
        }
        if (status != NodeStatus::Available)
            return Verdict::Refuse(Explain(statuses, *node, status));
        if (MonthClosePending(scene))
            return Verdict::Refuse(std::string(kMonthClosePending));

        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
        if (!book)
            return Verdict::Refuse("The resort's ledger is unavailable.");
        if (Ledger::Balance(*book, Ledger::Account::Cash) < cost)
            return Verdict::Refuse(std::format("Insufficient funds in the resort ledger for {}.", NameOf(*node)));
        return Verdict::Accept();
    }

    GameCommandVerdict Apply(Scene& scene, const ResearchCommand& command)
    {
        // Revalidated at apply: a queued command meets the world as it is now.
        if (const auto verdict = Validate(scene, command); !verdict.Accepted)
            return verdict;
        const auto content = Content::ForScene(scene);
        const ContentDefinition& node = *content->Find(command.Node);
        const Ledger::Money cost = node.GetInteger("ResearchCost").value();

        auto* ledger = Ledger::Find(scene);
        if (const auto error = Ledger::RecordExpense(*ledger, kBook, Month(scene), Ledger::ExpenseCategory::Research, cost);
            error != Ledger::PostingError::None)
            return Verdict::Refuse(std::string(Ledger::Describe(error)));

        Component& research = Ensure(scene);
        ResearchRecord record;
        record.Node = node.Id;
        record.ResearchedAt = Clock::Now(scene);
        record.Paid = cost;
        const auto at = std::lower_bound(research.Researched.begin(), research.Researched.end(), node.Id.ToView(),
                                         [](const ResearchRecord& existing, std::string_view key)
                                         { return existing.Node.ToView() < key; });
        research.Researched.Insert(std::move(record), static_cast<i32>(at - research.Researched.begin()));
        ++research.Revision;
        return Verdict::Accept();
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        // A scene without the component digests as an empty one: the world's
        // start gives it exactly that.
        const Component* research = Find(scene);
        const u64 count = research ? static_cast<u64>(research->Researched.Num()) : 0;
        hasher.WriteU64(count);
        if (!research)
            return;
        for (const ResearchRecord& record : research->Researched)
        {
            hasher.WriteString(record.Node.ToView());
            hasher.WriteU64(record.ResearchedAt);
            hasher.WriteI64(record.Paid);
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes("Kestrel.ResearchView");
        registry.AddCommand<ResearchCommand>(std::string(kResearchCommand), &Validate, &Apply);
        registry.AddStateView({ std::string(kNodesView),
                                { { "NodeKey", GameViewColumnType::U64 },
                                  { "Status", GameViewColumnType::U32 },
                                  { "FirstDay", GameViewColumnType::I32 },
                                  { "Cost", GameViewColumnType::I64 },
                                  { "ResearchedAt", GameViewColumnType::U64 },
                                  { "MissingPrerequisite", GameViewColumnType::U64 } } });
        registry.AddStateView({ std::string(kUnlocksView),
                                { { "DefinitionKey", GameViewColumnType::U64 },
                                  { "Available", GameViewColumnType::U32 },
                                  { "MissingTech", GameViewColumnType::U64 } } });
    }
} // namespace Kestrel::Research
