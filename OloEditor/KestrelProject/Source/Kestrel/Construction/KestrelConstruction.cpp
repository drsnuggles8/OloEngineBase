#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/GameplayChannels.h"
#include "OloEngine/Scene/Scene.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>

namespace Kestrel::Construction
{
    struct BuildingVisual
    {
        u64 Id;
        u64 Asset;
        OloEngine::FString Definition;
    };
} // namespace Kestrel::Construction

namespace OloEngine
{
    template<>
    void Scene::OnComponentAdded<Kestrel::Construction::BuildingVisual>(Entity, Kestrel::Construction::BuildingVisual&)
    {
    }
} // namespace OloEngine

namespace Kestrel::Construction
{
    using namespace OloEngine;
    void SerializeSave(FArchive& ar, KestrelConstructionComponent& site);

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Site = KestrelConstructionComponent;
        using Money = Ledger::Money;
        constexpr u32 kFullRate = 10'000;
        constexpr std::string_view kStateChannel = "Kestrel.ConstructionState";
        constexpr std::string_view kMonthClosePending = "Construction is paused until the ledger closes the previous month.";

        enum class Action
        {
            Undo,
            Redo,
            Test,
            Open,
            Close,
            Demolish
        };

        struct Quote
        {
            TerrainRead Read = TerrainRead::VerifySource;
            FString Definition;
            glm::vec3 Center{ 0.0f };
            glm::vec3 Size{ 0.0f };
            Money Cost = 0;
            u64 Foundation = 0;
        };

        Site* FindWritable(Scene& scene)
        {
            return const_cast<Site*>(Find(std::as_const(scene)));
        }

        template<typename S>
        auto FindBuilding(S& site, u64 id)
        {
            const auto it = std::lower_bound(site.Buildings.begin(), site.Buildings.end(), id,
                                             [](const Building& building, u64 key)
                                             { return building.Id < key; });
            return it != site.Buildings.end() && it->Id == id ? &*it : nullptr;
        }

        const Building* FindPresent(const Site& site, u64 id)
        {
            const Building* building = FindBuilding(site, id);
            return building && building->Present ? building : nullptr;
        }

        Ledger::LedgerMonth Month(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            const CalendarDate date = Calendar::DateOf(clock ? clock->State.Now : 0, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
            return { date.Year, date.Month };
        }

        bool MonthClosePending(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            return clock && Clock::PendingMonthEnd(clock->State, Clock::ConfigOf(*clock)) != Clock::kNever;
        }

        const Ledger::BookRecord* Book(const Scene& scene)
        {
            const auto* ledger = Ledger::Find(scene);
            return ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
        }

        Verdict CheckCash(const Scene& scene, Money cost)
        {
            const auto* book = Book(scene);
            if (!book)
                return Verdict::Refuse("The resort's ledger is unavailable.");
            if (cost > 0 && Ledger::Balance(*book, Ledger::Account::Cash) < cost)
                return Verdict::Refuse("Insufficient funds in the resort ledger.");
            return Verdict::Accept();
        }

        Verdict CheckSite(const Site* site)
        {
            if (!site || !site->Parcel)
                return Verdict::Refuse("This scenario has no construction parcel.");
            if (site->RefundBasisPoints > kFullRate || site->RecoveryBasisPoints > kFullRate || !site->TestDurationSeconds)
                return Verdict::Refuse("Construction rates, costs or test duration are outside their supported range.");
            return Verdict::Accept();
        }

        Verdict CheckUses(const Site& site, u64 id, const SiteUse& uses)
        {
            const auto current = [&](u64 source)
            { return source == 0 || (source < id && FindPresent(site, source)); };
            if (!current(uses.Support))
                return Verdict::Refuse("The supporting building is unavailable.");
            if (!current(uses.TerrainSource))
                return Verdict::Refuse("The required terrain effect is unavailable.");
            if (!current(uses.ForestSource))
                return Verdict::Refuse("The required forest effect is unavailable.");
            return Verdict::Accept();
        }

        Verdict CheckDependents(const Site& site, u64 id)
        {
            for (const Building& building : site.Buildings)
            {
                if (!building.Present)
                    continue;
                if (building.Uses.Support == id)
                    return Verdict::Refuse("Another building depends on this object.");
                if (building.Uses.TerrainSource == id)
                    return Verdict::Refuse("Another construction transaction relies on this terrain effect.");
                if (building.Uses.ForestSource == id)
                    return Verdict::Refuse("Another construction transaction relies on this forest effect.");
            }
            return Verdict::Accept();
        }

        bool Overlaps(glm::vec3 a, glm::vec3 aSize, glm::vec3 b, glm::vec3 bSize)
        {
            return std::abs(a.x - b.x) < (aSize.x + bSize.x) * 0.5f &&
                   std::abs(a.z - b.z) < (aSize.z + bSize.z) * 0.5f;
        }

        Verdict QuoteBuilding(const Scene& scene, const Site& site, u64 id, const SiteUse& uses, glm::vec2 point,
                              const ContentDefinition& definition, Quote& quote)
        {
            if (const auto verdict = CheckUses(site, id, uses); !verdict.Accepted)
                return verdict;
            if (site.RightHolder != kBook.Owner)
                return Verdict::Refuse("The resort has no construction rights on this parcel.");
            // The pinned content scheme is the one this definition came from.
            if (const auto content = Content::ForScene(scene))
            {
                if (std::string locked; !Research::AreUnlocked(scene, *content, definition.GetReferences(Research::kRequiresTechField), &locked))
                    return Verdict::Refuse(std::move(locked));
            }
            else if (!definition.GetReferences(Research::kRequiresTechField).empty())
                return Verdict::Refuse("The technology required for this building is unavailable.");
            quote.Definition = definition.Id;
            quote.Cost = definition.GetInteger("Cost").value();
            if (const auto verdict = CheckCash(scene, quote.Cost); !verdict.Accepted)
                return verdict;
            quote.Size = glm::vec3(definition.GetVec3("Size").value());
            GroundSample ground{};
            if (const auto verdict = SampleParcel(scene, site, point, quote.Size, ground, quote.Read); !verdict.Accepted)
                return verdict;
            quote.Center = { point.x, ground.Height + quote.Size.y * 0.5f, point.y };
            quote.Foundation = ground.Signature;
            for (const Building& building : site.Buildings)
            {
                if (building.Present && building.Id != id && building.Parcel == site.Parcel &&
                    Overlaps(quote.Center, quote.Size, building.Center, building.Size))
                    return Verdict::Refuse("The footprint overlaps an existing building.");
            }
            return Verdict::Accept();
        }

        Verdict QuoteRequest(const Scene& scene, const Site& site, const PlacementCommand& command, u64 id, Quote& quote)
        {
            if (!std::isfinite(command.X) || !std::isfinite(command.Z))
                return Verdict::Refuse("The placement coordinates or payload are invalid.");
            std::string reason;
            const auto content = Content::ForScene(scene, &reason);
            if (!content)
                return Verdict::Refuse(std::move(reason));
            const auto* definition = content->Find(command.Definition);
            if (!definition || definition->Type.ToView() != Content::kBuilding)
                return Verdict::Refuse("This building definition is unavailable.");
            if (definition->GetInteger("Cost").value() != command.QuotedCost)
                return Verdict::Refuse("The building price changed. Refresh the quote and try again.");
            return QuoteBuilding(scene, site, id, command.Uses, { command.X, command.Z }, *definition, quote);
        }

        Verdict QuoteRedo(const Scene& scene, const Site& site, const Building& building, Quote& quote)
        {
            std::string reason;
            const auto content = Content::ForScene(scene, &reason);
            if (!content)
                return Verdict::Refuse(std::move(reason));
            const auto* definition = content->Find(building.Definition.ToView());
            if (!definition || definition->Type.ToView() != Content::kBuilding)
                return Verdict::Refuse("The saved building definition is no longer available.");
            return QuoteBuilding(scene, site, building.Id, building.Uses, { building.Center.x, building.Center.z }, *definition, quote);
        }

        Verdict CheckAsset(const Scene& scene, const Building& building)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* asset = ledger && building.Asset ? Ledger::FindAsset(*ledger, kBook, building.Asset) : nullptr;
            if (!Book(scene) || (building.Paid > 0 ? !asset || asset->Cost != building.Paid : building.Asset != 0))
                return Verdict::Refuse("The original construction payment could not be verified in the ledger.");
            return Verdict::Accept();
        }

        Verdict CheckRemoval(const Scene& scene, const Site& site, const Building& building)
        {
            if (const auto verdict = CheckDependents(site, building.Id); !verdict.Accepted)
                return verdict;
            if (site.RightHolder != kBook.Owner || building.RightHolder != site.RightHolder || building.Parcel != site.Parcel)
                return Verdict::Refuse("The original land and rights reservations cannot be reversed.");
            return CheckAsset(scene, building);
        }

        Verdict CheckCorrection(const Scene& scene, const Site& site, const Building& building)
        {
            if (const auto verdict = CheckRemoval(scene, site, building); !verdict.Accepted)
                return verdict;
            GroundSample ground{};
            if (const auto verdict = SampleParcel(scene, site, { building.Center.x, building.Center.z }, building.Size, ground);
                !verdict.Accepted)
                return verdict;
            if (ground.Signature != building.Foundation)
                return Verdict::Refuse("The terrain under this building has changed since the placement.");
            return Verdict::Accept();
        }

        Money Share(Money paid, u32 basisPoints)
        {
            return (paid / kFullRate) * basisPoints + (paid % kFullRate) * basisPoints / kFullRate;
        }

        Verdict Posted(Ledger::PostingError error)
        {
            return error == Ledger::PostingError::None ? Verdict::Accept() : Verdict::Refuse(std::string(Ledger::Describe(error)));
        }

        // The drafts are visible neither to gameplay nor to a state view. A
        // refusal discards both, without a compensating posting.
        class Transaction
        {
          public:
            Transaction(Site& site, KestrelLedgerComponent& ledger)
                : Draft(site), LedgerDraft(ledger), m_Site(site), m_Ledger(ledger) {}

            void Commit()
            {
                ++Draft.Revision;
                m_Site = std::move(Draft);
                m_Ledger = std::move(LedgerDraft);
            }

            Site Draft;
            KestrelLedgerComponent LedgerDraft;

          private:
            Site& m_Site;
            KestrelLedgerComponent& m_Ledger;
        };

        Verdict InjectedFailure()
        {
            return Verdict::Refuse("Injected construction transaction failure.");
        }

        Verdict PayForBuilding(Transaction& transaction, Building& building, const Quote& quote, Ledger::LedgerMonth month)
        {
            building.Paid = quote.Cost;
            building.Asset = 0;
            if (!quote.Cost)
                return Verdict::Accept();
            if (transaction.Draft.NextAsset == std::numeric_limits<u64>::max())
                return Verdict::Refuse("The construction asset ID space is exhausted.");
            building.Asset = transaction.Draft.NextAsset++;
            return Posted(Ledger::Capitalize(transaction.LedgerDraft, kBook, month, building.Asset, quote.Cost,
                                             Ledger::Tunables::kDefaultDepreciation, Ledger::AssetService::AwaitingOpening));
        }

        Verdict Retire(Transaction& transaction, const Building& building, Ledger::LedgerMonth month, u32 rate)
        {
            if (building.Asset == 0)
                return Verdict::Accept();
            return Posted(Ledger::RetireAsset(transaction.LedgerDraft, kBook, month, building.Asset, Share(building.Paid, rate)));
        }

        Verdict DraftPlacement(Transaction& transaction, Building& building, const Quote& quote, SiteUse uses,
                               Ledger::LedgerMonth month, u64 now, FailureAt failure)
        {
            building.Uses.Support = uses.Support;
            if (failure == FailureAt::Dependencies)
                return InjectedFailure();
            building.RightHolder = transaction.Draft.RightHolder;
            if (failure == FailureAt::Rights)
                return InjectedFailure();
            building.Parcel = transaction.Draft.Parcel;
            building.Center = quote.Center;
            building.Size = quote.Size;
            if (failure == FailureAt::Land)
                return InjectedFailure();
            building.Foundation = quote.Foundation;
            building.Uses.TerrainSource = uses.TerrainSource;
            if (failure == FailureAt::Terrain)
                return InjectedFailure();
            // Buildings reserve their forest footprint. Actual clearing is #1855.
            building.Uses.ForestSource = uses.ForestSource;
            if (failure == FailureAt::Forest)
                return InjectedFailure();
            building.Definition = quote.Definition;
            if (const auto verdict = PayForBuilding(transaction, building, quote, month); !verdict.Accepted)
                return verdict;
            if (failure == FailureAt::Money)
                return InjectedFailure();
            building.Present = true;
            building.BuiltAt = now;
            building.Status = Lifecycle::Red;
            building.TestReadyAt = 0;
            return Verdict::Accept();
        }

        void DropRedo(Site& site)
        {
            site.Buildings.RemoveAll([](const Building& building)
                                     { return !building.Present; });
            site.Redo.Reset();
        }

        void RemoveDemolishedBuilding(Site& site, u64 id)
        {
            // Recorded dependencies only point to older IDs. Walking in ID order
            // therefore catches indirect dependents in the same pass.
            std::unordered_set<u64> removed{ id };
            for (const Building& building : site.Buildings)
            {
                if (!building.Present && (removed.contains(building.Uses.Support) || removed.contains(building.Uses.TerrainSource) ||
                                          removed.contains(building.Uses.ForestSource)))
                    removed.insert(building.Id);
            }
            site.Undo.RemoveSingle(id);
            site.Redo.RemoveAll([&](u64 entry)
                                { return removed.contains(entry); });
            site.Buildings.RemoveAll([&](const Building& building)
                                     { return removed.contains(building.Id); });
        }

        Verdict ValidatePlacement(const Scene& scene, const PlacementCommand& command, bool modify, Quote& quote)
        {
            const Site* site = Find(scene);
            if (const auto verdict = CheckSite(site); !verdict.Accepted)
                return verdict;
            if (MonthClosePending(scene))
                return Verdict::Refuse(std::string(kMonthClosePending));
            if (!modify)
            {
                if (command.Object || site->NextId == std::numeric_limits<u64>::max())
                    return Verdict::Refuse("The placement does not identify a new building.");
                return QuoteRequest(scene, *site, command, site->NextId, quote);
            }
            const Building* building = FindPresent(*site, command.Object);
            if (!building || !building->EverOpened)
                return Verdict::Refuse("Paid structural modifications require a building that has opened.");
            if (const auto verdict = CheckRemoval(scene, *site, *building); !verdict.Accepted)
                return verdict;
            return QuoteRequest(scene, *site, command, building->Id, quote);
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        void GetWorldOrigin(glm::vec3* origin)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            *origin = scene ? scene->GetWorldOrigin() : glm::vec3(0.0f);
        }

        MonoString* GetPlacementQuote(u64 definition, i64 quotedCost, f32 x, f32 z, f32* centerY)
        {
            *centerY = 0.0f;
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ScriptEngine::CreateString("There is no active construction scene.");
            PlacementCommand command;
            command.Definition = ContentRef{ definition };
            command.QuotedCost = quotedCost;
            command.X = x;
            command.Z = z;
            Quote quote;
            quote.Read = TerrainRead::Preview;
            if (const auto verdict = ValidatePlacement(*scene, command, false, quote); !verdict.Accepted)
                return ScriptEngine::CreateString(verdict.Reason.c_str());
            *centerY = quote.Center.y;
            return nullptr;
        }
#endif

        Verdict Modify(Scene& scene, const PlacementCommand& command)
        {
            Quote quote;
            if (const auto verdict = ValidatePlacement(scene, command, true, quote); !verdict.Accepted)
                return verdict;
            Transaction transaction(*FindWritable(scene), *Ledger::Find(scene));
            Building& building = *FindBuilding(transaction.Draft, command.Object);
            const auto month = Month(scene);
            if (const auto verdict = Retire(transaction, building, month, transaction.Draft.RecoveryBasisPoints); !verdict.Accepted)
                return verdict;
            if (const auto verdict = DraftPlacement(transaction, building, quote, command.Uses, month, Clock::Now(scene), FailureAt::None); !verdict.Accepted)
                return verdict;
            DropRedo(transaction.Draft);
            transaction.Commit();
            return Verdict::Accept();
        }

        u64 ActionTarget(const Site& site, Action action, u64 requested)
        {
            if (requested)
                return requested;
            if (action == Action::Undo && !site.Undo.IsEmpty())
                return site.Undo.Last();
            if (action == Action::Redo && !site.Redo.IsEmpty())
                return site.Redo.Last();
            return 0;
        }

        Verdict ValidateAction(const Scene& scene, const ObjectCommand& command, Action action, Quote& quote)
        {
            const Site* site = Find(scene);
            if (const auto verdict = CheckSite(site); !verdict.Accepted)
                return verdict;
            if (action != Action::Close && MonthClosePending(scene))
                return Verdict::Refuse(std::string(kMonthClosePending));
            const u64 id = ActionTarget(*site, action, command.Id);
            if (action == Action::Redo)
            {
                const Building* building = FindBuilding(*site, id);
                if (site->Redo.IsEmpty() || site->Redo.Last() != id || !building || building->Present)
                    return Verdict::Refuse("There is no matching construction redo step.");
                return QuoteRedo(scene, *site, *building, quote);
            }
            const Building* building = FindPresent(*site, id);
            if (!building)
                return Verdict::Refuse(action == Action::Undo ? "There is no matching construction undo step." : "This building is unavailable.");
            switch (action)
            {
                case Action::Undo:
                    if (building->EverOpened)
                        return Verdict::Refuse("This building has opened. Use paid modification or demolition.");
                    return CheckCorrection(scene, *site, *building);
                case Action::Test:
                    if (building->Status != Lifecycle::Red)
                        return Verdict::Refuse("Close the building before starting another test run.");
                    if (Clock::Now(scene) > std::numeric_limits<u64>::max() - site->TestDurationSeconds)
                        return Verdict::Refuse("The test would extend beyond the simulation calendar.");
                    return CheckCash(scene, Ledger::ToMinorUnits(site->TestCost));
                case Action::Open:
                    if (building->Status != Lifecycle::Yellow || Clock::Now(scene) < building->TestReadyAt)
                        return Verdict::Refuse("Complete the test run before opening this building.");
                    return CheckAsset(scene, *building);
                case Action::Close:
                    return Verdict::Accept();
                case Action::Demolish:
                    if (!building->EverOpened)
                        return Verdict::Refuse("Use construction undo before first opening.");
                    if (const auto verdict = CheckRemoval(scene, *site, *building); !verdict.Accepted)
                        return verdict;
                    return CheckCash(scene, Ledger::ToMinorUnits(site->DemolitionCost));
                case Action::Redo:
                    break;
            }
            return Verdict::Refuse("Unknown construction action.");
        }

        Verdict ApplyFinancialAction(Scene& scene, Site& site, u64 id, Action action, const Quote& quote)
        {
            Transaction transaction(site, *Ledger::Find(scene));
            Building& building = *FindBuilding(transaction.Draft, id);
            const auto month = Month(scene);
            switch (action)
            {
                case Action::Undo:
                    if (building.Asset)
                    {
                        const auto verdict = Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, month, building.Asset,
                                                                                  Share(building.Paid, site.RefundBasisPoints)));
                        if (!verdict.Accepted)
                            return verdict;
                    }
                    building.Present = false;
                    building.Asset = 0;
                    building.BuiltAt = 0;
                    building.Status = Lifecycle::Red;
                    building.TestReadyAt = 0;
                    building.Closures = 0;
                    transaction.Draft.Undo.RemoveSingle(id);
                    transaction.Draft.Redo.Add(id);
                    break;
                case Action::Redo:
                    if (const auto verdict = DraftPlacement(transaction, building, quote, building.Uses, month, Clock::Now(scene), FailureAt::None); !verdict.Accepted)
                        return verdict;
                    transaction.Draft.Redo.Pop();
                    transaction.Draft.Undo.Add(id);
                    break;
                case Action::Test:
                    if (site.TestCost > 0)
                    {
                        if (const auto verdict = Posted(Ledger::RecordExpense(transaction.LedgerDraft, kBook, month, Ledger::ExpenseCategory::OtherExpense,
                                                                              Ledger::ToMinorUnits(site.TestCost)));
                            !verdict.Accepted)
                            return verdict;
                    }
                    building.Status = Lifecycle::Yellow;
                    building.TestReadyAt = Clock::Now(scene) + site.TestDurationSeconds;
                    break;
                case Action::Demolish:
                    if (const auto verdict = Retire(transaction, building, month, site.RecoveryBasisPoints); !verdict.Accepted)
                        return verdict;
                    if (site.DemolitionCost > 0)
                    {
                        if (const auto verdict = Posted(Ledger::RecordExpense(transaction.LedgerDraft, kBook, month, Ledger::ExpenseCategory::OtherExpense,
                                                                              Ledger::ToMinorUnits(site.DemolitionCost)));
                            !verdict.Accepted)
                            return verdict;
                    }
                    RemoveDemolishedBuilding(transaction.Draft, id);
                    break;
                default:
                    return Verdict::Refuse("This action is not a construction payment.");
            }
            transaction.Commit();
            return Verdict::Accept();
        }

        Verdict ApplyAction(Scene& scene, const ObjectCommand& command, Action action)
        {
            Quote quote;
            if (const auto verdict = ValidateAction(scene, command, action, quote); !verdict.Accepted)
                return verdict;
            Site& site = *FindWritable(scene);
            const u64 id = ActionTarget(site, action, command.Id);
            if (action != Action::Open && action != Action::Close)
                return ApplyFinancialAction(scene, site, id, action, quote);
            Building& building = *FindBuilding(site, id);
            if (action == Action::Open && building.Asset)
            {
                if (const auto verdict = Posted(Ledger::PlaceInService(*Ledger::Find(scene), kBook, Month(scene), building.Asset)); !verdict.Accepted)
                    return verdict;
            }
            building.Status = action == Action::Open ? Lifecycle::Green : Lifecycle::Red;
            building.EverOpened |= action == Action::Open;
            building.TestReadyAt = 0;
            ++site.Revision;
            return Verdict::Accept();
        }

        Verdict ValidateClosures(const Scene& scene, const ClosuresCommand& command)
        {
            if (command.Reserved || (command.Mask & ~kClosureMask))
                return Verdict::Refuse("The temporary closure mask is invalid.");
            const Site* site = Find(scene);
            if (!site || !FindPresent(*site, command.Id))
                return Verdict::Refuse("This building is unavailable.");
            return Verdict::Accept();
        }

        void ApplyClosures(Scene& scene, const ClosuresCommand& command)
        {
            Site& site = *FindWritable(scene);
            Building& building = *FindBuilding(site, command.Id);
            if (building.Closures != command.Mask)
            {
                building.Closures = command.Mask;
                ++site.Revision;
            }
        }

        // The authored site's ground, read once its terrain is in the scene. The
        // site itself is authored (the start scene holds it); nothing here creates
        // one.
        Site* PrepareSite(Scene& scene)
        {
            Site* site = FindWritable(scene);
            if (site && !site->GroundInitialized)
                InitializeParcel(scene, *site);
            return site;
        }

        void Setup(Scene& scene, Timestep)
        {
            (void)PrepareSite(scene);
        }

        // How a building is drawn (#1930): its definition's model, base down at the
        // footprint, scaled from the definition's Size to the building's; or the tinted
        // build box filling the building's box, for a definition with no model ("0") and,
        // with an error, for one whose model does not load.
        struct VisualPlan
        {
            Ref<MeshSource> Model;
            glm::vec3 Translation{ 0.0f };
            glm::vec3 Scale{ 1.0f };
        };

        VisualPlan PlanVisual(Scene& scene, const ContentDefinition* definition, const Building& building)
        {
            VisualPlan plan;
            plan.Translation = scene.AbsoluteToRebased(building.Center);
            plan.Scale = building.Size;
            const std::string_view mesh = definition ? definition->GetString("Mesh").value_or("0") : "0";
            if (mesh == "0" || !Project::HasAssetManager())
                return plan;
            u64 handle = 0;
            const auto [end, error] = std::from_chars(mesh.data(), mesh.data() + mesh.size(), handle);
            if (error == std::errc{} && end == mesh.data() + mesh.size())
                plan.Model = AssetManager::GetAsset<MeshSource>(AssetHandle(handle));
            if (!plan.Model)
            {
                // A named model that does not load is a broken package, not a style choice:
                // say so, and draw the box so the building is still there to see.
                OLO_CORE_ERROR("[Kestrel] Building {}: model '{}' is not a loadable MeshSource; drawing its build box",
                               definition->GetString("Name").value_or("?"), mesh);
                return plan;
            }
            const glm::dvec3 authored = definition->GetVec3("Size").value_or(glm::dvec3(building.Size));
            plan.Scale = glm::vec3(building.Size) / glm::max(glm::vec3(authored), glm::vec3(1e-3f));
            plan.Translation.y -= building.Size.y * 0.5f;
            return plan;
        }

        // Every building of one model shares one LOD chain: generated once (with the model's
        // saved import settings) on a runtime-owned template entity that keeps its levels alive,
        // and copied, owning nothing, onto each building. Without it forty huts built forty
        // identical chains on the game thread and held forty copies of every level.
        void AttachSharedLods(Scene& scene, Entity building, const Ref<MeshSource>& model)
        {
            const std::string name = fmt::format("Kestrel LOD chain {}", static_cast<u64>(model->GetHandle()));
            Entity chain = scene.FindEntityByName(name);
            if (!chain)
            {
                chain = scene.CreateEntity(name);
                scene.MarkRuntimeOwned(chain);
                chain.AddComponent<MeshComponent>(model);
                (void)ModelImporter::EnsureAutoLODGroup(chain);
                chain.RemoveComponent<MeshComponent>();
            }
            if (!chain.HasComponent<LODGroupComponent>())
                return;
            LODGroupComponent shared = chain.GetComponent<LODGroupComponent>();
            shared.m_AutoGenerated = false; // the template owns the levels
            building.AddComponent<LODGroupComponent>(std::move(shared));
        }

        void SyncVisuals(Scene& scene, const Site& site)
        {
            const Application* app = Application::TryGet();
            if (!app || app->IsHeadless())
                return;

            // Saves retain the register. The editor and runtime derive these
            // renderable entities again when the restored register is published.
            const auto content = Content::ForScene(scene);
            const auto definitionOf = [&](const Building& building)
            { return content ? content->Find(building.Definition.ToView()) : nullptr; };
            std::unordered_set<u64> projected;
            TArray<Entity> obsolete;
            auto visuals = scene.GetAllEntitiesWith<BuildingVisual, TransformComponent>();
            for (auto handle : visuals)
            {
                const auto& visual = visuals.get<BuildingVisual>(handle);
                const auto& transform = visuals.get<TransformComponent>(handle);
                const Building* building = FindPresent(site, visual.Id);
                const VisualPlan plan = building ? PlanVisual(scene, definitionOf(*building), *building) : VisualPlan{};
                if (!building || building->Asset != visual.Asset || building->Definition != visual.Definition ||
                    !Math::BitwiseEqual(plan.Translation, transform.Translation) || !Math::BitwiseEqual(plan.Scale, transform.Scale))
                    obsolete.Add(Entity(handle, &scene));
                else
                    projected.insert(visual.Id);
            }
            for (Entity entity : obsolete)
                scene.DestroyEntity(entity);

            for (const Building& building : site.Buildings)
            {
                if (!building.Present || projected.contains(building.Id))
                    continue;
                const auto* definition = definitionOf(building);
                const auto name = definition ? definition->GetString("Name").value_or("Building") : "Building";
                constexpr glm::dvec4 neutral{ 0.5, 0.5, 0.5, 1.0 };
                const auto color = definition ? definition->GetVec4("Color").value_or(neutral) : neutral;
                Entity entity = scene.CreateEntity(std::string(name));
                scene.MarkRuntimeOwned(entity);
                entity.AddComponent<BuildingVisual>(building.Id, building.Asset, building.Definition);
                auto& transform = entity.GetComponent<TransformComponent>();
                const VisualPlan plan = PlanVisual(scene, definition, building);
                transform.Translation = plan.Translation;
                transform.Scale = plan.Scale;
                if (plan.Model)
                {
                    // The model's own materials draw it, with its model's shared LOD chain.
                    entity.AddComponent<MeshComponent>(plan.Model);
                    AttachSharedLods(scene, entity, plan.Model);
                    continue;
                }
                const auto cube = MeshPrimitives::CreateSharedDefault(MeshPrimitives::SharedDefault::Cube);
                entity.AddComponent<MeshComponent>(cube->GetMeshSource()).m_Primitive = MeshPrimitive::Cube;
                auto& material = entity.AddComponent<MaterialComponent>().m_Material;
                material.SetBaseColorFactor(glm::vec4(color));
                material.SetMetallicFactor(0.0f);
                material.SetRoughnessFactor(0.9f);
            }
        }

        void ProjectVisuals(Scene& scene, Timestep)
        {
            Site* site = FindWritable(scene);
            if (site && site->ProjectedRevision != site->Revision)
            {
                SyncVisuals(scene, *site);
                site->ProjectedRevision = site->Revision;
            }
        }

        void TracePublish(const GameStateViewStore& views, u32 buildings, const Site& site)
        {
            // Opt-in evidence for the same loose and packaged gameplay paths.
            static const bool trace = Env::Get("OLO_KESTREL_CONSTRUCTION_TRACE").value_or("0") == "1";
            if (!trace)
                return;
            const auto resorts = views.GetColumn<u64>(Ledger::kBalancesView, Ledger::kColumnResort);
            const auto owners = views.GetColumn<u64>(Ledger::kBalancesView, Ledger::kColumnOwner);
            const auto accounts = views.GetColumn<u32>(Ledger::kBalancesView, Ledger::kColumnAccount);
            const auto balances = views.GetColumn<i64>(Ledger::kBalancesView, Ledger::kColumnBalance);
            const sizet rows = std::min({ resorts.size(), owners.size(), accounts.size(), balances.size() });
            for (sizet row = 0; row < rows; ++row)
            {
                if (resorts[row] == kBook.Resort && owners[row] == kBook.Owner && accounts[row] == static_cast<u32>(Ledger::Account::Cash))
                {
                    OLO_INFO("[Kestrel.Construction] LedgerBalances cash={} buildings={} undo={} redo={}",
                             balances[row], buildings, site.Undo.Num(), site.Redo.Num());
                    return;
                }
            }
        }

        void Publish(Scene& scene, Timestep)
        {
            Site* site = FindWritable(scene);
            if (!site)
                return;
            auto& views = scene.GetGameState().Views;
            if (site->Revision == site->PublishedRevision && views.GetVersion(kHistoryView) != 0)
                return;
            const auto count = static_cast<u32>(std::ranges::count_if(site->Buildings, &Building::Present));
            auto buildings = views.BeginPublish(kBuildingsView, count);
            auto history = views.BeginPublish(kHistoryView, 1);
            auto book = views.BeginPublish(kSiteView, 1);
            if (!buildings.IsValid() || !history.IsValid() || !book.IsValid())
                return;
            const auto ids = buildings.Column<u64>("Id");
            const auto keys = buildings.Column<u64>("DefinitionKey");
            const auto center = buildings.Column<glm::vec3>("Center");
            const auto size = buildings.Column<glm::vec3>("Size");
            const auto paid = buildings.Column<i64>("Paid");
            const auto status = buildings.Column<u32>("Lifecycle");
            const auto closures = buildings.Column<u32>("Closures");
            const auto builtAt = buildings.Column<u64>("BuiltAt");
            u32 row = 0;
            for (const Building& building : site->Buildings)
            {
                if (!building.Present)
                    continue;
                const auto key = building.Definition.ToView();
                ids[row] = building.Id;
                keys[row] = ContentRef::FromId(key).Value;
                center[row] = building.Center;
                size[row] = building.Size;
                paid[row] = building.Paid;
                status[row] = static_cast<u32>(building.Status);
                closures[row] = building.Closures;
                builtAt[row] = building.BuiltAt;
                ++row;
            }
            history.Column<u32>("Undo")[0] = static_cast<u32>(site->Undo.Num());
            history.Column<u32>("Redo")[0] = static_cast<u32>(site->Redo.Num());
            // The book this site's construction pays from and posts to.
            book.Column<u64>(Ledger::kColumnResort)[0] = kBook.Resort;
            book.Column<u64>(Ledger::kColumnOwner)[0] = kBook.Owner;
            TracePublish(views, count, *site);
            site->PublishedRevision = site->Revision;
        }

        void AddAction(GameModuleRegistry& registry, std::string_view name, Action action)
        {
            registry.AddCommand<ObjectCommand>(std::string(name), [action](const Scene& scene, const ObjectCommand& command)
                                               {
                    Quote quote;
                    return ValidateAction(scene, command, action, quote); }, [action](Scene& scene, const ObjectCommand& command)
                                               { return ApplyAction(scene, command, action); });
        }
    } // namespace

    const KestrelConstructionComponent* Find(const Scene& scene)
    {
        const Site* result = nullptr;
        u64 lowest = 0;
        auto sites = scene.GetAllEntitiesWith<IDComponent, Site>();
        for (auto entity : sites)
        {
            const u64 id = sites.get<IDComponent>(entity).ID;
            if (!result || id < lowest)
            {
                lowest = id;
                result = &sites.get<Site>(entity);
            }
        }
        return result;
    }

    std::optional<Availability> QueryAvailability(const Scene& scene, u64 id)
    {
        if (const Site* site = Find(scene))
        {
            if (const Building* building = FindPresent(*site, id))
                return Availability{ building->Status, building->EverOpened, building->Closures };
        }
        return std::nullopt;
    }

    GameCommandVerdict Place(Scene& scene, const PlacementCommand& command, FailureAt failure)
    {
        Quote quote;
        if (const auto verdict = ValidatePlacement(scene, command, false, quote); !verdict.Accepted)
            return verdict;
        Transaction transaction(*FindWritable(scene), *Ledger::Find(scene));
        Building building;
        building.Id = transaction.Draft.NextId++;
        if (const auto verdict = DraftPlacement(transaction, building, quote, command.Uses, Month(scene), Clock::Now(scene), failure); !verdict.Accepted)
            return verdict;
        DropRedo(transaction.Draft);
        transaction.Draft.Undo.Add(building.Id);
        transaction.Draft.Buildings.Add(std::move(building));
        transaction.Commit();
        return Verdict::Accept();
    }

    void StartWorld(Scene& scene)
    {
        PrepareSite(scene);
    }

    void RebaseWorld(Scene& scene, const glm::vec3& shift)
    {
        if (auto* site = FindWritable(scene); site && site->TerrainFingerprint)
            site->TerrainRoot.Rebased += shift;
    }

    void RegisterSiteSetup(GameModuleRegistry& registry)
    {
        registry.AddSystem("Kestrel.ConstructionSetup", &Setup)
            .Reads(Clock::kClockChannel)
            .Writes(kStateChannel)
            .Writes(Ledger::kStateChannel);
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Site>(&SerializeSave);
        registry.AddSystem("Kestrel.ConstructionPublish", &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Ledger::kViewChannel)
            .Writes("Kestrel.ConstructionView");
        registry.AddSystem("Kestrel.ConstructionProjection", &ProjectVisuals).Reads(kStateChannel).Writes(GameplayChannel::kLocalTransforms);

        registry.AddCommand<PlacementCommand>(std::string(kPlace), [](const Scene& scene, const PlacementCommand& command)
                                              { Quote quote; return ValidatePlacement(scene, command, false, quote); }, [](Scene& scene, const PlacementCommand& command)
                                              { return Place(scene, command); });
        registry.AddCommand<PlacementCommand>(std::string(kModify), [](const Scene& scene, const PlacementCommand& command)
                                              { Quote quote; return ValidatePlacement(scene, command, true, quote); }, &Modify);
        AddAction(registry, kUndo, Action::Undo);
        AddAction(registry, kRedo, Action::Redo);
        AddAction(registry, kTest, Action::Test);
        AddAction(registry, kOpen, Action::Open);
        AddAction(registry, kClose, Action::Close);
        AddAction(registry, kDemolish, Action::Demolish);
        registry.AddCommand<ClosuresCommand>(std::string(kSetClosures), &ValidateClosures, &ApplyClosures);

        registry.AddStateView({ std::string(kBuildingsView), { { "Id", GameViewColumnType::U64 }, { "DefinitionKey", GameViewColumnType::U64 }, { "Center", GameViewColumnType::Vec3 }, { "Size", GameViewColumnType::Vec3 }, { "Paid", GameViewColumnType::I64 }, { "Lifecycle", GameViewColumnType::U32 }, { "Closures", GameViewColumnType::U32 }, { "BuiltAt", GameViewColumnType::U64 } } });
        registry.AddStateView({ std::string(kHistoryView), { { "Undo", GameViewColumnType::U32 }, { "Redo", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kSiteView), { { std::string(Ledger::kColumnResort), GameViewColumnType::U64 }, { std::string(Ledger::kColumnOwner), GameViewColumnType::U64 } } });
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetPlacementQuote", reinterpret_cast<const void*>(&GetPlacementQuote));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetWorldOrigin", reinterpret_cast<const void*>(&GetWorldOrigin));
#endif
    }
} // namespace Kestrel::Construction
