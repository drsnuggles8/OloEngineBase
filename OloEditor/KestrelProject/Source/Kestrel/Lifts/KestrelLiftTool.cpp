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
#include <map>
#include <optional>
#include <span>
#include <string>
#include <tuple>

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
            // The pistes of a lift that was demolished here belong to this one now.
            if (const auto end = PisteNetwork::FreeEndAt(scene, edit.Bottom.Position))
                edit.Bottom.Key = edit.Line.From = end;
            if (const auto end = PisteNetwork::FreeEndAt(scene, edit.Top.Position))
                edit.Top.Key = edit.Line.To = end;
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

        // How much farther aside than it must the tool looks for a place the ground allows.
        constexpr f64 kMostAside = 12.0;

        // A lift's place beside another one: metres aside of it, and how much farther up the line than that lift's
        // its bottom and its top station stand.
        struct BesidePlace
        {
            f64 Aside = 0.0;
            f64 Bottom = 0.0;
            f64 Top = 0.0;

            [[nodiscard]] glm::dvec2 BottomAt(const LiftLine::Layout& line, glm::dvec2 aside) const
            {
                return line.Bottom + aside * Aside + line.Direction() * Bottom;
            }
            [[nodiscard]] glm::dvec2 TopAt(const LiftLine::Layout& line, glm::dvec2 aside) const
            {
                return line.Top + aside * Aside + line.Direction() * Top;
            }
        };

        // The nearest place beside a lift, from `least` metres aside on, at which a line of this type can be built:
        // station beside station first, then with one of them or both farther up or down the line, as twin lifts are
        // where the ground beside the old station does not take one. Station beside station at `least` when there is
        // none, so that the player sees why. The answer holds until something is built, unless it was no matter of the place.
        BesidePlace BesideOn(const Scene& scene, const KestrelConstructionComponent& site, ContentRef type, f32 halfWidth, u64 lift,
                             const LiftLine::Layout& line, glm::dvec2 aside, f64 least, bool right)
        {
            struct Known
            {
                const Scene* World = nullptr;
                u64 Stamp = 0;
                std::map<std::tuple<u64, u64, bool>, BesidePlace> Places;
            };
            static Known s_Known; // one build tool per process, as for its preview
            if (s_Known.World != &scene || s_Known.Stamp != site.EffectStamp)
                s_Known = { &scene, site.EffectStamp, {} };
            const std::tuple key{ type.Value, lift, right };
            if (const auto found = s_Known.Places.find(key); found != s_Known.Places.end())
                return found->second;
            const auto find = [&]() -> std::optional<BesidePlace>
            {
                constexpr std::array<glm::dvec2, 13> kShifts{ { { 0, 0 }, { 10, 0 }, { 0, -10 }, { 10, -10 }, { -10, 0 }, { 0, 10 }, { -10, 10 }, { 20, 0 }, { 0, -20 }, { 20, -20 }, { -20, 0 }, { 0, 20 }, { 32, -32 } } };
                for (const glm::dvec2 shift : kShifts)
                {
                    for (f64 metres = least; metres <= least + kMostAside; metres += 1.0)
                    {
                        const BesidePlace place{ metres, shift.x, shift.y };
                        const std::array points{ glm::vec2(place.BottomAt(line, aside)), glm::vec2(place.TopAt(line, aside)) };
                        const auto quote = Construction::QuotePlacement(scene, Construction::ShapeAt(Construction::Kind::Lift, type, 0, points, halfWidth, 0.0f));
                        if (quote.Verdict.Accepted || quote.LiftRefusal == LiftLine::Refusal::Cost)
                            return place;
                        // It is no matter of the place: this lift is not researched yet, or last month is being closed.
                        if (quote.LiftRefusal == LiftLine::Refusal::None)
                            return std::nullopt;
                    }
                }
                return BesidePlace{ least };
            };
            const auto place = find();
            return place ? s_Known.Places.emplace(key, *place).first->second : BesidePlace{ least };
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

    std::optional<StationSnap> SnapStation(const Scene& scene, ContentRef type, glm::vec2 cursor, std::optional<glm::vec2> bottom)
    {
        // A station is as big as a house: this close the player means the place beside the other one.
        constexpr f32 kToEnd = 18.0f, kToBottom = 15.0f, kToTop = 30.0f, kToLine = 12.0f;
        constexpr f32 kFarthest = 34.0f; // from the place right beside a lift to the one the ground allows
        const auto* site = Construction::Find(scene);
        const auto* network = PisteNetwork::Find(scene);
        const auto* definition = TypeOf(scene, type);
        const auto geometry = definition ? LiftLine::GeometryOf(*definition) : std::nullopt;
        const auto content = Content::ForScene(scene);
        if (!site || !geometry || !content)
            return std::nullopt;

        std::optional<StationSnap> best;
        f32 nearest = std::numeric_limits<f32>::max();
        const auto offer = [&](const StationSnap& snap, f32 reach)
        {
            const f32 distance = glm::length(snap.At - cursor);
            if (distance > reach || distance >= nearest)
                return;
            nearest = distance;
            best = snap;
        };
        if (network)
        {
            for (const Construction::Record& row : site->Records)
            {
                if (!row.Present || !row.Trail.Piste)
                    continue;
                // A bottom station takes the end of a piste, a top station the start of one.
                const PisteNetwork::Id end = bottom ? row.Trail.From : row.Trail.To;
                const auto node = end ? network->GetNodes().find(end) : network->GetNodes().end();
                if (node != network->GetNodes().end() && node->second.ConstructionObject == 0)
                    offer({ glm::vec2(glm::dvec2(node->second.Position.X, node->second.Position.Z) / 100.0) }, kToEnd);
            }
        }
        if (best)
            return best;

        const f32 halfWidth = static_cast<f32>(geometry->CorridorHalfWidth);
        for (const Construction::Record& row : site->Records)
        {
            if (!row.Present || row.Kind != Construction::Kind::Lift)
                continue;
            const auto line = Construction::LiftLineOf(scene, row.Id);
            const auto* other = content->Find(row.Definition.ToView());
            const auto otherType = other ? LiftLine::GeometryOf(*other) : std::nullopt;
            if (!line || !otherType || line->Horizontal < 1.0)
                continue;
            const glm::dvec2 up = line->Direction(), right(-up.y, up.x);
            // Far from both of its stations and its line there is nothing to read the ground for.
            if (LiftLine::DistanceToLine(*line, glm::dvec2(cursor)) > 90.0)
                continue;
            for (const bool onRight : { true, false })
            {
                const glm::dvec2 aside = onRight ? right : -right;
                const f64 least = LiftLine::LeastSideBySide(*geometry, halfWidth, { &*line, &*otherType, row.Shape.HalfWidth }, onRight);
                if (least <= 0.0)
                    continue;
                const auto place = glm::length(bottom ? glm::dvec2(*bottom) - line->Bottom : glm::dvec2(cursor) - line->Bottom - aside * least) > kToBottom + kFarthest
                                       ? std::optional<BesidePlace>{}
                                       : BesideOn(scene, *site, type, halfWidth, row.Id, *line, aside, least, onRight);
                if (!place)
                    continue;
                if (bottom)
                {
                    // The bottom station stands beside this lift's: the top one belongs beside its top, or on the way there.
                    const glm::dvec2 from = glm::dvec2(*bottom) - line->Bottom;
                    const f64 away = glm::dot(from, aside);
                    const bool there = glm::length(glm::dvec2(*bottom) - place->BottomAt(*line, aside)) < 0.5;
                    if (!there && (std::abs(glm::dot(from, up)) > 0.5 || away < least - 0.05 || away > least + kMostAside + 0.05))
                        continue;
                    const StationSnap top{ glm::vec2(there ? place->TopAt(*line, aside) : line->Top + aside * away), row.Id };
                    const f64 along = glm::dot(glm::dvec2(cursor - *bottom), up);
                    offer(top, kToTop);
                    if (!best && along > 20.0)
                        offer({ *bottom + glm::vec2(up * along), row.Id }, kToLine);
                    continue;
                }
                const glm::vec2 at(place->BottomAt(*line, aside));
                offer({ at, row.Id, glm::vec2(place->TopAt(*line, aside)) }, kToBottom + static_cast<f32>(glm::length(glm::dvec2(at) - line->Bottom - aside * least)));
            }
        }
        return best;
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

        // SnapStation for the script, with the ground's height where it snapped to. False: the pointer is free.
        bool GetLiftSnap(u64 type, i32 hasBottom, f32 bottomX, f32 bottomZ, glm::vec3* at, glm::vec3* top, i32* hasTop, u64* beside)
        {
            *hasTop = 0;
            *beside = 0;
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto snap = scene ? SnapStation(*scene, ContentRef{ type }, { at->x, at->z }, hasBottom ? std::optional(glm::vec2(bottomX, bottomZ)) : std::nullopt) : std::nullopt;
            if (!snap)
                return false;
            *at = { snap->At.x, Construction::GroundHeight(*scene, snap->At).value_or(at->y), snap->At.y };
            *beside = snap->Beside;
            if (snap->Top)
            {
                *top = { snap->Top->x, Construction::GroundHeight(*scene, *snap->Top).value_or(at->y), snap->Top->y };
                *hasTop = 1;
            }
            return true;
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
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftSnap", reinterpret_cast<const void*>(&GetLiftSnap));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftGuestsADay", reinterpret_cast<const void*>(&GetLiftGuestsADay));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftWindDays", reinterpret_cast<const void*>(&GetLiftWindDays));
        registry.AddScriptBinding("Kestrel.InternalCalls::Construction_GetLiftPreviewSupport", reinterpret_cast<const void*>(&GetLiftPreviewSupport));
#endif
    }
} // namespace Kestrel::LiftTool
