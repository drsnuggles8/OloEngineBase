#include "OloEnginePCH.h"

#include "Kestrel/Signs/SignLayout.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Signs/SignEdits.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Kestrel::Signs
{
    using namespace OloEngine;
    namespace Net = PisteNetwork;

    namespace
    {
        constexpr f64 kPi = std::numbers::pi;

        // Metres a marker or a post keeps from what it must not stand in.
        constexpr f64 kMarkerLiftGap = 0.5;
        constexpr f64 kMarkerBuildingGap = 0.5;
        constexpr f64 kPostGap = 1.5;
        constexpr f64 kPostToMarker = 1.5;
        constexpr f64 kPostToPost = 4.0;
        // How deep inside a run's edge each may stand: the trees are cleared there, and
        // skiers keep to the middle nine tenths (GuestCrowd).
        constexpr f64 kMarkerDepth = kMarkerInset + 0.25;
        constexpr f64 kPostDepth = 0.4;
        constexpr f64 kPostSearch = 40.0;
        // A lift's lane goes on past its stations: the queue below, the way off above.
        constexpr f64 kQueueLane = 20.0;
        constexpr f64 kUnloadLane = 12.0;

        constexpr f64 kFirstMarker = 15.0;
        constexpr f64 kLastMarker = 5.0;    // metres before the run's end
        constexpr f64 kHeadingReach = 20.0; // a board points at the run this far on
        constexpr f64 kApproachReach = 10.0;
        constexpr f64 kRopeFirst = 8.0;
        constexpr f64 kRopeLast = 40.0;
        constexpr f64 kRopeStep = 2.0;
        // Food and the way out are signed this far, unless they lie uphill.
        constexpr f64 kBuildingReach = 250.0;
        constexpr f64 kBuildingClimb = 10.0;

        // Largest key a run shows as its number (a laboratory network numbers from 200000).
        constexpr u64 kLargestNumber = 999;
        constexpr std::array<f32, kMaxBoards> kBoardHeights{ 2.34f, 2.10f, 1.86f, 1.62f, 1.38f };

        constexpr std::array<std::string_view, 2> kFood{ "kestrel.building.restaurant", "kestrel.building.hut" };
        constexpr std::array<std::string_view, 1> kWayOut{ "kestrel.building.parking" };

        glm::dvec2 Metres(Net::Point point)
        {
            return glm::dvec2(point.X, point.Z) * 0.01;
        }

        f64 Cross(glm::dvec2 a, glm::dvec2 b)
        {
            return a.x * b.y - a.y * b.x;
        }

        std::optional<glm::dvec2> Unit(glm::dvec2 v)
        {
            const f64 length = glm::length(v);
            if (!(length > 1e-6))
                return {};
            return v / length;
        }

        // A signpost is its node's, a marker its run's: how many spacings down, and which side.
        constexpr u64 kPostId = 1ull << 63;
        u64 MarkerId(u64 piste, u64 step, bool right)
        {
            return ((piste << 17 | step << 1 | (right ? 1u : 0u)) + 1) & ~kPostId;
        }

        // A small, fixed number for one thing on one sign.
        u64 Scatter(u64 value)
        {
            value += 0x9E3779B97F4A7C15ull;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }
        // -1 to 1.
        f32 Wobble(u64 value)
        {
            return static_cast<f32>(Scatter(value) % 2001) * 0.001f - 1.0f;
        }

        f32 YawOfX(glm::dvec2 towards)
        {
            return static_cast<f32>(std::atan2(-towards.y, towards.x));
        }
        f32 YawOfZ(glm::dvec2 towards)
        {
            return static_cast<f32>(std::atan2(towards.x, towards.y));
        }

        // The nearest point of a segment, as a share of its length.
        f64 Along(glm::dvec2 p, glm::dvec2 a, glm::dvec2 b)
        {
            const glm::dvec2 span = b - a;
            const f64 squared = glm::dot(span, span);
            return squared > 1e-12 ? std::clamp(glm::dot(p - a, span) / squared, 0.0, 1.0) : 0.0;
        }

        // ── What is on the ground ───────────────────────────────────────────

        struct Way // one corridor, metres
        {
            Net::Id Segment = 0;
            std::vector<glm::dvec2> Points;
            std::vector<f64> Half;
            glm::dvec2 Min{ 0.0 };
            glm::dvec2 Max{ 0.0 };
            bool Closed = false;
        };

        struct Lane
        {
            glm::dvec2 From{ 0.0 };
            glm::dvec2 To{ 0.0 };
            f64 Half = 0.0;
        };

        struct Box
        {
            glm::dvec2 Min{ 0.0 };
            glm::dvec2 Max{ 0.0 };
        };

        f64 Outside(glm::dvec2 p, glm::dvec2 min, glm::dvec2 max)
        {
            return glm::length(glm::max(glm::max(min - p, p - max), glm::dvec2(0.0)));
        }

        struct Plan
        {
            std::map<Net::Id, Way> Ways;
            std::set<Net::Id> ClosedLifts; // their segments
            std::vector<Lane> Lanes;
            std::vector<Box> Buildings;

            // Metres to the nearest run's edge: negative inside one.
            [[nodiscard]] f64 ToRuns(glm::dvec2 p, bool openOnly = false) const
            {
                f64 best = std::numeric_limits<f64>::max();
                for (const auto& [id, way] : Ways)
                {
                    if ((openOnly && way.Closed) || Outside(p, way.Min, way.Max) > std::max(best, 0.0))
                        continue;
                    for (sizet i = 1; i < way.Points.size(); ++i)
                    {
                        const f64 t = Along(p, way.Points[i - 1], way.Points[i]);
                        const f64 distance = glm::length(p - glm::mix(way.Points[i - 1], way.Points[i], t));
                        best = std::min(best, distance - std::lerp(way.Half[i - 1], way.Half[i], t));
                    }
                }
                return best;
            }

            [[nodiscard]] f64 ToLifts(glm::dvec2 p) const
            {
                f64 best = std::numeric_limits<f64>::max();
                for (const Lane& lane : Lanes)
                    best = std::min(best, glm::length(p - glm::mix(lane.From, lane.To, Along(p, lane.From, lane.To))) - lane.Half);
                return best;
            }

            [[nodiscard]] f64 ToBuildings(glm::dvec2 p) const
            {
                f64 best = std::numeric_limits<f64>::max();
                for (const Box& box : Buildings)
                    best = std::min(best, Outside(p, box.Min, box.Max));
                return best;
            }
        };

        // ── A named run from its start to its end ───────────────────────────

        struct Station
        {
            glm::dvec2 Position{ 0.0 };
            glm::dvec2 Direction{ 0.0, 1.0 };
            f64 Half = 0.0;
            Net::Id Segment = 0;
        };

        struct Run
        {
            u64 Piste = 0;
            u32 Number = 0;
            Style Colour = Style::Blue;
            std::string Name;
            std::vector<glm::dvec2> Points;
            std::vector<f64> Half;
            std::vector<f64> Distance;
            std::vector<Net::Id> Segment;         // of the stretch that ends at the point
            std::map<Net::Id, f64> SegmentStarts; // distance from the run's start

            [[nodiscard]] f64 Length() const
            {
                return Distance.empty() ? 0.0 : Distance.back();
            }

            [[nodiscard]] Station At(f64 distance) const
            {
                const auto it = std::ranges::lower_bound(Distance, distance);
                const sizet next = std::clamp<sizet>(static_cast<sizet>(it - Distance.begin()), 1, Distance.size() - 1);
                const f64 span = Distance[next] - Distance[next - 1];
                const f64 t = span > 1e-9 ? std::clamp((distance - Distance[next - 1]) / span, 0.0, 1.0) : 0.0;
                Station out;
                out.Position = glm::mix(Points[next - 1], Points[next], t);
                out.Direction = Unit(Points[next] - Points[next - 1]).value_or(glm::dvec2(0.0, 1.0));
                out.Half = std::lerp(Half[next - 1], Half[next], t);
                out.Segment = Segment[next];
                return out;
            }
        };

        Style StyleOf(const ContentDatabase& content, std::string_view rating)
        {
            const auto* rule = content.Find(rating);
            const auto color = rule && std::string_view(rule->Type) == Content::kPisteRule ? rule->GetVec4("Color") : std::nullopt;
            if (!color)
                return Style::Blue;
            // The painted boards come in three colours: a region's own grades take the nearest.
            if (std::max({ color->r, color->g, color->b }) < 0.25)
                return Style::Black;
            return color->r > color->b ? Style::Red : Style::Blue;
        }

        class Builder
        {
          public:
            Builder(const Scene& scene, const KestrelConstructionComponent& site, const Net::Network& network, const ContentDatabase& content,
                    std::span<const Edit> edits)
                : m_Scene(scene), m_Site(site), m_Network(network), m_Content(content), m_Edits(edits)
            {
            }

            // Why a sign may not stand at a point. Survey first.
            [[nodiscard]] std::string_view Obstacle(glm::dvec2 p, bool post) const
            {
                if (m_Plan.ToRuns(p) < -(post ? kPostDepth : kMarkerDepth))
                    return "People ski there. Put the sign at the run's edge.";
                if (m_Plan.ToLifts(p) < (post ? kPostGap : kMarkerLiftGap))
                    return "Keep the sign out of the lift's lane.";
                if (m_Plan.ToBuildings(p) < (post ? kPostGap : kMarkerBuildingGap))
                    return "A building is in the way.";
                return {};
            }

            [[nodiscard]] bool Build(Layout& out)
            {
                Survey();
                ReadRuns();
                return Construction::WithDrawnHeights(m_Scene, m_Site, [&](const Construction::GroundHeightQuery& ground)
                                                      {
                                                          m_Ground = &ground;
                                                          PlacePosts(out);
                                                          PlaceMarkers(out);
                                                          PlaceRopes(out);
                                                          m_Ground = nullptr; })
                    .Accepted;
            }

            void Survey()
            {
                const auto availability = Net::MakeAvailabilitySnapshot(m_Scene, m_Network);
                const auto shut = PisteHours::ShutNow(m_Scene, m_Network, availability);
                for (const auto& [id, corridor] : m_Network.GetCorridors())
                {
                    if (corridor.Samples.Num() < 2)
                        continue;
                    Way way;
                    way.Segment = id;
                    way.Closed = availability(Net::ElementKind::Segment, id).State != Net::Availability::Open || shut.contains(id);
                    way.Min = glm::dvec2(std::numeric_limits<f64>::max());
                    way.Max = glm::dvec2(std::numeric_limits<f64>::lowest());
                    for (const auto& sample : corridor.Samples)
                    {
                        const auto p = Metres(sample.Position);
                        const f64 half = sample.Width * 0.005;
                        way.Points.push_back(p);
                        way.Half.push_back(half);
                        way.Min = glm::min(way.Min, p - half);
                        way.Max = glm::max(way.Max, p + half);
                    }
                    m_Plan.Ways.emplace(id, std::move(way));
                }
                for (const auto& [id, segment] : m_Network.GetGraph().Segments)
                {
                    if (segment.Kind == Net::SegmentKind::Lift && availability(Net::ElementKind::Segment, id).State != Net::Availability::Open)
                        m_Plan.ClosedLifts.insert(id);
                }
                for (const auto& record : m_Site.Records)
                {
                    if (!record.Present)
                        continue;
                    if (record.Kind == Construction::Kind::Lift && record.Shape.Points.Num() >= 2)
                    {
                        const glm::dvec2 bottom(record.Shape.Points[0]);
                        const glm::dvec2 top(record.Shape.Points.Last());
                        const auto up = Unit(top - bottom).value_or(glm::dvec2(0.0, 1.0));
                        m_Plan.Lanes.push_back({ bottom - up * kQueueLane, top + up * kUnloadLane, static_cast<f64>(record.Shape.HalfWidth) });
                    }
                    else if (record.Kind == Construction::Kind::Building)
                    {
                        const glm::dvec2 centre(record.Center.x, record.Center.z);
                        // The box round a turned one.
                        const f64 c = std::abs(std::cos(record.TargetHeight)), s = std::abs(std::sin(record.TargetHeight));
                        const glm::dvec2 half = glm::dvec2(c * record.Size.x + s * record.Size.z, s * record.Size.x + c * record.Size.z) * 0.5;
                        m_Plan.Buildings.push_back({ centre - half, centre + half });
                    }
                }
            }

          private:
            const Scene& m_Scene;
            const KestrelConstructionComponent& m_Site;
            const Net::Network& m_Network;
            const ContentDatabase& m_Content;
            std::span<const Edit> m_Edits;
            const Construction::GroundHeightQuery* m_Ground = nullptr;
            Plan m_Plan;
            std::vector<Run> m_Runs;                               // by key
            std::map<Net::Id, std::vector<sizet>> m_RunsOfSegment; // indices into m_Runs
            // Where the game puts the posts: the other signs keep clear of these, so moving one
            // sign never moves another.
            std::vector<glm::dvec2> m_PostHomes;

            // An undone lift keeps its nodes and segment in the graph for redo.
            [[nodiscard]] bool Exists(u64 object) const
            {
                return object == 0 || Construction::QueryAvailability(m_Scene, object).has_value();
            }

            [[nodiscard]] std::optional<glm::vec3> OnGround(glm::dvec2 p) const
            {
                const glm::vec2 at(p);
                const auto height = (*m_Ground)(at);
                if (!height)
                    return {};
                return glm::vec3(at.x, *height, at.y);
            }

            // Where a sign of construction `object` stands that the game put at `home`: there,
            // where the player moved it, or nowhere.
            [[nodiscard]] std::optional<glm::vec3> Edited(u64 sign, u64 object, glm::vec3 home) const
            {
                const auto edit = std::ranges::lower_bound(m_Edits, sign, {}, &Edit::Sign);
                if (edit == m_Edits.end() || edit->Sign != sign)
                    return home;
                if (edit->Object != object)
                    return home; // the run is gone, and another one has its ID
                const glm::dvec2 known = glm::dvec2(edit->HomeX, edit->HomeZ) * 0.01;
                if (glm::length(known - glm::dvec2(home.x, home.z)) > 0.05)
                    return home; // the run changed under it
                if (edit->Removed)
                    return {};
                const glm::dvec2 chosen = glm::dvec2(edit->X, edit->Z) * 0.01;
                if (!Obstacle(chosen, (sign & kPostId) != 0).empty())
                    return home; // something was built there since
                return OnGround(chosen).value_or(home);
            }

            void ReadRuns()
            {
                const auto& pistes = m_Network.GetPistes();
                const bool byKey = pistes.empty() || pistes.rbegin()->first <= kLargestNumber;
                u32 rank = 0;
                for (const auto& [key, piste] : pistes)
                {
                    ++rank;
                    Run run;
                    run.Piste = key;
                    // Runs are numbered in the order they were built, and keep their number
                    // when another is removed.
                    run.Number = byKey ? static_cast<u32>(key) : rank;
                    run.Colour = StyleOf(m_Content, piste.Advertised.ToView());
                    run.Name = Names::Of(m_Scene, piste);
                    for (const Net::Id segment : piste.Segments)
                    {
                        const auto it = m_Plan.Ways.find(segment);
                        if (it == m_Plan.Ways.end())
                            continue;
                        const Way& way = it->second;
                        run.SegmentStarts.emplace(segment, run.Length());
                        for (sizet i = run.Points.empty() ? 0 : 1; i < way.Points.size(); ++i)
                        {
                            const f64 step = run.Points.empty() ? 0.0 : glm::length(way.Points[i] - run.Points.back());
                            run.Distance.push_back(run.Length() + step);
                            run.Points.push_back(way.Points[i]);
                            run.Half.push_back(way.Half[i]);
                            run.Segment.push_back(segment);
                        }
                    }
                    if (run.Points.size() < 2 || !(run.Length() > 0.0))
                        continue;
                    for (const auto& [segment, start] : run.SegmentStarts)
                        m_RunsOfSegment[segment].push_back(m_Runs.size());
                    m_Runs.push_back(std::move(run));
                }
            }

            // ── Signposts ───────────────────────────────────────────────────

            struct Onward
            {
                sizet Run = 0;
                glm::dvec2 Heading{ 0.0, 1.0 };
            };

            [[nodiscard]] glm::dvec2 HeadingFrom(const Way& way, glm::dvec2 from) const
            {
                // The point kHeadingReach on, along this corridor.
                f64 left = kHeadingReach;
                for (sizet i = 1; i < way.Points.size(); ++i)
                {
                    const f64 step = glm::length(way.Points[i] - way.Points[i - 1]);
                    if (step >= left && step > 1e-9)
                        return Unit(glm::mix(way.Points[i - 1], way.Points[i], left / step) - from).value_or(glm::dvec2(0.0, 1.0));
                    left -= step;
                }
                return Unit(way.Points.back() - from).value_or(glm::dvec2(0.0, 1.0));
            }

            [[nodiscard]] glm::dvec2 HeadingInto(const Way& way) const
            {
                f64 left = kApproachReach;
                for (sizet i = way.Points.size() - 1; i > 0; --i)
                {
                    const f64 step = glm::length(way.Points[i] - way.Points[i - 1]);
                    if (step >= left && step > 1e-9)
                        return Unit(way.Points.back() - glm::mix(way.Points[i], way.Points[i - 1], left / step)).value_or(glm::dvec2(0.0, 1.0));
                    left -= step;
                }
                return Unit(way.Points.back() - way.Points.front()).value_or(glm::dvec2(0.0, 1.0));
            }

            struct LiftAhead
            {
                Net::Id Segment = 0; // the lift
                Net::Id First = 0;   // the corridor to take towards it, 0 when it starts here
            };

            // The nearest lift by skiing time: the one that starts here, else over the open
            // runs. A closed lift only when no open one can be reached.
            [[nodiscard]] std::optional<LiftAhead> NearestLift(Net::Id from) const
            {
                const auto& graph = m_Network.GetGraph();
                using Candidate = std::pair<u64, Net::Id>;
                std::priority_queue<Candidate, std::vector<Candidate>, std::greater<>> open;
                std::map<Net::Id, std::pair<u64, Net::Id>> reached{ { from, { 0, 0 } } }; // time, first corridor
                open.emplace(0, from);
                std::optional<LiftAhead> closed;
                while (!open.empty())
                {
                    const auto [time, node] = open.top();
                    open.pop();
                    const auto known = reached.at(node);
                    if (known.first < time)
                        continue;
                    for (const Net::Id id : graph.Nodes.at(node).Outgoing)
                    {
                        const auto& segment = graph.Segments.at(id);
                        if (segment.Kind != Net::SegmentKind::Lift || !Exists(segment.ConstructionObject))
                            continue;
                        const LiftAhead lift{ id, known.second };
                        if (!m_Plan.ClosedLifts.contains(id))
                            return lift;
                        if (!closed)
                            closed = lift;
                    }
                    for (const Net::Id id : graph.Nodes.at(node).Outgoing)
                    {
                        const auto& segment = graph.Segments.at(id);
                        const auto way = m_Plan.Ways.find(id);
                        if (segment.Kind != Net::SegmentKind::Ski || way == m_Plan.Ways.end() || way->second.Closed)
                            continue;
                        const u64 arrival = time + segment.TravelSeconds;
                        const auto it = reached.find(segment.To);
                        if (it != reached.end() && it->second.first <= arrival)
                            continue;
                        reached.insert_or_assign(segment.To, std::pair{ arrival, known.second ? known.second : id });
                        open.emplace(arrival, segment.To);
                    }
                }
                return closed;
            }

            [[nodiscard]] const Construction::Record* NearestBuilding(std::span<const std::string_view> definitions, glm::vec3 from) const
            {
                const Construction::Record* best = nullptr;
                f64 nearest = kBuildingReach;
                for (const auto& record : m_Site.Records)
                {
                    if (!record.Present || !record.EverOpened || record.Kind != Construction::Kind::Building ||
                        std::ranges::find(definitions, record.Definition.ToView()) == definitions.end())
                        continue;
                    const f64 distance = glm::length(glm::dvec2(record.Center.x, record.Center.z) - glm::dvec2(from.x, from.z));
                    if (distance >= nearest || record.Center.y - 0.5 * record.Size.y > from.y + kBuildingClimb)
                        continue;
                    nearest = distance;
                    best = &record;
                }
                return best;
            }

            [[nodiscard]] std::optional<glm::vec3> FindPostSite(glm::dvec2 node, glm::dvec2 ahead) const
            {
                constexpr i32 kDirections = 24;
                std::optional<glm::vec3> best;
                f64 lowest = std::numeric_limits<f64>::max();
                for (f64 radius = 2.0; radius <= kPostSearch && radius < lowest; radius += 1.0)
                {
                    for (i32 i = 0; i < kDirections; ++i)
                    {
                        const f64 angle = 2.0 * kPi * i / kDirections;
                        const glm::dvec2 direction(std::cos(angle), std::sin(angle));
                        const glm::dvec2 p = node + radius * direction;
                        const f64 clear = m_Plan.ToRuns(p);
                        // Near, ahead of whoever comes, and not among the trees beside the run.
                        const f64 cost = radius + 3.0 * (1.0 - glm::dot(direction, ahead)) + 3.0 * std::max(0.0, clear);
                        if (cost >= lowest || clear < -kPostDepth || m_Plan.ToLifts(p) < kPostGap || m_Plan.ToBuildings(p) < kPostGap)
                            continue;
                        const bool crowded = std::ranges::any_of(m_PostHomes, [&](glm::dvec2 other)
                                                                 { return glm::length(other - p) < kPostToPost; });
                        if (crowded)
                            continue;
                        if (const auto site = OnGround(p))
                        {
                            lowest = cost;
                            best = site;
                        }
                    }
                }
                return best;
            }

            // The direction a board is hung in: where it leads, but never so nearly along the
            // reader's own way that its edge is all they see.
            [[nodiscard]] static f32 BoardYaw(glm::dvec2 heading, glm::dvec2 approach, glm::dvec2 toNode, u64 seed)
            {
                f64 angle = std::atan2(Cross(approach, heading), glm::dot(approach, heading));
                constexpr f64 least = kLeastFaceRadians;
                const bool ahead = std::abs(angle) < least;
                const bool back = std::abs(angle) > kPi - least;
                if (ahead || back)
                {
                    // Straight on has no side of its own: lean over the snow, not the trees.
                    const f64 off = ahead ? std::abs(angle) : kPi - std::abs(angle);
                    const f64 side = off > 0.035 ? angle : Cross(approach, toNode);
                    angle = std::copysign(ahead ? least : kPi - least, side);
                }
                angle += kBoardJitterRadians * Wobble(seed);
                const glm::dvec2 shown(approach.x * std::cos(angle) - approach.y * std::sin(angle),
                                       approach.x * std::sin(angle) + approach.y * std::cos(angle));
                return YawOfX(shown);
            }

            void PlacePosts(Layout& out)
            {
                const auto& graph = m_Network.GetGraph();
                for (const auto& [id, node] : m_Network.GetNodes())
                {
                    if (!Exists(node.ConstructionObject))
                        continue;
                    const glm::dvec2 centre = Metres(node.Position);
                    std::vector<Onward> onward;
                    std::set<sizet> leaving;
                    std::set<sizet> arriving;
                    glm::dvec2 in(0.0);
                    glm::dvec2 up(0.0); // the way riders arrive by a lift
                    glm::dvec2 on(0.0);
                    for (const Net::Id segment : graph.Nodes.at(id).Outgoing)
                    {
                        const auto way = m_Plan.Ways.find(segment);
                        if (way == m_Plan.Ways.end())
                            continue;
                        const auto heading = HeadingFrom(way->second, centre);
                        on += heading;
                        if (const auto runs = m_RunsOfSegment.find(segment); runs != m_RunsOfSegment.end())
                        {
                            for (const sizet run : runs->second)
                            {
                                if (leaving.insert(run).second)
                                    onward.push_back({ run, heading });
                            }
                        }
                    }
                    for (const Net::Id segment : graph.Nodes.at(id).Incoming)
                    {
                        const auto way = m_Plan.Ways.find(segment);
                        if (way == m_Plan.Ways.end())
                        {
                            const auto& link = graph.Segments.at(segment);
                            if (link.Kind == Net::SegmentKind::Lift && Exists(link.ConstructionObject))
                                up += Unit(centre - Metres(m_Network.GetNodes().at(link.From).Position)).value_or(glm::dvec2(0.0));
                            continue;
                        }
                        in += HeadingInto(way->second);
                        if (const auto runs = m_RunsOfSegment.find(segment); runs != m_RunsOfSegment.end())
                            arriving.insert(runs->second.begin(), runs->second.end());
                    }
                    std::set<sizet> meeting = leaving;
                    meeting.insert(arriving.begin(), arriving.end());
                    const bool station = node.Kind == Net::NodeKind::LiftStation;
                    const bool starts = std::ranges::any_of(leaving, [&](sizet run)
                                                            { return !arriving.contains(run); });
                    if (meeting.empty() || (!station && !starts && meeting.size() < 2))
                        continue; // only a bend of one run

                    const glm::dvec2 approach = Unit(in).value_or(Unit(up).value_or(Unit(on).value_or(glm::dvec2(0.0, 1.0))));
                    const auto home = FindPostSite(centre, approach);
                    if (home)
                        m_PostHomes.emplace_back(home->x, home->z);
                    const auto place = home ? Edited(kPostId | id, node.ConstructionObject, *home) : std::nullopt;
                    if (!place)
                        continue;
                    const glm::dvec2 post(place->x, place->z);

                    Signpost sign;
                    sign.Id = kPostId | id;
                    sign.Object = node.ConstructionObject;
                    sign.Position = *place;
                    sign.Yaw = static_cast<f32>(kPi) * Wobble(id);
                    sign.Node = id;
                    sign.Approach = glm::vec2(approach);
                    const auto add = [&](Board board, glm::dvec2 heading)
                    {
                        if (sign.Boards.Num() >= static_cast<i32>(kMaxBoards))
                            return;
                        board.Heading = glm::vec2(heading);
                        board.Height = kBoardHeights[static_cast<sizet>(sign.Boards.Num())];
                        board.Yaw = BoardYaw(heading, approach, centre - post, Scatter(id) ^ static_cast<u64>(sign.Boards.Num()));
                        sign.Boards.Add(std::move(board));
                    };

                    std::ranges::sort(onward, {}, [&](const Onward& row)
                                      { return m_Runs[row.Run].Number; });
                    for (const Onward& row : onward)
                    {
                        const Run& run = m_Runs[row.Run];
                        Board board;
                        board.To = Board::Leads::Run;
                        board.Colour = run.Colour;
                        board.Target = run.Piste;
                        board.Number = run.Number;
                        board.Text = FString(run.Name);
                        add(std::move(board), row.Heading);
                    }
                    if (const auto lift = NearestLift(id))
                    {
                        const auto& segment = graph.Segments.at(lift->Segment);
                        Board board;
                        board.To = Board::Leads::Lift;
                        board.Target = lift->Segment;
                        // As its panel and its station name it.
                        const std::string name = Names::Of(m_Scene, segment.ConstructionObject);
                        board.Text = FString(!name.empty() ? name : std::format("Lift {}", lift->Segment));
                        add(std::move(board), lift->First ? HeadingFrom(m_Plan.Ways.at(lift->First), centre) : Unit(centre - post).value_or(approach));
                    }
                    for (const auto kinds : { std::span<const std::string_view>(kFood), std::span<const std::string_view>(kWayOut) })
                    {
                        const auto* building = NearestBuilding(kinds, *place);
                        const auto* definition = building ? m_Content.Find(building->Definition.ToView()) : nullptr;
                        if (!definition)
                            continue;
                        Board board;
                        board.To = Board::Leads::Building;
                        board.Target = building->Id;
                        board.Text = FString(Names::Of(m_Scene, *building));
                        add(std::move(board), Unit(glm::dvec2(building->Center.x, building->Center.z) - post).value_or(approach));
                    }
                    if (!sign.Boards.IsEmpty())
                        out.Posts.Add(std::move(sign));
                }
            }

            // ── Markers ─────────────────────────────────────────────────────

            void PlaceMarkers(Layout& out) const
            {
                constexpr std::array<f64, 5> kNudges{ 0.0, 3.0, -3.0, 6.0, -6.0 };
                std::unordered_set<Net::Id> marked; // a stretch two runs share is the first one's
                for (const Run& run : m_Runs)
                {
                    const f64 length = run.Length();
                    const f64 first = std::min(kFirstMarker, 0.5 * length);
                    u64 step = 0;
                    for (f64 distance = first; distance <= std::max(first, length - kLastMarker); distance += kMarkerSpacing, ++step)
                    {
                        for (const f64 side : { -1.0, 1.0 })
                        {
                            for (const f64 nudge : kNudges)
                            {
                                const Station at = run.At(std::clamp(distance + nudge, 0.0, length));
                                if (marked.contains(at.Segment))
                                    continue;
                                const glm::dvec2 across(-at.Direction.y, at.Direction.x);
                                const glm::dvec2 p = at.Position + across * (side * std::max(0.0, at.Half - kMarkerInset));
                                if (m_Plan.ToRuns(p) < -kMarkerDepth || m_Plan.ToLifts(p) < kMarkerLiftGap || m_Plan.ToBuildings(p) < kMarkerBuildingGap)
                                    continue;
                                const bool beside = std::ranges::any_of(m_PostHomes, [&](glm::dvec2 post)
                                                                        { return glm::length(post - p) < kPostToMarker; });
                                const auto home = beside ? std::nullopt : OnGround(p);
                                if (!home)
                                    continue;
                                const u64 sign = MarkerId(run.Piste, step, side > 0.0);
                                const u64 object = m_Network.GetGraph().Segments.at(at.Segment).ConstructionObject;
                                // One disc faces uphill, the other down.
                                if (const auto place = Edited(sign, object, *home))
                                    out.Markers.Add({ sign, object, *place, YawOfZ(-at.Direction), run.Piste, run.Number, run.Colour, FString(run.Name) });
                                break;
                            }
                        }
                    }
                    for (const auto& [segment, start] : run.SegmentStarts)
                        marked.insert(segment);
                }
            }

            // ── Closed runs ─────────────────────────────────────────────────

            // The rope hangs where open snow ends: at a run's start, where an open run comes in
            // and where a lift lets its riders off. The closed stretches behind it need none.
            [[nodiscard]] bool OpenSnowAt(Net::Id node) const
            {
                const auto& graph = m_Network.GetGraph();
                bool ski = false;
                for (const Net::Id id : graph.Nodes.at(node).Incoming)
                {
                    if (const auto it = m_Plan.Ways.find(id); it != m_Plan.Ways.end())
                    {
                        ski = true;
                        if (!it->second.Closed)
                            return true;
                        continue;
                    }
                    const auto& link = graph.Segments.at(id);
                    if (link.Kind == Net::SegmentKind::Lift && Exists(link.ConstructionObject))
                        return true;
                }
                return !ski;
            }

            // Hangs a rope across a closed stretch, as near its start as there is room beside
            // the open run it leaves. False when there is room nowhere along it.
            bool HangRope(Net::Id id, const Way& way, Layout& out) const
            {
                Run stretch;
                for (sizet i = 0; i < way.Points.size(); ++i)
                {
                    stretch.Distance.push_back(i == 0 ? 0.0 : stretch.Distance.back() + glm::length(way.Points[i] - way.Points[i - 1]));
                    stretch.Segment.push_back(id);
                }
                stretch.Points = way.Points;
                stretch.Half = way.Half;
                const f64 length = stretch.Length();
                TArray<RopePiece> best;
                for (f64 distance = std::min(kRopeFirst, 0.5 * length); distance <= length; distance += kRopeStep)
                {
                    if (distance > kRopeLast && !best.IsEmpty())
                        break; // part of a rope here rather than a whole one far down
                    const Station at = stretch.At(distance);
                    const glm::dvec2 across(-at.Direction.y, at.Direction.x); // the model's +X
                    const i32 count = std::max(1, static_cast<i32>(std::lround(2.0 * at.Half / kRopeSpan)));
                    TArray<RopePiece> pieces;
                    for (i32 i = 0; i < count; ++i)
                    {
                        const glm::dvec2 p = at.Position + across * ((i - 0.5 * (count - 1)) * kRopeSpan);
                        // Never across an open run, a lift's lane or a building.
                        if (m_Plan.ToRuns(p, /*openOnly=*/true) < 0.5 * kRopeSpan || m_Plan.ToLifts(p) < 0.5 * kRopeSpan || m_Plan.ToBuildings(p) < 0.5 * kRopeSpan)
                            continue;
                        const auto left = OnGround(p - across * (0.5 * kRopeSpan));
                        const auto right = OnGround(p + across * (0.5 * kRopeSpan));
                        if (left && right)
                            pieces.Add({ 0.5f * (*left + *right), YawOfZ(-at.Direction), (right->y - left->y) / static_cast<f32>(kRopeSpan), id, false });
                    }
                    const bool whole = pieces.Num() == count;
                    if (pieces.Num() > best.Num())
                        best = std::move(pieces);
                    if (whole)
                        break;
                }
                if (best.IsEmpty())
                    return false;
                best[best.Num() / 2].WithBoard = true;
                out.Ropes.Append(best);
                return true;
            }

            void PlaceRopes(Layout& out) const
            {
                const auto& graph = m_Network.GetGraph();
                std::vector<Net::Id> next;
                for (const auto& [id, way] : m_Plan.Ways)
                {
                    if (way.Closed && m_RunsOfSegment.contains(id) && OpenSnowAt(graph.Segments.at(id).From))
                        next.push_back(id);
                }
                std::set<Net::Id> seen;
                while (!next.empty())
                {
                    const Net::Id id = next.back();
                    next.pop_back();
                    if (!seen.insert(id).second || HangRope(id, m_Plan.Ways.at(id), out))
                        continue;
                    // No room for it on this stretch: people can go on to the closed ones behind
                    // it, so each of those gets one.
                    for (const Net::Id onward : graph.Nodes.at(graph.Segments.at(id).To).Outgoing)
                    {
                        const auto it = m_Plan.Ways.find(onward);
                        if (it != m_Plan.Ways.end() && it->second.Closed && m_RunsOfSegment.contains(onward))
                            next.push_back(onward);
                    }
                }
            }
        };
    } // namespace

    u64 Layout::Fingerprint() const
    {
        CanonicalHasher hash;
        const auto place = [&](const glm::vec3& position, f32 yaw)
        {
            hash.WriteF32(position.x);
            hash.WriteF32(position.y);
            hash.WriteF32(position.z);
            hash.WriteF32(yaw);
        };
        hash.WriteU64(static_cast<u64>(Markers.Num()));
        for (const Marker& marker : Markers)
        {
            place(marker.Position, marker.Yaw);
            hash.WriteU64(marker.Piste);
            hash.WriteU32(marker.Number);
            hash.WriteString(marker.Name.ToView());
            hash.WriteU8(static_cast<u8>(marker.Colour));
        }
        hash.WriteU64(static_cast<u64>(Posts.Num()));
        for (const Signpost& post : Posts)
        {
            place(post.Position, post.Yaw);
            hash.WriteU64(post.Node);
            hash.WriteU64(static_cast<u64>(post.Boards.Num()));
            for (const Board& board : post.Boards)
            {
                hash.WriteU8(static_cast<u8>(board.To));
                hash.WriteU8(static_cast<u8>(board.Colour));
                hash.WriteU64(board.Target);
                hash.WriteU32(board.Number);
                hash.WriteString(board.Text.ToView());
                hash.WriteF32(board.Yaw);
                hash.WriteF32(board.Height);
            }
        }
        hash.WriteU64(static_cast<u64>(Ropes.Num()));
        for (const RopePiece& rope : Ropes)
        {
            place(rope.Position, rope.Yaw);
            hash.WriteF32(rope.Slope);
            hash.WriteU64(rope.Segment);
            hash.WriteBool(rope.WithBoard);
        }
        return hash.Finish();
    }

    static bool BuildEdited(const Scene& scene, std::span<const Edit> edits, Layout& out)
    {
        out = {};
        const auto* network = Net::Find(scene);
        const auto* site = Construction::Find(scene);
        const auto content = Content::ForScene(scene);
        if (!network || !site || !content || network->GetCorridors().empty())
            return true; // no runs, no signs
        if (Builder(scene, *site, *network, *content, edits).Build(out))
            return true;
        out = {};
        return false;
    }

    bool BuildLayout(const Scene& scene, Layout& out)
    {
        return BuildEdited(scene, EditsOf(scene), out);
    }

    std::optional<Home> HomeOf(const Scene& scene, u64 sign)
    {
        Layout untouched;
        if (sign == 0 || !BuildEdited(scene, {}, untouched))
            return {};
        if (const auto post = std::ranges::find(untouched.Posts, sign, &Signpost::Id); post != untouched.Posts.end())
            return Home{ post->Position, post->Object };
        if (const auto marker = std::ranges::find(untouched.Markers, sign, &Marker::Id); marker != untouched.Markers.end())
            return Home{ marker->Position, marker->Object };
        return {};
    }

    std::string_view CheckEdit(const Scene& scene, u64 sign, std::optional<glm::dvec2> to)
    {
        const auto home = HomeOf(scene, sign);
        if (!home)
            return "This sign is gone. Point at another one.";
        if (!to)
            return {};
        if (glm::length(*to - glm::dvec2(home->Position.x, home->Position.z)) > kMoveReach)
            return "Keep the sign within 30 m of its place.";
        const auto* site = Construction::Find(scene);
        const auto* network = Net::Find(scene);
        const auto content = Content::ForScene(scene);
        if (!site || !network || !content || !Construction::ReadGroundHeight(scene, *site, glm::vec2(*to)))
            return "There is no ground there.";
        Builder builder(scene, *site, *network, *content, {});
        builder.Survey();
        return builder.Obstacle(*to, (sign & kPostId) != 0);
    }

    u64 SourceKey(const Scene& scene)
    {
        CanonicalHasher hash;
        hash.WriteU64(Net::RevisionOf(scene));
        const auto* site = Construction::Find(scene);
        hash.WriteU64(site ? site->Revision : 0);
        // A run that opens or closes for snow changes no construction record (#2169).
        hash.WriteU64(Snow::RunCoverKey(scene));
        hash.WriteU64(PisteHours::KeyAt(scene, Clock::Now(scene))); // nor one that opens or closes by its hours (#2294)
        hash.WriteU64(site ? Construction::ReadHeightFingerprint(scene, *site) : 0);
        hash.WriteU64(EditRevision(scene));
        hash.WriteU64(Names::Revision(scene));
        const auto content = Content::ForScene(scene);
        hash.WriteU64(content ? content->GetFingerprint().Value : 0);
        return hash.Finish();
    }
} // namespace Kestrel::Signs
