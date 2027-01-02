#include "OloEnginePCH.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Construction/KestrelTrailLine.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Core/Application.h"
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
#include "OloEngine/Terrain/TerrainProfile.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <algorithm>
#include <numbers>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <utility>
#include <vector>

namespace Kestrel::Construction
{
    struct BuildingVisual
    {
        u64 Id;
        u64 Asset;
        OloEngine::FString Definition;
        bool RoofSnow = false;
        u64 SnowHours = 0; // of the snowpack when the roof was last looked at
        bool Extended = false;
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
        // Far above any slice price and far below where Money sums could overflow.
        constexpr Money kMaxPrice = 1'000'000'000'000'000;
        constexpr std::string_view kStateChannel = "Kestrel.ConstructionState";
        constexpr std::string_view kMonthClosePending = "The books for last month are being closed. Try again in a moment.";

        enum class Action
        {
            Undo,
            Redo,
            Test,
            Open,
            Close,
            Extend,
            Demolish
        };

        // What a placement, a replacement or a redo asks for, before it is quoted.
        struct Request
        {
            Construction::Kind Kind = Construction::Kind::Building;
            const ContentDefinition* Definition = nullptr;
            // Buildings: one anchor point. Other kinds: the footprint as sent.
            Footprint Shape;
            f32 TargetHeight = 0.0f;
            SiteUse Uses;
        };

        // What moving ground does to the records that stand on it, committed with it:
        // their foundations are the ground as it is then, and a named piste is
        // measured again.
        struct Neighbours
        {
            struct Footing
            {
                u64 Record = 0;
                u64 Foundation = 0;
            };
            TArray<Footing> Footings;
            TArray<PisteNetwork::PisteFit> Pistes;
            // Pistes that make room for this lift, and the network with them on their new lines.
            std::vector<PisteNetwork::PisteYield> Yields;
            std::optional<PisteNetwork::Network> Network;
        };

        // A request priced and checked against the current world.
        struct Quote
        {
            TerrainRead Read = TerrainRead::VerifySource;
            // An undo that puts everything back as it was, so that it can be built again.
            bool Returns = false;
            // A preview reports the grading and clearing the footprint lies on
            // (Required) instead of refusing a request that does not name them.
            bool AdoptRequiredUses = false;
            Construction::Kind Kind = Construction::Kind::Building;
            FString Definition;
            Footprint Shape;
            // Where the shape really lies: along a smooth trail's curve, else the shape itself.
            Footprint Traced;
            f32 TargetHeight = 0.0f;
            glm::vec3 Center{ 0.0f };
            glm::vec3 Size{ 0.0f };
            Money Cost = 0;
            u64 Foundation = 0;
            SiteUse Required;
            TArray<TerrainDelta> Terrain;
            TArray<u64> GroundSources;
            TArray<GroundPad> Pads;
            Money Earthworks = 0;
            Money Clearing = 0;
            f64 ClearedArea = 0.0;
            Neighbours Around;
            ForestDelta Forest;
            // Lift: the engineered line, its supports as the record stores them,
            // and the kind of refusal when the engineering or a crossing refused it.
            std::optional<LiftLine::Layout> Line;
            TArray<LiftSupport> Supports;
            LiftLine::Refusal LiftRefusal = LiftLine::Refusal::None;
        };

        Site* FindWritable(Scene& scene)
        {
            return const_cast<Site*>(Find(std::as_const(scene)));
        }

        template<typename S>
        auto FindRecord(S& site, u64 id)
        {
            const auto it = std::lower_bound(site.Records.begin(), site.Records.end(), id,
                                             [](const Record& record, u64 key)
                                             { return record.Id < key; });
            return it != site.Records.end() && it->Id == id ? &*it : nullptr;
        }

        const Record* FindPresent(const Site& site, u64 id)
        {
            const Record* record = FindRecord(site, id);
            return record && record->Present ? record : nullptr;
        }

        std::string Named(std::string_view pattern, Construction::Kind kind)
        {
            const std::string_view name = KindName(kind);
            return std::vformat(pattern, std::make_format_args(name));
        }

        // The point a record's ground height is read at: a building's centre,
        // otherwise its first point.
        glm::vec2 Anchor(const Record& record)
        {
            return record.Kind == Kind::Building ? glm::vec2(record.Center.x, record.Center.z) : record.Shape.Points[0];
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

        // As the HUD shows money (KestrelMoney.FormatMoney), rounded up: what is missing is never shown as less.
        std::string WholeMoney(Money amount)
        {
            std::string digits = std::to_string((amount + Ledger::kMinorUnitsPerWhole - 1) / Ledger::kMinorUnitsPerWhole);
            for (sizet at = digits.size(); at > 3;)
            {
                at -= 3;
                digits.insert(at, ",");
            }
            return digits;
        }

        Verdict CheckCash(const Scene& scene, Money cost)
        {
            const auto* book = Book(scene);
            if (!book)
                return Verdict::Refuse("The resort has no account to pay from. Start a new game.");
            if (const Money cash = Ledger::Balance(*book, Ledger::Account::Cash); cost > 0 && cash < cost)
                return Verdict::Refuse(std::format("There is not enough money for this: {} missing. Build something smaller, or wait until more guests have paid.",
                                                   WholeMoney(cost - cash)));
            return Verdict::Accept();
        }

        Verdict CheckSite(const Site* site)
        {
            if (!site || !site->Parcel)
                return Verdict::Refuse("Nothing can be built here. Choose another scenario.");
            if (site->RefundBasisPoints > kFullRate || site->RecoveryBasisPoints > kFullRate || !site->TestDurationSeconds)
                return Fault("the scenario's construction rates, costs or test duration are out of range");
            return Verdict::Accept();
        }

        // Each named source is an older present record of the kind its slot needs.
        Verdict CheckUses(const Site& site, u64 id, const SiteUse& uses)
        {
            const auto current = [&](u64 source, std::optional<Construction::Kind> kind)
            {
                const Record* record = source == 0 ? nullptr : FindPresent(site, source);
                return source == 0 || (source < id && record && (!kind || record->Kind == *kind));
            };
            if (!current(uses.Support, std::nullopt))
                return Fault("the supporting construction is not an older present record");
            if (!current(uses.TerrainSource, Kind::Grade))
                return Fault("the terrain source must name a present grading");
            if (!current(uses.ForestSource, Kind::Clear))
                return Fault("the forest source must name a present forest clearing");
            return Verdict::Accept();
        }

        Verdict CheckDependents(const Site& site, u64 id)
        {
            for (const Record& record : site.Records)
            {
                if (!record.Present)
                    continue;
                if (record.Uses.Support == id)
                    return Verdict::Refuse(Named("Something else stands on this {}. Remove that first.", record.Kind));
                if (record.Trail.FromOwner == id || record.Trail.ToOwner == id)
                    return Verdict::Refuse("A piste starts or ends here. Remove that piste first.");
                if (record.Uses.TerrainSource == id)
                    return Verdict::Refuse("Something was built on this levelled ground. Remove that first.");
                if (record.Uses.ForestSource == id)
                    return Verdict::Refuse("Something was built in this clearing. Remove that first.");
                if (record.GroundSources.Contains(id))
                    return Verdict::Refuse(Named("Another {} uses the ground levelled for this. Remove that first.", record.Kind));
            }
            return Verdict::Accept();
        }

        // Records of these kinds may not share ground. Trails cross under lifts
        // and join other trails; two lifts may cross where the 3D clearance check
        // of their lines passes (AUD-23, CheckLiftCrossings); a grading's or
        // clearing's own kind may not overlap because their effects would stack.
        bool Conflicts(Construction::Kind a, Construction::Kind b)
        {
            const auto pair = [&](Construction::Kind x, Construction::Kind y)
            { return (a == x && b == y) || (a == y && b == x); };
            return pair(Kind::Building, Kind::Building) || pair(Kind::Building, Kind::Lift) || pair(Kind::Building, Kind::Trail) ||
                   pair(Kind::Grade, Kind::Grade) || pair(Kind::Clear, Kind::Clear);
        }

        std::string ConflictReason(Construction::Kind existing)
        {
            switch (existing)
            {
                case Construction::Kind::Building:
                    return "A building already stands here. Build beside it, or remove it first.";
                case Construction::Kind::Lift:
                    return "A lift already runs here. Build beside it, or remove it first.";
                case Construction::Kind::Trail:
                    return "A piste already runs here. Build beside it, or remove it first.";
                case Construction::Kind::Grade:
                    return "The ground here is already levelled. Level the ground beside it.";
                case Construction::Kind::Clear:
                    return "The forest here is already cleared. Clear the forest beside it.";
            }
            return "Something already stands here. Build beside it.";
        }

        // The first present record a footprint may not share ground with, as a refusal. A piste
        // counts with the curve it runs (#2206).
        std::optional<std::string> Overlapped(const Site& site, u64 id, Construction::Kind kind, const Footprint& shape)
        {
            for (const Record& record : site.Records)
            {
                if (record.Present && record.Id != id && record.Parcel == site.Parcel && Conflicts(kind, record.Kind) &&
                    (IsSmoothTrail(record) ? Shape::Overlaps(shape, TracedShape(record)) : Shape::Overlaps(shape, record.Shape)))
                    return ConflictReason(record.Kind);
            }
            return std::nullopt;
        }

        // The definition a request of this kind is priced from.
        bool DefinitionFits(const ContentDefinition& definition, Construction::Kind kind)
        {
            const std::string_view type = definition.Type.ToView();
            switch (kind)
            {
                case Kind::Building:
                    return type == Content::kBuilding;
                case Kind::Lift:
                    return type == Content::kLiftType;
                case Kind::Trail:
                case Kind::Grade:
                case Kind::Clear:
                {
                    if (type != Content::kWork)
                        return false;
                    constexpr std::array<std::string_view, kKindCount> kWorkKinds = { "", "", "Trail", "Grade", "Clear" };
                    return definition.GetString("Kind") == kWorkKinds[static_cast<u8>(kind)];
                }
            }
            return false;
        }

        // BaseCost plus UnitCost for each whole unit of `units` (rounded to the
        // nearest unit), or empty when the price leaves the supported range.
        std::optional<Money> PriceBySize(i64 base, i64 unit, f64 units)
        {
            if (!std::isfinite(units) || units < 0.0 || units > 1.0e12)
                return std::nullopt;
            const auto whole = static_cast<i64>(std::llround(units));
            if (whole > 0 && unit > (kMaxPrice - base) / whole)
                return std::nullopt;
            return base + unit * whole;
        }

        Verdict PayloadOf(const PlacementCommand& command, Request& request)
        {
            if (command.Kind >= kKindCount || command.PointCount == 0 || command.PointCount > kMaxShapePoints)
                return Fault("the placement's coordinates or payload are invalid");
            request.Kind = static_cast<Construction::Kind>(command.Kind);
            for (u32 i = command.PointCount; i < kMaxShapePoints; ++i)
            {
                if (!Math::BitwiseEqual(command.Points[i], glm::vec2(0.0f)))
                    return Fault("the placement's coordinates or payload are invalid");
            }
            request.Shape.Points.Append(command.Points.data(), static_cast<i32>(command.PointCount));
            request.Shape.HalfWidth = command.HalfWidth;
            request.TargetHeight = command.TargetHeight;
            request.Uses = command.Uses;
            const bool building = request.Kind == Kind::Building;
            constexpr f32 kMaxBuildingHeading = 2.0f * std::numbers::pi_v<f32> + 1.0e-3f;
            if ((building && (command.PointCount != 1 || !Math::BitwiseEqual(command.HalfWidth, 0.0f) || std::abs(command.TargetHeight) > kMaxBuildingHeading)) ||
                (request.Kind != Kind::Grade && request.Kind != Kind::Lift && !building && !Math::BitwiseEqual(command.TargetHeight, 0.0f)) ||
                !std::isfinite(command.TargetHeight) ||
                (request.Kind == Kind::Lift && (command.TargetHeight < 0.0f || command.TargetHeight > LiftLine::kMaxClearanceMargin)))
                return Fault("the placement's coordinates or payload are invalid");
            for (const glm::vec2 point : request.Shape.Points)
            {
                if (!Math::IsFinite(point))
                    return Fault("the placement's coordinates or payload are invalid");
            }
            return Verdict::Accept();
        }

        // The quoted footprint: a building's rectangle, or the request's own
        // shape validated for its kind.
        Verdict ShapeOf(const Request& request, Quote& quote)
        {
            if (request.Kind == Kind::Building)
            {
                const auto size = glm::vec3(request.Definition->GetVec3("Size").value());
                quote.Size = size;
                if (Math::BitwiseEqual(request.TargetHeight, 0.0f))
                    quote.Shape = Shape::Rectangle(request.Shape.Points[0], { size.x, size.z });
                else
                {
                    const f64 c = std::cos(static_cast<f64>(request.TargetHeight));
                    const f64 s = std::sin(static_cast<f64>(request.TargetHeight));
                    const glm::dvec2 center(request.Shape.Points[0]);
                    const glm::dvec2 across(c * (0.5 * size.x), -s * (0.5 * size.x));
                    const glm::dvec2 along(s * (0.5 * size.z), c * (0.5 * size.z));
                    quote.Shape = {};
                    for (const glm::dvec2 corner : { center - across - along, center + across - along, center + across + along, center - across + along })
                        quote.Shape.Points.Add(glm::vec2(corner));
                }
                // Far from the origin, f32 can round a small rectangle to a line.
                if (!Shape::Normalize(quote.Shape).empty())
                    return Fault("the building's rectangle has no area");
                quote.Traced = quote.Shape;
                return Verdict::Accept();
            }
            quote.Shape = request.Shape;
            if (const auto reason = Shape::Normalize(quote.Shape); !reason.empty())
                return Fault(reason);
            if ((request.Kind == Kind::Lift || request.Kind == Kind::Trail) && !quote.Shape.IsCorridor())
                return Fault(Named("a {} needs a line of at least two points and a width", request.Kind));
            quote.Traced = TracedShape(quote.Shape, request.Kind == Kind::Trail && request.TargetHeight > 0.5f);
            glm::vec2 low{ 0.0f }, high{ 0.0f };
            Shape::Bounds(quote.Traced, low, high);
            quote.Size = { high.x - low.x, 0.0f, high.y - low.y };
            return Verdict::Accept();
        }

        // A grading may move the ground only under records it relies on: their
        // undo then waits for the grading's, so every foundation stays the ground
        // its record was built on. Never under a record a lift runs on: the lift
        // runs as the line it registered (Lifts::Validate).
        Verdict CheckGradedGround(const Scene& scene, const Site& site, u64 id, const Quote& quote, const TArray<u32>& changed)
        {
            TArray<u64> under;
            if (const auto verdict = RecordsOnSamples(scene, site, changed, id, under, quote.Read); !verdict.Accepted)
                return verdict;
            for (const u64 other : under)
            {
                const Record& record = *FindPresent(site, other);
                if (Lifts::RunsOn(scene, other))
                    return Verdict::Refuse("A lift runs on this ground. Level the ground beside it.");
                if (record.Trail.Piste)
                    return Verdict::Refuse("A piste runs over this ground. Remove the piste first.");
                if (other != quote.Required.Support && other != quote.Required.TerrainSource && other != quote.Required.ForestSource)
                    return Verdict::Refuse(Named("There is a {} on this ground. Level the ground beside it.", record.Kind));
            }
            return Verdict::Accept();
        }

        LiftLine::Layout StoredLine(const Record& record);

        // Whether the ground under a lift's line is too steep for its riders, and whether its rope hangs too low or too
        // high over it: one fault does not excuse the other.
        std::pair<bool, bool> FaultsOf(const LiftLine::Layout& line, const LiftLine::Geometry& type, const TerrainProfile::HeightQuery& ground,
                                       const GroundCellCrossings& cells)
        {
            constexpr f64 kAny = std::numeric_limits<f64>::infinity();
            LiftLine::Geometry slope = type, rope = type;
            slope.MinClearance = -kAny;
            slope.MaxClearance = kAny;
            rope.MaxGradient = kAny;
            return { LiftLine::CheckGround(line, slope, 0.0, line.Horizontal, ground, cells).has_value(),
                     LiftLine::CheckGround(line, rope, 0.0, line.Horizontal, ground, cells).has_value() };
        }

        // Whether every record that stands on the `changed` samples takes the ground
        // `change` makes of them, and what it needs committed with it. A building
        // keeps its ground, a lift the ground of its supports and its line's rules;
        // a named piste follows the ground and is rated again. `givesBack`: the record is
        // leaving, and its ground with it.
        Verdict CheckNeighbours(const Scene& scene, const Site& site, const GroundChange& change, const TArray<u32>& changed, Neighbours& around, bool besideLift = false,
                                bool givesBack = false)
        {
            // The command has verified the terrain source by the time it asks this.
            constexpr TerrainRead read = TerrainRead::Preview;
            TArray<u64> under;
            if (auto verdict = RecordsOnSamples(scene, site, changed, change.Record, under, read); !verdict.Accepted)
                return verdict;
            if (under.IsEmpty())
                return Verdict::Accept();
            const auto content = Content::ForScene(scene);
            // The mountain's posts are metres apart, so the level ground of a station beside another lift
            // reaches a little under that lift's line.
            const f64 settle = besideLift ? 0.15 : 0.0;
            for (const u64 other : under)
            {
                const Record& record = *FindPresent(site, other);
                const bool level = record.Kind == Kind::Building;
                GroundSample ground;
                GroundChange without = change;
                without.Without = other;
                // As it was measured when it was built: a piste along its curve (#2206).
                const Footprint traced = TracedShape(record);
                const FootprintQuery query{ &traced, Anchor(record), false, without };
                if (auto verdict = SampleFootprint(scene, site, query, ground, read); !verdict.Accepted)
                    return verdict;
                if (ground.Signature == record.Foundation)
                    continue;
                if (level)
                    return Verdict::Refuse("This would move the ground under another building. Build farther away from it.");
                around.Footings.Add({ other, ground.Signature });
                if (record.Kind != Kind::Lift && !record.Trail.Piste)
                    continue;

                std::optional<std::string> broken;
                bool tooSteep = false, hangsWrong = false;
                // Supports that no longer stand on the ground they were built on, and that ground.
                std::vector<std::pair<f64, f32>> shifted;
                // Every metre, when the line's rules fail.
                TArray<f32> underLine;
                Verdict fits = Verdict::Accept();
                PisteNetwork::PisteFit fit;
                const auto visit = [&](const GroundHeightQuery& height, const GroundCellCrossings& cells, const LiftLine::BandCeiling& ceiling)
                {
                    if (record.Trail.Piste)
                    {
                        fits = PisteNetwork::FitPiste(scene, record, change.Record, height, cells, ceiling, fit);
                        return;
                    }
                    const auto* definition = content ? content->Find(record.Definition.ToView()) : nullptr;
                    const auto type = definition ? LiftLine::GeometryOf(*definition) : std::nullopt;
                    if (!type)
                    {
                        broken = "its lift type is unavailable";
                        return;
                    }
                    const LiftLine::Layout line = StoredLine(record);
                    for (i32 si = 0; si < line.Supports.Num(); ++si)
                    {
                        const LiftLine::Support& support = line.Supports[si];
                        const bool station = si == 0 || si + 1 == line.Supports.Num();
                        // A centimetre: a tower's footing hides it. Of the bank of a lift right beside it, as
                        // much as the footing is deep.
                        const f64 tol = station ? 0.01 : 0.01 + settle;
                        const auto here = height(glm::vec2(line.PointAt(support.Distance)));
                        if (!here || std::abs(static_cast<f64>(*here) - support.Ground) > tol)
                            shifted.emplace_back(support.Distance, here.value_or(std::numeric_limits<f32>::max()));
                    }
                    const TerrainProfile::HeightQuery profile = [&](glm::dvec2 point) -> std::optional<f64>
                    {
                        const auto value = height(glm::vec2(point));
                        return value ? std::optional<f64>(*value) : std::nullopt;
                    };
                    LiftLine::Geometry checkType = *type;
                    // No rule reads the clearance again once a lift stands, and its riders' room is not
                    // in it: this is the ground under them, a hand higher or lower.
                    checkType.MinClearance -= settle;
                    checkType.MaxClearance += settle;
                    broken = LiftLine::CheckGround(line, checkType, 0.0, line.Horizontal, profile, cells);
                    if (broken)
                        std::tie(tooSteep, hangsWrong) = FaultsOf(line, checkType, profile, cells);
                    for (f64 at = 0.0; broken && at < line.Horizontal + 1.0; at += 1.0)
                        underLine.Add(height(glm::vec2(line.PointAt(std::min(at, line.Horizontal)))).value_or(std::numeric_limits<f32>::max()));
                };
                if (auto verdict = WithGroundHeights(scene, site, read, visit, change); !verdict.Accepted)
                    return verdict;
                if ((broken || !shifted.empty()) && record.Kind == Kind::Lift)
                {
                    // A new build is not to blame for a fault the lift had before it (from an older save, or
                    // from the lift beside it), as long as it leaves the ground under that line as it was.
                    const auto* definition = content ? content->Find(record.Definition.ToView()) : nullptr;
                    if (const auto type = definition ? LiftLine::GeometryOf(*definition) : std::nullopt)
                    {
                        const LiftLine::Layout line = StoredLine(record);
                        bool wasTooSteep = false, hungWrong = false;
                        bool risen = false, supportMoved = !shifted.empty();
                        const auto checkBefore = [&](const GroundHeightQuery& height, const GroundCellCrossings& cells, const LiftLine::BandCeiling&)
                        {
                            const TerrainProfile::HeightQuery profile = [&](glm::dvec2 point) -> std::optional<f64>
                            {
                                const auto value = height(glm::vec2(point));
                                return value ? std::optional<f64>(*value) : std::nullopt;
                            };
                            std::tie(wasTooSteep, hungWrong) = FaultsOf(line, *type, profile, cells);
                            supportMoved = std::ranges::any_of(shifted, [&](const auto& support)
                                                               {
                                const auto here = height(glm::vec2(line.PointAt(support.first)));
                                return !here || std::abs(*here - support.second) > 0.01; });
                            for (i32 i = 0; i < underLine.Num(); ++i)
                            {
                                const auto here = height(glm::vec2(line.PointAt(std::min(static_cast<f64>(i), line.Horizontal))));
                                risen |= !here || std::abs(*here - underLine[i]) > settle + 0.01;
                            }
                        };
                        if (WithGroundHeights(scene, site, read, checkBefore, GroundChange{}).Accepted && !risen && (!tooSteep || wasTooSteep) && (!hangsWrong || hungWrong))
                            broken.reset();
                        // A lift that stood there before what leaves now, with its towers where they were built: a fault it had on
                        // the ground it was built on is none of the removal's. One that a later record makes is.
                        if (broken && givesBack && shifted.empty() && record.Id < change.Record)
                        {
                            bool builtSteep = false, builtWrong = false;
                            const auto asBuilt = [&](const GroundHeightQuery& height, const GroundCellCrossings& cells, const LiftLine::BandCeiling&)
                            {
                                std::tie(builtSteep, builtWrong) = FaultsOf(line, *type, [&](glm::dvec2 point) -> std::optional<f64>
                                                                            {
                                    const auto value = height(glm::vec2(point));
                                    return value ? std::optional<f64>(*value) : std::nullopt; }, cells);
                            };
                            if (WithGroundHeights(scene, site, read, asBuilt, GroundChange{ .Until = record.Id }).Accepted && (!tooSteep || builtSteep) && (!hangsWrong || builtWrong))
                                broken.reset();
                        }
                        if (supportMoved)
                            broken = std::format("a support of the {} stands on it", type->Name.ToView());
                    }
                }
                if (broken)
                    return Verdict::Refuse(std::format("This would move the ground under another lift: {}. Build farther away from it.", *broken));
                if (!fits.Accepted)
                    return Verdict::Refuse(std::format("This would change the ground of the piste {}. {}", Names::Of(scene, record), fits.Reason));
                if (record.Trail.Piste)
                    around.Pistes.Add(std::move(fit));
            }
            return Verdict::Accept();
        }

        Verdict CheckRequiredUses(const Request& request, const SiteUse& required)
        {
            if (request.Uses.TerrainSource != required.TerrainSource)
                return Fault(required.TerrainSource ? "the footprint lies on graded ground and the placement must name that grading"
                                                    : "the named grading is not under this footprint");
            if (request.Uses.ForestSource != required.ForestSource)
                return Fault(required.ForestSource ? "the footprint lies in cleared forest and the placement must name that clearing"
                                                   : "the named forest clearing is not under this footprint");
            return Verdict::Accept();
        }

        // A lift-kind record's line as the engineering built it: its stored supports.
        LiftLine::Layout StoredLine(const Record& record)
        {
            LiftLine::Layout line;
            line.Bottom = glm::dvec2(record.Shape.Points[0]);
            line.Top = glm::dvec2(record.Shape.Points.Last());
            line.Horizontal = glm::length(line.Top - line.Bottom);
            for (const LiftSupport& support : record.Supports)
                line.Supports.Add({ support.Distance, support.Ground, support.Height, false });
            if (!line.Supports.IsEmpty())
                line.Rise = line.Supports.Last().Ground - line.Supports[0].Ground;
            line.Length = std::sqrt(line.Horizontal * line.Horizontal + line.Rise * line.Rise);
            return line;
        }

        // The ground under the new lines of the pistes that make room, in the place of what was read under the old ones.
        Verdict FootYields(const Scene& scene, const Site& site, const GroundChange& change, Quote& quote)
        {
            auto& around = quote.Around;
            if (around.Yields.empty())
            {
                around.Network.reset();
                return Verdict::Accept();
            }
            for (const auto& yield : around.Yields)
            {
                const Record& trail = *FindPresent(site, yield.Record);
                for (i32 i = around.Pistes.Num() - 1; i >= 0; --i)
                {
                    if (around.Pistes[i].Piste == trail.Trail.Piste)
                        around.Pistes.RemoveAt(i);
                }
                for (i32 i = around.Footings.Num() - 1; i >= 0; --i)
                {
                    if (around.Footings[i].Record == yield.Record)
                        around.Footings.RemoveAt(i);
                }
                Record moved = trail;
                moved.Shape = yield.Shape;
                moved.Trail.WidthsCm = yield.WidthsCm;
                GroundChange without = change;
                without.Without = yield.Record;
                const Footprint traced = TracedShape(moved);
                GroundSample ground;
                if (auto verdict = SampleFootprint(scene, site, { &traced, Anchor(moved), false, without }, ground, quote.Read); !verdict.Accepted)
                    return verdict;
                around.Footings.Add({ yield.Record, ground.Signature });
            }
            return Verdict::Accept();
        }

        // Engineers a lift-kind request's line (#1741): its towers, its refusals and
        // its crossings with every other present lift, as built. The supports are
        // kept at the precision the record stores, so the quote, the record and every
        // later check of this line read the same numbers.
        Verdict EngineerLift(const Scene& scene, const Site& site, u64 id, const Request& request, Quote& quote)
        {
            const auto refuse = [&](LiftLine::Refusal kind, std::string reason)
            {
                quote.LiftRefusal = kind;
                return Verdict::Refuse(std::move(reason));
            };
            std::string reason;
            const auto geometry = LiftLine::GeometryOf(*request.Definition, &reason);
            if (!geometry)
                return refuse(LiftLine::Refusal::Shape, Fault(reason).Reason);
            if (static_cast<f64>(quote.Shape.HalfWidth) < geometry->CorridorHalfWidth - 1.0e-3)
                return refuse(LiftLine::Refusal::Shape, Fault(std::format("a {}'s half width is at least {:.1f} m", geometry->Name.ToView(),
                                                                          geometry->CorridorHalfWidth))
                                                            .Reason);
            // The other present lifts as built: their records, types and lines.
            const auto content = Content::ForScene(scene);
            TArray<const Record*> rows;
            TArray<LiftLine::Geometry> types;
            TArray<LiftLine::Layout> lines;
            for (const Record& record : site.Records)
            {
                if (!record.Present || record.Kind != Kind::Lift || record.Id == id || record.Parcel != site.Parcel)
                    continue;
                const auto* definition = content ? content->Find(record.Definition.ToView()) : nullptr;
                const auto type = definition ? LiftLine::GeometryOf(*definition) : std::nullopt;
                if (!type || record.Supports.Num() < 2)
                    return refuse(LiftLine::Refusal::Crossing,
                                  std::format("{} is of a kind this resort does not know. Remove it before you build another lift.", Names::Of(scene, record)));
                rows.Add(&record);
                types.Add(*type);
                lines.Add(StoredLine(record));
            }
            const auto blocked = [&](glm::dvec2 point)
            {
                for (i32 i = 0; i < rows.Num(); ++i)
                {
                    if (LiftLine::DistanceToLine(lines[i], point) < LiftLine::SweptHalfWidth(types[i], rows[i]->Shape.HalfWidth) + LiftLine::kSideBySideMargin)
                        return true;
                }
                return false;
            };
            // One read of the parcel for the whole line (a command's verifies the
            // terrain source once): the profile and every crossing read through it.
            LiftLine::Result result;
            std::optional<std::string> crossing;
            const GroundChange change{ id, &quote.Terrain };
            const auto read = WithGroundHeights(scene, site, quote.Read, [&](const GroundHeightQuery& height, const GroundCellCrossings& cells, const LiftLine::BandCeiling& ceiling)
                                                {
                const TerrainProfile::HeightQuery ground = [&](glm::dvec2 point) -> std::optional<f64>
                {
                    const auto value = height(glm::vec2(point));
                    return value ? std::optional<f64>(*value) : std::nullopt;
                };
                result = LiftLine::Engineer(*geometry, std::span(quote.Shape.Points.GetData(), static_cast<sizet>(quote.Shape.Points.Num())),
                                            request.TargetHeight, ground, blocked, cells);
                if (!result.Accepted())
                    return;
                // What the record stores is what every later check reads.
                quote.Supports.Reset();
                for (LiftLine::Support& support : result.Line.Supports)
                {
                    quote.Supports.Add({ static_cast<f32>(support.Distance), static_cast<f32>(support.Ground), static_cast<f32>(support.Height) });
                    const LiftSupport& stored = quote.Supports.Last();
                    support = { stored.Distance, stored.Ground, stored.Height, support.Pinned };
                }
                const LiftLine::CrossingLine line{ &result.Line, &*geometry, quote.Shape.HalfWidth };
                for (i32 i = 0; i < rows.Num() && !crossing; ++i)
                {
                    const std::string name = Names::Of(scene, *rows[i]);
                    const LiftLine::CrossingLine existing{ &lines[i], &types[i], rows[i]->Shape.HalfWidth };
                    crossing = LiftLine::CheckCrossing(line, existing, name, ground, cells);
                }
                Record placed;
                placed.Shape = quote.Shape;
                const auto* network = PisteNetwork::Find(scene);
                for (const Record& trail : site.Records)
                {
                    if (crossing)
                        break;
                    if (!trail.Present || !trail.Trail.Piste)
                        continue;
                    const auto problem = PisteNetwork::CheckTrailCrossing(trail, line, cells, ceiling, network, &placed);
                    if (!problem.Found())
                        continue;
                    // A piste ends at the lift beside this one: it goes round the new station.
                    if (network && !quote.Around.Network)
                        quote.Around.Network = *network;
                    auto yield = network ? PisteNetwork::YieldTo(scene, trail, line, placed, { height, cells, ceiling }, *quote.Around.Network) : std::nullopt;
                    if (yield)
                        quote.Around.Yields.push_back(std::move(*yield));
                    else
                        crossing = PisteNetwork::DescribeUnderLift(problem.Conflict, *geometry, Names::Of(scene, trail));
                } }, change);
            if (!read.Accepted)
                return refuse(LiftLine::Refusal::Land, read.Reason);
            if (!result.Accepted())
                return refuse(result.Kind, std::move(result.Reason));
            if (crossing)
                return refuse(LiftLine::Refusal::Crossing, std::move(*crossing));
            if (auto verdict = FootYields(scene, site, change, quote); !verdict.Accepted)
                return refuse(LiftLine::Refusal::Land, std::move(verdict.Reason));
            quote.Line = std::move(result.Line);
            return Verdict::Accept();
        }

        // A square around a point: the ground a tower's footing stands on.
        constexpr f32 kTowerFooting = 2.6f;

        // A lift station's rectangle: `across` the line and `along` it, around the end
        // of the line it stands at.
        Footprint StationArea(glm::dvec2 station, glm::dvec2 direction, f64 across, f64 along)
        {
            const glm::dvec2 u = direction * (0.5 * along);
            const glm::dvec2 v = glm::dvec2(-direction.y, direction.x) * (0.5 * across);
            Footprint area;
            for (const glm::dvec2 corner : { station - u - v, station + u - v, station + u + v, station - u + v })
                area.Points.Add(glm::vec2(corner));
            return area;
        }

        // The areas a lift's supports stand on: its stations' level ground, its
        // towers' footings and, for a surface lift, the track its riders are pulled up.
        // When `trimTrackAtStations` is true, the track stops at the edge of each
        // station pad so a neighbouring station on a coarse grid does not collide with
        // the sloped track posts while joining the station pad.
        void SupportAreas(const LiftLine::Layout& line, const ContentDefinition* type, TArray<Footprint>& areas, bool trimTrackAtStations = false, bool stationsOnly = false)
        {
            const f64 across = type ? type->GetNumber("StationPadWidthMetres").value_or(kTowerFooting) : kTowerFooting;
            const f64 along = type ? type->GetNumber("StationPadLengthMetres").value_or(kTowerFooting) : kTowerFooting;
            for (i32 i = 0; i < line.Supports.Num(); ++i)
            {
                const glm::dvec2 at = line.PointAt(line.Supports[i].Distance);
                const bool station = i == 0 || i + 1 == line.Supports.Num();
                if (stationsOnly && !station)
                    continue;
                areas.Add(station ? StationArea(at, line.Direction(), across, along) : Shape::Rectangle(glm::vec2(at), glm::vec2(kTowerFooting)));
            }
            if (!stationsOnly && type && type->GetString("Kind") == std::optional<std::string_view>("Surface"))
            {
                const f64 trim = trimTrackAtStations ? 0.5 * along : 0.0;
                if (line.Horizontal > 2.0 * trim + 0.5)
                {
                    Footprint track;
                    track.Points.Add(glm::vec2(line.PointAt(trim)));
                    track.Points.Add(glm::vec2(line.PointAt(line.Horizontal - trim)));
                    track.HalfWidth = 0.5f;
                    areas.Add(std::move(track));
                }
            }
        }

        // The ground the other present records stand on near `shape`: a pad joins it or
        // stays off it. For a new lift beside an existing lift, only the existing lift's
        // station pads are held (so parallel stations share a terrace even on a coarse
        // 10 m terrain grid); CheckNeighbours still re-verifies the existing lift's towers
        // and track if any post under them moves.
        TArray<HeldGround> HeldAround(const Site& site, const ContentDatabase& content, u64 id, const Footprint& shape, Kind placingKind)
        {
            // Farther than any bank is graded, with room for a station's own pad: the
            // build preview asks every frame, and most of a resort is elsewhere.
            const auto reach = static_cast<f32>(kMaxBankReach) * 2.0f;
            glm::vec2 low{ 0.0f }, high{ 0.0f };
            Shape::Bounds(shape, low, high);
            TArray<HeldGround> held;
            for (const Record& record : site.Records)
            {
                if (!record.Present || record.Id == id || record.Parcel != site.Parcel)
                    continue;
                glm::vec2 otherLow{ 0.0f }, otherHigh{ 0.0f };
                Shape::Bounds(record.Shape, otherLow, otherHigh);
                if (glm::any(glm::greaterThan(otherLow, high + reach)) || glm::any(glm::lessThan(otherHigh, low - reach)))
                    continue;
                if (record.Kind == Kind::Building)
                    held.Add({ record.Id, record.Kind, record.Shape });
                else if (record.Kind == Kind::Lift)
                {
                    TArray<Footprint> areas;
                    SupportAreas(StoredLine(record), content.Find(record.Definition.ToView()), areas, true, placingKind == Kind::Lift);
                    for (Footprint& area : areas)
                        held.Add({ record.Id, record.Kind, std::move(area) });
                }
            }
            return held;
        }

        // Levels the ground a building or a lift's stations stand on and prices it.
        Verdict LevelGround(const Scene& scene, const Site& site, u64 id, const Request& request, Quote& quote)
        {
            const auto content = Content::ForScene(scene);
            const auto pads = content ? content->GetDefinitions(Content::kPad) : TArray<const ContentDefinition*>{};
            const ContentDefinition* rules = pads.IsEmpty() ? nullptr : pads[0];
            const auto gradings = rules ? rules->GetReferences("Grading") : std::span<const FString>{};
            const ContentDefinition* grading = gradings.empty() ? nullptr : content->Find(gradings[0].ToView());
            if (!grading || !DefinitionFits(*grading, Kind::Grade))
                return Fault("the content has no rules for levelling the ground (a Pad definition with its grading)");
            const auto number = [](const ContentDefinition& definition, std::string_view field)
            { return definition.GetNumber(field).value(); };
            PadQuery query;
            query.Record = id;
            query.Rules = { number(*rules, "MarginMetres"), 0.01 * number(*rules, "MaxBankPercent"), number(*rules, "MaxCutMetres"),
                            number(*rules, "MaxFillMetres") };
            TArray<PadSite> sites;
            if (request.Kind == Kind::Building)
                sites.Add({ quote.Shape, KindName(Kind::Building), 0.0 });
            else
            {
                const ContentDefinition& type = *request.Definition;
                const glm::dvec2 bottom(quote.Shape.Points[0]);
                const glm::dvec2 top(quote.Shape.Points.Last());
                const f64 length = glm::length(top - bottom);
                const f64 steepest = 0.01 * number(type, "MaxStationSlopePercent");
                const auto area = [&](glm::dvec2 station)
                { return StationArea(station, (top - bottom) / length, number(type, "StationPadWidthMetres"), number(type, "StationPadLengthMetres")); };
                sites.Add({ area(bottom), "bottom station", steepest });
                sites.Add({ area(top), "top station", steepest });
                // A twentieth inside the limit: the line's gradient is measured across
                // cells, where it can run a little steeper than between their corners.
                if (type.GetString("Kind") == std::optional<std::string_view>("Surface"))
                    query.TrackGradient = 0.95 * 0.01 * number(type, "MaxGradientPercent");
            }
            const auto held = HeldAround(site, *content, id, quote.Shape, request.Kind);
            query.Sites = { sites.GetData(), static_cast<sizet>(sites.Num()) };
            query.Held = { held.GetData(), static_cast<sizet>(held.Num()) };
            PadResult result;
            if (auto verdict = BuildPads(scene, site, query, result, quote.Read); !verdict.Accepted)
                return verdict;
            f64 moved = 0.0;
            for (const GroundPad& pad : result.Pads)
                moved += pad.Moved;
            const auto price = PriceBySize(0, grading->GetInteger("UnitCost").value(), moved);
            if (!price)
                return Verdict::Refuse(Named("This {} is too large. Make it smaller.", request.Kind));
            quote.Earthworks = *price;
            quote.Pads = std::move(result.Pads);
            quote.Terrain = std::move(result.Deltas);
            quote.GroundSources = std::move(result.Sources);
            // A replacement gives back the ground the old pads moved.
            if (const Record* old = FindPresent(site, id))
            {
                TArray<u32> before;
                if (auto verdict = MovedSamples(scene, site, old->Terrain, before, quote.Read); !verdict.Accepted)
                    return verdict;
                result.Changed.Append(before);
                std::ranges::sort(result.Changed);
                const auto repeated = std::ranges::unique(result.Changed);
                result.Changed.SetNum(static_cast<i32>(repeated.begin() - result.Changed.begin()));
            }
            return CheckNeighbours(scene, site, { id, &quote.Terrain }, result.Changed, quote.Around, request.Kind == Kind::Lift);
        }

        // Clears the ground a lift's two stations and their guests use (#2157) as
        // well as the lift line corridor between them. Only natural, not-yet-cleared
        // forest costs money; open snow and already-cleared ground are free. What is
        // paid is stored in Record::Paid and refunded verbatim on undo.
        Verdict ClearStations(const Scene& scene, const Site& site, u64 id, const Request& request, Quote& quote)
        {
            const auto content = Content::ForScene(scene);
            const auto pads = content ? content->GetDefinitions(Content::kPad) : TArray<const ContentDefinition*>{};
            const auto works = pads.IsEmpty() ? std::span<const FString>{} : pads[0]->GetReferences("Clearing");
            const ContentDefinition* work = works.empty() ? nullptr : content->Find(works[0].ToView());
            if (!work || !DefinitionFits(*work, Kind::Clear))
                return Fault("the content has no price for clearing forest (a Pad definition with its clearing)");
            const ContentDefinition& type = *request.Definition;
            const glm::dvec2 bottom(quote.Shape.Points[0]);
            const glm::dvec2 top(quote.Shape.Points.Last());
            const f64 horizontal = glm::length(top - bottom);
            const glm::dvec2 up = (top - bottom) / horizontal;
            // Looking up the line with +Y up, +X east and +Z south, right is up
            // turned a quarter: (-z, x).
            const glm::dvec2 right(-up.y, up.x);
            const auto addRect = [&](const glm::dvec2 low, const glm::dvec2 high, f64 toLeft, f64 toRight) -> Verdict
            {
                Footprint area;
                for (const glm::dvec2 corner : { low - right * toLeft, low + right * toRight, high + right * toRight, high - right * toLeft })
                    area.Points.Add(glm::vec2(glm::round(corner * 100.0) / 100.0));
                if (const auto reason = Shape::Normalize(area); !reason.empty())
                    return Verdict::Refuse(std::string(reason));
                quote.Forest.Areas.Add(std::move(area));
                return Verdict::Accept();
            };
            const f64 bottomUphill = type.GetNumber("BottomClearUphillMetres").value();
            const f64 topDownhill = type.GetNumber("TopClearDownhillMetres").value();
            for (const auto& [station, name] : { std::pair{ bottom, std::string_view("Bottom") }, std::pair{ top, std::string_view("Top") } })
            {
                const auto metres = [&](std::string_view side)
                { return type.GetNumber(std::format("{}Clear{}Metres", name, side)).value(); };
                const glm::dvec2 low = station - up * metres("Downhill");
                const glm::dvec2 high = station + up * metres("Uphill");
                const f64 toLeft = metres("Left");
                const f64 toRight = metres("Right");
                if (const auto verdict = addRect(low, high, toLeft, toRight); !verdict.Accepted)
                    return verdict;
            }
            // Clear the lift line corridor between the two station clearings.
            if (const f64 lineLength = horizontal - bottomUphill - topDownhill; lineLength > 0.05)
            {
                const auto geometry = LiftLine::GeometryOf(type);
                const f64 halfWidth = geometry ? LiftLine::SweptHalfWidth(*geometry, geometry->CorridorHalfWidth)
                                               : static_cast<f64>(quote.Shape.HalfWidth);
                const glm::dvec2 lineStart = bottom + up * bottomUphill;
                const glm::dvec2 lineEnd = top - up * topDownhill;
                if (const auto verdict = addRect(lineStart, lineEnd, halfWidth, halfWidth); !verdict.Accepted)
                    return verdict;
            }
            f64 cleared = 0.0;
            if (const auto verdict = MeasureLiftClearing(scene, site, id, { quote.Forest.Areas.GetData(), static_cast<sizet>(quote.Forest.Areas.Num()) }, cleared, quote.Read);
                !verdict.Accepted)
                return verdict;
            quote.ClearedArea = cleared;
            if (cleared <= 0.0)
            {
                quote.Clearing = 0;
                return Verdict::Accept();
            }
            const auto price = PriceBySize(0, work->GetInteger("UnitCost").value(), cleared);
            if (!price)
                return Verdict::Refuse(Named("This {} is too large. Make it smaller.", request.Kind));
            quote.Clearing = *price;
            return Verdict::Accept();
        }

        // The price of a building, a lift or a trail; grading and clearing are
        // priced from the delta they quote.
        std::optional<Money> PriceOf(const Request& request, const Quote& quote)
        {
            const ContentDefinition& definition = *request.Definition;
            const auto base = [&](std::string_view field)
            { return definition.GetInteger(field).value(); };
            switch (request.Kind)
            {
                case Kind::Building:
                    return base("Cost");
                case Kind::Lift:
                {
                    // The line's slope length, then its towers.
                    if (!quote.Line)
                        return std::nullopt;
                    const auto line = PriceBySize(base("BaseCost"), base("CostPerMetre"), quote.Line->Length);
                    const Money perTower = base("CostPerTower");
                    const auto towers = static_cast<Money>(quote.Line->TowerCount());
                    if (!line || (towers > 0 && perTower > (kMaxPrice - *line) / towers))
                        return std::nullopt;
                    return *line + perTower * towers;
                }
                case Kind::Trail:
                    return PriceBySize(base("BaseCost"), base("UnitCost"), Shape::Length(quote.Traced));
                case Kind::Grade:
                case Kind::Clear:
                    break;
            }
            return std::nullopt;
        }

        // Prices and checks a request as record `id` against the current world.
        // The order of the checks is the order of their refusals.
        Verdict QuoteRecord(const Scene& scene, const Site& site, u64 id, const Request& request, Quote& quote, Money credit = 0)
        {
            // A lift's refusal also names its kind (#1741): land, rights and
            // footprint refusals are land, the ledger's is cost.
            const auto lift = [&](LiftLine::Refusal kind, Verdict verdict)
            {
                if (!verdict.Accepted && request.Kind == Kind::Lift && quote.LiftRefusal == LiftLine::Refusal::None)
                    quote.LiftRefusal = kind;
                return verdict;
            };
            if (const auto verdict = CheckUses(site, id, request.Uses); !verdict.Accepted)
                return verdict;
            if (site.RightHolder != kBook.Owner)
                return lift(LiftLine::Refusal::Land, Verdict::Refuse("This land does not belong to the resort. Build on its own land."));
            const ContentDefinition& definition = *request.Definition;
            // The pinned content scheme is the one this definition came from.
            if (const auto content = Content::ForScene(scene))
            {
                if (std::string locked; !Research::AreUnlocked(scene, *content, definition.GetReferences(Research::kRequiresTechField), &locked))
                    return Verdict::Refuse(std::move(locked));
            }
            else if (!definition.GetReferences(Research::kRequiresTechField).empty())
                return Verdict::Refuse(Named("This {} has to be researched first. Open Research.", request.Kind));
            quote.Kind = request.Kind;
            quote.Definition = definition.Id;
            quote.TargetHeight = request.TargetHeight;
            if (const auto verdict = ShapeOf(request, quote); !verdict.Accepted)
                return lift(LiftLine::Refusal::Shape, verdict);

            // A building's anchor is its centre; another kind's is the first point
            // of its normalised footprint, the same on placement and on redo.
            const glm::vec2 anchor = request.Kind == Kind::Building ? request.Shape.Points[0] : quote.Shape.Points[0];
            GroundSample ground;
            const FootprintQuery query{ &quote.Traced, anchor, request.Kind == Kind::Building, { id } };
            if (const auto verdict = SampleFootprint(scene, site, query, ground, quote.Read); !verdict.Accepted)
                return lift(LiftLine::Refusal::Land, verdict);
            if (ground.Grades.Num() > 1)
                return lift(LiftLine::Refusal::Land, Verdict::Refuse("This reaches over two levelled places. Build on one of them."));
            if (ground.Clears.Num() > 1)
                return lift(LiftLine::Refusal::Land, Verdict::Refuse("This reaches into two clearings. Build in one of them."));
            quote.Required = { request.Uses.Support, ground.Grades.IsEmpty() ? 0 : ground.Grades[0], ground.Clears.IsEmpty() ? 0 : ground.Clears[0] };
            if (!quote.AdoptRequiredUses)
            {
                if (const auto verdict = CheckRequiredUses(request, quote.Required); !verdict.Accepted)
                    return verdict;
            }
            // A preview proposes these sources: they must be ones the command could
            // name (older present records of the right kind), or the quote says why.
            else if (const auto verdict = CheckUses(site, id, quote.Required); !verdict.Accepted)
                return Verdict::Refuse("The ground here has changed since this was built. Remove it and build it again.");
            quote.Foundation = ground.Signature;
            f32 height = ground.Height;
            if (request.Kind == Kind::Building || request.Kind == Kind::Lift)
            {
                if (auto verdict = LevelGround(scene, site, id, request, quote); !verdict.Accepted)
                {
                    // Ground it cannot have at all explains more than how it lies.
                    if (auto reason = Overlapped(site, id, request.Kind, quote.Traced))
                        verdict = Verdict::Refuse(std::move(*reason));
                    return lift(LiftLine::Refusal::Land, verdict);
                }
                // The grading under the footprint is named by the command (Required).
                if (quote.Required.TerrainSource)
                    quote.GroundSources.RemoveSingle(quote.Required.TerrainSource);
                if (!quote.Terrain.IsEmpty())
                    height = quote.Pads[0].Level;
            }
            quote.Center = { anchor.x, height + quote.Size.y * 0.5f, anchor.y };
            if (request.Kind == Kind::Lift)
            {
                if (const auto verdict = EngineerLift(scene, site, id, request, quote); !verdict.Accepted)
                    return verdict;
                // Its towers and track stand on other records' level ground too.
                TArray<Footprint> areas;
                SupportAreas(*quote.Line, request.Definition, areas);
                if (const auto verdict = AddGroundSources(scene, site, { areas.GetData(), static_cast<sizet>(areas.Num()) }, id,
                                                          quote.GroundSources, TerrainRead::Preview);
                    !verdict.Accepted)
                    return lift(LiftLine::Refusal::Land, verdict);
                if (quote.Required.TerrainSource)
                    quote.GroundSources.RemoveSingle(quote.Required.TerrainSource);
                if (const auto verdict = ClearStations(scene, site, id, request, quote); !verdict.Accepted)
                    return lift(LiftLine::Refusal::Land, verdict);
            }
            // Only a replacement can meet newer ground: undo and demolition count on
            // sources being older.
            if (!quote.GroundSources.IsEmpty() && quote.GroundSources.Last() > id)
                return Verdict::Refuse("This reaches ground that was levelled later for something else. Remove it and build it anew.");

            std::optional<Money> cost = PriceOf(request, quote);
            const auto base = definition.GetInteger("BaseCost").value_or(0);
            const auto unit = definition.GetInteger("UnitCost").value_or(0);
            if (request.Kind == Kind::Grade)
            {
                f64 moved = 0.0;
                TArray<u32> changed;
                TerrainDelta delta;
                if (const auto verdict = BuildGrade(scene, site, quote.Shape, request.TargetHeight, id, delta, moved, changed, quote.Read);
                    !verdict.Accepted)
                    return verdict;
                quote.Terrain.Add(std::move(delta));
                if (const auto verdict = CheckGradedGround(scene, site, id, quote, changed); !verdict.Accepted)
                    return verdict;
                cost = PriceBySize(base, unit, moved);
            }
            else if (request.Kind == Kind::Clear)
            {
                f64 area = 0.0;
                if (const auto verdict = BuildClear(scene, site, quote.Shape, quote.Forest, area, quote.Read); !verdict.Accepted)
                    return verdict;
                cost = PriceBySize(base, unit, area);
            }
            if (!cost)
                return Verdict::Refuse(Named("This {} is too large. Make it smaller.", request.Kind));
            if (quote.Earthworks > kMaxPrice - *cost || quote.Clearing > kMaxPrice - *cost - quote.Earthworks)
                return Verdict::Refuse(Named("This {} is too large. Make it smaller.", request.Kind));
            quote.Cost = *cost + quote.Earthworks + quote.Clearing;
            if (const auto verdict = CheckCash(scene, quote.Cost - credit); !verdict.Accepted)
                return lift(LiftLine::Refusal::Cost, verdict);
            if (auto reason = Overlapped(site, id, request.Kind, quote.Traced))
                return lift(LiftLine::Refusal::Land, Verdict::Refuse(std::move(*reason)));
            return Verdict::Accept();
        }

        Verdict ResolveRequest(const Scene& scene, const PlacementCommand& command, Request& request)
        {
            if (const auto verdict = PayloadOf(command, request); !verdict.Accepted)
                return verdict;
            std::string reason;
            const auto content = Content::ForScene(scene, &reason);
            if (!content)
                return Verdict::Refuse(std::move(reason));
            request.Definition = content->Find(command.Definition);
            if (!request.Definition || !DefinitionFits(*request.Definition, request.Kind))
                return Verdict::Refuse(Named("This {} cannot be built in this resort. Choose another one from the menu.", request.Kind));
            return Verdict::Accept();
        }

        Verdict QuoteRedo(const Scene& scene, const Site& site, const Record& record, Quote& quote)
        {
            std::string reason;
            const auto content = Content::ForScene(scene, &reason);
            if (!content)
                return Verdict::Refuse(std::move(reason));
            Request request;
            request.Kind = record.Kind;
            request.Definition = content->Find(record.Definition.ToView());
            if (!request.Definition || !DefinitionFits(*request.Definition, record.Kind))
                return Verdict::Refuse(Named("This kind of {} no longer exists. Choose another one from the menu.", record.Kind));
            if (record.Kind == Kind::Building)
                request.Shape.Points.Add(Anchor(record));
            else
                request.Shape = record.Shape;
            request.TargetHeight = record.TargetHeight;
            request.Uses = record.Uses;
            return QuoteRecord(scene, site, record.Id, request, quote);
        }

        Verdict CheckAsset(const Scene& scene, const Record& record)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* asset = ledger && record.Asset ? Ledger::FindAsset(*ledger, kBook, record.Asset) : nullptr;
            if (!Book(scene) || (record.Paid > 0 ? !asset || asset->Cost != record.Paid : record.Asset != 0))
                return Verdict::Refuse("What was paid for this is not in the books. Demolish it instead.");
            return Verdict::Accept();
        }

        // Whether the ground may return to what it is without this record's deltas.
        // This may be the first question after a load, so it reads the ground itself.
        Verdict CheckGroundReturn(const Scene& scene, const Site& site, const Record& record, Neighbours& around, TerrainRead read)
        {
            if (record.Terrain.IsEmpty())
                return Verdict::Accept();
            TArray<u32> moved;
            if (auto verdict = MovedSamples(scene, site, record.Terrain, moved, read); !verdict.Accepted)
                return verdict;
            // As much as its build was allowed to settle: a third lift beside both has settled some of it.
            return CheckNeighbours(scene, site, { record.Id }, moved, around, record.Kind == Kind::Lift, true);
        }

        Verdict CheckRemoval(const Scene& scene, const Site& site, const Record& record, bool checkTrail = true)
        {
            if (const auto verdict = CheckDependents(site, record.Id); !verdict.Accepted)
                return verdict;
            if (site.RightHolder != kBook.Owner || record.RightHolder != site.RightHolder || record.Parcel != site.Parcel)
                return Verdict::Refuse("This land has changed hands since. Demolish it instead.");
            if (checkTrail && record.Trail.Piste)
            {
                // Refuse at submission too, before accepting a receipt for
                // an undo that would strand a built piste at a junction.
                PisteNetwork::TrailDraft network;
                if (auto verdict = network.Remove(scene, record); !verdict.Accepted)
                    return verdict;
            }
            return CheckAsset(scene, record);
        }

        Verdict CheckCorrection(const Scene& scene, const Site& site, const Record& record, bool checkTrail = true)
        {
            if (const auto verdict = CheckRemoval(scene, site, record, checkTrail); !verdict.Accepted)
                return verdict;
            GroundSample ground;
            const Footprint traced = TracedShape(record);
            const FootprintQuery query{ &traced, Anchor(record), false, { record.Id } };
            if (const auto verdict = SampleFootprint(scene, site, query, ground); !verdict.Accepted)
                return verdict;
            if (ground.Signature != record.Foundation)
                return Verdict::Refuse(Named("The ground under this {} has changed since it was built. Demolish it instead.", record.Kind));
            return Verdict::Accept();
        }

        // What taking a lift, a building or a piste away changes around it (#22 of the playtest of 1 January).
        // Nothing that merely touches it stands in the way: a piste keeps its line and is closed where it has
        // lost its way up, and levelled ground a neighbour stands on stays.
        struct Departure
        {
            // People are still on the piste: it closes, and goes when they are down.
            bool Waits = false;
            bool KeepsGround = false;
            Neighbours Around;
            std::optional<PisteNetwork::TrailDraft> Network;
            TArray<PisteNetwork::FreedJoin> Freed;
            // Open pistes no lift leads to any more.
            TArray<u64> Closing;
        };

        // The pistes guests reach from the top of a lift; `staying` leaves out those that only wait for their last people.
        std::unordered_set<u64> PistesWithALift(const Site& site, const PisteNetwork::Network& network, u64 without, bool staying)
        {
            const auto stands = [&](u64 id)
            {
                const Record* record = id && id != without ? FindPresent(site, id) : nullptr;
                return record && !(staying && record->Leaving);
            };
            std::unordered_set<PisteNetwork::Id> seen;
            std::vector<PisteNetwork::Id> pending;
            const auto reach = [&](PisteNetwork::Id node)
            {
                if (seen.insert(node).second)
                    pending.push_back(node);
            };
            const auto& graph = network.GetGraph();
            for (const auto& [id, segment] : graph.Segments)
            {
                if (segment.Kind == PisteNetwork::SegmentKind::Lift && stands(segment.ConstructionObject))
                    reach(segment.To);
            }
            std::unordered_set<u64> pistes;
            while (!pending.empty())
            {
                const auto node = graph.Nodes.find(pending.back());
                pending.pop_back();
                if (node == graph.Nodes.end())
                    continue;
                for (const PisteNetwork::Id id : node->second.Outgoing)
                {
                    const auto& segment = graph.Segments.at(id);
                    if (segment.Kind != PisteNetwork::SegmentKind::Ski || !stands(segment.ConstructionObject))
                        continue;
                    pistes.insert(segment.ConstructionObject);
                    reach(segment.To);
                }
            }
            return pistes;
        }

        Verdict PrepareDeparture(const Scene& scene, const Site& site, const Record& record, TerrainRead read, Departure& departure)
        {
            bool sharesGround = false;
            for (const Record& other : site.Records)
            {
                if (!other.Present)
                    continue;
                if (other.Uses.Support == record.Id)
                    return Verdict::Refuse(Named("Something else stands on this {}. Remove that first.", record.Kind));
                if (other.Uses.TerrainSource == record.Id)
                    return Verdict::Refuse("Something was built on this levelled ground. Remove that first.");
                if (other.Uses.ForestSource == record.Id)
                    return Verdict::Refuse("Something was built in this clearing. Remove that first.");
                sharesGround |= other.GroundSources.Contains(record.Id);
            }
            if (site.RightHolder != kBook.Owner || record.RightHolder != site.RightHolder || record.Parcel != site.Parcel)
                return Verdict::Refuse("This land has changed hands since, so it is not yours to clear.");
            if (const auto verdict = CheckAsset(scene, record); !verdict.Accepted)
                return verdict;
            if (const auto* network = PisteNetwork::Find(scene); network && (record.Kind == Kind::Lift || record.Trail.Piste))
            {
                departure.Network.emplace();
                departure.Waits = !departure.Network->TakeOut(scene, record, departure.Freed);
                const auto closing = [&](bool staying)
                {
                    return [before = PistesWithALift(site, *network, 0, staying),
                            after = PistesWithALift(site, departure.Network->State, record.Id, staying)](u64 id)
                    { return before.contains(id) && !after.contains(id); };
                };
                // The removal closes what has no way up at that moment. The question before it names that, and also what
                // closes later because the other way up is going already.
                const auto now = closing(false), later = closing(true);
                for (const Record& other : site.Records)
                {
                    if (other.Present && other.Id != record.Id && other.Status == Lifecycle::Green &&
                        (now(other.Id) || (read == TerrainRead::Preview && later(other.Id))))
                        departure.Closing.Add(other.Id);
                }
                if (departure.Waits)
                {
                    departure.Network.reset();
                    departure.Freed.Reset();
                    return Verdict::Accept();
                }
            }
            if (!sharesGround)
                sharesGround = !CheckGroundReturn(scene, site, record, departure.Around, read).Accepted;
            departure.KeepsGround = sharesGround && !record.Terrain.IsEmpty();
            if (departure.KeepsGround)
                departure.Around = {};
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

        // One construction change. The drafts are visible neither to gameplay nor
        // to a state view: the site's draft carries every record, and with them
        // every terrain delta (the ground) and forest delta (the cleared forest);
        // the ledger's draft carries the postings and the asset-id allocator.
        // Commit publishes them together; a refusal discards them together,
        // without a compensating posting.
        class Transaction
        {
          public:
            Transaction(Scene& scene, Site& site, KestrelLedgerComponent& ledger)
                : Draft(site), LedgerDraft(ledger), m_Scene(scene), m_Site(site), m_Ledger(ledger) {}

            void Commit()
            {
                const bool ledgerChanged = LedgerDraft.PostingCount != m_Ledger.PostingCount;
                ++Draft.Revision;
                Draft.EffectStamp = NextEffectStamp();
                for (const auto& footing : Around.Footings)
                    FindRecord(Draft, footing.Record)->Foundation = footing.Foundation;
                for (auto& yield : Around.Yields)
                {
                    Record& trail = *FindRecord(Draft, yield.Record);
                    trail.Shape = std::move(yield.Shape);
                    trail.Trail.WidthsCm = std::move(yield.WidthsCm);
                    Draft.ProjectedTrails = {};
                }
                m_Site = std::move(Draft);
                m_Ledger = std::move(LedgerDraft);
                if (Around.Network && !Around.Yields.empty())
                    PisteNetwork::CommitTrail(m_Scene, std::move(*Around.Network));
                PisteNetwork::CommitFits(m_Scene, Around.Pistes);
                if (ledgerChanged)
                    Economy::RefreshDistressRecovery(m_Scene);
            }

            Site Draft;
            KestrelLedgerComponent LedgerDraft;
            // What the change of ground asks of its neighbours (CheckNeighbours).
            Neighbours Around;

          private:
            Scene& m_Scene;
            Site& m_Site;
            KestrelLedgerComponent& m_Ledger;
        };

        Verdict InjectedFailure()
        {
            return Fault("injected construction transaction failure");
        }

        Verdict PayForRecord(Transaction& transaction, Record& record, const Quote& quote, Ledger::LedgerMonth month)
        {
            record.Paid = quote.Cost;
            record.Asset = 0;
            if (!quote.Cost)
                return Verdict::Accept();
            const auto asset = Ledger::AllocateAssetId(transaction.LedgerDraft);
            if (!asset)
                return Fault("the ledger has no free asset ID");
            record.Asset = *asset;
            return Posted(Ledger::Capitalize(transaction.LedgerDraft, kBook, month, record.Asset, quote.Cost,
                                             Ledger::Tunables::kDefaultDepreciation, Ledger::AssetService::AwaitingOpening));
        }

        Verdict Retire(Transaction& transaction, const Record& record, Ledger::LedgerMonth month, u32 rate)
        {
            if (record.ExtensionAsset)
            {
                if (const auto verdict = Posted(Ledger::RetireAsset(transaction.LedgerDraft, kBook, month, record.ExtensionAsset, Share(record.ExtensionPaid, rate)));
                    !verdict.Accepted)
                    return verdict;
            }
            if (record.Asset == 0)
                return Verdict::Accept();
            return Posted(Ledger::RetireAsset(transaction.LedgerDraft, kBook, month, record.Asset, Share(record.Paid, rate)));
        }

        // Whether an asset of a record is paid for and does not wear yet.
        bool AwaitsService(const Scene& scene, u64 id)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* asset = id && ledger ? Ledger::FindAsset(*ledger, kBook, id) : nullptr;
            return asset && asset->FirstDepreciationMonth == Ledger::kNoMonth;
        }

        // A building is open from the moment it is built. For kUndoSeconds it can still be undone for the full price,
        // as one that waited for its opening could; then, or when the player closes it, its asset goes into service.
        bool CanStillUndoOpened(const Scene& scene, const Record& record)
        {
            return record.Kind == Kind::Building && record.Status == Lifecycle::Green && Clock::Now(scene) - record.BuiltAt < kUndoSeconds &&
                   (record.Asset == 0 || AwaitsService(scene, record.Asset));
        }

        void ForgetExtension(Record& record)
        {
            record.Extended = false;
            record.ExtensionAsset = 0;
            record.ExtensionPaid = 0;
            record.ExtendedAt = 0;
        }

        // What extending a building gives and costs, from its content. No seats: it cannot be extended.
        struct ExtensionOffer
        {
            i64 Seats = 0;
            Ledger::Money Cost = 0;
        };

        ExtensionOffer OfferOf(const Scene& scene, const Record& record)
        {
            const auto content = Content::ForScene(scene);
            const auto* definition = content && record.Kind == Kind::Building ? content->Find(record.Definition.ToView()) : nullptr;
            const auto read = [&](std::string_view field)
            { return definition ? definition->GetInteger(field).value_or(0) : i64{ 0 }; };
            const i64 cost = read("ExtensionCost");
            return cost > 0 ? ExtensionOffer{ read("ExtendedSeatsInside"), Ledger::ToMinorUnits(cost) } : ExtensionOffer{};
        }

        Verdict DraftPlacement(Transaction& transaction, Record& record, const Quote& quote, const SiteUse& uses,
                               Ledger::LedgerMonth month, u64 now, FailureAt failure)
        {
            record.Kind = quote.Kind;
            record.Uses.Support = uses.Support;
            if (failure == FailureAt::Dependencies)
                return InjectedFailure();
            record.RightHolder = transaction.Draft.RightHolder;
            if (failure == FailureAt::Rights)
                return InjectedFailure();
            record.Parcel = transaction.Draft.Parcel;
            record.Shape = quote.Shape;
            record.TargetHeight = quote.TargetHeight;
            record.Center = quote.Center;
            record.Size = quote.Size;
            if (failure == FailureAt::Land)
                return InjectedFailure();
            // The ground: the foundation it stands on and the delta it makes.
            record.Foundation = quote.Foundation;
            record.Uses.TerrainSource = uses.TerrainSource;
            record.Terrain = quote.Terrain;
            record.GroundSources = quote.GroundSources;
            if (failure == FailureAt::Terrain)
                return InjectedFailure();
            record.Uses.ForestSource = uses.ForestSource;
            record.Forest = quote.Forest;
            record.Supports = quote.Supports;
            if (failure == FailureAt::Forest)
                return InjectedFailure();
            record.Definition = quote.Definition;
            if (const auto verdict = PayForRecord(transaction, record, quote, month); !verdict.Accepted)
                return verdict;
            if (failure == FailureAt::Money)
                return InjectedFailure();
            record.Present = true;
            record.BuiltAt = now;
            ForgetExtension(record);
            if (record.Kind == Kind::Building)
            {
                // A paid replacement of one that was open is no new building to undo.
                if (record.EverOpened && record.Asset)
                {
                    if (const auto verdict = Posted(Ledger::PlaceInService(transaction.LedgerDraft, kBook, month, record.Asset)); !verdict.Accepted)
                        return verdict;
                }
                record.Status = Lifecycle::Green;
                record.EverOpened = true;
            }
            else
            {
                record.Status = Lifecycle::Red;
            }
            record.TestReadyAt = 0;
            return Verdict::Accept();
        }

        void DropRedo(Site& site)
        {
            site.Records.RemoveAll([](const Record& record)
                                   { return !record.Present; });
            site.Redo.Reset();
        }

        // `before` and `network`: the piste network with and without the record, or null if it was not in it.
        void RemoveDemolishedRecord(Site& site, u64 id, const PisteNetwork::Network* before, const PisteNetwork::Network* network)
        {
            std::unordered_set<u64> removed{ id };
            // An undone piste names no lift newer than itself as what it relies on (TrailDraft), so a station it
            // would join must not go with this one. A place that was not there before belongs to something else that
            // is undone, and comes back with it.
            const auto homeless = [&](const Record& record)
            {
                const auto gone = [&](PisteNetwork::Id join)
                {
                    if (!join || (join & PisteNetwork::kCorridorSnapFlag) || !before->GetNodes().contains(join))
                        return false;
                    const auto node = network->GetNodes().find(join);
                    return node == network->GetNodes().end() || removed.contains(node->second.ConstructionObject);
                };
                return before && network && record.Trail.Piste && (gone(record.Trail.From) || gone(record.Trail.To));
            };
            // Recorded dependencies only point to older IDs. Walking in ID order
            // therefore catches indirect dependents in the same pass.
            for (const Record& record : site.Records)
            {
                if (!record.Present && (removed.contains(record.Uses.Support) || removed.contains(record.Uses.TerrainSource) ||
                                        removed.contains(record.Uses.ForestSource) || removed.contains(record.Trail.FromOwner) ||
                                        removed.contains(record.Trail.ToOwner) || homeless(record) ||
                                        std::ranges::any_of(record.GroundSources, [&](u64 source)
                                                            { return removed.contains(source); })))
                    removed.insert(record.Id);
            }
            site.Undo.RemoveSingle(id);
            site.Redo.RemoveAll([&](u64 entry)
                                { return removed.contains(entry); });
            site.Records.RemoveAll([&](const Record& record)
                                   { return removed.contains(record.Id); });
        }

        // Whether a lift segment of the piste network is bound to this record (the
        // lift tool's, #1741): its stations and travel time are the line's.
        bool LiftSegmentFollows(const Scene& scene, u64 id)
        {
            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return false;
            for (const auto& [key, segment] : network->GetGraph().Segments)
            {
                if (segment.Kind == PisteNetwork::SegmentKind::Lift && segment.ConstructionObject == id)
                    return true;
            }
            return false;
        }

        Verdict ValidatePlacement(const Scene& scene, const PlacementCommand& command, bool modify, Quote& quote)
        {
            const Site* site = Find(scene);
            if (const auto verdict = CheckSite(site); !verdict.Accepted)
                return verdict;
            if (MonthClosePending(scene))
                return Verdict::Refuse(std::string(kMonthClosePending));
            Request request;
            if (const auto verdict = ResolveRequest(scene, command, request); !verdict.Accepted)
                return verdict;
            u64 id = 0;
            if (!modify)
            {
                if (command.Object || site->NextId == std::numeric_limits<u64>::max())
                    return Fault("a placement carries no record ID");
                id = site->NextId;
            }
            else
            {
                const Record* record = FindPresent(*site, command.Object);
                if (!record || !record->EverOpened)
                    return Verdict::Refuse("This has never been open. Undo it and build the other one instead.");
                if (record->Kind != request.Kind)
                    return Verdict::Refuse(Named("This is a {0}, so only another {0} can take its place. Choose one from the menu.", record->Kind));
                if (record->Trail.Piste)
                    return Verdict::Refuse("Close this piste and choose Edit piste to change it.");
                // A lift runs as the line its record paid for (Lifts::Validate).
                if (Lifts::RunsOn(scene, record->Id))
                    return Verdict::Refuse("A lift runs here. Demolish it before you build another line.");
                // Its stations and segment stand where the old line's ends were.
                if (record->Kind == Kind::Lift && LiftSegmentFollows(scene, record->Id))
                    return Verdict::Refuse("A lift cannot be moved. Demolish it and build the new line.");
                if (const auto verdict = CheckRemoval(scene, *site, *record); !verdict.Accepted)
                    return verdict;
                id = record->Id;
            }
            if (const auto verdict = QuoteRecord(scene, *site, id, request, quote); !verdict.Accepted)
                return verdict;
            // The start valley's road, coach stop and village stay (#2209).
            if (request.Kind == Kind::Building && Arrival::Of(site) &&
                Arrival::Blocks({ quote.Center.x, quote.Center.z }, { quote.Size.x, quote.Size.z }))
                return Verdict::Refuse("The road and the village stay free. Build a few metres farther away.");
            // A preview reports the current price; only a command can be stale.
            if (!quote.AdoptRequiredUses && quote.Cost != command.QuotedCost)
                return Verdict::Refuse("The price has just changed. Look at the new one and confirm again.");
            return Verdict::Accept();
        }

        // The records some present record relies on, in one pass over the site.
        std::unordered_set<u64> ReliedOn(const Site& site)
        {
            std::unordered_set<u64> ids;
            for (const Record& record : site.Records)
            {
                if (!record.Present)
                    continue;
                for (const u64 source : { record.Uses.Support, record.Uses.TerrainSource, record.Uses.ForestSource,
                                          record.Trail.FromOwner, record.Trail.ToOwner })
                {
                    if (source)
                        ids.insert(source);
                }
                ids.insert(record.GroundSources.begin(), record.GroundSources.end());
            }
            return ids;
        }

        // An undo the network would refuse (a trail that is the last way out of
        // an unbound junction) is neither picked automatically nor counted.
        bool Undoable(const Scene& scene, const Site& site, const std::unordered_set<u64>& reliedOn, u64 id)
        {
            const Record* record = FindPresent(site, id);
            if (record && (record->Leaving || CanStillUndoExtension(scene, *record)))
                return true;
            if (!record || !GivesMoneyBack(scene, *record) || reliedOn.contains(id))
                return false;
            // Nor one whose level ground a piste still needs.
            if (Neighbours around; !CheckGroundReturn(scene, site, *record, around, TerrainRead::Preview).Accepted)
                return false;
            PisteNetwork::TrailDraft network;
            return !record->Trail.Piste || network.Remove(scene, *record).Accepted;
        }

        Verdict Modify(Scene& scene, const PlacementCommand& command)
        {
            Quote quote;
            if (const auto verdict = ValidatePlacement(scene, command, true, quote); !verdict.Accepted)
                return verdict;
            Transaction transaction(scene, *FindWritable(scene), *Ledger::Find(scene));
            Record& record = *FindRecord(transaction.Draft, command.Object);
            const auto month = Month(scene);
            if (const auto verdict = Retire(transaction, record, month, transaction.Draft.RecoveryBasisPoints); !verdict.Accepted)
                return verdict;
            if (const auto verdict = DraftPlacement(transaction, record, quote, command.Uses, month, Clock::Now(scene), FailureAt::None); !verdict.Accepted)
                return verdict;
            DropRedo(transaction.Draft);
            transaction.Around = std::move(quote.Around);
            transaction.Commit();
            Names::DropRedo(scene);
            return Verdict::Accept();
        }

        // Undo without a target undoes the newest entry that can still be undone:
        // an opened record, one another record relies on, or a trail the network
        // still needs is passed over.
        u64 ActionTarget(const Scene& scene, const Site& site, Action action, u64 requested)
        {
            if (requested)
                return requested;
            if (action == Action::Undo)
            {
                const auto reliedOn = ReliedOn(site);
                for (i32 i = site.Undo.Num() - 1; i >= 0; --i)
                {
                    if (Undoable(scene, site, reliedOn, site.Undo[i]))
                        return site.Undo[i];
                }
                return 0;
            }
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
            const u64 id = ActionTarget(scene, *site, action, command.Id);
            if (action == Action::Redo)
            {
                const Record* record = FindRecord(*site, id);
                if (site->Redo.IsEmpty() || site->Redo.Last() != id || !record || record->Present)
                    return Verdict::Refuse("There is nothing to build again.");
                return QuoteRedo(scene, *site, *record, quote);
            }
            if (action == Action::Undo && command.Id == 0 && id == 0)
                return Verdict::Refuse(site->Undo.IsEmpty() ? "There is nothing to undo."
                                                            : "Nothing can be undone: everything has been open, or something else needs it. Demolish it instead.");
            const Record* record = FindPresent(*site, id);
            if (!record)
                return Verdict::Refuse(action == Action::Undo ? "There is nothing to undo here." : "This is gone. Select something else.");
            switch (action)
            {
                case Action::Undo:
                {
                    if (record->Leaving || CanStillUndoExtension(scene, *record))
                        return Verdict::Accept();
                    if (!GivesMoneyBack(scene, *record))
                        return Verdict::Refuse(Named("This {} has been open, so it cannot be undone. Demolish it instead.", record->Kind));
                    quote.Returns = !PisteNetwork::JoinedByAPiste(scene, record->Id) && CheckCorrection(scene, *site, *record).Accepted &&
                                    CheckGroundReturn(scene, *site, *record, quote.Around, TerrainRead::VerifySource).Accepted;
                    if (quote.Returns)
                        return Verdict::Accept();
                    if (const auto verdict = CheckMountain(scene, *site, TerrainRead::VerifySource); !verdict.Accepted)
                        return verdict;
                    // Something has come to touch it since. It goes as a demolished one does, for its full price.
                    Departure departure;
                    return PrepareDeparture(scene, *site, *record, TerrainRead::VerifySource, departure);
                }
                case Action::Test:
                    if (record->Kind != Kind::Lift)
                        return Verdict::Refuse(Named("A {} needs no test. Choose Open.", record->Kind));
                    if (record->Status != Lifecycle::Red)
                        return Verdict::Refuse(Named("Close the {} before you test it again.", record->Kind));
                    if (Clock::Now(scene) > std::numeric_limits<u64>::max() - site->TestDurationSeconds)
                        return Verdict::Refuse("The calendar ends before the test would. Load an earlier save.");
                    return CheckCash(scene, Ledger::ToMinorUnits(site->TestCost));
                case Action::Extend:
                {
                    const auto offer = OfferOf(scene, *record);
                    if (offer.Seats <= 0)
                        return Verdict::Refuse(Named("This {} cannot be extended.", record->Kind));
                    if (record->Extended)
                        return Verdict::Refuse("This has been extended already. Build a second one for more seats.");
                    return CheckCash(scene, offer.Cost);
                }
                case Action::Open:
                    if (record->Status == Lifecycle::Green)
                        return Verdict::Accept();
                    if (record->Kind != Kind::Lift)
                        return CheckAsset(scene, *record);
                    if (record->Status != Lifecycle::Yellow || Clock::Now(scene) < record->TestReadyAt)
                        return Verdict::Refuse(Named("This {} has not finished its test. Test it and wait, then open it.", record->Kind));
                    return CheckAsset(scene, *record);
                case Action::Close:
                    return Verdict::Accept();
                case Action::Demolish:
                {
                    if (record->Leaving)
                        return Verdict::Refuse("This piste is going already: it waits for the last people on it.");
                    Departure departure;
                    if (const auto verdict = PrepareDeparture(scene, *site, *record, TerrainRead::VerifySource, departure); !verdict.Accepted)
                        return verdict;
                    return GivesMoneyBack(scene, *record) ? Verdict::Accept() : CheckCash(scene, Ledger::ToMinorUnits(site->DemolitionCost));
                }
                case Action::Redo:
                    break;
            }
            return Fault("unknown construction action");
        }

        // Takes a record away with everything PrepareDeparture found.
        Verdict Depart(Scene& scene, Site& site, u64 id, Departure& departure, Ledger::LedgerMonth month)
        {
            Transaction transaction(scene, site, *Ledger::Find(scene));
            transaction.Around = std::move(departure.Around);
            Record& record = *FindRecord(transaction.Draft, id);
            if (GivesMoneyBack(scene, record))
            {
                for (const auto& [asset, paid] : { std::pair{ record.ExtensionAsset, record.ExtensionPaid }, std::pair{ record.Asset, record.Paid } })
                {
                    if (!asset)
                        continue;
                    if (const auto verdict = Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, month, asset, Share(paid, site.RefundBasisPoints)));
                        !verdict.Accepted)
                        return verdict;
                }
            }
            else
            {
                if (const auto verdict = Retire(transaction, record, month, site.RecoveryBasisPoints); !verdict.Accepted)
                    return verdict;
                if (site.DemolitionCost > 0)
                {
                    if (const auto verdict = Posted(Ledger::RecordExpense(transaction.LedgerDraft, kBook, month, Ledger::ExpenseCategory::OtherExpense,
                                                                          Ledger::ToMinorUnits(site.DemolitionCost)));
                        !verdict.Accepted)
                        return verdict;
                }
            }
            if (departure.KeepsGround)
            {
                for (TerrainDelta& delta : record.Terrain)
                    transaction.Draft.Kept.Add({ id, std::move(delta) });
                std::ranges::stable_sort(transaction.Draft.Kept, {}, &KeptGround::Record);
                for (Record& other : transaction.Draft.Records)
                    other.GroundSources.RemoveSingle(id);
            }
            for (const auto& freed : departure.Freed)
            {
                auto& trail = FindRecord(transaction.Draft, freed.Trail)->Trail;
                (freed.Start ? trail.From : trail.To) = freed.Join;
                (freed.Start ? trail.FromOwner : trail.ToOwner) = 0;
            }
            for (const u64 closing : departure.Closing)
                FindRecord(transaction.Draft, closing)->Status = Lifecycle::Red;
            const bool trail = record.Trail.Piste != 0;
            RemoveDemolishedRecord(transaction.Draft, id, PisteNetwork::Find(scene), departure.Network ? &departure.Network->State : nullptr);
            if (trail)
                transaction.Draft.ProjectedTrails = {};
            if (departure.Network)
                PisteNetwork::CommitTrail(scene, std::move(departure.Network->State));
            transaction.Commit();
            return Verdict::Accept();
        }

        // Closes a piste with people on it until the last of them is down (ClockListener).
        void LeaveLater(Site& site, u64 id)
        {
            Record& record = *FindRecord(site, id);
            record.Leaving = true;
            record.WasOpen = record.Status == Lifecycle::Green;
            record.Status = Lifecycle::Red;
            // The newest step is the first to be undone.
            site.Undo.RemoveSingle(id);
            site.Undo.Add(id);
            ++site.Revision;
        }

        void StayAfterAll(Site& site, Record& record)
        {
            record.Status = record.WasOpen ? Lifecycle::Green : Lifecycle::Red;
            record.Leaving = false;
            record.WasOpen = false;
            ++site.Revision;
        }

        Verdict Demolish(Scene& scene, Site& site, u64 id)
        {
            Departure departure;
            if (const auto verdict = PrepareDeparture(scene, site, *FindRecord(site, id), TerrainRead::VerifySource, departure); !verdict.Accepted)
                return verdict;
            if (departure.Waits)
            {
                LeaveLater(site, id);
                return Verdict::Accept();
            }
            return Depart(scene, site, id, departure, Month(scene));
        }

        Verdict ApplyFinancialAction(Scene& scene, Site& site, u64 id, Action action, const Quote& quote)
        {
            Transaction transaction(scene, site, *Ledger::Find(scene));
            transaction.Around = quote.Around;
            Record& record = *FindRecord(transaction.Draft, id);
            std::optional<PisteNetwork::TrailDraft> network;
            if (record.Trail.Piste && action != Action::Test)
            {
                PisteNetwork::TrailQuote preview;
                network.emplace();
                const auto verdict = action == Action::Redo ? network->Add(scene, record, preview, PisteNetwork::TrailDraft::Mode::Redo) : network->Remove(scene, record);
                if (!verdict.Accepted)
                    return verdict;
            }
            const auto month = Month(scene);
            switch (action)
            {
                case Action::Undo:
                    if (CanStillUndoExtension(scene, record))
                    {
                        if (const auto verdict = Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, month, record.ExtensionAsset,
                                                                                      Share(record.ExtensionPaid, site.RefundBasisPoints)));
                            !verdict.Accepted)
                            return verdict;
                        ForgetExtension(record);
                        transaction.Commit();
                        return Verdict::Accept();
                    }
                    if (record.Asset)
                    {
                        const auto verdict = Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, month, record.Asset,
                                                                                  Share(record.Paid, site.RefundBasisPoints)));
                        if (!verdict.Accepted)
                            return verdict;
                    }
                    // The ground and the forest return with the record's deltas; a redo
                    // quotes them afresh. It keeps whose ground it stood on: without that
                    // record there is no redo (RemoveDemolishedRecord).
                    record.Present = false;
                    record.Asset = 0;
                    record.BuiltAt = 0;
                    record.Status = Lifecycle::Red;
                    record.EverOpened = false;
                    record.TestReadyAt = 0;
                    record.Closures = 0;
                    record.Terrain.Reset();
                    record.Forest = {};
                    record.Supports.Reset();
                    transaction.Draft.Undo.RemoveSingle(id);
                    transaction.Draft.Redo.Add(id);
                    break;
                case Action::Redo:
                    if (const auto verdict = DraftPlacement(transaction, record, quote, record.Uses, month, Clock::Now(scene), FailureAt::None); !verdict.Accepted)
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
                    record.Status = Lifecycle::Yellow;
                    record.TestReadyAt = Clock::Now(scene) + site.TestDurationSeconds;
                    break;
                case Action::Extend:
                {
                    const auto offer = OfferOf(scene, record);
                    const auto asset = Ledger::AllocateAssetId(transaction.LedgerDraft);
                    if (!asset)
                        return Fault("the ledger has no free asset ID");
                    if (const auto verdict = Posted(Ledger::Capitalize(transaction.LedgerDraft, kBook, month, *asset, offer.Cost,
                                                                       Ledger::Tunables::kDefaultDepreciation, Ledger::AssetService::AwaitingOpening));
                        !verdict.Accepted)
                        return verdict;
                    record.Extended = true;
                    record.ExtensionAsset = *asset;
                    record.ExtensionPaid = offer.Cost;
                    record.ExtendedAt = Clock::Now(scene);
                    // The newest step is the first to be undone.
                    transaction.Draft.Undo.RemoveSingle(id);
                    transaction.Draft.Undo.Add(id);
                    break;
                }
                default:
                    return Fault("this action is not a construction payment");
            }
            if (network)
            {
                transaction.Draft.ProjectedTrails = {};
                PisteNetwork::CommitTrail(scene, std::move(network->State));
            }
            transaction.Commit();
            if (action == Action::Undo || action == Action::Redo)
                Names::Follow(scene, id);
            return Verdict::Accept();
        }

        Verdict ApplyAction(Scene& scene, const ObjectCommand& command, Action action)
        {
            Quote quote;
            if (const auto verdict = ValidateAction(scene, command, action, quote); !verdict.Accepted)
                return verdict;
            Site& site = *FindWritable(scene);
            const u64 id = ActionTarget(scene, site, action, command.Id);
            if (Record* leaving = FindRecord(site, id); leaving && leaving->Leaving && action == Action::Undo)
            {
                StayAfterAll(site, *leaving);
                return Verdict::Accept();
            }
            if (action == Action::Demolish || (action == Action::Undo && !CanStillUndoExtension(scene, *FindRecord(site, id)) && !quote.Returns))
                return Demolish(scene, site, id);
            if (action != Action::Open && action != Action::Close)
                return ApplyFinancialAction(scene, site, id, action, quote);
            Record& record = *FindRecord(site, id);
            // Open already: nothing changes, and it can still be undone for its price.
            if (action == Action::Open && record.Status == Lifecycle::Green)
                return Verdict::Accept();
            if ((action == Action::Open || record.EverOpened) && AwaitsService(scene, record.Asset))
            {
                if (const auto verdict = Posted(Ledger::PlaceInService(*Ledger::Find(scene), kBook, Month(scene), record.Asset)); !verdict.Accepted)
                    return verdict;
            }
            const bool noRun = Snow::AnyOpenRun(scene) == 0;
            record.Status = action == Action::Open ? Lifecycle::Green : Lifecycle::Red;
            record.EverOpened |= action == Action::Open;
            record.TestReadyAt = 0;
            ++site.Revision;
            if (action == Action::Open)
            {
                // A piste that waits for its last people stays.
                record.Leaving = false;
                record.WasOpen = false;
                Snow::SurveyNewRuns(scene);
                if (noRun)
                    Snow::TellAdvanceOfFirstRun(scene);
            }
            return Verdict::Accept();
        }

        Verdict ValidateClosures(const Scene& scene, const ClosuresCommand& command)
        {
            if (command.Reserved || (command.Mask & ~kClosureMask))
                return Fault("the temporary closure mask is invalid");
            const Site* site = Find(scene);
            if (!site || !FindPresent(*site, command.Id))
                return Verdict::Refuse("This is gone. Select something else.");
            return Verdict::Accept();
        }

        void ApplyClosures(Scene& scene, const ClosuresCommand& command)
        {
            Site& site = *FindWritable(scene);
            Record& record = *FindRecord(site, command.Id);
            if (record.Closures != command.Mask)
            {
                const bool noRun = Snow::AnyOpenRun(scene) == 0;
                record.Closures = command.Mask;
                ++site.Revision;
                if (noRun)
                    Snow::TellAdvanceOfFirstRun(scene);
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
            if (site)
                Arrival::Prepare(scene, *site);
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
            f32 Heading = 0.0f;
        };

        // One of a definition's two models, "Mesh" or "SnowMesh"; none for "0".
        Ref<MeshSource> LoadModel(const ContentDefinition& definition, std::string_view field)
        {
            const std::string_view mesh = definition.GetString(field).value_or("0");
            if (mesh == "0" || !Project::HasAssetManager())
                return nullptr;
            u64 handle = 0;
            Ref<MeshSource> model;
            const auto [end, error] = std::from_chars(mesh.data(), mesh.data() + mesh.size(), handle);
            if (error == std::errc{} && end == mesh.data() + mesh.size())
                model = AssetManager::GetAsset<MeshSource>(AssetHandle(handle));
            // A named model that does not load is a broken package, not a style choice: say so, and
            // draw what is left, so the building is still there to see.
            if (!model)
                OLO_ERROR("[Kestrel] Building {}: {} '{}' is not a loadable MeshSource; drawing {}", definition.GetString("Name").value_or("?"), field, mesh,
                          field == "Mesh" ? "its build box" : "the building without snow");
            return model;
        }

        VisualPlan PlanVisual(Scene& scene, const ContentDefinition* definition, const Record& building, bool roofSnow)
        {
            VisualPlan plan;
            plan.Translation = scene.AbsoluteToRebased(building.Center);
            plan.Scale = building.Size;
            plan.Heading = building.TargetHeight;
            if (!definition)
                return plan;
            if (building.Extended)
            {
                if (roofSnow)
                    plan.Model = LoadModel(*definition, "ExtendedSnowMesh");
                if (!plan.Model)
                    plan.Model = LoadModel(*definition, "ExtendedMesh");
            }
            if (!plan.Model && roofSnow)
                plan.Model = LoadModel(*definition, "SnowMesh");
            if (!plan.Model)
                plan.Model = LoadModel(*definition, "Mesh");
            if (!plan.Model)
                return plan;
            const glm::dvec3 authored = definition->GetVec3("Size").value_or(glm::dvec3(building.Size));
            plan.Scale = glm::vec3(building.Size) / glm::max(glm::vec3(authored), glm::vec3(1e-3f));
            plan.Translation.y -= building.Size.y * 0.5f;
            return plan;
        }

        // Every building of one model shares one LOD chain: generated once (with the model's
        // saved import settings) on a runtime-owned template entity that keeps its levels alive,
        // and copied, owning nothing, onto each building. Without it forty huts built forty
        // identical chains on the game thread and held forty copies of every level.
        Entity SharedLodChain(Scene& scene, const Ref<MeshSource>& model)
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
            return chain;
        }

        void AttachSharedLods(Scene& scene, Entity building, const Ref<MeshSource>& model)
        {
            Entity chain = SharedLodChain(scene, model);
            if (!chain.HasComponent<LODGroupComponent>())
                return;
            LODGroupComponent shared = chain.GetComponent<LODGroupComponent>();
            shared.m_AutoGenerated = false; // the template owns the levels
            building.AddComponent<LODGroupComponent>(std::move(shared));
        }

        bool RoofSnowOf(const Scene& scene, const Record& building, bool shown)
        {
            return KeepsRoofSnow(shown, Snow::DepthAt(scene, { building.Center.x, building.Center.z }));
        }

        // Built lifts share GuestCrowd's displayed instant in LiftVisuals.
        // Trails project separately because the parcel's foliage renderer can
        // appear later or be replaced without a construction change.
        void SyncVisuals(Scene& scene, const Site& site)
        {
            // Saves retain the register. The editor and runtime derive these
            // renderable entities again when the restored register is published.
            const auto content = Content::ForScene(scene);
            const auto definitionOf = [&](const Record& record)
            { return content ? content->Find(record.Definition.ToView()) : nullptr; };
            const auto* snowpack = Snow::Find(std::as_const(scene));
            const u64 hours = snowpack ? snowpack->Hours : 0;
            std::unordered_set<u64> projected;
            std::unordered_map<u64, bool> roofs; // the roofs of those drawn until now
            TArray<Entity> obsolete;
            auto visuals = scene.GetAllEntitiesWith<BuildingVisual, TransformComponent>();
            for (auto handle : visuals)
            {
                auto& visual = visuals.get<BuildingVisual>(handle);
                const auto& transform = visuals.get<TransformComponent>(handle);
                const Record* record = FindPresent(site, visual.Id);
                const bool building = record && record->Kind == Kind::Building;
                const bool roofSnow = building && RoofSnowOf(scene, *record, visual.RoofSnow);
                roofs[visual.Id] = roofSnow;
                visual.SnowHours = hours;
                const VisualPlan plan = building ? PlanVisual(scene, definitionOf(*record), *record, roofSnow) : VisualPlan{};
                if (!building || roofSnow != visual.RoofSnow || record->Asset != visual.Asset || record->Definition != visual.Definition ||
                    record->Extended != visual.Extended ||
                    !Math::BitwiseEqual(plan.Translation, transform.Translation) || !Math::BitwiseEqual(plan.Scale, transform.Scale) ||
                    !Math::BitwiseEqual(plan.Heading, transform.GetRotationEuler().y))
                    obsolete.Add(Entity(handle, &scene));
                else
                    projected.insert(visual.Id);
            }
            for (Entity entity : obsolete)
                scene.DestroyEntity(entity);

            for (const Record& record : site.Records)
            {
                if (!record.Present || record.Kind != Kind::Building || projected.contains(record.Id))
                    continue;
                const auto* definition = definitionOf(record);
                const auto name = definition ? definition->GetString("Name").value_or("Building") : "Building";
                constexpr glm::dvec4 neutral{ 0.5, 0.5, 0.5, 1.0 };
                const auto color = definition ? definition->GetVec4("Color").value_or(neutral) : neutral;
                Entity entity = scene.CreateEntity(std::string(name));
                scene.MarkRuntimeOwned(entity);
                const auto drawn = roofs.find(record.Id);
                const bool roofSnow = drawn != roofs.end() ? drawn->second : RoofSnowOf(scene, record, false);
                entity.AddComponent<BuildingVisual>(record.Id, record.Asset, record.Definition, roofSnow, hours, record.Extended);
                auto& transform = entity.GetComponent<TransformComponent>();
                const VisualPlan plan = PlanVisual(scene, definition, record, roofSnow);
                transform.Translation = plan.Translation;
                transform.SetRotationEuler({ 0.0f, plan.Heading, 0.0f });
                transform.Scale = plan.Scale;
                if (plan.Model)
                {
                    // The model's own materials draw it, with its model's shared LOD chain.
                    entity.AddComponent<MeshComponent>(plan.Model);
                    AttachSharedLods(scene, entity, plan.Model);
                    // The other season's model comes along now, with the building, and not with the
                    // first snowfall in the middle of the game.
                    if (const auto other = LoadModel(*definition, roofSnow ? "Mesh" : "SnowMesh"); other && other != plan.Model)
                        (void)SharedLodChain(scene, other);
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

        // Looks at the roofs once for every hour of snow: true when one of them changes.
        bool RoofsChange(Scene& scene, const Site& site)
        {
            const auto* snowpack = Snow::Find(std::as_const(scene));
            const u64 hours = snowpack ? snowpack->Hours : 0;
            bool changes = false;
            auto visuals = scene.GetAllEntitiesWith<BuildingVisual>();
            for (const auto handle : visuals)
            {
                auto& visual = visuals.get<BuildingVisual>(handle);
                if (visual.SnowHours == hours)
                    continue;
                visual.SnowHours = hours;
                const Record* record = FindPresent(site, visual.Id);
                changes |= record && RoofSnowOf(scene, *record, visual.RoofSnow) != visual.RoofSnow;
            }
            return changes;
        }

        void ProjectVisuals(Scene& scene, Timestep)
        {
            Site* site = FindWritable(scene);
            if (!site)
                return;
            const Application* app = Application::TryGet();
            if (app && !app->IsHeadless())
                DrawBuildings(scene);
            ProjectTrails(scene, *site);
        }

        // Without a window too: a server's physics stands on the same ground. The
        // forest goes with it, so both changes rebuild the trees once.
        void ProjectTerrain(Scene& scene, Timestep)
        {
            if (Site* site = FindWritable(scene))
            {
                ProjectGround(scene, *site);
                ProjectForest(scene, *site);
            }
        }

        u32 CountUndoable(const Scene& scene, const Site& site)
        {
            const auto reliedOn = ReliedOn(site);
            return static_cast<u32>(std::ranges::count_if(site.Undo, [&](u64 id)
                                                          { return Undoable(scene, site, reliedOn, id); }));
        }

        void TracePublish(const Scene& scene, const GameStateViewStore& views, u32 records, const Site& site)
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
                    OLO_INFO("[Kestrel.Construction] LedgerBalances cash={} records={} undo={} undoable={} redo={}", balances[row], records,
                             site.Undo.Num(), CountUndoable(scene, site), site.Redo.Num());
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
            // A network edit alone can change which trail undo is possible.
            const u64 network = PisteNetwork::RevisionOf(scene);
            if (site->Revision == site->PublishedRevision && network == site->PublishedNetworkRevision &&
                views.GetVersion(kHistoryView) != 0)
                return;
            const auto count = static_cast<u32>(std::ranges::count_if(site->Records, &Record::Present));
            auto records = views.BeginPublish(kRecordsView, count);
            auto history = views.BeginPublish(kHistoryView, 1);
            auto book = views.BeginPublish(kSiteView, 1);
            if (!records.IsValid() || !history.IsValid() || !book.IsValid())
                return;
            const auto ids = records.Column<u64>("Id");
            const auto kinds = records.Column<u32>("Kind");
            const auto keys = records.Column<u64>("DefinitionKey");
            const auto center = records.Column<glm::vec3>("Center");
            const auto size = records.Column<glm::vec3>("Size");
            const auto heading = records.Column<f32>("Heading");
            const auto paid = records.Column<i64>("Paid");
            const auto status = records.Column<u32>("Lifecycle");
            const auto closures = records.Column<u32>("Closures");
            const auto builtAt = records.Column<u64>("BuiltAt");
            const auto extended = records.Column<u32>("Extended");
            u32 row = 0;
            for (const Record& record : site->Records)
            {
                if (!record.Present)
                    continue;
                ids[row] = record.Id;
                kinds[row] = static_cast<u32>(record.Kind);
                keys[row] = ContentRef::FromId(record.Definition.ToView()).Value;
                center[row] = record.Center;
                size[row] = record.Size;
                heading[row] = record.Kind == Kind::Building ? record.TargetHeight : 0.0f;
                paid[row] = record.Paid + record.ExtensionPaid;
                status[row] = static_cast<u32>(record.Status);
                closures[row] = record.Closures;
                builtAt[row] = record.BuiltAt;
                extended[row] = record.Extended ? 1u : 0u;
                ++row;
            }
            history.Column<u32>("Undo")[0] = static_cast<u32>(site->Undo.Num());
            history.Column<u32>("Undoable")[0] = CountUndoable(scene, *site);
            history.Column<u32>("Redo")[0] = static_cast<u32>(site->Redo.Num());
            // The book this site's construction pays from and posts to.
            book.Column<u64>(Ledger::kColumnResort)[0] = kBook.Resort;
            book.Column<u64>(Ledger::kColumnOwner)[0] = kBook.Owner;
            TracePublish(scene, views, count, *site);
            site->PublishedRevision = site->Revision;
            site->PublishedNetworkRevision = network;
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

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        void GetWorldOrigin(glm::vec3* origin)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            *origin = scene ? scene->GetWorldOrigin() : glm::vec3(0.0f);
        }

        // What taking this away now would change: how many open pistes lose their last way up with it, and
        // whether it is a piste that first waits for the people on it.
        u64 GetDeparture(u64 id, u32 undo, u32* closing, u32* waits)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto preview = scene ? PreviewDeparture(*scene, id, undo != 0) : DeparturePreview{};
            *closing = preview.Closing;
            *waits = preview.Waits ? 1u : 0u;
            return preview.Record;
        }

        // The build mode's preview of a building at one point, new or in the place of
        // the record `replacement` (0: new): the refusal, or
        // null with the centre height. Either way the price with its earthworks, and
        // the grade and clear it would rely on, which the tool sends as the command's
        // QuotedCost and Uses. The pad is kept for Construction_GetPreviewPad.
        MonoString* GetPlacementQuote(u64 definition, u64 replacement, f32 x, f32 z, f32 heading, i64* cost, i64* earthworks, f32* centerY, u64* terrainSource, u64* forestSource)
        {
            *cost = 0;
            *earthworks = 0;
            *centerY = 0.0f;
            *terrainSource = 0;
            *forestSource = 0;
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ScriptEngine::CreateString("Nothing can be built here. Start a new game.");
            auto command = BuildingAt(ContentRef{ definition }, 0, x, z, heading);
            command.Object = replacement;
            auto quote = QuotePlacement(*scene, command);
            *cost = quote.Cost;
            *earthworks = quote.Earthworks;
            PreviewPads() = std::move(quote.Pads);
            *terrainSource = quote.Required.TerrainSource;
            *forestSource = quote.Required.ForestSource;
            if (!quote.Verdict.Accepted)
                return ScriptEngine::CreateString(quote.Verdict.Reason.c_str());
            *centerY = quote.CenterY;
            return nullptr;
        }

        // One pad of the last building or lift preview: the middle of its level ground
        // (absolute world), its size across and along, and its yaw. False past the last.
        bool GetPreviewPad(i32 index, glm::vec3* center, glm::vec2* size, f32* heading)
        {
            *center = glm::vec3(0.0f);
            *size = glm::vec2(0.0f);
            *heading = 0.0f;
            const auto& pads = PreviewPads();
            if (index < 0 || index >= pads.Num())
                return false;
            const GroundPad& pad = pads[index];
            *center = { pad.Center.x, pad.Level, pad.Center.y };
            *size = pad.Size;
            // The yaw about +Y that turns +X onto the pad's own X.
            *heading = std::atan2(-pad.AxisX.y, pad.AxisX.x);
            return true;
        }
    } // namespace
#endif

    TArray<GroundPad>& PreviewPads()
    {
        static TArray<GroundPad> s_Pads;
        return s_Pads;
    }

    PlacementCommand BuildingAt(ContentRef definition, Ledger::Money quotedCost, f32 x, f32 z, f32 heading)
    {
        PlacementCommand command;
        command.Definition = definition;
        command.QuotedCost = quotedCost;
        command.Kind = static_cast<u32>(Kind::Building);
        command.PointCount = 1;
        command.TargetHeight = heading;
        command.Points[0] = { x, z };
        return command;
    }

    PlacementCommand ShapeAt(Kind kind, ContentRef definition, Ledger::Money quotedCost, std::span<const glm::vec2> points, f32 halfWidth,
                             f32 targetHeight)
    {
        PlacementCommand command;
        command.Definition = definition;
        command.QuotedCost = quotedCost;
        command.Kind = static_cast<u32>(kind);
        command.PointCount = static_cast<u32>(std::min<sizet>(points.size(), kMaxShapePoints));
        std::copy_n(points.begin(), command.PointCount, command.Points.begin());
        command.HalfWidth = halfWidth;
        command.TargetHeight = targetHeight;
        return command;
    }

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

    std::string_view Describe(Lifecycle status)
    {
        switch (status)
        {
            case Lifecycle::Red:
                return "It is not open.";
            case Lifecycle::Yellow:
                return "It is on its test run, so it takes no guests yet.";
            case Lifecycle::Green:
                break;
        }
        return {};
    }

    std::string DescribeClosures(u32 closures)
    {
        std::string causes;
        for (const auto& [closure, cause] : { std::pair{ Daily, "daily closure" }, std::pair{ Weather, "weather" }, std::pair{ Safety, "safety" } })
        {
            if ((closures & closure) != 0)
                causes += std::string(causes.empty() ? "" : ", ") + cause;
        }
        return causes.empty() ? causes : "Closed for now: " + causes + ".";
    }

    std::optional<Availability> QueryAvailability(const Scene& scene, u64 id)
    {
        if (const Site* site = Find(scene))
        {
            if (const Record* record = FindPresent(*site, id))
                return Availability{ record->Kind, record->Status, record->EverOpened, record->Closures };
        }
        return std::nullopt;
    }

    GameCommandVerdict Fault(std::string_view reason)
    {
        return Verdict::Refuse(std::format("Fault: {}.", reason));
    }

    std::optional<RecordLine> LineOf(const Scene& scene, u64 id)
    {
        const Site* site = Find(scene);
        const Record* record = site ? FindPresent(*site, id) : nullptr;
        if (!record || !record->Shape.IsCorridor())
            return std::nullopt;
        RecordLine line;
        line.Definition = record->Definition;
        std::optional<f32> previous;
        std::optional<f32> first;
        // A lift runs straight from station to station; its other points are the
        // towers the player pinned on that line (#1741).
        TArray<glm::vec2> points = record->Shape.Points;
        if (record->Kind == Kind::Lift)
            points = { record->Shape.Points[0], record->Shape.Points.Last() };
        for (i32 i = 0; i < points.Num(); ++i)
        {
            // A command's measurement: the verified terrain read, not the preview's throttle.
            const auto height = ReadGroundHeight(scene, *site, points[i], TerrainRead::VerifySource);
            if (!height)
                return std::nullopt;
            if (previous)
            {
                const glm::dvec2 plan = glm::dvec2(points[i]) - glm::dvec2(points[i - 1]);
                const f64 climb = static_cast<f64>(*height) - static_cast<f64>(*previous);
                line.Length += std::sqrt(glm::dot(plan, plan) + climb * climb);
            }
            else
                first = height;
            previous = height;
        }
        line.Rise = static_cast<f64>(*previous) - static_cast<f64>(*first);
        return line;
    }

    std::optional<LiftLine::Layout> LiftLineOf(const Scene& scene, u64 id)
    {
        const Site* site = Find(scene);
        const Record* record = site ? FindPresent(*site, id) : nullptr;
        if (!record || record->Kind != Kind::Lift || record->Supports.Num() < 2)
            return std::nullopt;
        return StoredLine(*record);
    }

    std::optional<f32> GroundHeight(const Scene& scene, glm::vec2 point)
    {
        const Site* site = Find(scene);
        return site ? ReadGroundHeight(scene, *site, point) : std::nullopt;
    }

    bool IsForestCleared(const Scene& scene, glm::vec2 point)
    {
        const Site* site = Find(scene);
        return site && ReadForestCleared(scene, *site, point);
    }

    PlacementQuote QuotePlacement(const Scene& scene, const PlacementCommand& command)
    {
        PlacementQuote result;
        Quote quote;
        quote.Read = TerrainRead::Preview;
        quote.AdoptRequiredUses = true;
        result.Verdict = ValidatePlacement(scene, command, command.Object != 0, quote);
        result.Cost = quote.Cost;
        result.CenterY = quote.Center.y;
        result.Required = quote.Required;
        result.Pads = std::move(quote.Pads);
        result.Earthworks = quote.Earthworks;
        result.Clearing = quote.Clearing;
        result.ClearedArea = quote.ClearedArea;
        result.Line = std::move(quote.Line);
        result.LiftRefusal = quote.LiftRefusal;
        return result;
    }

    GameCommandVerdict Place(Scene& scene, const PlacementCommand& command, FailureAt failure)
    {
        Quote quote;
        if (const auto verdict = ValidatePlacement(scene, command, false, quote); !verdict.Accepted)
            return verdict;
        Transaction transaction(scene, *FindWritable(scene), *Ledger::Find(scene));
        Record record;
        const u64 id = transaction.Draft.NextId++;
        record.Id = id;
        if (const auto verdict = DraftPlacement(transaction, record, quote, command.Uses, Month(scene), Clock::Now(scene), failure); !verdict.Accepted)
            return verdict;
        DropRedo(transaction.Draft);
        transaction.Draft.Undo.Add(record.Id);
        transaction.Draft.Records.Add(std::move(record));
        transaction.Around = std::move(quote.Around);
        transaction.Commit();
        Names::DropRedo(scene);
        Names::Follow(scene, id);
        return Verdict::Accept();
    }

    namespace
    {
        struct TrailPlacement
        {
            PisteNetwork::TrailQuote Preview;
            PisteNetwork::TrailDraft Network;
            Record Row;
            Quote Price;
        };

        Verdict PrepareTrail(const Scene& scene, const PisteNetwork::TrailCommand& command, TrailPlacement& draft, bool preview)
        {
            const auto* site = Find(scene);
            if (const auto verdict = CheckSite(site); !verdict.Accepted)
                return verdict;
            if (MonthClosePending(scene))
                return Verdict::Refuse(std::string(kMonthClosePending));
            if (site->NextId == std::numeric_limits<u64>::max())
                return Fault("the site has no free record ID");
            if (command.Count < 2)
                return Verdict::Refuse("A piste needs a start and an end. Click farther down the mountain.");
            if (command.Count > kMaxShapePoints || (command.Flags & ~u32{ PisteNetwork::kSmoothTrail }) != 0)
                return Fault("a trail command carries at most sixteen points and no flag but the smooth one");
            const auto end = std::ranges::find(command.Name, '\0');
            if (end == command.Name.end() || std::none_of(command.Name.begin(), end, [](char c)
                                                          { return static_cast<u8>(c) > 32; }) ||
                std::any_of(command.Name.begin(), end, [](char c)
                            { return static_cast<u8>(c) < 32; }))
                return Verdict::Refuse("The piste needs a name. Press F2 and type one.");
            const auto database = Content::ForScene(scene);
            const auto* rating = database ? database->Find(command.Advertised) : nullptr;
            if (!rating || rating->Type.ToView() != Content::kPisteRule)
                return Verdict::Refuse("This difficulty does not exist here. Choose another one with R.");
            Request request;
            request.Kind = Kind::Trail;
            request.Definition = database->Find(command.Work);
            if (!request.Definition || !DefinitionFits(*request.Definition, Kind::Trail))
                return Verdict::Refuse("Pistes cannot be built in this resort. Choose another scenario.");
            request.Uses = { 0, command.TerrainSource, command.ForestSource };
            request.TargetHeight = command.Flags & PisteNetwork::kSmoothTrail ? kSmoothSections : kStraightSections;
            auto& row = draft.Row;
            Money credit = 0;
            PisteNetwork::Id oldFrom = 0;
            PisteNetwork::Id oldTo = 0;
            row.Id = command.Edit ? command.Edit : site->NextId;
            if (command.Edit)
            {
                const auto* old = FindPresent(*site, command.Edit);
                if (!old || !old->Trail.Piste || old->Definition.ToView() != request.Definition->Id.ToView())
                    return Verdict::Refuse("This piste is gone. Select another one to change.");
                if (old->Status != Lifecycle::Red)
                    return Verdict::Refuse("Close this piste before you change it.");
                if (old->Leaving)
                    return Verdict::Refuse("This piste is being taken away. Choose Keep it first.");
                if (auto result = CheckCorrection(scene, *site, *old, false); !result.Accepted)
                    return result;
                if (auto result = draft.Network.Remove(scene, *old, false); !result.Accepted)
                    return result;
                oldFrom = old->Trail.From;
                oldTo = old->Trail.To;
                credit = Share(old->Paid, old->EverOpened ? site->RecoveryBasisPoints : site->RefundBasisPoints);
                row.EverOpened = old->EverOpened;
                row.Closures = old->Closures;
                row.Trail.Piste = old->Trail.Piste;
            }
            const std::string_view name(command.Name.data(), static_cast<sizet>(end - command.Name.begin()));
            row.Trail.Name = FString(name);
            // The sketch of a renamed piste shows the name the player gave it (#2286). That one
            // stays a label, so that the piste is built as it would be without it.
            if (const auto given = command.Edit ? Names::GivenTo(scene, command.Edit) : std::string_view{}; !given.empty() && given == name)
                row.Trail.Name = FindPresent(*site, command.Edit)->Trail.Name;
            row.Trail.Advertised = rating->Id;
            row.Trail.From = command.From;
            row.Trail.To = command.To;
            for (u32 i = 0; i < command.Count; ++i)
            {
                const auto p = command.Points[i];
                const glm::vec2 point{ static_cast<f32>(p.X / 100.0), static_cast<f32>(p.Z / 100.0) };
                if (i && Shape::TooClose(point, request.Shape.Points.Last()))
                {
                    draft.Preview.BadPoint = static_cast<i32>(i);
                    return Verdict::Refuse("Two points lie on top of each other. Move one of them, or delete it with Del.");
                }
                const auto width = command.WidthsCm[i];
                if (!width || width > 20'000)
                    return Verdict::Refuse("A piste is at most 200 m wide. Make it narrower with [.");
                request.Shape.Points.Add(point);
                request.Shape.HalfWidth = std::max(request.Shape.HalfWidth, static_cast<f32>(width) / 200.0f);
                row.Trail.WidthsCm.Add(width);
            }
            // Reserve the widest envelope for land and foundations. Piste
            // validation and tree exclusion use the actual local widths.
            auto& quote = draft.Price;
            quote.AdoptRequiredUses = preview;
            quote.Read = preview ? TerrainRead::Preview : TerrainRead::VerifySource;
            const auto placement = QuoteRecord(scene, *site, row.Id, request, quote, credit);
            draft.Preview.Cost = quote.Cost;
            draft.Preview.Credit = credit;
            draft.Preview.Required = quote.Required;
            if (!placement.Accepted)
                return placement;
            if (!preview && command.QuotedCost != quote.Cost)
                return Verdict::Refuse("The price has just changed. Look at the new one and confirm again.");
            row.Kind = Kind::Trail;
            row.Shape = quote.Shape;
            row.TargetHeight = quote.TargetHeight;
            using Mode = PisteNetwork::TrailDraft::Mode;
            if (const auto result = draft.Network.Add(scene, row, draft.Preview, preview ? Mode::Preview : Mode::Build); !result.Accepted)
                return result;
            if (command.Edit)
            {
                if (const auto reason = PisteNetwork::CheckTrailJunctions(scene, draft.Network.State, oldFrom, oldTo); !reason.empty())
                    return Verdict::Refuse(std::string(reason));
            }
            return Verdict::Accept();
        }

        Verdict BuildTrail(Scene& scene, const PisteNetwork::TrailCommand& command)
        {
            TrailPlacement draft;
            if (const auto result = PrepareTrail(scene, command, draft, false); !result.Accepted)
                return result;
            Transaction transaction(scene, *FindWritable(scene), *Ledger::Find(scene));
            if (command.Edit)
            {
                const auto& old = *FindRecord(transaction.Draft, command.Edit);
                const auto result = old.EverOpened ? Retire(transaction, old, Month(scene), transaction.Draft.RecoveryBasisPoints)
                                    : old.Asset    ? Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, Month(scene), old.Asset,
                                                                                          Share(old.Paid, transaction.Draft.RefundBasisPoints)))
                                                   : Verdict::Accept();
                if (!result.Accepted)
                    return result;
            }
            if (const auto result = DraftPlacement(transaction, draft.Row, draft.Price, draft.Price.Required, Month(scene),
                                                   Clock::Now(scene), FailureAt::None);
                !result.Accepted)
                return result;
            DropRedo(transaction.Draft);
            if (command.Edit)
                *FindRecord(transaction.Draft, command.Edit) = std::move(draft.Row);
            else
            {
                transaction.Draft.Undo.Add(transaction.Draft.NextId++);
                transaction.Draft.Records.Add(std::move(draft.Row));
            }
            transaction.Draft.ProjectedTrails = {};
            PisteNetwork::CommitTrail(scene, std::move(draft.Network.State));
            transaction.Commit();
            Names::DropRedo(scene);
            if (!command.Edit)
                Names::Follow(scene, Find(scene)->Undo.Last());
            // Named again in its sketch: that name takes the place of the one from the panel.
            if (const auto given = command.Edit ? Names::GivenTo(scene, command.Edit) : std::string_view{}; !given.empty() && given != std::string_view(command.Name.data()))
                Names::Forget(scene, command.Edit);
            return Verdict::Accept();
        }
    } // namespace

    u64 NextUndoable(const Scene& scene)
    {
        const auto* site = Find(scene);
        return site ? ActionTarget(scene, *site, Action::Undo, 0) : 0;
    }

    DeparturePreview PreviewDeparture(const Scene& scene, u64 id, bool undo)
    {
        const auto* site = Find(scene);
        if (!site)
            return {};
        const auto action = undo ? Action::Undo : Action::Demolish;
        DeparturePreview preview{ .Record = ActionTarget(scene, *site, action, id) };
        const Record* record = FindPresent(*site, preview.Record);
        // What stays, and what is refused, closes nothing.
        if (!record || record->Leaving || (undo && CanStillUndoExtension(scene, *record)))
            return preview;
        Quote quote;
        Departure departure;
        if (!ValidateAction(scene, { preview.Record }, action, quote).Accepted || quote.Returns ||
            !PrepareDeparture(scene, *site, *record, TerrainRead::Preview, departure).Accepted)
            return preview;
        preview.Closing = static_cast<u32>(departure.Closing.Num());
        preview.Waits = departure.Waits;
        return preview;
    }

    bool IsUndoable(const Scene& scene, u64 id)
    {
        const auto* site = Find(scene);
        return site && site->Undo.Find(id) >= 0 && Undoable(scene, *site, ReliedOn(*site), id);
    }

    PisteNetwork::TrailQuote GetTrailPreview(const Scene& scene, const PisteNetwork::TrailCommand& command)
    {
        TrailPlacement draft;
        draft.Preview.Verdict = PrepareTrail(scene, command, draft, true);
        return draft.Preview;
    }

    GameCommandVerdict ValidatePlace(const Scene& scene, const PlacementCommand& command)
    {
        Quote quote;
        return ValidatePlacement(scene, command, false, quote);
    }

    void ShareLods(Scene& scene, Entity building, const Ref<MeshSource>& model)
    {
        AttachSharedLods(scene, building, model);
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
        // It rewrites the terrain's collision body, so it runs before the world step
        // starts. An edge, not a physics channel: the engine's systems register first,
        // so writing one the kick reads would put this after the kick as well.
        registry.AddSystem("Kestrel.ConstructionGround", &ProjectTerrain).Reads(kStateChannel).Before("PhysicsKick");
    }

    bool KeepsRoofSnow(bool shown, f32 depthMetres)
    {
        return shown ? depthMetres >= kRoofSnowUntil : depthMetres >= kRoofSnowFrom;
    }

    void DrawBuildings(Scene& scene)
    {
        Site* site = FindWritable(scene);
        if (!site || (site->ProjectedRevision == site->Revision && !RoofsChange(scene, *site)))
            return;
        SyncVisuals(scene, *site);
        site->ProjectedRevision = site->Revision;
    }

    std::optional<bool> HasRoofSnow(const Scene& scene, u64 id)
    {
        const auto visuals = scene.GetAllEntitiesWith<BuildingVisual>();
        for (const auto handle : visuals)
        {
            if (const auto& visual = visuals.get<BuildingVisual>(handle); visual.Id == id)
                return visual.RoofSnow;
        }
        return std::nullopt;
    }

    bool CanStillUndoExtension(const Scene& scene, const Record& record)
    {
        return record.Extended && Clock::Now(scene) - record.ExtendedAt < kUndoSeconds && AwaitsService(scene, record.ExtensionAsset);
    }

    bool GivesMoneyBack(const Scene& scene, const Record& record)
    {
        return !record.EverOpened || CanStillUndoOpened(scene, record);
    }

    Clock::SceneListener ClockListener()
    {
        // The second a record changes by itself, or kNever: a lift opens when its test ends, and a building goes into
        // service when it can no longer be undone. A test that ended before `from` waits for the player's Open: that is
        // a lift from a save made before lifts opened by themselves.
        static constexpr auto due = [](const Scene& scene, const Record& record, u64 from) -> u64
        {
            if (!record.Present)
                return Clock::kNever;
            // Asks every minute whether the last of them is down.
            if (record.Leaving)
                return (from / 60 + 1) * 60;
            if (record.Kind == Kind::Lift && record.Status == Lifecycle::Yellow)
                return record.TestReadyAt > from ? record.TestReadyAt : Clock::kNever;
            u64 next = Clock::kNever;
            if (record.Kind == Kind::Building && record.Status == Lifecycle::Green && AwaitsService(scene, record.Asset))
                next = record.BuiltAt + kUndoSeconds;
            if (AwaitsService(scene, record.ExtensionAsset))
                next = std::min(next, record.ExtendedAt + kUndoSeconds);
            return next;
        };
        static constexpr std::array writes{ kStateChannel, Ledger::kStateChannel, Guests::kStateChannel, Patrol::kStateChannel };
        return Clock::SceneListener{
            .Name = "Construction",
            .Writes = writes,
            .NextTick = [](const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from) -> u64
            {
                u64 next = Clock::kNever;
                if (const Site* site = Find(scene))
                {
                    for (const Record& record : site->Records)
                        next = std::min(next, due(scene, record, from));
                }
                // The tick that ends at that second.
                return next == Clock::kNever ? next : std::max(from, next - std::min<u64>(next, config.TickSeconds));
            },
            .Tick = [](Scene& scene, const CalendarConfig& config, ClockState&, u64 start, u32 seconds)
            {
                Site* site = FindWritable(scene);
                if (!site)
                    return;
                const auto date = Calendar::DateOf(start, config);
                bool changed = false;
                TArray<u64> leaving;
                for (Record& record : site->Records)
                {
                    const u64 end = start + seconds;
                    if (due(scene, record, start) > end)
                        continue;
                    if (record.Leaving)
                    {
                        leaving.Add(record.Id);
                        continue;
                    }
                    const auto intoService = [&](u64 asset)
                    {
                        const auto verdict = AwaitsService(scene, asset)
                                                 ? Posted(Ledger::PlaceInService(*Ledger::Find(scene), kBook, { date.Year, date.Month }, asset))
                                                 : Verdict::Accept();
                        if (!verdict.Accepted)
                            OLO_ERROR("[Kestrel.Construction] Construction #{} could not go into service by itself: {}", record.Id, verdict.Reason);
                        changed |= verdict.Accepted;
                        return verdict.Accepted;
                    };
                    if (record.ExtensionAsset && record.ExtendedAt + kUndoSeconds <= end)
                        (void)intoService(record.ExtensionAsset);
                    const bool opens = record.Kind == Kind::Lift || (record.Status == Lifecycle::Green && record.BuiltAt + kUndoSeconds <= end);
                    if (!opens || !intoService(record.Asset))
                        continue;
                    record.Status = Lifecycle::Green;
                    record.EverOpened = true;
                    record.TestReadyAt = 0;
                    changed = true;
                }
                if (changed)
                    ++site->Revision;
                for (const u64 id : leaving)
                {
                    Departure departure;
                    auto verdict = PrepareDeparture(scene, *site, *FindRecord(*site, id), TerrainRead::VerifySource, departure);
                    if (verdict.Accepted && !departure.Waits)
                        verdict = Depart(scene, *site, id, departure, { date.Year, date.Month });
                    if (verdict.Accepted)
                        continue;
                    OLO_ERROR("[Kestrel.Construction] Piste #{} could not be removed after its last skier: {} It stays, closed.", id, verdict.Reason);
                    Record& record = *FindRecord(*site, id);
                    record.WasOpen = false;
                    StayAfterAll(*site, record);
                } },
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Site>(&SerializeSave);
        registry.AddCommand<PisteNetwork::TrailCommand>(std::string(PisteNetwork::kBuildTrail), [](const Scene& scene, const PisteNetwork::TrailCommand& command)
                                                        {
                TrailPlacement draft;
                return PrepareTrail(scene, command, draft, false); }, &BuildTrail);
        PisteNetwork::RegisterTrailBindings(registry);
        registry.AddSystem("Kestrel.ConstructionPublish", &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Ledger::kViewChannel)
            .Writes("Kestrel.ConstructionView");
        registry.AddSystem("Kestrel.ConstructionProjection", &ProjectVisuals).Reads(kStateChannel).Reads(Snow::kChannel).Writes(GameplayChannel::kLocalTransforms);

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
        AddAction(registry, kExtend, Action::Extend);
        AddAction(registry, kDemolish, Action::Demolish);
        registry.AddCommand<ClosuresCommand>(std::string(kSetClosures), &ValidateClosures, &ApplyClosures);

        registry.AddStateView({ std::string(kRecordsView), { { "Id", GameViewColumnType::U64 }, { "Kind", GameViewColumnType::U32 }, { "DefinitionKey", GameViewColumnType::U64 }, { "Center", GameViewColumnType::Vec3 }, { "Size", GameViewColumnType::Vec3 }, { "Heading", GameViewColumnType::F32 }, { "Paid", GameViewColumnType::I64 }, { "Lifecycle", GameViewColumnType::U32 }, { "Closures", GameViewColumnType::U32 }, { "BuiltAt", GameViewColumnType::U64 }, { "Extended", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kHistoryView), { { "Undo", GameViewColumnType::U32 }, { "Undoable", GameViewColumnType::U32 }, { "Redo", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kSiteView), { { std::string(Ledger::kColumnResort), GameViewColumnType::U64 }, { std::string(Ledger::kColumnOwner), GameViewColumnType::U64 } } });
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetPlacementQuote", reinterpret_cast<const void*>(&GetPlacementQuote));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetDeparture", reinterpret_cast<const void*>(&GetDeparture));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetPreviewPad", reinterpret_cast<const void*>(&GetPreviewPad));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetWorldOrigin", reinterpret_cast<const void*>(&GetWorldOrigin));
#endif
    }
} // namespace Kestrel::Construction
