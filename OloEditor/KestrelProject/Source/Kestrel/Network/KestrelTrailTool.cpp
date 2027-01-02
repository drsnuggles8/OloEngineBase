#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelTrailFit.h"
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
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <unordered_set>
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

        TrailProblem Refused(std::string text)
        {
            TrailProblem problem;
            problem.What = TrailProblem::Kind::Other;
            problem.Text = std::move(text);
            return problem;
        }

        TrailProblem Refused(std::string text, i32 section, glm::dvec2 at)
        {
            auto problem = Refused(std::move(text));
            problem.Section = section;
            problem.At = at;
            return problem;
        }

        // Samples the ground at most every five metres along one section of the line. The section starts
        // and ends at its nodes to the centimetre, whatever the curve between them does.
        TrailProblem Profile(const Construction::GroundHeightQuery& ground, const Node& from, const Node& to,
                             std::span<const CorridorMask::Knot> knots, u32 startWidth, u32 endWidth, i32 section, CorridorEdit& edit, TrailQuote& quote)
        {
            const sizet last = knots.size() - 1;
            const auto position = [&](sizet i)
            {
                return i == 0      ? glm::dvec2(from.Position.X, from.Position.Z)
                       : i == last ? glm::dvec2(to.Position.X, to.Position.Z)
                                   : glm::dvec2(knots[i].Position) * 100.0;
            };
            const auto width = [&](sizet i)
            { return i == 0 ? static_cast<f64>(startWidth) : i == last ? static_cast<f64>(endWidth)
                                                                       : static_cast<f64>(knots[i].HalfWidth) * 200.0; };
            const auto metres = [](Point point)
            { return glm::dvec2(point.X, point.Z) / 100.0; };
            f64 length = 0.0;
            sizet samples = 1;
            for (sizet i = 1; i <= last; ++i)
            {
                const f64 piece = glm::length(position(i) - position(i - 1));
                length += piece;
                samples += std::max<sizet>(1, static_cast<sizet>(std::ceil(piece / kProfileSpacingCm)));
            }
            if (length < 1.0)
                return Refused("Two points lie on top of each other. Move one of them, or delete it with Del.", section, metres(to.Position));
            if (samples > kMaxCorridorSamples)
                return Refused("These two points are too far apart. Click once more between them.", section, metres(to.Position));
            edit.Edge.From = from.Key;
            edit.Edge.To = to.Key;
            edit.Edge.TravelSeconds = static_cast<u32>(std::ceil(length / kSpeedCmPerSecond));
            edit.Edge.Capacity = std::max(1u, static_cast<u32>(length * std::min(startWidth, endWidth) / kAreaPerGuestCm2));
            edit.SampleCount = 0;
            quote.Length += length / 100.0;
            for (sizet i = 1; i <= last; ++i)
            {
                const glm::dvec2 a = position(i - 1), b = position(i);
                const f64 wide = width(i - 1), next = width(i);
                const auto intervals = std::max<u32>(1, static_cast<u32>(std::ceil(glm::length(b - a) / kProfileSpacingCm)));
                for (u32 j = i == 1 ? 0 : 1; j <= intervals; ++j)
                {
                    const f64 t = static_cast<f64>(j) / intervals;
                    auto& sample = edit.Samples[edit.SampleCount++];
                    sample.Position = { static_cast<i32>(std::lround(std::lerp(a.x, b.x, t))), static_cast<i32>(std::lround(std::lerp(a.y, b.y, t))) };
                    sample.Width = static_cast<u32>(std::lround(std::lerp(wide, next, t)));
                    const glm::vec2 point{ static_cast<f32>(sample.Position.X / 100.0), static_cast<f32>(sample.Position.Z / 100.0) };
                    const auto height = ground(point);
                    const auto cm = height ? Centimetres(*height) : std::nullopt;
                    if (!cm)
                        return Refused("The piste leaves the resort's land here. Keep it inside the border.", section, glm::dvec2(point));
                    sample.Height = *cm;
                    const glm::dvec2 at = metres(sample.Position);
                    quote.Run.push_back({ quote.Run.empty() ? 0.0 : quote.Run.back().Along + glm::length(at - quote.Run.back().At), *cm / 100.0, section, at });
                }
            }
            return {};
        }

        std::string NameOf(const ContentDefinition& rule)
        {
            return std::string(rule.GetString("Name").value_or(rule.Id.ToView()));
        }

        TrailProblem Steep(TrailProblem::Kind kind, const TrailQuote& quote, std::string text)
        {
            auto problem = Refused(std::move(text), quote.SteepestSection, quote.SteepestAt);
            problem.What = kind;
            return problem;
        }

        TrailProblem Rate(const ContentDatabase& content, const Construction::TrailDesign& design, TrailQuote& quote, PisteEdit& piste)
        {
            const auto* advertised = content.Find(design.Advertised.ToView());
            if (!advertised || advertised->Type.ToView() != Content::kPisteRule)
                return Refused("This difficulty does not exist here. Choose another one with R.");
            const auto convention = advertised->GetString("Convention");
            const auto read = [&](const ContentDefinition& rule)
            {
                const GradeReading reading = ReadGrade(rule, quote.Run);
                if (!quote.Run.empty())
                {
                    quote.Gradient = reading.Percent;
                    quote.SteepestSection = quote.Run[static_cast<sizet>(reading.At)].Section;
                    quote.SteepestAt = quote.Run[static_cast<sizet>(reading.At)].At;
                }
                return reading.Fits;
            };
            std::vector<const ContentDefinition*> rules;
            for (const auto* rule : content.GetDefinitions(Content::kPisteRule))
            {
                if (rule->GetString("Convention") == convention)
                    rules.push_back(rule);
            }
            std::ranges::sort(rules, {}, [](const ContentDefinition* entry)
                              { return std::pair{ entry->GetInteger("Rank").value(), entry->Id.ToView() }; });
            const auto fitting = std::ranges::find_if(rules, [&](const ContentDefinition* rule)
                                                      { return read(*rule); });
            const ContentDefinition* assessed = fitting != rules.end() ? *fitting : nullptr;
            if (!assessed)
                return Steep(TrailProblem::Kind::Steep, quote,
                             std::format("At {:.0f} % it is too steep here for any piste. Draw it across the slope.", quote.Gradient));
            quote.Assessed = NameOf(*assessed);
            quote.AssessedId = std::string(assessed->Id.ToView());
            quote.AssessedRank = assessed->GetInteger("Rank").value();
            // One harder than its choice is always allowed; what is too steep for the choice is measured against that one.
            if (!read(*advertised))
                return Steep(TrailProblem::Kind::Rating, quote,
                             std::format("At {:.0f} % it is too steep here for {}. Choose {} with R, or draw it across the slope.", quote.Gradient,
                                         NameOf(*advertised), quote.Assessed));
            (void)read(*assessed);
            std::ranges::copy(design.Name.ToView(), piste.Name.begin());
            std::ranges::copy(advertised->Id.ToView(), piste.Advertised.begin());
            std::ranges::copy(assessed->Id.ToView(), piste.Assessed.begin());
            piste.Current = piste.Assessed;
            return {};
        }

        // A registered station is a permitted endpoint. Require the trail to
        // leave away from the lift, and check every other span as usual.
        bool LeavesStation(const Network& network, const Record& lift, Id join, glm::vec2 at, glm::vec2 away)
        {
            const auto it = network.GetNodes().find(join);
            // A lift that is being placed (no ID yet) takes over an end an earlier one left behind.
            if (it == network.GetNodes().end() || it->second.ConstructionObject != lift.Id || (lift.Id && it->second.Kind != NodeKind::LiftStation))
                return false;
            const auto& line = lift.Shape.Points;
            const auto leaves = [&](glm::vec2 station, glm::vec2 next)
            {
                return glm::length(glm::dvec2(at) - glm::dvec2(station)) < 0.02 &&
                       glm::dot(glm::dvec2(away - at), glm::dvec2(next - station)) <= 0.0;
            };
            return leaves(line[0], line[1]) || leaves(line.Last(), line[line.Num() - 2]);
        }

        void FillCorridorMetrics(CorridorEdit& edit)
        {
            f64 length = 0.0;
            u32 minWidth = std::numeric_limits<u32>::max();
            for (u32 i = 0; i < edit.SampleCount; ++i)
            {
                minWidth = std::min(minWidth, edit.Samples[i].Width);
                if (i > 0)
                    length += Distance(edit.Samples[i - 1].Position, edit.Samples[i].Position);
            }
            if (minWidth == std::numeric_limits<u32>::max())
                minWidth = kTrailMinimumWidthCm;
            edit.Edge.TravelSeconds = std::max(1u, static_cast<u32>(std::ceil(length / kSpeedCmPerSecond)));
            edit.Edge.Capacity = std::max(1u, static_cast<u32>(length * minWidth / kAreaPerGuestCm2));
        }

        constexpr std::string_view kHurtSkier = "A hurt skier lies on that piste. Wait until the ski patrol has helped.";

        // The place of somebody lying on a run is a share of that run's length, so it keeps its length.
        bool HurtGuestOn(const Scene& scene, Id segment)
        {
            const auto* guests = Guests::Find(scene);
            return guests && std::ranges::any_of(guests->Present, [segment](const Guests::Guest& guest)
                                                 { return guest.Act == Guests::Activity::Skiing && guest.Where == segment && guest.Day.Injured == Guests::kDown; });
        }

        PisteEdit EditFromPiste(const NamedPiste& piste)
        {
            PisteEdit edit;
            edit.Key = piste.Key;
            edit.SegmentCount = static_cast<u32>(std::min<sizet>(static_cast<sizet>(piste.Segments.Num()), kMaxPisteSegments));
            for (u32 i = 0; i < edit.SegmentCount; ++i)
                edit.Segments[i] = piste.Segments[static_cast<i32>(i)];
            const auto copyText = [](const FString& src, auto& dst)
            {
                const auto view = src.ToView();
                const sizet n = std::min(view.size(), dst.size() - 1);
                std::memcpy(dst.data(), view.data(), n);
                dst[n] = '\0';
            };
            copyText(piste.Name, edit.Name);
            copyText(piste.Assessed, edit.Assessed);
            copyText(piste.Advertised, edit.Advertised);
            copyText(piste.Current, edit.Current);
            return edit;
        }

        TrailProblem Attach(const Scene& scene, const Network& network, Node& node, Id join, u64 record, Id& owner, bool redo)
        {
            const auto it = network.GetNodes().find(join);
            if (it == network.GetNodes().end() || it->second.Position != node.Position)
                return Refused("The place this piste joins has moved or is gone. Click on a station or on a point of another piste.");
            node = it->second;
            // A lift can be newer than the piste at its station: it took over the end an older one left (FreeEndAt).
            // The piste does not depend on it then, and a record only ever names older ones.
            const u64 holder = node.Kind == NodeKind::LiftStation && node.ConstructionObject >= record ? 0 : node.ConstructionObject;
            if ((node.ConstructionObject && !Construction::QueryAvailability(scene, node.ConstructionObject)) || (redo && owner != holder))
                return Refused("The lift or piste this one joins is gone. Click on another station or piste.");
            owner = holder;
            return {};
        }

        // The piste a segment belongs to, by the name the player gave it.
        std::string PisteOf(const Scene& scene, const Network& network, Id segment)
        {
            for (const auto& [key, piste] : network.GetPistes())
            {
                if (std::ranges::find(piste.Segments, segment) != piste.Segments.end())
                    return Names::Of(scene, piste);
            }
            return {};
        }

        // The network's own geometry report, for the first thing it found.
        TrailProblem ProblemOf(const Scene& scene, const Network& network, const GeometryIssue& issue, const Construction::TrailDesign& design, i32 sections, const TrailQuote& quote)
        {
            const auto own = [&](Id segment)
            { return segment >= design.FirstSegment && segment < design.FirstSegment + static_cast<Id>(sections); };
            const i32 section = own(issue.Segment) ? static_cast<i32>(issue.Segment - design.FirstSegment) + 1 : 0;
            glm::dvec2 at(0.0);
            if (const auto it = network.GetCorridors().find(issue.Segment); it != network.GetCorridors().end() && !it->second.Samples.IsEmpty())
            {
                const auto& samples = it->second.Samples;
                const auto& place = samples[std::min(static_cast<i32>(issue.SampleIndex), samples.Num() - 1)].Position;
                at = glm::dvec2(place.X, place.Z) / 100.0;
            }
            switch (issue.Reason)
            {
                case GeometryReason::BelowMinimumWidth:
                    return Refused(std::format("The piste is narrower than {} m here. Widen it with ].", kTrailMinimumWidthCm / 100), section, at);
                case GeometryReason::AboveMaximumGradient:
                    return Steep(TrailProblem::Kind::Steep, quote, "It is too steep here. Draw it across the slope.");
                case GeometryReason::UnjoinedIntersection:
                {
                    auto problem = Refused({}, section, at);
                    if (own(issue.Other))
                    {
                        problem.What = TrailProblem::Kind::Itself;
                        problem.Text = "The piste runs into itself here. Move this point farther out, or make it narrower with [.";
                        return problem;
                    }
                    const std::string name = PisteOf(scene, network, issue.Other);
                    problem.What = TrailProblem::Kind::Piste;
                    problem.Object = issue.Other;
                    problem.Text = std::format("It runs into {} here. Click on a point of that piste to join it, or keep beside it.",
                                               name.empty() ? std::string("another piste") : name);
                    return problem;
                }
                case GeometryReason::DanglingEnd:
                    return Refused("Nobody can ski on from here. End it at a station, on another piste or on open snow.", section, at);
                case GeometryReason::MissingRatingRule:
                case GeometryReason::InvalidMinimumWidth:
                case GeometryReason::InvalidCorridor:
                    break;
            }
            return Refused("This piste cannot be checked. Draw it again.", section, at);
        }
    } // namespace

    TrailSurroundings TrailSurroundings::Read(const Scene& scene, u64 exclude)
    {
        TrailSurroundings around;
        const auto* site = Construction::Find(scene);
        around.Content = Content::ForScene(scene);
        if (!site || !around.Content)
        {
            around.Refusal = "Nothing can be built here. Start a new game.";
            return around;
        }
        for (const Record& other : site->Records)
        {
            if (!other.Present || other.Id == exclude)
                continue;
            if (other.Kind == Construction::Kind::Building && other.Parcel == site->Parcel)
                around.Buildings.push_back(&other);
            if (other.Kind != Construction::Kind::Lift)
                continue;
            auto line = Construction::LiftLineOf(scene, other.Id);
            const auto* definition = around.Content->Find(other.Definition.ToView());
            auto type = definition ? LiftLine::GeometryOf(*definition) : std::nullopt;
            if (!line || !type)
            {
                around.Refusal = std::format("{} is of a kind this resort does not know. Remove it before building a piste.", Names::Of(scene, other));
                return around;
            }
            around.Lifts.push_back({ &other, std::move(*line), std::move(*type) });
        }
        return around;
    }

    TrailProblem CheckTrailCrossing(const Record& trail, const LiftLine::CrossingLine& lift, const LiftLine::Breaks& cells,
                                    const LiftLine::BandCeiling& ceiling, const Network* network, const Record* builtLift)
    {
        const auto& design = trail.Trail;
        const auto line = Construction::TraceTrail(trail);
        const i32 sections = line.Points.Num() - 1;
        // The station rule looks at the way the line really leaves, one short piece from the station.
        const bool joined = builtLift && network && sections > 0;
        const i32 lastKnot = line.Knots.Num() - 1;
        const bool starts = joined && LeavesStation(*network, *builtLift, design.From, line.Knots[0].Position, line.Knots[1].Position);
        const bool ends = joined && LeavesStation(*network, *builtLift, design.To, line.Knots[lastKnot].Position, line.Knots[lastKnot - 1].Position);
        const auto stationAt = [&](i32 knot)
        {
            using Join = LiftLine::TrailSpan::Join;
            return glm::length(glm::dvec2(line.Knots[knot].Position) - lift.Line->Bottom) < 0.02 ? Join::Bottom : Join::Top;
        };
        for (i32 section = 1; section <= sections; ++section)
        {
            for (i32 knot = line.Points[section - 1] + 1; knot <= line.Points[section]; ++knot)
            {
                LiftLine::TrailSpan span;
                span.From = line.Knots[knot - 1];
                span.To = line.Knots[knot];
                // The whole first and last section is the way from and to the station.
                if (starts && section == 1)
                    span.Station = stationAt(0);
                else if (ends && section == sections)
                    span.Station = stationAt(lastKnot);
                if (const auto conflict = LiftLine::CheckCrossing(lift, span, cells, ceiling))
                {
                    auto problem = Refused(LiftLine::Describe(*conflict, *lift.Type), section, conflict->At);
                    problem.What = TrailProblem::Kind::Lift;
                    problem.Object = builtLift ? builtLift->Id : 0;
                    problem.Conflict = *conflict;
                    return problem;
                }
            }
        }
        return {};
    }

    std::string DescribeUnderLift(const LiftLine::TrailConflict& conflict, const LiftLine::Geometry& type, std::string_view name)
    {
        using Kind = LiftLine::TrailConflict::Kind;
        const std::string piste = name.empty() ? std::string("a piste") : std::format("the piste {}", name);
        switch (conflict.What)
        {
            case Kind::Station:
                return std::format("A station would stand on {}. Move the line beside it.", piste);
            case Kind::Tower:
                return std::format("A tower would stand on {}. Move the line, or put a tower beside the piste with Shift-click.", piste);
            case Kind::Track:
                return std::format("This lift's riders stand on the snow, so it cannot cross {}. Move the line beside it.", piste);
            case Kind::LowRope:
                return std::format("It would pass {:.1f} m above the skiers on {} and needs {:.1f} m. Raise the towers with ].", std::max(conflict.Gap, 0.0), piste,
                                   type.CrossingClearance);
            case Kind::Unmeasured:
                break;
        }
        return std::format("How high the lift would pass over {} cannot be measured. Move the line.", piste);
    }

    TrailProblem TrailDraft::SplitCorridor(const Scene& scene, Id encodedJoin, Id junctionKey, Point at, u64 newOwner,
                                           Id nextSegmentFloor, Id& targetOwner, bool redo)
    {
        const Id requestedSeg = encodedJoin & ~kCorridorSnapFlag;
        const NamedPiste* owningPiste = nullptr;
        for (const auto& [pisteKey, piste] : State.GetPistes())
        {
            if (std::ranges::find(piste.Segments, requestedSeg) != piste.Segments.end())
            {
                owningPiste = &piste;
                break;
            }
        }
        if (!owningPiste)
            return Refused("The piste this one joins is gone. Click on another station or piste.");

        // The segment of that piste `at` lies on: other junctions may have split it since.
        Id targetSegId = 0;
        i32 bestIdx = -1;
        f64 bestDist = std::numeric_limits<f64>::max();
        f64 bestT = 0.0;
        const glm::dvec2 targetPos(at.X, at.Z);
        for (const Id segId : owningPiste->Segments)
        {
            const auto it = State.GetCorridors().find(segId);
            if (it == State.GetCorridors().end() || it->second.Samples.Num() < 2)
                continue;
            const auto& samples = it->second.Samples;
            for (i32 k = 1; k < samples.Num(); ++k)
            {
                const glm::dvec2 a(samples[k - 1].Position.X, samples[k - 1].Position.Z);
                const glm::dvec2 b(samples[k].Position.X, samples[k].Position.Z);
                const glm::dvec2 ab = b - a;
                const f64 lenSq = glm::dot(ab, ab);
                const f64 t = lenSq > 0.0 ? std::clamp(glm::dot(targetPos - a, ab) / lenSq, 0.0, 1.0) : 0.0;
                const f64 dist = glm::length(targetPos - (a + t * ab));
                if (dist < bestDist)
                {
                    bestDist = dist;
                    targetSegId = segId;
                    bestIdx = k - 1;
                    bestT = t;
                }
            }
        }
        // A metre: the tool puts the join on the centre line, to the centimetre.
        if (!targetSegId || bestIdx < 0 || bestDist > 100.0)
            return Refused("The place this piste joins has moved or is gone. Click on a station or on a point of another piste.");
        if (HurtGuestOn(scene, targetSegId))
            return Refused(std::string(kHurtSkier));

        const Corridor orig = State.GetCorridors().at(targetSegId);
        if ((orig.Edge.ConstructionObject && !Construction::QueryAvailability(scene, orig.Edge.ConstructionObject)) ||
            (redo && targetOwner != orig.Edge.ConstructionObject))
            return Refused("The lift or piste this one joins is gone. Click on another station or piste.");
        if (orig.Edge.ConstructionObject >= newOwner)
            return Refused("This piste is older than the one it would join. Draw the newer one onto this one instead.");
        targetOwner = orig.Edge.ConstructionObject;

        if (State.GetNodes().contains(junctionKey))
            return Refused("This piste cannot be put back: its place is taken. Draw a new one.");

        const auto& samples = orig.Samples;
        const Sample& sa = samples[bestIdx];
        const Sample& sb = samples[bestIdx + 1];
        // On a point of the piste or right beside it: the junction is that point, so that the older piste keeps its line.
        i32 existing = -1;
        for (const i32 k : { bestIdx, bestIdx + 1 })
        {
            if (Distance(samples[k].Position, at) < 5.0 && (existing < 0 || Distance(samples[k].Position, at) < Distance(samples[existing].Position, at)))
                existing = k;
        }
        if (existing == 0 || existing == samples.Num() - 1)
            return Refused("This point is too close to an existing point of that piste. Click on that point instead.");
        const Sample junctionSample = existing > 0 ? samples[existing] : Sample{ at, static_cast<i32>(std::lround(std::lerp(static_cast<f64>(sa.Height), static_cast<f64>(sb.Height), bestT))), static_cast<u32>(std::lround(std::lerp(static_cast<f64>(sa.Width), static_cast<f64>(sb.Width), bestT))) };
        const i32 above = existing > 0 ? existing - 1 : bestIdx, below = existing > 0 ? existing + 1 : bestIdx + 1;

        CorridorEdit firstEdit;
        firstEdit.Edge = orig.Edge;
        firstEdit.Edge.To = junctionKey;
        for (i32 k = 0; k <= above; ++k)
        {
            if (firstEdit.SampleCount < kMaxCorridorSamples)
                firstEdit.Samples[firstEdit.SampleCount++] = samples[k];
        }
        if (firstEdit.SampleCount < kMaxCorridorSamples)
            firstEdit.Samples[firstEdit.SampleCount++] = junctionSample;

        CorridorEdit secondEdit;
        secondEdit.Edge = orig.Edge;
        // The IDs right after this record's own segments, so that a redo takes the ones the build took
        // and not those of a later record that waits for its own redo.
        secondEdit.Edge.Key = nextSegmentFloor;
        while (State.GetGraph().Segments.contains(secondEdit.Edge.Key))
            ++secondEdit.Edge.Key;
        secondEdit.Edge.From = junctionKey;
        secondEdit.Samples[secondEdit.SampleCount++] = junctionSample;
        for (i32 k = below; k < samples.Num(); ++k)
        {
            if (secondEdit.SampleCount < kMaxCorridorSamples)
                secondEdit.Samples[secondEdit.SampleCount++] = samples[k];
        }

        if (firstEdit.SampleCount < 2 || secondEdit.SampleCount < 2)
            return Refused("This point is too close to an existing point of that piste. Click on that point instead.");
        if (owningPiste->Segments.Num() + 1 > static_cast<i32>(kMaxPisteSegments))
            return Refused("Too many pistes already meet that one. Join it somewhere else.");

        FillCorridorMetrics(firstEdit);
        FillCorridorMetrics(secondEdit);

        // It is a point of the older piste, which guests pass whether the new one is open or not.
        const Node junction{ junctionKey, junctionSample.Position, existing > 0 ? NodeKind::Junction : NodeKind::Inserted, orig.Edge.ConstructionObject };
        State.Apply(junction);
        State.Apply(firstEdit);
        State.Apply(secondEdit);

        PisteEdit updated = EditFromPiste(*owningPiste);
        updated.SegmentCount = 0;
        for (const Id segId : owningPiste->Segments)
        {
            updated.Segments[updated.SegmentCount++] = segId;
            if (segId == targetSegId)
                updated.Segments[updated.SegmentCount++] = secondEdit.Edge.Key;
        }
        State.Apply(updated);
        return {};
    }

    std::string TrailDraft::HealSplit(const Scene& scene, Id junctionKey, u64 recordId, bool strict)
    {
        const auto nodeIt = State.GetNodes().find(junctionKey);
        const auto adjIt = State.GetGraph().Nodes.find(junctionKey);
        if (nodeIt == State.GetNodes().end() || adjIt == State.GetGraph().Nodes.end() || nodeIt->second.ConstructionObject == recordId)
            return {};
        const auto& links = adjIt->second;
        if (links.Incoming.size() != 1 || links.Outgoing.size() != 1)
            return strict ? "Another piste joins this one. Change or remove that piste first." : "";

        const Id firstId = *links.Incoming.begin();
        const Id secondId = *links.Outgoing.begin();
        const auto firstIt = State.GetCorridors().find(firstId);
        const auto secondIt = State.GetCorridors().find(secondId);
        if (firstIt == State.GetCorridors().end() || secondIt == State.GetCorridors().end() ||
            firstIt->second.Edge.ConstructionObject != secondIt->second.Edge.ConstructionObject ||
            firstIt->second.Edge.ConstructionObject == recordId)
            return strict ? "Another piste joins this one. Change or remove that piste first." : "";

        const NamedPiste* owningPiste = nullptr;
        for (const auto& [pisteKey, piste] : State.GetPistes())
        {
            for (i32 k = 0; k + 1 < piste.Segments.Num(); ++k)
            {
                if (piste.Segments[k] == firstId && piste.Segments[k + 1] == secondId)
                {
                    owningPiste = &piste;
                    break;
                }
            }
            if (owningPiste)
                break;
        }
        if (!owningPiste)
            return strict ? "Another piste joins this one. Change or remove that piste first." : "";

        if (HurtGuestOn(scene, firstId) || HurtGuestOn(scene, secondId))
            return strict ? std::string(kHurtSkier) : "";

        const Corridor first = firstIt->second;
        const Corridor second = secondIt->second;
        CorridorEdit merged;
        merged.Edge = first.Edge;
        merged.Edge.To = second.Edge.To;
        // A sample the split put on the line goes again, one that was there already stays.
        const bool added = nodeIt->second.Kind == NodeKind::Inserted;
        const i32 kept = first.Samples.Num() - (added ? 1 : 0);
        if (static_cast<u32>(kept + second.Samples.Num() - 1) > kMaxCorridorSamples)
            return strict ? "This piste has changed meanwhile. Select it again." : "";
        for (i32 k = 0; k < kept; ++k)
            merged.Samples[merged.SampleCount++] = first.Samples[k];
        for (i32 k = 1; k < second.Samples.Num(); ++k)
            merged.Samples[merged.SampleCount++] = second.Samples[k];
        FillCorridorMetrics(merged);

        PisteEdit updated = EditFromPiste(*owningPiste);
        updated.SegmentCount = 0;
        for (const Id segId : owningPiste->Segments)
        {
            if (segId != secondId)
                updated.Segments[updated.SegmentCount++] = segId;
        }
        State.Apply(updated);
        State.Apply(Removal{ secondId, ElementKind::Segment });
        State.Apply(merged);
        State.Apply(Removal{ junctionKey, ElementKind::Node });
        return {};
    }

    TrailProblem TrailDraft::LayOut(const Scene& scene, Record& record, const Construction::TrailLine& line, TrailQuote& quote, bool redo,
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
            return Refused("This piste cannot be put back: its place is taken. Draw a new one.");

        piste.Key = design.Piste;
        Node previous;
        for (i32 i = 0; i <= last; ++i)
        {
            const auto point = record.Shape.Points[i];
            const auto x = Centimetres(point.x);
            const auto z = Centimetres(point.y);
            if (!x || !z)
                return Refused("A point of this piste lies outside the map. Move it back.");
            const Id join = i == 0 ? design.From : (i == last ? design.To : 0);
            const auto kind = i == 0 || i == last ? NodeKind::Access : NodeKind::Junction;
            Node node{ design.FirstNode + static_cast<Id>(i), { *x, *z }, kind, record.Id };
            if (join && (join & kCorridorSnapFlag) != 0)
            {
                auto& owner = i == 0 ? design.FromOwner : design.ToOwner;
                const Id floor = design.FirstSegment + static_cast<Id>(last);
                if (auto problem = SplitCorridor(scene, join, node.Key, node.Position, record.Id, floor, owner, redo); problem.Found())
                    return problem;
                node = State.GetNodes().at(node.Key);
            }
            else if (join)
            {
                auto& owner = i == 0 ? design.FromOwner : design.ToOwner;
                if (auto problem = Attach(scene, State, node, join, record.Id, owner, redo); problem.Found())
                    return problem;
                if (owner >= record.Id)
                    return Refused("This piste is older than the one it would join. Draw the newer one onto this one instead.");
            }
            else
            {
                if (State.GetNodes().contains(node.Key))
                    return Refused("This piste cannot be put back: its place is taken. Draw a new one.");
                State.Apply(node);
            }
            if (i > 0)
            {
                CorridorEdit edit;
                edit.Edge.Key = design.FirstSegment + static_cast<Id>(i - 1);
                edit.Edge.ConstructionObject = record.Id;
                if (State.GetGraph().Segments.contains(edit.Edge.Key))
                    return Refused("This piste cannot be put back: its place is taken. Draw a new one.");
                const i32 first = line.Points[i - 1];
                const std::span<const CorridorMask::Knot> knots(&line.Knots[first], static_cast<sizet>(line.Points[i] - first + 1));
                if (auto problem = Profile(height, previous, node, knots, design.WidthsCm[i - 1], design.WidthsCm[i], i, edit, quote); problem.Found())
                    return problem;
                if (i == 1)
                    quote.Drop = edit.Samples[0].Height / 100.0;
                if (i == last)
                    quote.Drop -= edit.Samples[edit.SampleCount - 1].Height / 100.0;
                if (const auto reason = State.Check(edit); !reason.empty())
                    return Refused("This piste cannot be built like this. Draw it again.", i, glm::dvec2(point));
                State.Apply(edit);
                piste.Segments[piste.SegmentCount++] = edit.Edge.Key;
            }
            previous = node;
        }
        return {};
    }

    TrailProblem TrailDraft::Lay(const Scene& scene, Record& record, const TrailSurroundings& around, const TrailGround& ground, TrailQuote& quote,
                                 bool redo)
    {
        const auto line = Construction::TraceTrail(record);
        PisteEdit piste;
        if (auto problem = LayOut(scene, record, line, quote, redo, ground.Height, piste); problem.Found())
            return problem;
        const auto fail = [&](TrailProblem problem)
        {
            quote.BadPoint = problem.Section > 0 ? problem.Section : -1;
            return problem;
        };
        if (!around.Buildings.empty())
        {
            const auto shape = Construction::TracedShape(record);
            for (const Record* building : around.Buildings)
            {
                if (!Construction::Shape::Overlaps(shape, building->Shape))
                    continue;
                auto problem = Refused("A building stands in the way. Go round it, or make the piste narrower with [.");
                problem.What = TrailProblem::Kind::Building;
                problem.Object = building->Id;
                const glm::dvec2 at(building->Center.x, building->Center.z);
                problem.At = at;
                f64 nearest = std::numeric_limits<f64>::max();
                for (i32 section = 1; section < line.Points.Num(); ++section)
                {
                    for (i32 knot = line.Points[section - 1] + 1; knot <= line.Points[section]; ++knot)
                    {
                        const f64 distance = CorridorMask::DistanceToEdge(at, line.Knots[knot - 1], line.Knots[knot]);
                        if (distance < nearest)
                        {
                            nearest = distance;
                            problem.Section = section;
                        }
                    }
                }
                return fail(std::move(problem));
            }
        }
        for (const auto& lift : around.Lifts)
        {
            const LiftLine::CrossingLine crossing{ &lift.Line, &lift.Type, lift.Row->Shape.HalfWidth };
            if (auto problem = CheckTrailCrossing(record, crossing, ground.Cells, ground.Ceiling, &State, lift.Row); problem.Found())
                return fail(std::move(problem));
        }
        if (auto problem = Rate(*around.Content, record.Trail, quote, piste); problem.Found())
            return fail(std::move(problem));
        if (const auto reason = State.Check(piste); !reason.empty())
            return Refused("This piste cannot be built like this. Draw it again.");
        State.Apply(piste);
        const auto issues = State.ValidatePiste(piste.Key, kTrailMinimumWidthCm, *around.Content);
        if (!issues.IsEmpty())
            return fail(ProblemOf(scene, State, issues[0], record.Trail, record.Shape.Points.Num() - 1, quote));
        return {};
    }

    void TrailDraft::TakeBack(const Scene& scene, const Record& record)
    {
        const auto& design = record.Trail;
        if (const auto it = State.GetPistes().find(design.Piste); it != State.GetPistes().end())
            State.Apply(Removal{ design.Piste, ElementKind::Piste });
        const i32 last = record.Shape.Points.Num() - 1;
        for (i32 i = 0; i < last; ++i)
        {
            if (const Id key = design.FirstSegment + static_cast<Id>(i); State.GetCorridors().contains(key))
                State.Apply(Removal{ key, ElementKind::Segment });
        }
        // Heal any corridor splits in reverse order (To before From) so double-splits on one segment restore cleanly.
        if (last > 0 && (design.To & kCorridorSnapFlag) != 0)
            (void)HealSplit(scene, design.FirstNode + static_cast<Id>(last), record.Id, false);
        if ((design.From & kCorridorSnapFlag) != 0)
            (void)HealSplit(scene, design.FirstNode, record.Id, false);
        for (i32 i = 0; i <= last; ++i)
        {
            // A joined end is somebody else's node. LayOut gave its own nodes this record's ID.
            const auto it = State.GetNodes().find(design.FirstNode + static_cast<Id>(i));
            if (it != State.GetNodes().end() && it->second.ConstructionObject == record.Id)
                State.Apply(Removal{ it->first, ElementKind::Node });
        }
    }

    GameCommandVerdict TrailDraft::Add(const Scene& scene, Record& record, TrailQuote& quote, Mode mode)
    {
        const auto* site = Construction::Find(scene);
        const auto around = TrailSurroundings::Read(scene, record.Id);
        if (!site || !around.Refusal.empty())
            return Verdict::Refuse(site ? around.Refusal : std::string("Nothing can be built here. Start a new game."));
        // An edit already staged removal from this private graph.
        if (const auto* current = Find(scene); current && (!record.Trail.Piste || mode == Mode::Redo))
            State = *current;
        const auto read = mode == Mode::Preview ? Construction::TerrainRead::Preview : Construction::TerrainRead::VerifySource;
        const auto ground = Construction::WithGroundHeights(scene, *site, read, [&](const Construction::GroundHeightQuery& height, const Construction::GroundCellCrossings& cells, const LiftLine::BandCeiling& ceiling)
                                                            { quote.Problem = Lay(scene, record, around, { height, cells, ceiling }, quote, mode == Mode::Redo); });
        if (!ground.Accepted)
            return ground;
        return quote.Problem.Found() ? Verdict::Refuse(quote.Problem.Text) : Verdict::Accept();
    }

    GameCommandVerdict TrailDraft::Remove(const Scene& scene, const Record& record, bool checkJunctions)
    {
        const auto* existing = Find(scene);
        const auto& design = record.Trail;
        if (!existing || !existing->GetPistes().contains(design.Piste))
            return Verdict::Refuse("This piste has changed meanwhile. Select it again.");
        const auto* guests = Guests::Find(scene);
        State = *existing;
        const TArray<Id> pisteSegments = existing->GetPistes().at(design.Piste).Segments;
        State.Apply(Removal{ design.Piste, ElementKind::Piste });
        const i32 last = record.Shape.Points.Num() - 1;
        for (const Id segId : pisteSegments)
        {
            const Removal remove{ segId, ElementKind::Segment };
            const auto it = State.GetCorridors().find(remove.Key);
            if (it == State.GetCorridors().end() || it->second.Edge.ConstructionObject != record.Id)
                return Verdict::Refuse("This piste has changed meanwhile. Select it again.");
            if (guests)
            {
                const auto occupied = guests->Occupancy.find(remove.Key);
                if (occupied != guests->Occupancy.end() && occupied->second > 0)
                    return Verdict::Refuse("Skiers are still on this piste. Close it and wait until they are down.");
            }
            if (!State.Check(remove).empty())
                return Verdict::Refuse("Another piste joins this one. Change or remove that piste first.");
            State.Apply(remove);
        }
        // The pistes this one joined midway are whole again, the last split first.
        if (last > 0 && (design.To & kCorridorSnapFlag) != 0)
        {
            if (const auto reason = HealSplit(scene, design.FirstNode + static_cast<Id>(last), record.Id, true); !reason.empty())
                return Verdict::Refuse(reason);
        }
        if ((design.From & kCorridorSnapFlag) != 0)
        {
            if (const auto reason = HealSplit(scene, design.FirstNode, record.Id, true); !reason.empty())
                return Verdict::Refuse(reason);
        }
        for (i32 i = 0; i <= last; ++i)
        {
            if ((i == 0 && design.From) || (i == last && design.To))
                continue;
            const Removal remove{ design.FirstNode + static_cast<Id>(i), ElementKind::Node };
            if (!State.Check(remove).empty())
                return Verdict::Refuse("Another piste joins this one. Change or remove that piste first.");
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

    bool JoinedByAPiste(const Scene& scene, u64 record)
    {
        const auto* network = Find(scene);
        const auto* site = Construction::Find(scene);
        if (!network || !site)
            return false;
        const auto stands = [&](Id node)
        {
            const auto it = network->GetNodes().find(node);
            return it != network->GetNodes().end() && it->second.ConstructionObject == record;
        };
        return std::ranges::any_of(site->Records, [&](const Record& row)
                                   { return row.Present && row.Id != record && row.Trail.Piste &&
                                            (row.Trail.FromOwner == record || row.Trail.ToOwner == record || stands(row.Trail.From) || stands(row.Trail.To)); });
    }

    bool TrailDraft::TakeOut(const Scene& scene, const Record& record, TArray<FreedJoin>& freed)
    {
        const auto* existing = Find(scene);
        const auto* site = Construction::Find(scene);
        if (!existing || !site)
            return true;
        State = *existing;
        const auto& design = record.Trail;
        const auto piste = State.GetPistes().find(design.Piste);
        const TArray<Id> segments = design.Piste && piste != State.GetPistes().end() ? piste->second.Segments : TArray<Id>{};
        const auto* guests = Guests::Find(scene);
        // The network's own count (kSetTraffic) too: a segment with traffic on it must not go.
        const bool empty = std::ranges::none_of(segments, [&](Id segment)
                                                {
            const auto occupied = guests ? guests->Occupancy.find(segment) : decltype(guests->Occupancy)::const_iterator{};
            return HurtGuestOn(scene, segment) || State.Occupancy(segment) > 0 || (guests && occupied != guests->Occupancy.end() && occupied->second > 0); });

        // The pistes that end on it. A junction another piste put on this one's line is that piste's own end.
        std::unordered_set<Id> used;
        for (const Record& row : site->Records)
        {
            if (!row.Present || row.Id == record.Id || !row.Trail.Piste || row.Shape.Points.IsEmpty())
                continue;
            for (const bool start : { true, false })
            {
                const Id join = start ? row.Trail.From : row.Trail.To;
                const u64 owner = start ? row.Trail.FromOwner : row.Trail.ToOwner;
                const bool midway = (join & kCorridorSnapFlag) != 0;
                const Id end = midway || !join ? row.Trail.FirstNode + static_cast<Id>(start ? 0 : row.Shape.Points.Num() - 1) : join;
                used.insert(end);
                if (owner != record.Id)
                    continue;
                freed.Add({ row.Id, start, midway ? 0 : join });
                if (const auto node = State.GetNodes().find(end); midway && node != State.GetNodes().end())
                    State.Apply(Node{ end, node->second.Position, NodeKind::Access, row.Id });
            }
        }

        if (!segments.IsEmpty())
        {
            State.Apply(Removal{ design.Piste, ElementKind::Piste });
            for (const Id segment : segments)
                State.Apply(Removal{ segment, ElementKind::Segment });
            // The pistes it joined midway are whole again, unless another one joins at the same point.
            const i32 last = record.Shape.Points.Num() - 1;
            for (const Id end : { design.FirstNode + static_cast<Id>(last), design.FirstNode, design.To, design.From })
            {
                const auto node = State.GetNodes().find(end);
                if (node != State.GetNodes().end() && node->second.Kind == NodeKind::Inserted)
                    (void)HealSplit(scene, end, record.Id, false);
            }
        }

        // Its own points go, except those something still joins: they stay as open ground.
        TArray<Node> own;
        for (const auto& [id, node] : State.GetNodes())
        {
            if (node.ConstructionObject == record.Id)
                own.Add(node);
        }
        for (Node& node : own)
        {
            const auto& links = State.GetGraph().Nodes.at(node.Key);
            const auto foreign = [&](Id segment)
            { return State.GetGraph().Segments.at(segment).ConstructionObject != record.Id; };
            if (used.contains(node.Key) || std::ranges::any_of(links.Incoming, foreign) || std::ranges::any_of(links.Outgoing, foreign))
            {
                // A station stays one in the network: the old lift's segment still ends there.
                if (node.Kind != NodeKind::LiftStation)
                    node.Kind = NodeKind::Access;
                node.ConstructionObject = 0;
                State.Apply(node);
            }
            else if (links.Incoming.empty() && links.Outgoing.empty())
            {
                State.Apply(Removal{ node.Key, ElementKind::Node });
            }
        }
        return empty;
    }

    GameCommandVerdict FitPiste(const Scene& scene, const Record& trail, u64 without, const Construction::GroundHeightQuery& height,
                                const LiftLine::Breaks& cells, const LiftLine::BandCeiling& ceiling, PisteFit& fit)
    {
        const auto* network = Find(scene);
        const auto around = TrailSurroundings::Read(scene, without);
        if (!around.Refusal.empty())
            return Verdict::Refuse(around.Refusal);
        const auto piste = network ? network->GetPistes().find(trail.Trail.Piste) : std::map<Id, NamedPiste>::const_iterator{};
        if (!network || piste == network->GetPistes().end())
            return Verdict::Refuse("A piste here has changed meanwhile. Try again.");
        fit.Piste = piste->first;
        TrailQuote quote;
        for (const Id segment : piste->second.Segments)
        {
            const auto corridor = network->GetCorridors().find(segment);
            if (corridor == network->GetCorridors().end())
                return Verdict::Refuse("A piste here has changed meanwhile. Try again.");
            const auto& samples = corridor->second.Samples;
            for (i32 i = 0; i < samples.Num(); ++i)
            {
                // Where and how the trail was profiled when it was built (Profile).
                const Point at = samples[i].Position;
                const auto ground = height({ static_cast<f32>(at.X / 100.0), static_cast<f32>(at.Z / 100.0) });
                const auto cm = ground ? Centimetres(*ground) : std::nullopt;
                if (!cm)
                    return Verdict::Refuse("The height of a piste here cannot be measured. Build farther from it.");
                const glm::dvec2 place = glm::dvec2(at.X, at.Z) / 100.0;
                quote.Run.push_back({ quote.Run.empty() ? 0.0 : quote.Run.back().Along + (i > 0 ? glm::length(place - quote.Run.back().At) : 0.0), *cm / 100.0, 0, place });
                fit.Heights.Add(*cm);
            }
        }
        PisteEdit rated;
        if (Rate(*around.Content, trail.Trail, quote, rated).Found())
            return Verdict::Refuse("It would be steeper there than its grade allows. Build farther from it, or change that piste first.");
        fit.Assessed = FString(rated.Assessed.data());
        for (const auto& lift : around.Lifts)
        {
            const LiftLine::CrossingLine crossing{ &lift.Line, &lift.Type, lift.Row->Shape.HalfWidth };
            if (CheckTrailCrossing(trail, crossing, cells, ceiling, network, lift.Row).Found())
                return Verdict::Refuse("It would come too close to a lift's rope. Build farther from it, or change that piste first.");
        }
        return Verdict::Accept();
    }

    bool TrailDraft::LayYield(const Scene& scene, const Record& trail, const Record& moved, const TrailSurroundings& around, const LiftLine::CrossingLine& lift,
                              const Record& placed, const TrailGround& ground)
    {
        const auto was = Construction::TraceTrail(trail), is = Construction::TraceTrail(moved);
        if (CheckTrailCrossing(moved, lift, ground.Cells, ground.Ceiling, &State, &placed).Found())
            return false;
        for (const auto& other : around.Lifts)
        {
            if (other.Row->Id == placed.Id)
                continue;
            const LiftLine::CrossingLine crossing{ &other.Line, &other.Type, other.Row->Shape.HalfWidth };
            if (CheckTrailCrossing(moved, crossing, ground.Cells, ground.Ceiling, &State, other.Row).Found())
                return false;
        }
        const auto shape = Construction::TracedShape(moved);
        if (std::ranges::any_of(around.Buildings, [&](const Record* building)
                                { return Construction::Shape::Overlaps(shape, building->Shape); }))
            return false;

        const auto& design = trail.Trail;
        const auto found = State.GetPistes().find(design.Piste);
        if (found == State.GetPistes().end() || found->second.Segments.IsEmpty())
            return false;
        const NamedPiste piste = found->second;
        const i32 last = trail.Shape.Points.Num() - 1;
        const Id firstNode = State.GetCorridors().at(piste.Segments[0]).Edge.From, lastNode = State.GetCorridors().at(piste.Segments.Last()).Edge.To;
        const auto nodeOf = [&](i32 point)
        { return point == 0 ? firstNode : point == last ? lastNode
                                                        : design.FirstNode + static_cast<Id>(point); };
        const auto sameSection = [&](i32 section)
        {
            const i32 a = was.Points[section - 1], b = is.Points[section - 1], count = was.Points[section] - a;
            if (is.Points[section] - b != count)
                return false;
            for (i32 i = 0; i <= count; ++i)
            {
                if (glm::length(was.Knots[a + i].Position - is.Knots[b + i].Position) > 0.001f || std::abs(was.Knots[a + i].HalfWidth - is.Knots[b + i].HalfWidth) > 0.001f)
                    return false;
            }
            return true;
        };
        for (i32 point = 1; point < last; ++point)
        {
            if (glm::length(trail.Shape.Points[point] - moved.Shape.Points[point]) < 0.001f)
                continue;
            const auto node = State.GetNodes().find(nodeOf(point));
            if (node == State.GetNodes().end() || node->second.ConstructionObject != trail.Id)
                return false;
            const auto& links = State.GetGraph().Nodes.at(node->first);
            if (links.Incoming.size() != 1 || links.Outgoing.size() != 1)
                return false; // another piste joins here
            Node next = node->second;
            next.Position = { *Centimetres(moved.Shape.Points[point].x), *Centimetres(moved.Shape.Points[point].y) };
            State.Apply(next);
        }
        TrailQuote quote;
        for (const Id segment : piste.Segments)
        {
            const auto corridor = State.GetCorridors().find(segment);
            if (corridor == State.GetCorridors().end())
                return false;
            const i32 section = segment >= design.FirstSegment && segment < design.FirstSegment + static_cast<Id>(last) ? static_cast<i32>(segment - design.FirstSegment) + 1 : 0;
            CorridorEdit edit;
            edit.Edge = corridor->second.Edge;
            if (section && !sameSection(section))
            {
                // Another piste joins this stretch midway: it keeps its line.
                if (edit.Edge.From != nodeOf(section - 1) || edit.Edge.To != nodeOf(section) || HurtGuestOn(scene, segment))
                    return false;
                const i32 first = is.Points[section - 1];
                const std::span<const CorridorMask::Knot> knots(&is.Knots[first], static_cast<sizet>(is.Points[section] - first + 1));
                if (Profile(ground.Height, State.GetNodes().at(edit.Edge.From), State.GetNodes().at(edit.Edge.To), knots, moved.Trail.WidthsCm[section - 1],
                            moved.Trail.WidthsCm[section], section, edit, quote)
                        .Found())
                    return false;
            }
            else
            {
                for (const Sample& sample : corridor->second.Samples)
                {
                    const auto height = ground.Height({ static_cast<f32>(sample.Position.X / 100.0), static_cast<f32>(sample.Position.Z / 100.0) });
                    const auto cm = height ? Centimetres(*height) : std::nullopt;
                    if (!cm)
                        return false;
                    edit.Samples[edit.SampleCount] = sample;
                    edit.Samples[edit.SampleCount++].Height = *cm;
                    const glm::dvec2 at = glm::dvec2(sample.Position.X, sample.Position.Z) / 100.0;
                    quote.Run.push_back({ quote.Run.empty() ? 0.0 : quote.Run.back().Along + glm::length(at - quote.Run.back().At), *cm / 100.0, section, at });
                }
            }
            if (!State.Check(edit).empty())
                return false;
            State.Apply(edit);
        }
        PisteEdit rated;
        if (Rate(*around.Content, design, quote, rated).Found())
            return false;
        const auto* before = around.Content->Find(piste.Assessed.ToView());
        if (before && quote.AssessedRank > before->GetInteger("Rank").value_or(0))
            return false;
        PisteEdit edit = EditFromPiste(piste);
        edit.Assessed = rated.Assessed;
        if (piste.Current == piste.Assessed)
            edit.Current = rated.Assessed;
        State.Apply(edit);
        return State.ValidatePiste(piste.Key, kTrailMinimumWidthCm, *around.Content).IsEmpty();
    }

    std::optional<PisteYield> YieldTo(const Scene& scene, const Record& trail, const LiftLine::CrossingLine& lift, const Record& placed, const TrailGround& ground,
                                      Network& state)
    {
        constexpr f64 kNear = 35.0; // from the station the piste joins to the one beside it
        const i32 last = trail.Shape.Points.Num() - 1;
        if (last < 2 || !Construction::IsSmoothTrail(trail))
            return {};
        const auto around = TrailSurroundings::Read(scene, placed.Id);
        if (!around.Refusal.empty())
            return {};

        // Where a piste may go between its station and its next point but one, seen from the station: out past its
        // end and towards the new one, in shares of the room a piste needs beside a lift.
        struct Mouth
        {
            glm::dvec2 At{ 0.0 }, Out{ 0.0 }, Aside{ 0.0 };
            f64 Distance = 0.0;
        };
        const auto mouthAt = [&](bool start) -> std::optional<Mouth>
        {
            const glm::dvec2 at(trail.Shape.Points[start ? 0 : last]);
            for (const auto& other : around.Lifts)
            {
                for (const bool top : { false, true })
                {
                    const glm::dvec2 station = top ? other.Line.Top : other.Line.Bottom, beside = top ? lift.Line->Top : lift.Line->Bottom;
                    if (glm::length(station - at) > 0.05 || glm::length(beside - at) > kNear)
                        continue;
                    const glm::dvec2 out = other.Line.Direction() * (top ? 1.0 : -1.0), across(-out.y, out.x);
                    const f64 aside = glm::dot(beside - at, across);
                    return Mouth{ at, out, across * (aside < 0.0 ? -1.0 : 1.0), std::abs(aside) };
                }
            }
            return {};
        };
        const std::array<std::optional<Mouth>, 2> mouths{ mouthAt(true), mouthAt(false) };
        if (!mouths[0] && !mouths[1])
            return {};
        // Out by the first number, aside by the second, both in shares of that room, and aside by the third in
        // shares of the distance between the two stations. The first one leaves the point where it is.
        constexpr std::array<std::array<f64, 3>, 9> kWays{ { { 0.0, 0.0, 0.0 }, { 0.1, -1.0, 0.0 }, { 1.0, 0.0, 0.0 }, { 1.2, 0.0, 0.5 }, { 1.4, 0.0, 1.0 }, { 1.7, 0.0, 0.5 }, { 2.0, 0.0, 1.0 }, { 1.2, -0.5, 0.0 }, { 2.4, 0.5, 1.0 } } };

        const f64 band = LiftLine::SweptHalfWidth(*lift.Type, lift.HalfWidth);
        const glm::dvec2 up = lift.Line->Direction(), across(-up.y, up.x);
        for (const u32 narrow : { 20'000u, 800u, kTrailMinimumWidthCm })
        {
            for (sizet first = 0; first < (mouths[0] ? kWays.size() : 1); ++first)
            {
                for (sizet second = 0; second < (mouths[1] ? kWays.size() : 1); ++second)
                {
                    Record moved = trail;
                    const auto lead = [&](const std::optional<Mouth>& mouth, sizet way, i32 end, i32 next)
                    {
                        if (!mouth)
                            return;
                        for (const i32 point : { end, next })
                            moved.Trail.WidthsCm[point] = std::min(moved.Trail.WidthsCm[point], std::max(narrow, kTrailMinimumWidthCm));
                        if (!way)
                            return;
                        const f64 room = band + 0.005 * moved.Trail.WidthsCm[next] + 1.0;
                        const auto& [out, aside, share] = kWays[way];
                        const glm::dvec2 at = mouth->At + mouth->Out * (out * room) + mouth->Aside * (aside * room + share * mouth->Distance);
                        moved.Shape.Points[next] = glm::vec2(glm::round(at * 100.0) / 100.0);
                    };
                    lead(mouths[0], first, 0, 1);
                    lead(mouths[1], second, last, last - 1);
                    // What lies beside the new lift moves out of its way.
                    for (i32 point = 1; point < last; ++point)
                    {
                        if ((point == 1 && first) || (point == last - 1 && second))
                            continue;
                        const glm::dvec2 from = glm::dvec2(moved.Shape.Points[point]) - lift.Line->Bottom;
                        const f64 room = band + 0.005 * moved.Trail.WidthsCm[point] + 1.0, along = glm::dot(from, up), aside = glm::dot(from, across);
                        if (along < -room || along > lift.Line->Horizontal + room || std::abs(aside) >= room)
                            continue;
                        const auto& mouth = mouths[0] ? mouths[0] : mouths[1];
                        const f64 outside = glm::dot(mouth->Aside, across) < 0.0 ? -1.0 : 1.0;
                        const f64 side = std::abs(aside) > 0.5 * room ? (aside < 0.0 ? -1.0 : 1.0) : outside;
                        const glm::dvec2 at = glm::dvec2(moved.Shape.Points[point]) + across * (side * room - aside);
                        moved.Shape.Points[point] = glm::vec2(glm::round(at * 100.0) / 100.0);
                    }
                    bool apart = true;
                    for (i32 point = 1; point <= last; ++point)
                        apart &= glm::length(moved.Shape.Points[point] - moved.Shape.Points[point - 1]) > 3.0f;
                    // The line alone first: most ways end here.
                    if (!apart || CheckTrailCrossing(moved, lift, ground.Cells, ground.Ceiling, &state, &placed).Found())
                        continue;
                    TrailDraft draft{ state };
                    if (!draft.LayYield(scene, trail, moved, around, lift, placed, ground))
                        continue;
                    state = std::move(draft.State);
                    return PisteYield{ trail.Id, moved.Shape, moved.Trail.WidthsCm };
                }
            }
        }
        return {};
    }

    Id SnapTrailPoint(const Scene& scene, glm::vec3& hit, u64 edit)
    {
        const auto* network = Find(scene);
        if (!network)
            return 0;
        // EXP-05 snap radii in metres. A station is as big as a house and what a piste is drawn from
        // and to; a point of a piste is one of many.
        constexpr f64 kSnapToStation = 18.0;
        constexpr f64 kSnapToPoint = 12.0;
        const Node* nearest = nullptr;
        f64 best = 1.0;
        for (const auto& [id, node] : network->GetNodes())
        {
            if (edit && node.ConstructionObject >= edit)
                continue;
            const auto point = glm::dvec2(node.Position.X, node.Position.Z) / 100.0;
            const f64 distance = glm::length(point - glm::dvec2(hit.x, hit.z)) / (node.Kind == NodeKind::LiftStation ? kSnapToStation : kSnapToPoint);
            // An undone lift keeps its graph IDs for redo, including when a
            // different lift has since been built at the same coordinates.
            if (distance < best && (!node.ConstructionObject || Construction::QueryAvailability(scene, node.ConstructionObject)))
            {
                nearest = &node;
                best = distance;
            }
        }
        if (nearest)
        {
            hit.x = static_cast<f32>(nearest->Position.X / 100.0);
            hit.z = static_cast<f32>(nearest->Position.Z / 100.0);
            if (const auto* site = Construction::Find(scene))
                hit.y = Construction::ReadGroundHeight(scene, *site, { hit.x, hit.z }).value_or(hit.y);
            return nearest->Key;
        }
        // Otherwise a piste can begin or end anywhere along another one.
        Id bestSeg = 0;
        glm::dvec2 bestPoint(0.0);
        f64 bestCorridorDist = std::numeric_limits<f64>::max();
        const glm::dvec2 cursor(hit.x, hit.z);
        for (const auto& [key, piste] : network->GetPistes())
        {
            const u64 owner = piste.Segments.IsEmpty() ? 0 : network->GetCorridors().at(piste.Segments[0]).Edge.ConstructionObject;
            if (!owner || (edit && owner >= edit) || !Construction::QueryAvailability(scene, owner))
                continue;
            for (const Id segment : piste.Segments)
            {
                const auto& samples = network->GetCorridors().at(segment).Samples;
                for (i32 k = 1; k < samples.Num(); ++k)
                {
                    const glm::dvec2 a = glm::dvec2(samples[k - 1].Position.X, samples[k - 1].Position.Z) / 100.0;
                    const glm::dvec2 b = glm::dvec2(samples[k].Position.X, samples[k].Position.Z) / 100.0;
                    const glm::dvec2 ab = b - a;
                    const f64 lenSq = glm::dot(ab, ab);
                    const f64 t = lenSq > 0.0 ? std::clamp(glm::dot(cursor - a, ab) / lenSq, 0.0, 1.0) : 0.0;
                    const glm::dvec2 proj = a + t * ab;
                    const f64 dist = glm::length(cursor - proj);
                    const f64 halfWidth = std::lerp(static_cast<f64>(samples[k - 1].Width), static_cast<f64>(samples[k].Width), t) / 200.0;
                    if (dist <= std::max(halfWidth, kSnapToPoint) && dist < bestCorridorDist)
                    {
                        bestCorridorDist = dist;
                        // The first segment keeps its ID through every split and its undoing.
                        bestSeg = piste.Segments[0];
                        bestPoint = proj;
                    }
                }
            }
        }
        if (!bestSeg)
            return 0;
        hit.x = static_cast<f32>(bestPoint.x);
        hit.z = static_cast<f32>(bestPoint.y);
        if (const auto* site = Construction::Find(scene))
            hit.y = Construction::ReadGroundHeight(scene, *site, { hit.x, hit.z }).value_or(hit.y);
        return kCorridorSnapFlag | bestSeg;
    }

    Id FindTrailFinish(const Scene& scene, Id from, const glm::vec3& last)
    {
        const auto* network = Find(scene);
        const auto* site = Construction::Find(scene);
        if (!network || !site)
            return 0;
        const auto& nodes = network->GetNodes();
        // The bottom end of every lift that stands, by its own segment.
        const auto start = nodes.find(from);
        Id nearest = 0;
        f64 best = std::numeric_limits<f64>::max();
        for (const auto& [id, segment] : network->GetGraph().Segments)
        {
            if (segment.Kind != SegmentKind::Lift || !segment.ConstructionObject || !Construction::QueryAvailability(scene, segment.ConstructionObject))
                continue;
            const auto bottom = nodes.find(segment.From);
            if (bottom == nodes.end() || segment.From == from)
                continue;
            if (start != nodes.end() && segment.To == from)
                return segment.From;
            const glm::dvec2 at = glm::dvec2(bottom->second.Position.X, bottom->second.Position.Z) / 100.0;
            const auto height = Construction::ReadGroundHeight(scene, *site, glm::vec2(at));
            const f64 distance = glm::length(at - glm::dvec2(last.x, last.z));
            if (!height || *height >= last.y || distance >= best)
                continue;
            best = distance;
            nearest = segment.From;
        }
        return nearest;
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        // What the tool shows of a sketch, field for field TrailTool.Shown. The sketch goes in as it was
        // drawn and comes back as it can be built.
        struct Shown
        {
            i64 Cost = 0;
            i64 Credit = 0;
            f32 Length = 0.0f;
            f32 Drop = 0.0f;
            f32 Gradient = 0.0f;
            // The section to mark, from 1, and the place, or 0.
            i32 BadSection = 0;
            glm::vec3 BadPlace{ 0.0f };
            glm::vec3 SteepestPlace{ 0.0f };
            glm::vec3 Color{ 0.5f };
            u32 HasPlace = 0;
            u32 Reversed = 0;
        };
        static_assert(sizeof(Shown) == 80);

        // `points` gets, for each drawn point, its index in the returned sketch or -1. `line` gets five
        // values a knot (X, height, Z, half width, section from 1) and `knots` their number.
        MonoString* GetFit(MonoArray* sketch, MonoArray* points, MonoArray* line, i32* knots, Shown* shown, MonoString** assessed)
        {
            *knots = 0;
            *shown = {};
            *assessed = nullptr;
            constexpr sizet kStride = 5;
            constexpr sizet kMostKnots = Construction::kMaxShapePoints * 16 + 1;
            const auto* scene = ScriptEngine::GetSceneContext();
            if (!scene || !sketch || mono_array_length(sketch) != sizeof(TrailCommand) || !points ||
                mono_array_length(points) != Construction::kMaxShapePoints || !line || mono_array_length(line) != kMostKnots * kStride)
                return ScriptEngine::CreateString("The piste cannot be shown.");
            TrailCommand drawn;
            std::memcpy(&drawn, mono_array_addr_with_size(sketch, 1, 0), sizeof(drawn));
            const TrailFit fit = FitTrail(*scene, drawn);
            std::memcpy(mono_array_addr_with_size(sketch, 1, 0), &fit.Sketch, sizeof(fit.Sketch));
            for (sizet i = 0; i < fit.PointOf.size(); ++i)
                mono_array_set(points, i32, i, fit.PointOf[i]);
            const auto* site = Construction::Find(*scene);
            const auto on = [&](glm::dvec2 at)
            {
                const glm::vec2 place(at);
                const auto height = site ? Construction::ReadGroundHeight(*scene, *site, place) : std::nullopt;
                return glm::vec3(place.x, height.value_or(0.0f), place.y);
            };
            const auto& knotsOf = fit.Line.Knots;
            const i32 count = std::min(knotsOf.Num(), static_cast<i32>(kMostKnots));
            for (i32 i = 0, section = 1; i < count; ++i)
            {
                while (section + 1 < fit.Line.Points.Num() && i > fit.Line.Points[section])
                    ++section;
                const glm::vec3 place = on(glm::dvec2(knotsOf[i].Position));
                const std::array<f32, kStride> values{ place.x, place.y, place.z, knotsOf[i].HalfWidth, static_cast<f32>(section) };
                for (sizet v = 0; v < kStride; ++v)
                    mono_array_set(line, f32, static_cast<sizet>(i) * kStride + v, values[v]);
            }
            *knots = count;
            const auto& quote = fit.Quote;
            shown->Cost = quote.Cost;
            shown->Credit = quote.Credit;
            shown->Length = static_cast<f32>(quote.Length);
            shown->Drop = static_cast<f32>(quote.Drop);
            shown->Gradient = static_cast<f32>(quote.Gradient);
            shown->Reversed = fit.Reversed ? 1u : 0u;
            shown->BadSection = quote.Problem.Section;
            if (quote.Problem.At)
            {
                shown->BadPlace = on(*quote.Problem.At);
                shown->HasPlace = 1;
            }
            shown->SteepestPlace = on(quote.SteepestAt);
            const auto content = Content::ForScene(*scene);
            const auto* measured = content ? content->Find(quote.AssessedId) : nullptr;
            if (measured)
                *assessed = ScriptEngine::CreateString(quote.Assessed.c_str());
            // The colour of the signs: the chosen grade, or the measured one.
            const auto* sign = content && !(drawn.Flags & kChooseRating) ? content->Find(drawn.Advertised) : measured;
            if (const auto color = sign ? sign->GetVec4("Color") : std::nullopt)
                shown->Color = glm::clamp(glm::vec3(*color), glm::vec3(0.0f), glm::vec3(1.0f));
            return quote.Verdict.Accepted ? nullptr : ScriptEngine::CreateString(quote.Verdict.Reason.c_str());
        }

        // The command's own check of one sketch, as the module applies it.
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
                return ScriptEngine::CreateString("The piste cannot be shown.");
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

        // The node "finish at the valley station" ends at, and its place; 0 when there is none.
        u64 GetFinish(u64 from, glm::vec3* last, glm::vec3* station)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* network = scene ? Find(*scene) : nullptr;
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            const Id node = network && site ? FindTrailFinish(*scene, from, *last) : 0;
            if (!node)
                return 0;
            const auto& position = network->GetNodes().at(node).Position;
            const glm::vec2 at(static_cast<f32>(position.X / 100.0), static_cast<f32>(position.Z / 100.0));
            *station = { at.x, Construction::ReadGroundHeight(*scene, *site, at).value_or(0.0f), at.y };
            return node;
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
            command.Flags = Construction::IsSmoothTrail(*it) ? kSmoothTrail : 0u;
            command.Count = static_cast<u32>(it->Shape.Points.Num());
            const auto name = Names::Of(*scene, *it);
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
                const auto knots = Construction::TraceTrail(row).Knots;
                for (i32 i = 1; i < knots.Num(); ++i)
                {
                    const glm::dvec2 start(knots[i - 1].Position);
                    const auto span = glm::dvec2(knots[i].Position) - start;
                    const auto t = std::clamp(glm::dot(p - start, span) / glm::dot(span, span), 0.0, 1.0);
                    const f64 distance = glm::length(p - start - t * span);
                    const f64 radius = std::lerp(static_cast<f64>(knots[i - 1].HalfWidth), static_cast<f64>(knots[i].HalfWidth), t);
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
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetFit", reinterpret_cast<const void*>(&GetFit));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetFinish", reinterpret_cast<const void*>(&GetFinish));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetSketch", reinterpret_cast<const void*>(&ReadSketch));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetAt", reinterpret_cast<const void*>(&TrailAt));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetSnap", reinterpret_cast<const void*>(&GetSnap));
        registry.AddScriptBinding("Kestrel.InternalCalls::Trail_GetNames", reinterpret_cast<const void*>(&GetTrailNames));
#endif
    }
} // namespace Kestrel::PisteNetwork
