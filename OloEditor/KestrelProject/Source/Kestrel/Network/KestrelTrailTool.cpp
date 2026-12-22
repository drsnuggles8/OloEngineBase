#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "OloEngine/Project/GameModule/GameModule.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include <mono/metadata/appdomain.h>
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <utility>

namespace Kestrel::PisteNetwork
{
    using namespace OloEngine;

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Construction::Record;
        // EXP-05 trial layout, traffic and sampling defaults.
        constexpr f64 kProfileSpacingCm = 500.0;
        constexpr f64 kSpeedCmPerSecond = 600.0;
        constexpr u32 kAreaPerGuestCm2 = 500'000;

        template<typename Map>
        Id NextKey(const Map& rows)
        {
            return rows.empty() ? 1 : rows.rbegin()->first + 1;
        }

        std::optional<i32> Centimetres(f32 metres)
        {
            const f64 value = std::round(static_cast<f64>(metres) * 100.0);
            if (!std::isfinite(value) || value < std::numeric_limits<i32>::min() || value > std::numeric_limits<i32>::max())
                return {};
            return static_cast<i32>(value);
        }

        f64 Distance(Point from, Point to)
        {
            return glm::length(glm::dvec2(to.X, to.Z) - glm::dvec2(from.X, from.Z));
        }

        Verdict Profile(const Construction::GroundHeightQuery& ground, const Node& from, const Node& to,
                        u32 startWidth, u32 endWidth, CorridorEdit& edit, TrailQuote& quote)
        {
            const f64 length = Distance(from.Position, to.Position);
            if (length < 1.0)
                return Verdict::Refuse("Move the next trail point away from the previous one.");
            const auto intervals = static_cast<u32>(std::ceil(length / kProfileSpacingCm));
            if (intervals >= kMaxCorridorSamples)
                return Verdict::Refuse("Add another point to sample the ground at least every five metres.");
            edit.Edge.From = from.Key;
            edit.Edge.To = to.Key;
            edit.Edge.TravelSeconds = static_cast<u32>(std::ceil(length / kSpeedCmPerSecond));
            edit.Edge.Capacity = std::max(1u, static_cast<u32>(length * std::min(startWidth, endWidth) / kAreaPerGuestCm2));
            edit.SampleCount = intervals + 1;
            for (u32 j = 0; j <= intervals; ++j)
            {
                const f64 t = static_cast<f64>(j) / intervals;
                auto& sample = edit.Samples[j];
                sample.Position = { static_cast<i32>(std::lround(std::lerp(from.Position.X, to.Position.X, t))),
                                    static_cast<i32>(std::lround(std::lerp(from.Position.Z, to.Position.Z, t))) };
                sample.Width = static_cast<u32>(std::lround(std::lerp(startWidth, endWidth, t)));
                const glm::vec2 point{ static_cast<f32>(sample.Position.X / 100.0), static_cast<f32>(sample.Position.Z / 100.0) };
                const auto height = ground(point);
                const auto cm = height ? Centimetres(*height) : std::nullopt;
                if (!cm)
                    return Verdict::Refuse("The trail profile leaves readable terrain.");
                sample.Height = *cm;
                if (j > 0)
                {
                    const auto& previous = edit.Samples[j - 1];
                    const f64 rise = std::abs(static_cast<f64>(sample.Height) - previous.Height);
                    quote.Gradient = std::max(quote.Gradient, 100.0 * rise / Distance(previous.Position, sample.Position));
                }
            }
            return Verdict::Accept();
        }

        Verdict Rate(const ContentDatabase& content, const Construction::TrailDesign& design, TrailQuote& quote, PisteEdit& piste)
        {
            const auto* advertised = content.Find(design.Advertised.ToView());
            if (!advertised || advertised->Type.ToView() != Content::kPisteRule)
                return Verdict::Refuse("The advertised rating is unavailable.");
            const auto convention = advertised->GetString("Convention");
            const ContentDefinition* assessed = nullptr;
            for (const auto* rule : content.GetDefinitions(Content::kPisteRule))
            {
                if (rule->GetString("Convention") != convention || rule->GetNumber("MaxGradientPercent").value() < quote.Gradient)
                    continue;
                const auto order = [](const ContentDefinition* entry)
                { return std::pair{ entry->GetInteger("Rank").value(), entry->Id.ToView() }; };
                if (!assessed || order(rule) < order(assessed))
                    assessed = rule;
            }
            if (!assessed)
                return Verdict::Refuse(std::format("The steepest section ({:.1f}%) exceeds every rating in this region.", quote.Gradient));
            quote.Assessed = assessed->GetString("Name").value_or(assessed->Id.ToView());
            if (quote.Gradient > advertised->GetNumber("MaxGradientPercent").value())
                return Verdict::Refuse(std::format("Too steep for {}. Assessed {} at {:.1f}%. Choose a harder rating or redraw.",
                                                   advertised->GetString("Name").value_or(advertised->Id.ToView()), quote.Assessed, quote.Gradient));
            std::ranges::copy(design.Name.ToView(), piste.Name.begin());
            std::ranges::copy(advertised->Id.ToView(), piste.Advertised.begin());
            std::ranges::copy(assessed->Id.ToView(), piste.Assessed.begin());
            piste.Current = piste.Assessed;
            return Verdict::Accept();
        }

        // The trail against every present lift but `without`, as built.
        std::optional<std::string> CheckLifts(const Scene& scene, const KestrelConstructionComponent& site, const ContentDatabase& content,
                                              const Record& trail, u64 without, const Network& network, const LiftLine::Breaks& cells,
                                              const LiftLine::BandCeiling& ceiling)
        {
            for (const auto& other : site.Records)
            {
                if (!other.Present || other.Kind != Construction::Kind::Lift || other.Id == without)
                    continue;
                const auto line = Construction::LiftLineOf(scene, other.Id);
                const auto* definition = content.Find(other.Definition.ToView());
                const auto type = definition ? LiftLine::GeometryOf(*definition) : std::nullopt;
                if (!line || !type)
                    return "The lift clearance profile is missing.";
                const LiftLine::CrossingLine lift{ &*line, &*type, other.Shape.HalfWidth };
                if (auto conflict = CheckTrailCrossing(trail, lift, cells, ceiling, &network, &other))
                    return conflict;
            }
            return std::nullopt;
        }

        // A registered station is a permitted endpoint. Require the trail to
        // leave away from the lift, and check every other span as usual.
        bool LeavesStation(const Network& network, const Record& lift, Id join, glm::vec2 at, glm::vec2 away)
        {
            const auto it = network.GetNodes().find(join);
            if (it == network.GetNodes().end() || it->second.ConstructionObject != lift.Id || it->second.Kind != NodeKind::LiftStation)
                return false;
            const auto& line = lift.Shape.Points;
            const auto leaves = [&](glm::vec2 station, glm::vec2 next)
            {
                return glm::length(glm::dvec2(at) - glm::dvec2(station)) < 0.02 &&
                       glm::dot(glm::dvec2(away - at), glm::dvec2(next - station)) <= 0.0;
            };
            return leaves(line[0], line[1]) || leaves(line.Last(), line[line.Num() - 2]);
        }

        Verdict Attach(const Scene& scene, const Network& network, Node& node, Id join, Id& owner, bool redo)
        {
            const auto it = network.GetNodes().find(join);
            if (it == network.GetNodes().end() || it->second.Position != node.Position)
                return Verdict::Refuse("Dangling trail end. Snap the point to an existing junction, access or lift station.");
            node = it->second;
            if ((node.ConstructionObject && !Construction::QueryAvailability(scene, node.ConstructionObject)) ||
                (redo && owner != node.ConstructionObject))
                return Verdict::Refuse("The construction at this join is no longer available.");
            owner = node.ConstructionObject;
            return Verdict::Accept();
        }
    } // namespace

    std::optional<std::string> CheckTrailCrossing(const Record& trail, const LiftLine::CrossingLine& lift,
                                                  const LiftLine::Breaks& cells, const LiftLine::BandCeiling& ceiling,
                                                  const Network* network, const Record* builtLift)
    {
        const auto& points = trail.Shape.Points;
        const auto& design = trail.Trail;
        for (i32 i = 1, n = points.Num(); i < n; ++i)
        {
            LiftLine::TrailSpan span;
            span.From = { points[i - 1], static_cast<f32>(design.WidthsCm[i - 1]) / 200.0f };
            span.To = { points[i], static_cast<f32>(design.WidthsCm[i]) / 200.0f };
            if (builtLift && network)
            {
                const bool starts = i == 1 && LeavesStation(*network, *builtLift, design.From, points[0], points[1]);
                const bool ends = i + 1 == n && LeavesStation(*network, *builtLift, design.To, points[i], points[i - 1]);
                if (starts || ends)
                {
                    const glm::dvec2 joined(starts ? span.From.Position : span.To.Position);
                    using Join = LiftLine::TrailSpan::Join;
                    span.Station = glm::length(joined - lift.Line->Bottom) < 0.02 ? Join::Bottom : Join::Top;
                }
            }
            if (auto refusal = LiftLine::CheckCrossing(lift, span, cells, ceiling))
                return std::format("Section {}. {}", i, *refusal);
        }
        return {};
    }

    GameCommandVerdict TrailDraft::LayOut(const Scene& scene, Record& record, TrailQuote& quote, bool redo,
                                          const Construction::GroundHeightQuery& height, PisteEdit& piste)
    {
        auto& design = record.Trail;
        if (!redo)
        {
            design.FirstNode = NextKey(State.GetNodes());
            design.FirstSegment = NextKey(State.GetGraph().Segments);
            if (!design.Piste)
                design.Piste = NextKey(State.GetPistes());
        }
        const i32 last = record.Shape.Points.Num() - 1;
        if (!design.FirstNode || !design.FirstSegment || !design.Piste || State.GetPistes().contains(design.Piste) ||
            design.FirstNode > std::numeric_limits<Id>::max() - Construction::kMaxShapePoints ||
            design.FirstSegment > std::numeric_limits<Id>::max() - Construction::kMaxShapePoints)
            return Verdict::Refuse("No free network IDs are available for this piste.");

        piste.Key = design.Piste;
        Node previous;
        for (i32 i = 0; i <= last; ++i)
        {
            const auto point = record.Shape.Points[i];
            const auto x = Centimetres(point.x);
            const auto z = Centimetres(point.y);
            if (!x || !z)
                return Verdict::Refuse("A trail point is outside the network map.");
            const Id join = i == 0 ? design.From : (i == last ? design.To : 0);
            const auto kind = i == 0 || i == last ? NodeKind::Access : NodeKind::Junction;
            Node node{ design.FirstNode + static_cast<Id>(i), { *x, *z }, kind, record.Id };
            if (join)
            {
                auto& owner = i == 0 ? design.FromOwner : design.ToOwner;
                if (auto result = Attach(scene, State, node, join, owner, redo); !result.Accepted)
                    return result;
                if (owner >= record.Id)
                    return Verdict::Refuse("A trail can only join an older construction.");
            }
            else
            {
                if (State.GetNodes().contains(node.Key))
                    return Verdict::Refuse("Another junction now uses this node ID.");
                State.Apply(node);
            }
            if (i > 0)
            {
                CorridorEdit edit;
                edit.Edge.Key = design.FirstSegment + static_cast<Id>(i - 1);
                edit.Edge.ConstructionObject = record.Id;
                if (State.GetGraph().Segments.contains(edit.Edge.Key))
                    return Verdict::Refuse("Another run now uses this segment ID.");
                const auto gradientBefore = quote.Gradient;
                if (auto result = Profile(height, previous, node, design.WidthsCm[i - 1], design.WidthsCm[i], edit, quote);
                    !result.Accepted)
                    return Verdict::Refuse(std::format("Section {}. {}", i, result.Reason));
                if (quote.Gradient > gradientBefore)
                    quote.SteepestSection = i;
                if (const auto reason = State.Check(edit); !reason.empty())
                    return Verdict::Refuse(std::string(reason));
                State.Apply(edit);
                piste.Segments[piste.SegmentCount++] = edit.Edge.Key;
            }
            previous = node;
        }
        return Verdict::Accept();
    }

    GameCommandVerdict TrailDraft::Add(const Scene& scene, Record& record, TrailQuote& quote, Mode mode)
    {
        const auto* site = Construction::Find(scene);
        const auto content = Content::ForScene(scene);
        if (!site || !content)
            return Verdict::Refuse("Trail construction needs a parcel and loaded content.");
        // An edit already staged removal from this private graph.
        if (const auto* current = Find(scene); current && (!record.Trail.Piste || mode == Mode::Redo))
            State = *current;
        const auto& design = record.Trail;
        PisteEdit piste;
        Verdict layout;
        const auto read = mode == Mode::Preview ? Construction::TerrainRead::Preview : Construction::TerrainRead::VerifySource;
        const auto check = [&](const Construction::GroundHeightQuery& height, const Construction::GroundCellCrossings& cells,
                               const LiftLine::BandCeiling& ceiling)
        {
            layout = LayOut(scene, record, quote, mode == Mode::Redo, height, piste);
            if (!layout.Accepted)
                return;
            if (auto conflict = CheckLifts(scene, *site, *content, record, 0, State, cells, ceiling))
                layout = Verdict::Refuse(std::move(*conflict));
        };
        const auto ground = Construction::WithGroundHeights(scene, *site, read, check);
        if (!ground.Accepted)
            return ground;
        if (!layout.Accepted)
            return layout;
        if (auto result = Rate(*content, design, quote, piste); !result.Accepted)
            return Verdict::Refuse(std::format("Section {}. {}", quote.SteepestSection, result.Reason));
        if (const auto reason = State.Check(piste); !reason.empty())
            return Verdict::Refuse(std::string(reason));
        State.Apply(piste);
        const auto issues = State.ValidatePiste(piste.Key, kTrailMinimumWidthCm, *content);
        if (!issues.IsEmpty())
            return Verdict::Refuse(std::format("Section {}. {}", issues[0].Segment - design.FirstSegment + 1, Describe(issues[0].Reason)));
        return Verdict::Accept();
    }

    GameCommandVerdict TrailDraft::Remove(const Scene& scene, const Record& record, bool checkJunctions)
    {
        const auto* existing = Find(scene);
        const auto& design = record.Trail;
        if (!existing || !existing->GetPistes().contains(design.Piste))
            return Verdict::Refuse("The named piste has changed.");
        const auto* guests = Guests::Find(scene);
        State = *existing;
        State.Apply(Removal{ design.Piste, ElementKind::Piste });
        const i32 last = record.Shape.Points.Num() - 1;
        for (i32 i = 0; i < last; ++i)
        {
            const Removal remove{ design.FirstSegment + static_cast<Id>(i), ElementKind::Segment };
            const auto it = State.GetCorridors().find(remove.Key);
            if (it == State.GetCorridors().end() || it->second.Edge.ConstructionObject != record.Id)
                return Verdict::Refuse("The trail's network binding has changed.");
            if (guests)
            {
                const auto occupied = guests->Occupancy.find(remove.Key);
                if (occupied != guests->Occupancy.end() && occupied->second > 0)
                    return Verdict::Refuse("Wait for skiers to clear this piste before changing or removing it.");
            }
            if (const auto reason = State.Check(remove); !reason.empty())
                return Verdict::Refuse(std::string(reason));
            State.Apply(remove);
        }
        for (i32 i = 0; i <= last; ++i)
        {
            if ((i == 0 && design.From) || (i == last && design.To))
                continue;
            const Removal remove{ design.FirstNode + static_cast<Id>(i), ElementKind::Node };
            if (const auto reason = State.Check(remove); !reason.empty())
                return Verdict::Refuse(std::string(reason));
            State.Apply(remove);
        }
        // An unowned junction can lose its original feeder while this
        // trail is present. Check the surviving graph before publishing.
        if (checkJunctions)
        {
            if (const auto reason = CheckTrailJunctions(scene, State, design.From, design.To); !reason.empty())
                return Verdict::Refuse(std::string(reason));
        }
        return Verdict::Accept();
    }

    GameCommandVerdict FitPiste(const Scene& scene, const Record& trail, u64 without, const Construction::GroundHeightQuery& height,
                                const LiftLine::Breaks& cells, const LiftLine::BandCeiling& ceiling, PisteFit& fit)
    {
        const auto* site = Construction::Find(scene);
        const auto* network = Find(scene);
        const auto content = Content::ForScene(scene);
        const auto piste = network ? network->GetPistes().find(trail.Trail.Piste) : std::map<Id, NamedPiste>::const_iterator{};
        if (!site || !network || !content || piste == network->GetPistes().end())
            return Verdict::Refuse("The named piste has changed.");
        fit.Piste = piste->first;
        TrailQuote quote;
        for (const Id segment : piste->second.Segments)
        {
            const auto corridor = network->GetCorridors().find(segment);
            if (corridor == network->GetCorridors().end())
                return Verdict::Refuse("The trail's network binding has changed.");
            const auto& samples = corridor->second.Samples;
            for (i32 i = 0; i < samples.Num(); ++i)
            {
                // Where and how the trail was profiled when it was built (Profile).
                const Point at = samples[i].Position;
                const auto ground = height({ static_cast<f32>(at.X / 100.0), static_cast<f32>(at.Z / 100.0) });
                const auto cm = ground ? Centimetres(*ground) : std::nullopt;
                if (!cm)
                    return Verdict::Refuse("The trail profile leaves readable terrain.");
                if (i > 0)
                {
                    const f64 rise = std::abs(static_cast<f64>(*cm) - fit.Heights.Last());
                    quote.Gradient = std::max(quote.Gradient, 100.0 * rise / Distance(samples[i - 1].Position, at));
                }
                fit.Heights.Add(*cm);
            }
        }
        PisteEdit rated;
        if (auto verdict = Rate(*content, trail.Trail, quote, rated); !verdict.Accepted)
            return verdict;
        fit.Assessed = FString(rated.Assessed.data());
        if (auto conflict = CheckLifts(scene, *site, *content, trail, without, *network, cells, ceiling))
            return Verdict::Refuse(std::move(*conflict));
        return Verdict::Accept();
    }

    Id SnapTrailPoint(const Scene& scene, glm::vec3& hit, u64 edit)
    {
        const auto* network = Find(scene);
        if (!network)
            return 0;
        const Node* nearest = nullptr;
        f64 best = 12.0; // EXP-05 snap radius in metres.
        for (const auto& [id, node] : network->GetNodes())
        {
            if (edit && node.ConstructionObject >= edit)
                continue;
            const auto point = glm::dvec2(node.Position.X, node.Position.Z) / 100.0;
            const f64 distance = glm::length(point - glm::dvec2(hit.x, hit.z));
            // An undone lift keeps its graph IDs for redo, including when a
            // different lift has since been built at the same coordinates.
            if (distance < best && (!node.ConstructionObject || Construction::QueryAvailability(scene, node.ConstructionObject)))
            {
                nearest = &node;
                best = distance;
            }
        }
        if (!nearest)
            return 0;
        hit.x = static_cast<f32>(nearest->Position.X / 100.0);
        hit.z = static_cast<f32>(nearest->Position.Z / 100.0);
        if (const auto* site = Construction::Find(scene))
            hit.y = Construction::ReadGroundHeight(scene, *site, { hit.x, hit.z }).value_or(hit.y);
        return nearest->Key;
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        MonoString* GetPreview(MonoArray* bytes, i64* cost, u64* terrain, u64* forest, MonoString** assessed, i64* credit, i32* badPoint)
        {
            *badPoint = -1;
            *cost = 0;
            *credit = 0;
            *terrain = 0;
            *forest = 0;
            *assessed = nullptr;
            const auto* scene = ScriptEngine::GetSceneContext();
            if (!scene || !bytes || mono_array_length(bytes) != sizeof(TrailCommand))
                return ScriptEngine::CreateString("The trail preview is unavailable.");
            TrailCommand command;
            std::memcpy(&command, mono_array_addr_with_size(bytes, 1, 0), sizeof(command));
            const auto result = Construction::GetTrailPreview(*scene, command);
            *badPoint = result.BadPoint;
            *cost = result.Cost;
            *credit = result.Credit;
            *terrain = result.Required.TerrainSource;
            *forest = result.Required.ForestSource;
            if (!result.Assessed.empty())
                *assessed = ScriptEngine::CreateString(std::format("{} ({:.1f}%)", result.Assessed, result.Gradient).c_str());
            return result.Verdict.Accepted ? nullptr : ScriptEngine::CreateString(result.Verdict.Reason.c_str());
        }

        // Copy the whole editable sketch in one read. Keep native centimetres and
        // endpoints intact even if the player changes only one interior point.
        bool ReadSketch(u64 id, MonoArray* bytes, MonoArray* heights)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            if (!site || !bytes || mono_array_length(bytes) != sizeof(TrailCommand) ||
                !heights || mono_array_length(heights) != Construction::kMaxShapePoints)
                return false;
            const auto it = std::ranges::find(site->Records, id, &Record::Id);
            if (it == site->Records.end() || !it->Present || !it->Trail.Piste)
                return false;
            TrailCommand command;
            command.Edit = id;
            command.Work = ContentRef::FromId(it->Definition.ToView());
            command.Advertised = ContentRef::FromId(it->Trail.Advertised.ToView());
            command.From = it->Trail.From;
            command.To = it->Trail.To;
            command.Count = static_cast<u32>(it->Shape.Points.Num());
            const auto name = it->Trail.Name.ToView();
            if (name.size() >= command.Name.size() || command.Count > command.Points.size())
                return false;
            std::ranges::copy(name, command.Name.begin());
            for (i32 i = 0; i < it->Shape.Points.Num(); ++i)
            {
                const auto point = it->Shape.Points[i];
                const auto height = Construction::ReadGroundHeight(*scene, *site, point);
                const auto x = Centimetres(point.x);
                const auto z = Centimetres(point.y);
                if (!height || !x || !z)
                    return false;
                command.Points[i] = { *x, *z };
                command.WidthsCm[i] = it->Trail.WidthsCm[i];
                mono_array_set(heights, f32, i, *height);
            }
            std::memcpy(mono_array_addr_with_size(bytes, 1, 0), &command, sizeof(command));
            return true;
        }

        u64 TrailAt(const glm::vec3* hit)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            if (!site || !hit)
                return 0;
            const glm::dvec2 p(hit->x, hit->z);
            f64 best = std::numeric_limits<f64>::max();
            u64 result = 0;
            for (const auto& row : site->Records)
            {
                if (!row.Present || !row.Trail.Piste)
                    continue;
                for (i32 i = 1; i < row.Shape.Points.Num(); ++i)
                {
                    const glm::dvec2 start(row.Shape.Points[i - 1]);
                    const auto span = glm::dvec2(row.Shape.Points[i]) - start;
                    const auto t = std::clamp(glm::dot(p - start, span) / glm::dot(span, span), 0.0, 1.0);
                    const f64 distance = glm::length(p - start - t * span);
                    const f64 radius = std::lerp(static_cast<f64>(row.Trail.WidthsCm[i - 1]), static_cast<f64>(row.Trail.WidthsCm[i]), t) / 200.0;
                    if (distance <= radius && distance < best)
                    {
                        best = distance;
                        result = row.Id;
                    }
                }
            }
            return result;
        }

        u64 GetSnap(glm::vec3* hit, u64 edit)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            return scene ? SnapTrailPoint(*scene, *hit, edit) : 0;
        }

        // One text column in ConstructionRecords order, read once per revision.
        MonoArray* GetTrailNames()
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            if (!site)
                return nullptr;
            const auto count = std::ranges::count_if(site->Records, &Record::Present);
            auto* names = ::mono_array_new(::mono_domain_get(), ::mono_get_string_class(), static_cast<uintptr_t>(count));
            uintptr_t index = 0;
            for (const auto& row : site->Records)
            {
                if (!row.Present)
                    continue;
                if (row.Trail.Piste)
                    mono_array_setref(names, index, ScriptEngine::CreateString(row.Trail.Name.ToStdString().c_str()));
                ++index;
            }
            return names;
        }
    } // namespace
#endif

    void RegisterTrailBindings([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetPreview", reinterpret_cast<const void*>(&GetPreview));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetSketch", reinterpret_cast<const void*>(&ReadSketch));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetAt", reinterpret_cast<const void*>(&TrailAt));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetSnap", reinterpret_cast<const void*>(&GetSnap));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetNames", reinterpret_cast<const void*>(&GetTrailNames));
#endif
    }
} // namespace Kestrel::PisteNetwork
