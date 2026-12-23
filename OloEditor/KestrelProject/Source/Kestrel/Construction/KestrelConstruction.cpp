#include "OloEnginePCH.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Construction/KestrelTrailLine.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/FunAreas/KestrelFunRuns.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Research/KestrelResearch.h"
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
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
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
            // Runs: the walls and waves asked for; the line is laid with the quote.
            const RunDesign* Run = nullptr;
        };

        // A request priced and checked against the current world.
        struct Quote
        {
            TerrainRead Read = TerrainRead::VerifySource;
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
            TerrainDelta Terrain;
            ForestDelta Forest;
            // Lift: the engineered line, its supports as the record stores them,
            // and the kind of refusal when the engineering or a crossing refused it.
            std::optional<LiftLine::Layout> Line;
            TArray<LiftSupport> Supports;
            LiftLine::Refusal LiftRefusal = LiftLine::Refusal::None;
            // Run: the design as laid on this ground, and the place that made it refused.
            RunDesign Run;
            i32 BadStep = -1;
            i32 BadPoint = -1;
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

        Verdict CheckCash(const Scene& scene, Money cost)
        {
            const auto* book = Book(scene);
            if (!book)
                return Verdict::Refuse("The resort has no account to pay from. Start a new game.");
            if (cost > 0 && Ledger::Balance(*book, Ledger::Account::Cash) < cost)
                return Verdict::Refuse("There is not enough money for this. Build something smaller, or wait until more guests have paid.");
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
                   pair(Kind::Grade, Kind::Grade) || pair(Kind::Clear, Kind::Clear) ||
                   // Bridges and tunnels come later (#2185): until then a run keeps to itself.
                   pair(Kind::Run, Kind::Building) || pair(Kind::Run, Kind::Lift) || pair(Kind::Run, Kind::Trail) || pair(Kind::Run, Kind::Run);
        }

        std::string ConflictReason(Construction::Kind asked, Construction::Kind existing)
        {
            if (asked == Kind::Run)
            {
                if (existing == Kind::Trail)
                    return "A toboggan run cannot cross a piste. Lead it past the piste.";
                return Named("The toboggan run needs ten metres to either side. Move it away from the {}.", existing);
            }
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
                case Construction::Kind::Run:
                    return "A toboggan run already runs here. Build beside it, or remove it first.";
            }
            return "Something already stands here. Build beside it.";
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
                    constexpr std::array<std::string_view, kKindCount> kWorkKinds = { "", "", "Trail", "Grade", "Clear", "" };
                    return definition.GetString("Kind") == kWorkKinds[static_cast<u8>(kind)];
                }
                case Kind::Run:
                    return type == Content::kFunRun;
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
            if (request.Kind == Kind::Run)
                return Verdict::Refuse("Draw a toboggan run with its own tool.");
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
            if ((building && (command.PointCount != 1 || !Math::BitwiseEqual(command.HalfWidth, 0.0f))) ||
                (request.Kind != Kind::Grade && request.Kind != Kind::Lift && !Math::BitwiseEqual(command.TargetHeight, 0.0f)) ||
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
                quote.Shape = Shape::Rectangle(request.Shape.Points[0], { size.x, size.z });
                // Far from the origin, f32 can round a small rectangle to a line.
                if (!Shape::Normalize(quote.Shape).empty())
                    return Fault("the building's rectangle has no area");
                quote.Traced = quote.Shape;
                return Verdict::Accept();
            }
            quote.Shape = request.Shape;
            if (const auto reason = Shape::Normalize(quote.Shape); !reason.empty())
                return Fault(reason);
            if ((request.Kind == Kind::Lift || request.Kind == Kind::Trail || request.Kind == Kind::Run) && !quote.Shape.IsCorridor())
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
                if (record.Kind == Kind::Run)
                    return Verdict::Refuse("A toboggan run lies on this ground. Remove the run first.");
                if (other != quote.Required.Support && other != quote.Required.TerrainSource && other != quote.Required.ForestSource)
                    return Verdict::Refuse(Named("There is a {} on this ground. Level the ground beside it.", record.Kind));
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
                                  std::format("Lift #{} is of a kind this resort does not know. Remove it before you build another lift.", record.Id));
                rows.Add(&record);
                types.Add(*type);
                lines.Add(StoredLine(record));
            }
            const auto blocked = [&](glm::dvec2 point)
            {
                for (i32 i = 0; i < rows.Num(); ++i)
                {
                    if (LiftLine::DistanceToLine(lines[i], point) < LiftLine::SweptHalfWidth(types[i], rows[i]->Shape.HalfWidth))
                        return true;
                }
                return false;
            };
            // One read of the parcel for the whole line (a command's verifies the
            // terrain source once): the profile and every crossing read through it.
            LiftLine::Result result;
            std::optional<std::string> crossing;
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
                    const std::string name = std::format("Lift #{}", rows[i]->Id);
                    const LiftLine::CrossingLine existing{ &lines[i], &types[i], rows[i]->Shape.HalfWidth };
                    crossing = LiftLine::CheckCrossing(line, existing, name, ground, cells);
                }
                for (const Record& trail : site.Records)
                {
                    if (crossing)
                        break;
                    if (!trail.Present || !trail.Trail.Piste)
                        continue;
                    if (const auto problem = PisteNetwork::CheckTrailCrossing(trail, line, cells, ceiling); problem.Found())
                        crossing = PisteNetwork::DescribeUnderLift(problem.Conflict, *geometry, trail.Trail.Name.ToView());
                } });
            if (!read.Accepted)
                return refuse(LiftLine::Refusal::Land, read.Reason);
            if (!result.Accepted())
                return refuse(result.Kind, std::move(result.Reason));
            if (crossing)
                return refuse(LiftLine::Refusal::Crossing, std::move(*crossing));
            quote.Line = std::move(result.Line);
            return Verdict::Accept();
        }

        // Lays a run's line on the ground (#2185): refuses only what no sled can ride and what
        // stands in the way. Too steep and too fast are the player's choice, with a warning.
        Verdict LayRun(const Scene& scene, const Site& site, const Request& request, Quote& quote)
        {
            const RunDesign& asked = *request.Run;
            quote.Run.Name = asked.Name;
            quote.Run.WallsCm = asked.WallsCm;
            quote.Run.WavesCm = asked.WavesCm;
            // The command's own centimetres, whatever f32 made of them.
            TArray<glm::dvec2> points;
            for (const glm::vec2 point : quote.Shape.Points)
                points.Add({ static_cast<f64>(std::llround(static_cast<f64>(point.x) * 100.0)) / 100.0, static_cast<f64>(std::llround(static_cast<f64>(point.y) * 100.0)) / 100.0 });
            FunRuns::Layout laid = FunRuns::Lay({ points.GetData(), static_cast<sizet>(points.Num()) },
                                                { asked.WavesCm.GetData(), static_cast<sizet>(asked.WavesCm.Num()) });
            if (laid.Line.Num() < 2)
                return Verdict::Refuse(std::format("A toboggan run is at most {} m long.", FunRuns::Tuning::kMaxLengthCm / 100));
            if (laid.Pieces.Num() > static_cast<i32>(FunRuns::kMaxPieces))
                return Verdict::Refuse("This run has too many curves and waves.");
            bool readable = true;
            const auto read = WithGroundHeights(scene, site, quote.Read, [&](const GroundHeightQuery& height, const GroundCellCrossings&, const LiftLine::BandCeiling&)
                                                {
                for (FunRuns::Step& step : laid.Line)
                {
                    const auto ground = height({ static_cast<f32>(step.X / 100.0), static_cast<f32>(step.Z / 100.0) });
                    readable = readable && ground.has_value();
                    step.Height = ground ? static_cast<i32>(std::lround(static_cast<f64>(*ground) * 100.0)) : 0;
                } });
            if (!read.Accepted)
                return read;
            if (!readable)
                return Verdict::Refuse("The run leaves the land the resort can build on.");
            quote.Run.Line = std::move(laid.Line);
            quote.Run.Pieces = std::move(laid.Pieces);
            const TArray<FunRuns::Step>& line = quote.Run.Line;
            // Loops keep their snow apart: the bed, both walls and the path between them.
            constexpr i64 kApart = 700;
            constexpr i32 kLoop = 4'000 / FunRuns::Tuning::kStepCm;
            for (i32 i = 0; i < line.Num(); i += 2)
            {
                for (i32 j = i + kLoop; j < line.Num(); j += 2)
                {
                    const i64 x = line[i].X - line[j].X, z = line[i].Z - line[j].Z;
                    if (x * x + z * z < kApart * kApart)
                    {
                        quote.BadStep = j;
                        return Verdict::Refuse("The run meets itself here. Keep its loops farther apart.");
                    }
                }
            }
            if (Arrival::Of(&site))
            {
                for (i32 i = 0; i < line.Num(); i += 2)
                {
                    if (Arrival::Blocks({ static_cast<f32>(line[i].X / 100.0), static_cast<f32>(line[i].Z / 100.0) }, glm::vec2(8.0f)))
                    {
                        quote.BadStep = i;
                        return Verdict::Refuse("The road and the village stay free. Lead the run past them.");
                    }
                }
            }
            if (const auto reason = FunRuns::Unrideable({ line.GetData(), static_cast<sizet>(line.Num()) }, quote.BadStep); !reason.empty())
                return Verdict::Refuse(std::string(reason));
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
                case Kind::Run:
                {
                    const auto kind = FunRuns::KindOf(definition);
                    return kind ? FunRuns::PriceOf(*kind, quote.Run) : std::nullopt;
                }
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
            const FootprintQuery query{ &quote.Traced, anchor, request.Kind == Kind::Building, id };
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
            quote.Center = { anchor.x, ground.Height + quote.Size.y * 0.5f, anchor.y };
            if (request.Kind == Kind::Lift)
            {
                if (const auto verdict = EngineerLift(scene, site, id, request, quote); !verdict.Accepted)
                    return verdict;
            }
            if (request.Kind == Kind::Run)
            {
                if (const auto verdict = LayRun(scene, site, request, quote); !verdict.Accepted)
                    return verdict;
            }

            std::optional<Money> cost = PriceOf(request, quote);
            const auto base = definition.GetInteger("BaseCost").value_or(0);
            const auto unit = definition.GetInteger("UnitCost").value_or(0);
            if (request.Kind == Kind::Grade)
            {
                f64 moved = 0.0;
                TArray<u32> changed;
                if (const auto verdict = BuildGrade(scene, site, quote.Shape, request.TargetHeight, id, quote.Terrain, moved, changed, quote.Read);
                    !verdict.Accepted)
                    return verdict;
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
            quote.Cost = *cost;
            if (const auto verdict = CheckCash(scene, quote.Cost - credit); !verdict.Accepted)
                return lift(LiftLine::Refusal::Cost, verdict);
            for (const Record& record : site.Records)
            {
                if (record.Present && record.Id != id && record.Parcel == site.Parcel && Conflicts(request.Kind, record.Kind) &&
                    (IsSmoothTrail(record) ? Shape::Overlaps(quote.Traced, TracedShape(record)) : Shape::Overlaps(quote.Traced, record.Shape)))
                    return lift(LiftLine::Refusal::Land, Verdict::Refuse(ConflictReason(request.Kind, record.Kind)));
            }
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
            request.Run = &record.Run;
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
            const FootprintQuery query{ &traced, Anchor(record), false, record.Id };
            if (const auto verdict = SampleFootprint(scene, site, query, ground); !verdict.Accepted)
                return verdict;
            if (ground.Signature != record.Foundation)
                return Verdict::Refuse(Named("The ground under this {} has changed since it was built. Demolish it instead.", record.Kind));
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
                m_Site = std::move(Draft);
                m_Ledger = std::move(LedgerDraft);
                if (ledgerChanged)
                    Economy::RefreshDistressRecovery(m_Scene);
            }

            Site Draft;
            KestrelLedgerComponent LedgerDraft;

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
            if (record.Asset == 0)
                return Verdict::Accept();
            return Posted(Ledger::RetireAsset(transaction.LedgerDraft, kBook, month, record.Asset, Share(record.Paid, rate)));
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
            if (failure == FailureAt::Terrain)
                return InjectedFailure();
            record.Uses.ForestSource = uses.ForestSource;
            record.Forest = quote.Forest;
            record.Supports = quote.Supports;
            if (record.Kind == Kind::Run)
                record.Run = quote.Run;
            if (failure == FailureAt::Forest)
                return InjectedFailure();
            record.Definition = quote.Definition;
            if (const auto verdict = PayForRecord(transaction, record, quote, month); !verdict.Accepted)
                return verdict;
            if (failure == FailureAt::Money)
                return InjectedFailure();
            record.Present = true;
            record.BuiltAt = now;
            record.Status = Lifecycle::Red;
            record.TestReadyAt = 0;
            return Verdict::Accept();
        }

        void DropRedo(Site& site)
        {
            site.Records.RemoveAll([](const Record& record)
                                   { return !record.Present; });
            site.Redo.Reset();
        }

        void RemoveDemolishedRecord(Site& site, u64 id)
        {
            // Recorded dependencies only point to older IDs. Walking in ID order
            // therefore catches indirect dependents in the same pass.
            std::unordered_set<u64> removed{ id };
            for (const Record& record : site.Records)
            {
                if (!record.Present && (removed.contains(record.Uses.Support) || removed.contains(record.Uses.TerrainSource) ||
                                        removed.contains(record.Uses.ForestSource) || removed.contains(record.Trail.FromOwner) ||
                                        removed.contains(record.Trail.ToOwner)))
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
            }
            return ids;
        }

        // An undo the network would refuse (a trail that is the last way out of
        // an unbound junction) is neither picked automatically nor counted.
        bool Undoable(const Scene& scene, const Site& site, const std::unordered_set<u64>& reliedOn, u64 id)
        {
            const Record* record = FindPresent(site, id);
            if (!record || record->EverOpened || reliedOn.contains(id))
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
            transaction.Commit();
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
                    if (record->EverOpened)
                        return Verdict::Refuse(Named("This {} has been open, so it cannot be undone. Demolish it instead.", record->Kind));
                    return CheckCorrection(scene, *site, *record);
                case Action::Test:
                    if (record->Kind == Kind::Trail)
                        return Verdict::Refuse("A piste needs no test. Choose Open.");
                    if (record->Status != Lifecycle::Red)
                        return Verdict::Refuse(Named("Close the {} before you test it again.", record->Kind));
                    if (Clock::Now(scene) > std::numeric_limits<u64>::max() - site->TestDurationSeconds)
                        return Verdict::Refuse("The calendar ends before the test would. Load an earlier save.");
                    return CheckCash(scene, Ledger::ToMinorUnits(site->TestCost));
                case Action::Open:
                    if (record->Kind == Kind::Trail)
                    {
                        if (record->Status != Lifecycle::Red)
                            return Verdict::Refuse("This piste is already open. Choose Close to keep guests off it.");
                        return CheckAsset(scene, *record);
                    }
                    if (record->Status != Lifecycle::Yellow || Clock::Now(scene) < record->TestReadyAt)
                        return Verdict::Refuse(Named("This {} has not finished its test. Test it and wait, then open it.", record->Kind));
                    return CheckAsset(scene, *record);
                case Action::Close:
                    return Verdict::Accept();
                case Action::Demolish:
                    if (!record->EverOpened)
                        return Verdict::Refuse("This has never been open. Undo it instead: that gives the money back.");
                    if (const auto verdict = CheckRemoval(scene, *site, *record); !verdict.Accepted)
                        return verdict;
                    return CheckCash(scene, Ledger::ToMinorUnits(site->DemolitionCost));
                case Action::Redo:
                    break;
            }
            return Fault("unknown construction action");
        }

        Verdict ApplyFinancialAction(Scene& scene, Site& site, u64 id, Action action, const Quote& quote)
        {
            Transaction transaction(scene, site, *Ledger::Find(scene));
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
                    if (record.Asset)
                    {
                        const auto verdict = Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, month, record.Asset,
                                                                                  Share(record.Paid, site.RefundBasisPoints)));
                        if (!verdict.Accepted)
                            return verdict;
                    }
                    // The ground and the forest return with the record's deltas;
                    // a redo quotes them afresh.
                    record.Present = false;
                    record.Asset = 0;
                    record.BuiltAt = 0;
                    record.Status = Lifecycle::Red;
                    record.TestReadyAt = 0;
                    record.Closures = 0;
                    record.Terrain = {};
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
                case Action::Demolish:
                    if (const auto verdict = Retire(transaction, record, month, site.RecoveryBasisPoints); !verdict.Accepted)
                        return verdict;
                    if (site.DemolitionCost > 0)
                    {
                        if (const auto verdict = Posted(Ledger::RecordExpense(transaction.LedgerDraft, kBook, month, Ledger::ExpenseCategory::OtherExpense,
                                                                              Ledger::ToMinorUnits(site.DemolitionCost)));
                            !verdict.Accepted)
                            return verdict;
                    }
                    RemoveDemolishedRecord(transaction.Draft, id);
                    break;
                default:
                    return Fault("this action is not a construction payment");
            }
            if (record.Kind == Kind::Run)
                transaction.Draft.ProjectedTrails = {};
            if (network)
            {
                transaction.Draft.ProjectedTrails = {};
                PisteNetwork::CommitTrail(scene, std::move(network->State));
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
            const u64 id = ActionTarget(scene, site, action, command.Id);
            if (action != Action::Open && action != Action::Close)
                return ApplyFinancialAction(scene, site, id, action, quote);
            Record& record = *FindRecord(site, id);
            if (action == Action::Open && record.Asset)
            {
                if (const auto verdict = Posted(Ledger::PlaceInService(*Ledger::Find(scene), kBook, Month(scene), record.Asset)); !verdict.Accepted)
                    return verdict;
            }
            record.Status = action == Action::Open ? Lifecycle::Green : Lifecycle::Red;
            record.EverOpened |= action == Action::Open;
            record.TestReadyAt = 0;
            ++site.Revision;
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
                record.Closures = command.Mask;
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
        };

        VisualPlan PlanVisual(Scene& scene, const ContentDefinition* definition, const Record& building)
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

        // Built lifts share GuestCrowd's displayed instant in LiftVisuals.
        // Trails project separately because the parcel's foliage renderer can
        // appear later or be replaced without a construction change.
        void SyncVisuals(Scene& scene, const Site& site)
        {
            const Application* app = Application::TryGet();
            if (!app || app->IsHeadless())
                return;

            // Saves retain the register. The editor and runtime derive these
            // renderable entities again when the restored register is published.
            const auto content = Content::ForScene(scene);
            const auto definitionOf = [&](const Record& record)
            { return content ? content->Find(record.Definition.ToView()) : nullptr; };
            std::unordered_set<u64> projected;
            TArray<Entity> obsolete;
            auto visuals = scene.GetAllEntitiesWith<BuildingVisual, TransformComponent>();
            for (auto handle : visuals)
            {
                const auto& visual = visuals.get<BuildingVisual>(handle);
                const auto& transform = visuals.get<TransformComponent>(handle);
                const Record* record = FindPresent(site, visual.Id);
                const bool building = record && record->Kind == Kind::Building;
                const VisualPlan plan = building ? PlanVisual(scene, definitionOf(*record), *record) : VisualPlan{};
                if (!building || record->Asset != visual.Asset || record->Definition != visual.Definition ||
                    !Math::BitwiseEqual(plan.Translation, transform.Translation) || !Math::BitwiseEqual(plan.Scale, transform.Scale))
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
                entity.AddComponent<BuildingVisual>(record.Id, record.Asset, record.Definition);
                auto& transform = entity.GetComponent<TransformComponent>();
                const VisualPlan plan = PlanVisual(scene, definition, record);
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
            if (!site)
                return;
            if (site->ProjectedRevision != site->Revision)
            {
                SyncVisuals(scene, *site);
                site->ProjectedRevision = site->Revision;
            }
            ProjectTrails(scene, *site);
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
            const auto paid = records.Column<i64>("Paid");
            const auto status = records.Column<u32>("Lifecycle");
            const auto closures = records.Column<u32>("Closures");
            const auto builtAt = records.Column<u64>("BuiltAt");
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
                paid[row] = record.Paid;
                status[row] = static_cast<u32>(record.Status);
                closures[row] = record.Closures;
                builtAt[row] = record.BuiltAt;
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

        // The build mode's preview of a building at one point: the refusal, or
        // null with the centre height. Either way the grade and clear it would
        // rely on, which the tool sends as the command's Uses.
        MonoString* GetPlacementQuote(u64 definition, i64 quotedCost, f32 x, f32 z, f32* centerY, u64* terrainSource, u64* forestSource)
        {
            *centerY = 0.0f;
            *terrainSource = 0;
            *forestSource = 0;
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ScriptEngine::CreateString("Nothing can be built here. Start a new game.");
            const auto quote = QuotePlacement(*scene, BuildingAt(ContentRef{ definition }, quotedCost, x, z));
            *terrainSource = quote.Required.TerrainSource;
            *forestSource = quote.Required.ForestSource;
            if (!quote.Verdict.Accepted)
                return ScriptEngine::CreateString(quote.Verdict.Reason.c_str());
            *centerY = quote.CenterY;
            return nullptr;
        }
    } // namespace
#endif

    PlacementCommand BuildingAt(ContentRef definition, Ledger::Money quotedCost, f32 x, f32 z)
    {
        PlacementCommand command;
        command.Definition = definition;
        command.QuotedCost = quotedCost;
        command.Kind = static_cast<u32>(Kind::Building);
        command.PointCount = 1;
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
        record.Id = transaction.Draft.NextId++;
        if (const auto verdict = DraftPlacement(transaction, record, quote, command.Uses, Month(scene), Clock::Now(scene), failure); !verdict.Accepted)
            return verdict;
        DropRedo(transaction.Draft);
        transaction.Draft.Undo.Add(record.Id);
        transaction.Draft.Records.Add(std::move(record));
        transaction.Commit();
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
            row.Trail.Name = FString(std::string_view(command.Name.data(), static_cast<sizet>(end - command.Name.begin())));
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

        struct RunPlacement
        {
            FunRuns::BuildQuote Preview;
            Record Row;
            Quote Price;
        };

        Verdict PrepareRun(const Scene& scene, const FunRuns::BuildCommand& command, RunPlacement& draft, bool preview)
        {
            const auto* site = Find(scene);
            if (const auto verdict = CheckSite(site); !verdict.Accepted)
                return verdict;
            if (MonthClosePending(scene))
                return Verdict::Refuse(std::string(kMonthClosePending));
            if (site->NextId == std::numeric_limits<u64>::max())
                return Fault("the site has no free record ID");
            if (command.Count < 2)
                return Verdict::Refuse("A toboggan run needs a start and an end. Click farther down the mountain.");
            if (command.Count > kMaxShapePoints || command.Reserved)
                return Fault("a run command carries at most sixteen points and no reserved bits");
            const auto end = std::ranges::find(command.Name, '\0');
            if (end == command.Name.end() || std::none_of(command.Name.begin(), end, [](char c)
                                                          { return static_cast<u8>(c) > 32; }) ||
                std::any_of(command.Name.begin(), end, [](char c)
                            { return static_cast<u8>(c) < 32; }))
                return Verdict::Refuse("The run needs a name. Press F2 and type one.");
            const auto database = Content::ForScene(scene);
            Request request;
            request.Kind = Kind::Run;
            request.Definition = database ? database->Find(command.Definition) : nullptr;
            const auto kind = request.Definition && DefinitionFits(*request.Definition, Kind::Run) ? FunRuns::KindOf(*request.Definition) : std::nullopt;
            if (!kind)
                return Verdict::Refuse("Toboggan runs cannot be built in this resort. Choose another scenario.");
            request.Uses = { 0, command.TerrainSource, command.ForestSource };
            request.Shape.HalfWidth = FunRuns::Tuning::kCorridorHalfWidth;
            auto& row = draft.Row;
            Money credit = 0;
            row.Id = command.Edit ? command.Edit : site->NextId;
            if (command.Edit)
            {
                const auto* old = FindPresent(*site, command.Edit);
                if (!old || old->Kind != Kind::Run || old->Definition.ToView() != request.Definition->Id.ToView())
                    return Verdict::Refuse("This run is gone. Select another one to change.");
                if (old->Status != Lifecycle::Red)
                    return Verdict::Refuse("Close this run before you change it.");
                if (auto result = CheckCorrection(scene, *site, *old, false); !result.Accepted)
                    return result;
                // Only the difference is paid: the snow and the timber are there already.
                credit = old->EverOpened ? old->Paid : Share(old->Paid, site->RefundBasisPoints);
                row.EverOpened = old->EverOpened;
                row.Closures = old->Closures;
            }
            row.Run.Name = FString(std::string_view(command.Name.data(), static_cast<sizet>(end - command.Name.begin())));
            for (u32 i = 0; i < kMaxShapePoints; ++i)
            {
                const auto p = command.Points[i];
                if (i >= command.Count)
                {
                    if (p.X || p.Z || command.WallsCm[i] || command.WavesCm[i])
                        return Fault("a run command's unused points are not empty");
                    continue;
                }
                const glm::vec2 point{ static_cast<f32>(p.X / 100.0), static_cast<f32>(p.Z / 100.0) };
                if (i && Shape::TooClose(point, request.Shape.Points.Last()))
                {
                    draft.Preview.BadPoint = static_cast<i32>(i);
                    return Verdict::Refuse(std::format("Move point {} away from point {}.", i + 1, i));
                }
                if (command.WallsCm[i] > static_cast<u32>(kind->MaxWallCm) || command.WavesCm[i] > static_cast<u32>(kind->MaxWaveCm))
                {
                    draft.Preview.BadPoint = static_cast<i32>(i);
                    return Verdict::Refuse(std::format("Walls are at most {} cm high and waves {} cm.", kind->MaxWallCm, kind->MaxWaveCm));
                }
                request.Shape.Points.Add(point);
                row.Run.WallsCm.Add(command.WallsCm[i]);
                row.Run.WavesCm.Add(command.WavesCm[i]);
            }
            request.Run = &row.Run;
            auto& quote = draft.Price;
            quote.AdoptRequiredUses = preview;
            quote.Read = preview ? TerrainRead::Preview : TerrainRead::VerifySource;
            const auto placement = QuoteRecord(scene, *site, row.Id, request, quote, credit);
            // An opened run gives back at most what the new one costs.
            draft.Preview.Credit = row.EverOpened ? std::min(credit, quote.Cost) : credit;
            draft.Preview.Cost = quote.Cost;
            draft.Preview.Required = quote.Required;
            draft.Preview.BadStep = quote.BadStep;
            if (preview)
                draft.Preview.Laid = quote.Run;
            if (!placement.Accepted)
                return placement;
            if (!preview && command.QuotedCost != quote.Cost)
                return Verdict::Refuse("The price has just changed. Look at the new one and confirm again.");
            return Verdict::Accept();
        }

        Verdict BuildRun(Scene& scene, const FunRuns::BuildCommand& command)
        {
            RunPlacement draft;
            if (const auto result = PrepareRun(scene, command, draft, false); !result.Accepted)
                return result;
            Transaction transaction(scene, *FindWritable(scene), *Ledger::Find(scene));
            if (command.Edit)
            {
                const auto& old = *FindRecord(transaction.Draft, command.Edit);
                const auto result = !old.Asset       ? Verdict::Accept()
                                    : old.EverOpened ? Posted(Ledger::RetireAsset(transaction.LedgerDraft, kBook, Month(scene), old.Asset, draft.Preview.Credit))
                                                     : Posted(Ledger::ReverseCapitalization(transaction.LedgerDraft, kBook, Month(scene), old.Asset, draft.Preview.Credit));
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
            transaction.Commit();
            // Its trees go, and those of the old line come back.
            FindWritable(scene)->ProjectedTrails = {};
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
            return Verdict::Accept();
        }
    } // namespace

    PisteNetwork::TrailQuote GetTrailPreview(const Scene& scene, const PisteNetwork::TrailCommand& command)
    {
        TrailPlacement draft;
        draft.Preview.Verdict = PrepareTrail(scene, command, draft, true);
        return draft.Preview;
    }

    FunRuns::BuildQuote GetRunPreview(const Scene& scene, const FunRuns::BuildCommand& command)
    {
        RunPlacement draft;
        draft.Preview.Verdict = PrepareRun(scene, command, draft, true);
        return std::move(draft.Preview);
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
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Site>(&SerializeSave);
        registry.AddCommand<PisteNetwork::TrailCommand>(std::string(PisteNetwork::kBuildTrail), [](const Scene& scene, const PisteNetwork::TrailCommand& command)
                                                        {
                TrailPlacement draft;
                return PrepareTrail(scene, command, draft, false); }, &BuildTrail);
        PisteNetwork::RegisterTrailBindings(registry);
        registry.AddCommand<FunRuns::BuildCommand>(std::string(FunRuns::kBuild), [](const Scene& scene, const FunRuns::BuildCommand& command)
                                                   {
                RunPlacement draft;
                return PrepareRun(scene, command, draft, false); }, &BuildRun);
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

        registry.AddStateView({ std::string(kRecordsView), { { "Id", GameViewColumnType::U64 }, { "Kind", GameViewColumnType::U32 }, { "DefinitionKey", GameViewColumnType::U64 }, { "Center", GameViewColumnType::Vec3 }, { "Size", GameViewColumnType::Vec3 }, { "Paid", GameViewColumnType::I64 }, { "Lifecycle", GameViewColumnType::U32 }, { "Closures", GameViewColumnType::U32 }, { "BuiltAt", GameViewColumnType::U64 } } });
        registry.AddStateView({ std::string(kHistoryView), { { "Undo", GameViewColumnType::U32 }, { "Undoable", GameViewColumnType::U32 }, { "Redo", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kSiteView), { { std::string(Ledger::kColumnResort), GameViewColumnType::U64 }, { std::string(Ledger::kColumnOwner), GameViewColumnType::U64 } } });
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetPlacementQuote", reinterpret_cast<const void*>(&GetPlacementQuote));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetWorldOrigin", reinterpret_cast<const void*>(&GetWorldOrigin));
#endif
    }
} // namespace Kestrel::Construction
