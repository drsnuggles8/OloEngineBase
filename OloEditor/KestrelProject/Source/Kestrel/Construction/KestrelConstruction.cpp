#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstruction.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/GameplayChannels.h"
#include "OloEngine/Scene/Scene.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainFrame.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <span>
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
            FString Definition;
            glm::vec3 Center{ 0.0f };
            glm::vec3 Size{ 0.0f };
            Money Cost = 0;
            u64 Foundation = 0;
        };

        struct Ground
        {
            f32 Height;
            u64 Signature;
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

        Verdict SampleGround(const Scene& scene, u64 parcel, glm::vec2 point, glm::vec3 size, Ground& ground)
        {
            const auto entity = scene.TryGetEntityWithUUID(UUID(parcel));
            if (!entity || !entity->HasComponent<TerrainComponent>())
                return Verdict::Refuse("The construction parcel has no terrain.");
            const auto& terrain = entity->GetComponent<TerrainComponent>();
            const TerrainFrame frame{ scene.ComputeWorldTransform(*entity) };
            const glm::vec2 extent{ terrain.m_WorldSizeX, terrain.m_WorldSizeZ };
            if (!Math::IsFinite(frame.Model) || !frame.SupportsVerticalHeight() || !Math::IsFinite(extent) || !std::isfinite(terrain.m_HeightScale) ||
                extent.x <= 0.0f || extent.y <= 0.0f)
                return Verdict::Refuse("The construction parcel needs a vertical height field with valid dimensions.");

            TArray<f32> scratch;
            std::span<const f32> heights;
            u32 resolution = 0;
            if (!Scene::CpuTerrainHeights(terrain, scratch, heights, resolution) || resolution < 2 ||
                heights.size() != static_cast<sizet>(resolution) * resolution)
                return Verdict::Refuse("The terrain surface is unavailable.");
            const auto data = terrain.m_TerrainData && terrain.m_TerrainData->GetResolution() == resolution
                                  ? terrain.m_TerrainData
                                  : TerrainData::FromCPUHeights(resolution, std::move(scratch));
            const glm::mat4 inverse = glm::inverse(frame.Model);
            const glm::mat3 normalMatrix = glm::transpose(glm::mat3(inverse));
            const glm::vec2 half = glm::vec2(size.x, size.z) * 0.5f;
            const glm::vec2 low = point - half;
            const glm::vec2 high = point + half;
            const glm::vec2 samples[] = { point, low, { low.x, high.y }, { high.x, low.y }, high };
            constexpr f32 minimumUp = 0.9510565f; // 18 degrees, the slice's footprint limit.
            CanonicalHasher signature;
            for (sizet i = 0; i < std::size(samples); ++i)
            {
                const glm::vec2 p = samples[i];
                const glm::vec3 local(inverse * glm::vec4(p.x, 0.0f, p.y, 1.0f));
                const glm::vec2 uv = glm::vec2(local.x, local.z) / extent;
                if (!Math::IsFinite(uv) || glm::any(glm::lessThan(uv, glm::vec2(0.0f))) || glm::any(glm::greaterThan(uv, glm::vec2(1.0f))))
                    return Verdict::Refuse("The footprint leaves the construction parcel.");
                const f32 terrainY = data->GetHeightAt(uv.x, uv.y) * terrain.m_HeightScale;
                const f32 height = (frame.Model * glm::vec4(local.x, terrainY, local.z, 1.0f)).y;
                const glm::vec3 normal = normalMatrix * data->GetNormalAt(uv.x, uv.y, extent.x, extent.y, terrain.m_HeightScale);
                const f32 up = std::abs(glm::normalize(normal).y);
                if (!std::isfinite(height) || !std::isfinite(up) || up < minimumUp)
                    return Verdict::Refuse("The construction footprint is too steep or has invalid ground.");
                if (i == 0)
                    ground.Height = height;
                signature.WriteF32(height);
                signature.WriteF32(up);
            }
            ground.Signature = signature.Finish();
            return Verdict::Accept();
        }

        Verdict QuoteBuilding(const Scene& scene, const Site& site, u64 id, const SiteUse& uses, glm::vec2 point,
                              const ContentDefinition& definition, Quote& quote)
        {
            if (const auto verdict = CheckUses(site, id, uses); !verdict.Accepted)
                return verdict;
            if (site.RightHolder != kBook.Owner)
                return Verdict::Refuse("The resort has no construction rights on this parcel.");
            if (!definition.GetReferences("RequiresTech").empty())
                return Verdict::Refuse("The technology required for this building is unavailable.");
            quote.Definition = definition.Id;
            quote.Cost = definition.GetInteger("Cost").value();
            quote.Size = glm::vec3(definition.GetVec3("Size").value());
            Ground ground{};
            if (const auto verdict = SampleGround(scene, site.Parcel, point, quote.Size, ground); !verdict.Accepted)
                return verdict;
            quote.Center = { point.x, ground.Height + quote.Size.y * 0.5f, point.y };
            quote.Foundation = ground.Signature;
            for (const ExistingFootprint& obstacle : site.Existing)
            {
                if (Overlaps(quote.Center, quote.Size, obstacle.Center, obstacle.Size))
                    return Verdict::Refuse("The footprint overlaps an existing structure from this checkpoint.");
            }
            for (const Building& building : site.Buildings)
            {
                if (building.Present && building.Id != id && building.Parcel == site.Parcel &&
                    Overlaps(quote.Center, quote.Size, building.Center, building.Size))
                    return Verdict::Refuse("The footprint overlaps an existing building.");
            }
            return CheckCash(scene, quote.Cost);
        }

        Verdict QuoteRequest(const Scene& scene, const Site& site, const PlacementCommand& command, u64 id, Quote& quote,
                             bool refreshContent)
        {
            if (command.Reserved || !std::isfinite(command.X) || !std::isfinite(command.Z))
                return Verdict::Refuse("The placement coordinates or payload are invalid.");
            const auto content = refreshContent ? GameModuleHost::GetActiveContent() : GameModuleHost::GetLastActiveContent();
            if (!content->Database)
                return Verdict::Refuse(content->Reason.ToStdString());
            if (command.Revision != content->Revision)
                return Verdict::Refuse("Building definitions changed. Refresh the quote and try again.");
            const auto definitions = content->Database->GetDefinitions(Content::kBuilding);
            if (command.Definition >= static_cast<u32>(definitions.Num()))
                return Verdict::Refuse("This building definition is unavailable.");
            return QuoteBuilding(scene, site, id, command.Uses, { command.X, command.Z }, *definitions[command.Definition], quote);
        }

        Verdict QuoteRedo(const Scene& scene, const Site& site, const Building& building, Quote& quote)
        {
            const auto content = GameModuleHost::GetActiveContent();
            if (!content->Database)
                return Verdict::Refuse(content->Reason.ToStdString());
            const auto* definition = content->Database->Find(building.Definition.ToView());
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
            Ground ground{};
            if (const auto verdict = SampleGround(scene, building.Parcel, { building.Center.x, building.Center.z }, building.Size, ground);
                !verdict.Accepted || ground.Signature != building.Foundation)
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
            return Posted(Ledger::Capitalize(transaction.LedgerDraft, kBook, month, building.Asset, quote.Cost));
        }

        Verdict Retire(Transaction& transaction, const Building& building, Ledger::LedgerMonth month, u32 rate)
        {
            if (building.Asset == 0)
                return Verdict::Accept();
            return Posted(Ledger::RetireAsset(transaction.LedgerDraft, kBook, month, building.Asset, Share(building.Paid, rate)));
        }

        Verdict DraftPlacement(Transaction& transaction, Building& building, const Quote& quote, SiteUse uses,
                               Ledger::LedgerMonth month, FailureAt failure)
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

        Verdict ValidatePlacement(const Scene& scene, const PlacementCommand& command, bool modify, Quote& quote,
                                  bool refreshContent = true)
        {
            const Site* site = Find(scene);
            if (const auto verdict = CheckSite(site); !verdict.Accepted)
                return verdict;
            if (!modify)
            {
                if (command.Object || site->NextId == std::numeric_limits<u64>::max())
                    return Verdict::Refuse("The placement does not identify a new building.");
                return QuoteRequest(scene, *site, command, site->NextId, quote, refreshContent);
            }
            const Building* building = FindPresent(*site, command.Object);
            if (!building || !building->EverOpened)
                return Verdict::Refuse("Paid structural modifications require a building that has opened.");
            if (const auto verdict = CheckRemoval(scene, *site, *building); !verdict.Accepted)
                return verdict;
            return QuoteRequest(scene, *site, command, building->Id, quote, refreshContent);
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        MonoString* GetPlacementQuote(u64 revision, u32 definition, f32 x, f32 z, f32* centerY)
        {
            *centerY = 0.0f;
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ScriptEngine::CreateString("There is no active construction scene.");
            PlacementCommand command;
            command.Revision = revision;
            command.Definition = definition;
            command.X = x;
            command.Z = z;
            Quote quote;
            // Catalog refresh runs in C# on its usual interval. Submit and apply
            // reread content then check the same native rules as this preview.
            if (const auto verdict = ValidatePlacement(*scene, command, false, quote, false); !verdict.Accepted)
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
            if (const auto verdict = Retire(transaction, building, month, 0); !verdict.Accepted)
                return verdict;
            if (const auto verdict = DraftPlacement(transaction, building, quote, command.Uses, month, FailureAt::None); !verdict.Accepted)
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
                    return CheckCash(scene, site->TestCost);
                case Action::Open:
                    if (building->Status != Lifecycle::Yellow || Clock::Now(scene) < building->TestReadyAt)
                        return Verdict::Refuse("Complete the test run before opening this building.");
                    return Verdict::Accept();
                case Action::Close:
                    return Verdict::Accept();
                case Action::Demolish:
                    if (!building->EverOpened)
                        return Verdict::Refuse("Use construction undo before first opening.");
                    if (const auto verdict = CheckRemoval(scene, *site, *building); !verdict.Accepted)
                        return verdict;
                    return CheckCash(scene, site->DemolitionCost);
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
                    if (const auto verdict = Retire(transaction, building, month, site.RefundBasisPoints); !verdict.Accepted)
                        return verdict;
                    building.Present = false;
                    building.Asset = 0;
                    building.Status = Lifecycle::Red;
                    building.TestReadyAt = 0;
                    building.Closures = 0;
                    transaction.Draft.Undo.RemoveSingle(id);
                    transaction.Draft.Redo.Add(id);
                    break;
                case Action::Redo:
                    if (const auto verdict = DraftPlacement(transaction, building, quote, building.Uses, month, FailureAt::None); !verdict.Accepted)
                        return verdict;
                    transaction.Draft.Redo.Pop();
                    transaction.Draft.Undo.Add(id);
                    break;
                case Action::Test:
                    if (site.TestCost > 0)
                    {
                        if (const auto verdict = Posted(Ledger::RecordExpense(transaction.LedgerDraft, kBook, month, Ledger::ExpenseCategory::OtherExpense,
                                                                              site.TestCost));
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
                                                                              site.DemolitionCost));
                            !verdict.Accepted)
                            return verdict;
                    }
                    transaction.Draft.Undo.RemoveSingle(id);
                    transaction.Draft.Buildings.RemoveAt(static_cast<i32>(&building - transaction.Draft.Buildings.GetData()));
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

        Site* RestorePrototypeSite(Scene& scene)
        {
            // The old slice's managed balance and history were transient. Its
            // saved cube meshes remain part of the site but carry no refund right.
            const auto parcel = scene.TryGetEntityWithUUID(UUID(kStartTerrain));
            if (!parcel || !parcel->HasComponent<TerrainComponent>() || !scene.TryGetEntityWithUUID(UUID(kStartCamera)))
                return nullptr;
            auto& site = scene.CreateEntity("Construction Site").AddComponent<Site>();
            site.Parcel = kStartTerrain;
            site.OpeningCapital = 10'000;
            const auto meshes = scene.GetAllEntitiesWith<IDComponent, MeshComponent, TransformComponent>();
            for (const auto entity : meshes)
            {
                if (meshes.get<MeshComponent>(entity).m_Primitive != MeshPrimitive::Cube)
                    continue;
                const glm::mat4 world = scene.ComputeWorldTransform(entity);
                const glm::vec3 size = glm::abs(glm::vec3(world[0])) + glm::abs(glm::vec3(world[1])) + glm::abs(glm::vec3(world[2]));
                if (Math::IsFinite(world) && Math::IsFinite(size) && glm::all(glm::greaterThan(size, glm::vec3(0.0f))))
                    site.Existing.Add(ExistingFootprint{ meshes.get<IDComponent>(entity).ID, glm::vec3(world[3]), size });
            }
            std::ranges::sort(site.Existing, {}, &ExistingFootprint::EntityId);
            OLO_INFO("[Kestrel.Construction] Restored the prototype construction site with {} existing footprints.", site.Existing.Num());
            return &site;
        }

        void Setup(Scene& scene, Timestep)
        {
            const Site* site = Find(scene);
            if (!site)
                site = RestorePrototypeSite(scene);
            if (site && site->Parcel && !Book(scene))
            {
                auto& ledger = Ledger::Ensure(scene);
                if (auto error = Ledger::OpenBook(ledger, kBook, Month(scene), site->OpeningCapital); error != Ledger::PostingError::None)
                    OLO_CORE_ERROR("[Kestrel] Could not seed construction capital: {}", Ledger::Describe(error));
            }
        }

        void SyncVisuals(Scene& scene, const Site& site)
        {
            const Application* app = Application::TryGet();
            if (!app || app->IsHeadless())
                return;

            // Saves retain the register. The editor and runtime derive these
            // renderable entities again when the restored register is published.
            std::unordered_set<u64> projected;
            TArray<Entity> obsolete;
            auto visuals = scene.GetAllEntitiesWith<BuildingVisual, TransformComponent>();
            for (auto handle : visuals)
            {
                const auto& visual = visuals.get<BuildingVisual>(handle);
                const auto& transform = visuals.get<TransformComponent>(handle);
                const Building* building = FindPresent(site, visual.Id);
                if (!building || building->Asset != visual.Asset || building->Definition != visual.Definition ||
                    !Math::BitwiseEqual(building->Center, transform.Translation) || !Math::BitwiseEqual(building->Size, transform.Scale))
                    obsolete.Add(Entity(handle, &scene));
                else
                    projected.insert(visual.Id);
            }
            for (Entity entity : obsolete)
                scene.DestroyEntity(entity);

            const auto content = GameModuleHost::GetLastActiveContent();
            for (const Building& building : site.Buildings)
            {
                if (!building.Present || projected.contains(building.Id))
                    continue;
                const auto* definition = content->Database ? content->Database->Find(building.Definition.ToView()) : nullptr;
                const auto name = definition ? definition->GetString("Name").value_or("Building") : "Building";
                constexpr glm::dvec4 neutral{ 0.5, 0.5, 0.5, 1.0 };
                const auto color = definition ? definition->GetVec4("Color").value_or(neutral) : neutral;
                Entity entity = scene.CreateEntity(std::string(name));
                scene.MarkRuntimeOwned(entity);
                entity.AddComponent<BuildingVisual>(building.Id, building.Asset, building.Definition);
                auto& transform = entity.GetComponent<TransformComponent>();
                transform.Translation = building.Center;
                transform.Scale = building.Size;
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
            if (!buildings.IsValid() || !history.IsValid())
                return;
            const auto ids = buildings.Column<u64>("Id");
            const auto keys = buildings.Column<u64>("DefinitionKey");
            const auto center = buildings.Column<glm::vec3>("Center");
            const auto size = buildings.Column<glm::vec3>("Size");
            const auto paid = buildings.Column<i64>("Paid");
            const auto status = buildings.Column<u32>("Lifecycle");
            u32 row = 0;
            for (const Building& building : site->Buildings)
            {
                if (!building.Present)
                    continue;
                const auto key = building.Definition.ToView();
                ids[row] = building.Id;
                keys[row] = Hash::FNV1a64(key.data(), key.size());
                center[row] = building.Center;
                size[row] = building.Size;
                paid[row] = building.Paid;
                status[row] = static_cast<u32>(building.Status);
                ++row;
            }
            history.Column<u32>("Undo")[0] = static_cast<u32>(site->Undo.Num());
            history.Column<u32>("Redo")[0] = static_cast<u32>(site->Redo.Num());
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
        if (const auto verdict = DraftPlacement(transaction, building, quote, command.Uses, Month(scene), failure); !verdict.Accepted)
            return verdict;
        DropRedo(transaction.Draft);
        transaction.Draft.Undo.Add(building.Id);
        transaction.Draft.Buildings.Add(std::move(building));
        transaction.Commit();
        return Verdict::Accept();
    }

    void RegisterOpeningCapital(GameModuleRegistry& registry)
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

        registry.AddStateView({ std::string(kBuildingsView), { { "Id", GameViewColumnType::U64 }, { "DefinitionKey", GameViewColumnType::U64 }, { "Center", GameViewColumnType::Vec3 }, { "Size", GameViewColumnType::Vec3 }, { "Paid", GameViewColumnType::I64 }, { "Lifecycle", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kHistoryView), { { "Undo", GameViewColumnType::U32 }, { "Redo", GameViewColumnType::U32 } } });
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetPlacementQuote", reinterpret_cast<const void*>(&GetPlacementQuote));
#endif
    }
} // namespace Kestrel::Construction
