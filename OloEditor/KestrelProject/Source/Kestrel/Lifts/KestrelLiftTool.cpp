#include "OloEnginePCH.h"

#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"
#include "Kestrel/Lifts/KestrelLifts.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/Scene.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>

namespace Kestrel::LiftTool
{
    using namespace OloEngine;
    using Verdict = GameCommandVerdict;

    namespace
    {
        const ContentDefinition* TypeOf(const Scene& scene, ContentRef type)
        {
            const auto content = Content::ForScene(scene);
            return content ? content->Find(type) : nullptr;
        }

        PisteNetwork::Point Centimetres(glm::vec2 point)
        {
            return { static_cast<i32>(std::llround(static_cast<f64>(point.x) * 100.0)), static_cast<i32>(std::llround(static_cast<f64>(point.y) * 100.0)) };
        }

        // The network edit for a line `lengthMetres` long: two lift stations and the
        // segment from the bottom to the top, bound to `record`, with the ride's
        // time and the riders the line holds at once as its travel time and
        // capacity.
        PisteNetwork::LiftLineEdit EditFor(const Scene& scene, const Construction::PlacementCommand& command, const Lifts::Machine& machine,
                                           u64 record, u32 lengthMetres)
        {
            PisteNetwork::LiftLineEdit edit;
            edit.Bottom.Position = Centimetres(command.Points[0]);
            edit.Bottom.Kind = PisteNetwork::NodeKind::LiftStation;
            edit.Bottom.ConstructionObject = record;
            edit.Top.Position = Centimetres(command.Points[command.PointCount - 1]);
            edit.Top.Kind = PisteNetwork::NodeKind::LiftStation;
            edit.Top.ConstructionObject = record;
            edit.Line.TravelSeconds = std::max(1u, Lifts::RideSeconds(machine, lengthMetres));
            // Metres of rope between two carriers: the interval at the rope's speed.
            const f64 spacing = static_cast<f64>(machine.IntervalMs) * static_cast<f64>(machine.RopeSpeedMm) / 1.0e6;
            const f64 carriers = spacing > 0.0 ? std::ceil(static_cast<f64>(lengthMetres) / spacing) : 1.0;
            edit.Line.Capacity = static_cast<u32>(std::clamp(carriers * machine.CarrierCapacity, 1.0, static_cast<f64>(std::numeric_limits<u32>::max())));
            edit.Line.ConstructionObject = record;
            PisteNetwork::AssignLiftLineIds(PisteNetwork::Find(scene), edit);
            // An operated lift keeps its ID after its segment is removed: the new
            // segment takes an ID no lift has either (a lift's ID is its segment's).
            if (const auto* lifts = Lifts::Find(scene); lifts && !lifts->Operated.IsEmpty() && lifts->Operated.Last().Id >= edit.Line.Key)
                edit.Line.Key = lifts->Operated.Last().Id + 1;
            return edit;
        }

        // Whole metres, as the lift registration takes them.
        u32 Metres(f64 value)
        {
            return static_cast<u32>(std::clamp(std::llround(value), 0ll, static_cast<long long>(std::numeric_limits<u32>::max())));
        }
    } // namespace

    namespace
    {
        // What the command adds beyond the placement: a lift line, a machine and a
        // network edit that can be made. Cheap: no engineering.
        Verdict CheckBeyondPlacement(const Scene& scene, const Construction::PlacementCommand& command)
        {
            if (command.Kind != static_cast<u32>(Construction::Kind::Lift) || command.Object != 0 || command.PointCount < 2 ||
                command.PointCount > Construction::kMaxShapePoints)
                return Construction::Fault("a lift command carries a bottom and a top station and no record ID");
            const ContentDefinition* type = TypeOf(scene, command.Definition);
            const auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
            if (!machine)
                return Verdict::Refuse("This lift cannot be built in this resort. Choose another one from the menu.");
            // The registration's own limit, before anything is paid for.
            if (const auto* lifts = Lifts::Find(scene); lifts && lifts->Operated.Num() >= static_cast<i32>(Lifts::kMaxLifts))
                return Verdict::Refuse(std::format("A resort has at most {} lifts. Demolish one first.", Lifts::kMaxLifts));
            // The network edit as it will be made, its binding left out: the record
            // does not exist until the placement.
            const auto edit = EditFor(scene, command, *machine, 0, 1);
            if (const auto reason = PisteNetwork::CheckLiftLine(scene, edit); !reason.empty())
                return Construction::Fault(reason);
            return Verdict::Accept();
        }
    } // namespace

    Verdict Validate(const Scene& scene, const Construction::PlacementCommand& command)
    {
        if (const auto verdict = CheckBeyondPlacement(scene, command); !verdict.Accepted)
            return verdict;
        return Construction::ValidatePlace(scene, command);
    }

    // The queue validated the command at the command point; the placement
    // validates its own part again as it commits.
    Verdict Apply(Scene& scene, const Construction::PlacementCommand& command, Built* built)
    {
        if (const auto verdict = CheckBeyondPlacement(scene, command); !verdict.Accepted)
            return verdict;
        auto* site = const_cast<KestrelConstructionComponent*>(Construction::Find(scene));
        auto* ledger = Ledger::Find(scene);
        if (!site || !ledger)
            return Construction::Fault("the site or its ledger is missing");
        // What a refused later step restores: the placement commits the site and
        // the ledger together, so both go back together.
        KestrelConstructionComponent siteBefore = *site;
        KestrelLedgerComponent ledgerBefore = *ledger;
        // Its stations' level ground can change a piste's profile with them.
        const auto* network = PisteNetwork::Find(scene);
        std::optional<PisteNetwork::Network> networkBefore = network ? std::optional(*network) : std::nullopt;
        const auto restore = [&]
        {
            *site = std::move(siteBefore);
            *ledger = std::move(ledgerBefore);
            if (networkBefore)
                PisteNetwork::CommitTrail(scene, std::move(*networkBefore));
        };

        if (const auto verdict = Construction::Place(scene, command); !verdict.Accepted)
            return verdict;
        const u64 record = site->Records.Last().Id;
        const auto line = Construction::LineOf(scene, record);
        const ContentDefinition* type = TypeOf(scene, command.Definition);
        const auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
        if (!line || !machine)
        {
            restore();
            return Verdict::Refuse("The ground under this line cannot be measured. Move the line.");
        }
        const auto edit = EditFor(scene, command, *machine, record, Metres(line->Length));
        if (const auto reason = PisteNetwork::AddLiftLine(scene, edit); !reason.empty())
        {
            restore();
            return Construction::Fault(reason);
        }
        Lifts::RegisterLiftCommand lift;
        lift.Segment = edit.Line.Key;
        lift.Type = command.Definition;
        lift.Construction = record;
        lift.LengthMetres = Metres(line->Length);
        lift.RiseMetres = Metres(line->Rise);
        auto verdict = Lifts::Validate(scene, lift);
        if (verdict.Accepted)
            verdict = Lifts::Apply(scene, lift);
        if (!verdict.Accepted)
        {
            PisteNetwork::RemoveLiftLine(scene, edit);
            restore();
            return verdict;
        }
        if (built)
            *built = { record, edit.Bottom.Key, edit.Top.Key, edit.Line.Key };
        return Verdict::Accept();
    }

    std::optional<Built> FindBuilt(const Scene& scene, u64 record)
    {
        const auto* network = PisteNetwork::Find(scene);
        if (!network || record == 0)
            return std::nullopt;
        for (const auto& [key, segment] : network->GetGraph().Segments)
        {
            if (segment.Kind == PisteNetwork::SegmentKind::Lift && segment.ConstructionObject == record)
            {
                const auto& nodes = network->GetNodes();
                const auto bottom = nodes.find(segment.From);
                const auto top = nodes.find(segment.To);
                if (bottom != nodes.end() && top != nodes.end() && bottom->second.ConstructionObject == record &&
                    top->second.ConstructionObject == record)
                    return Built{ record, segment.From, segment.To, key };
            }
        }
        return std::nullopt;
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        // The last preview's line, for the tool's stand-in drawing: one per process,
        // as there is one build tool.
        struct Preview
        {
            LiftLine::Layout Line;
            bool Valid = false;
        };

        Preview& LastPreview()
        {
            static Preview s_Preview;
            return s_Preview;
        }

        // The build tool's preview of a lift from the bottom station to the top
        // station, with up to four towers pinned at distances along the line and
        // the rope raised `margin` metres: null when it can be built, else the
        // reason; either way the price, the stats it could measure and the
        // command's corridor and sources. The line is kept for
        // Construction_GetLiftPreviewSupport.
        MonoString* GetLiftQuote(u64 type, f32 bottomX, f32 bottomZ, f32 topX, f32 topZ, f32 margin, f32 pin0, f32 pin1, f32 pin2, f32 pin3,
                                 i32 pinCount, i64* cost, i64* earthworks, i64* clearing, f32* clearedArea, f32* halfWidth, f32* length, f32* rise, i32* capacity, i32* towers, f32* leastClearance,
                                 i32* refusal, u64* terrainSource, u64* forestSource)
        {
            *cost = 0;
            *earthworks = 0;
            *clearing = 0;
            *clearedArea = 0.0f;
            Construction::PreviewPads().Reset();
            *halfWidth = 0.0f;
            *length = 0.0f;
            *rise = 0.0f;
            *capacity = 0;
            *towers = 0;
            *leastClearance = 0.0f;
            *refusal = static_cast<i32>(LiftLine::Refusal::None);
            *terrainSource = 0;
            *forestSource = 0;
            LastPreview().Valid = false;
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ScriptEngine::CreateString("Nothing can be built here. Start a new game.");
            const ContentDefinition* definition = TypeOf(*scene, ContentRef{ type });
            if (!definition)
                return ScriptEngine::CreateString("This lift cannot be built in this resort. Choose another one from the menu.");
            std::string reason;
            const auto geometry = LiftLine::GeometryOf(*definition, &reason);
            if (!geometry)
                return ScriptEngine::CreateString(Construction::Fault(reason).Reason.c_str());
            if (const auto machine = Lifts::MachineOf(*definition))
                *capacity = static_cast<i32>(Lifts::MachineCapacityPerHour(*machine));
            *halfWidth = static_cast<f32>(geometry->CorridorHalfWidth);

            const glm::vec2 bottom{ bottomX, bottomZ };
            const glm::vec2 top{ topX, topZ };
            const glm::vec2 offset = top - bottom;
            const f32 horizontal = glm::length(offset);
            std::array<glm::vec2, 6> points{};
            u32 count = 0;
            points[count++] = bottom;
            const std::array<f32, 4> pins{ pin0, pin1, pin2, pin3 };
            for (i32 i = 0; i < std::clamp(pinCount, 0, 4); ++i)
            {
                if (horizontal > 0.0f)
                    points[count++] = bottom + offset * (pins[static_cast<sizet>(i)] / horizontal);
            }
            points[count++] = top;
            auto command = Construction::ShapeAt(Construction::Kind::Lift, ContentRef{ type }, 0, std::span(points.data(), count), *halfWidth, margin);
            auto quote = Construction::QuotePlacement(*scene, command);
            *cost = quote.Cost;
            *earthworks = quote.Earthworks;
            *clearing = quote.Clearing;
            *clearedArea = static_cast<f32>(quote.ClearedArea);
            Construction::PreviewPads() = std::move(quote.Pads);
            *refusal = static_cast<i32>(quote.LiftRefusal);
            *terrainSource = quote.Required.TerrainSource;
            *forestSource = quote.Required.ForestSource;
            if (quote.Line)
            {
                *length = static_cast<f32>(quote.Line->Length);
                *rise = static_cast<f32>(quote.Line->Rise);
                *towers = static_cast<i32>(quote.Line->TowerCount());
                *leastClearance = static_cast<f32>(quote.Line->LeastClearance);
                LastPreview() = { *quote.Line, true };
            }
            else
            {
                // A line refused before its towers could be placed still says how
                // long it would be and how far it rises, and shows its two stations,
                // so the tool can draw where it was refused. No towers (-1): the
                // tool shows its towers, clearance and price as not known.
                *length = horizontal;
                *towers = -1;
                const auto groundBottom = Construction::GroundHeight(*scene, bottom);
                const auto groundTop = Construction::GroundHeight(*scene, top);
                if (groundBottom && groundTop)
                    *rise = *groundTop - *groundBottom;
                if (groundBottom && groundTop && horizontal > 0.0f)
                {
                    LiftLine::Layout stations;
                    stations.Bottom = glm::dvec2(bottom);
                    stations.Top = glm::dvec2(top);
                    stations.Horizontal = horizontal;
                    stations.Supports.Add({ 0.0, *groundBottom, geometry->StationRopeHeight, false });
                    stations.Supports.Add({ static_cast<f64>(horizontal), *groundTop, geometry->StationRopeHeight, false });
                    LastPreview() = { std::move(stations), true };
                }
            }
            if (!quote.Verdict.Accepted)
                return ScriptEngine::CreateString(quote.Verdict.Reason.c_str());
            // The command also edits the network: refuse here what it would, without
            // engineering the line a second time.
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            if (const auto verdict = CheckBeyondPlacement(*scene, command); !verdict.Accepted)
                return ScriptEngine::CreateString(verdict.Reason.c_str());
            return nullptr;
        }

        // About how many guests a day a lift of this type and length keeps moving without a
        // long queue (Guests::GuestsADay), for the build menu; 0 for an unknown type.
        i32 GetLiftGuestsADay(u64 type, f32 lengthMetres)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const ContentDefinition* definition = scene ? TypeOf(*scene, ContentRef{ type }) : nullptr;
            const auto machine = definition ? Lifts::MachineOf(*definition) : std::nullopt;
            if (!machine || !std::isfinite(lengthMetres) || lengthMetres <= 0.0f)
                return 0;
            const auto length = static_cast<u32>(std::min(lengthMetres, static_cast<f32>(Lifts::kMaxLengthMetres)));
            return static_cast<i32>(Guests::GuestsADay(*machine, length, Economy::AbilityShares(Content::ForScene(*scene).get())));
        }

        // On about how many days a winter the wind would stop a lift of this type between these two
        // absolute X/Z points, and in the windiest one (LiftWind::EstimateStopDays); -1 in a world without weather.
        f32 GetLiftWindDays(u64 type, f32 bottomX, f32 bottomZ, f32 topX, f32 topZ, i32* most)
        {
            *most = 0;
            const Scene* scene = ScriptEngine::GetSceneContext();
            const ContentDefinition* definition = scene ? TypeOf(*scene, ContentRef{ type }) : nullptr;
            const auto machine = definition ? Lifts::MachineOf(*definition) : std::nullopt;
            const auto stops = machine ? LiftWind::EstimateStopDays(*scene, { bottomX, bottomZ }, { topX, topZ }, machine->StopWind) : std::nullopt;
            if (!stops)
                return -1.0f;
            *most = static_cast<i32>(stops->Most);
            return stops->Average;
        }

        // One support of the last preview's line: its pivot (absolute world
        // position of the ground under it), the rope's height above it and the
        // heading up the line. False past the last support or without a line.
        bool GetLiftPreviewSupport(i32 index, glm::vec3* pivot, f32* height, f32* heading)
        {
            *pivot = glm::vec3(0.0f);
            *height = 0.0f;
            *heading = 0.0f;
            const Preview& preview = LastPreview();
            if (!preview.Valid || index < 0 || index >= preview.Line.Supports.Num())
                return false;
            const LiftLine::Support& support = preview.Line.Supports[index];
            const glm::dvec2 point = preview.Line.PointAt(support.Distance);
            *pivot = { static_cast<f32>(point.x), static_cast<f32>(support.Ground), static_cast<f32>(point.y) };
            *height = static_cast<f32>(support.Height);
            *heading = static_cast<f32>(preview.Line.Heading());
            return true;
        }
    } // namespace
#endif

    void Register(GameModuleRegistry& registry)
    {
        registry.AddCommand<Construction::PlacementCommand>(std::string(kBuildCommand), &Validate,
                                                            [](Scene& scene, const Construction::PlacementCommand& command)
                                                            { return Apply(scene, command); });
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftQuote", reinterpret_cast<const void*>(&GetLiftQuote));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftGuestsADay", reinterpret_cast<const void*>(&GetLiftGuestsADay));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftWindDays", reinterpret_cast<const void*>(&GetLiftWindDays));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftPreviewSupport", reinterpret_cast<const void*>(&GetLiftPreviewSupport));
#endif
    }
} // namespace Kestrel::LiftTool
