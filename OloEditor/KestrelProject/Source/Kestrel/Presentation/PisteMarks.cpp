#include "OloEnginePCH.h"

#include "Kestrel/Presentation/PisteMarks.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace Kestrel::PisteMarks
{
    using namespace OloEngine;

    namespace
    {
        // Where one detail gives way to the next, in metres from the camera.
        constexpr f32 kNearFrom = 350.0f;
        constexpr f32 kNearTo = 600.0f;
        constexpr f32 kFarFrom = 1300.0f;
        constexpr f32 kFarTo = 2200.0f;
        // A piste is drawn at least this wide on each side of its middle, or a 12 m run is three
        // pixels across from the other side of the valley.
        constexpr std::array<f32, kDetails> kLeastHalfWidth{ 0.0f, 5.0f, 9.0f };
        // The lines at a station stop this much before the run's own width would end them.
        constexpr f32 kStationSpare = 1.5f;
        // How far from a band a station still opens its lines, in metres: half as far again as the widest detail.
        constexpr f32 kStationReach = 1.5f * (kLeastHalfWidth.back() + kStationSpare);
        // Images made in one frame: a new resort's pistes appear over a few frames instead of in a hitch.
        constexpr i32 kImagesPerFrame = 2;
        // Under a tool's drawing (TrailTool.cs), over everything else on the ground.
        constexpr std::array<u8, kDetails> kOrder{ 1, 2, 3 };

        f32 Smooth(f32 from, f32 to, f32 x)
        {
            const f32 t = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        struct Grade
        {
            glm::vec3 Color{ 0.5f };
            u32 Difficulty = 1;
        };

        // The advertised grade: what the signs say (#2186). Its place among the grades of its own
        // convention, not its raw rank, so a convention that counts from 10 still has an easiest one.
        Grade GradeOf(const ContentDatabase& content, std::string_view advertised)
        {
            Grade grade;
            const auto* rule = content.Find(advertised);
            if (!rule || rule->Type.ToView() != Content::kPisteRule)
                return grade;
            if (const auto color = rule->GetVec4("Color"))
                grade.Color = glm::clamp(glm::vec3(*color), glm::vec3(0.0f), glm::vec3(1.0f));
            const auto rank = rule->GetInteger("Rank").value_or(0);
            const auto convention = rule->GetString("Convention");
            std::vector<i64> easier;
            for (const auto* other : content.GetDefinitions(Content::kPisteRule))
            {
                const auto r = other->GetInteger("Rank").value_or(0);
                if (other->GetString("Convention") == convention && r < rank && std::ranges::find(easier, r) == easier.end())
                    easier.push_back(r);
            }
            grade.Difficulty = std::min<u32>(3u, static_cast<u32>(easier.size()) + 1u);
            return grade;
        }

        struct Box
        {
            glm::vec2 Min{ std::numeric_limits<f32>::max() };
            glm::vec2 Max{ std::numeric_limits<f32>::lowest() };
        };

        Box BoundsOf(const Band& band)
        {
            Box box;
            for (const GroundBandPoint& point : band.Line)
            {
                // As wide as the widest detail draws it.
                const f32 half = std::max(point.HalfWidth, kLeastHalfWidth.back());
                box.Min = glm::min(box.Min, point.Position - half);
                box.Max = glm::max(box.Max, point.Position + half);
            }
            return box;
        }

        TArray<GroundBandPoint> Widened(const TArray<GroundBandPoint>& line, u32 detail)
        {
            TArray<GroundBandPoint> out = line;
            for (GroundBandPoint& point : out)
                point.HalfWidth = std::max(point.HalfWidth, kLeastHalfWidth[detail]);
            return out;
        }

        void Write(CanonicalHasher& hash, const Band& band)
        {
            hash.WriteU64(band.Segment);
            for (const GroundBandPoint& point : band.Line)
            {
                hash.WriteF32(point.Position.x);
                hash.WriteF32(point.Position.y);
                hash.WriteF32(point.HalfWidth);
            }
        }

        // Lines dye the snow. A dye only darkens, so on the green ground of a new game's November it is lost: where
        // little snow lies, a run is painted over the ground like the tool's drawing. On snow the paint would be pale.
        GroundMarkBlend BlendOf(const Band& band)
        {
            return band.Open || band.OnSnow ? GroundMarkBlend::Dye : GroundMarkBlend::Paint;
        }

        // Whether snow covers a run's ground at its thinnest place.
        bool IsCovered(const Snow::Operation& operation)
        {
            constexpr i32 kCoveredMm = 100;
            return operation.Kind == Snow::Service::Piste && operation.SnowMm >= kCoveredMm;
        }

        bool LiesOnSnow(const Snow::Field* field, u64 constructionObject)
        {
            return field && std::ranges::any_of(field->Operations, [&](const Snow::Operation& operation)
                                                { return operation.Id == constructionObject && IsCovered(operation); });
        }

        // Everything this band's images depend on, its neighbours' ground included.
        u64 KeyOf(const TArray<Band>& bands, i32 index)
        {
            const Band& band = bands[index];
            CanonicalHasher hash;
            Write(hash, band);
            hash.WriteF32(band.Start);
            hash.WriteF32(band.Low);
            hash.WriteF32(band.High);
            for (i32 c = 0; c < 3; ++c)
                hash.WriteF32(band.Color[c]);
            hash.WriteU32(band.Difficulty);
            hash.WriteBool(band.Open);
            hash.WriteBool(band.OnSnow);
            for (const glm::vec2 station : band.Stations)
            {
                hash.WriteF32(station.x);
                hash.WriteF32(station.y);
            }
            for (const i32 other : band.Neighbours)
            {
                hash.WriteBool(other < index);
                Write(hash, bands[other]);
            }
            return hash.Finish();
        }

        u64 SourceOf(const Scene& scene)
        {
            CanonicalHasher hash;
            const auto* site = Construction::Find(scene);
            hash.WriteU64(PisteNetwork::RevisionOf(scene));
            hash.WriteU64(site ? site->Revision : 0);
            // A run that opens or closes for snow changes no construction record (#2169).
            hash.WriteU64(Snow::RunCoverKey(scene));
            if (const auto* field = Snow::Find(scene))
            {
                for (const auto& operation : field->Operations)
                    hash.WriteBool(IsCovered(operation));
            }
            const auto content = Content::ForScene(scene);
            hash.WriteU64(content ? content->GetFingerprint().Value : 0);
            return hash.Finish();
        }

        void Remove(Scene& scene, const World::Marks& marks)
        {
            for (const UUID id : marks.Ids)
            {
                if (auto mark = scene.TryGetEntityWithUUID(id))
                    scene.DestroyEntity(*mark);
            }
        }

        std::optional<glm::vec3> CameraPosition(const Scene& scene)
        {
            const Entity camera = scene.GetPrimaryCameraEntity();
            if (!camera)
                return {};
            const glm::vec3 at(scene.GetWorldTransform(static_cast<entt::entity>(camera))[3]);
            if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
                return {};
            return scene.RebasedToAbsolute(at);
        }

        f32 DistanceTo(const Band& band, const glm::vec3& camera)
        {
            const f32 height = std::clamp(camera.y, band.Low, band.High);
            f32 least = std::numeric_limits<f32>::max();
            // Every fourth point: 20 m is little against the 250 m a detail takes to fade.
            for (i32 i = 0, last = band.Line.Num() - 1; i <= last; i = i < last ? std::min(i + 4, last) : last + 1)
                least = std::min(least, glm::distance(camera, glm::vec3(band.Line[i].Position.x, height, band.Line[i].Position.y)));
            return least;
        }
    } // namespace

    TArray<Band> BuildBands(const Scene& scene)
    {
        TArray<Band> bands;
        const auto* network = PisteNetwork::Find(scene);
        const auto content = Content::ForScene(scene);
        if (!network || !content)
            return bands;
        const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
        std::unordered_set<PisteNetwork::Id> marked;
        std::set<PisteNetwork::Id> stations; // where a run begins or ends
        for (const auto& [key, piste] : network->GetPistes())
        {
            for (const bool last : { false, true })
            {
                const auto segment = piste.Segments.IsEmpty() ? network->GetGraph().Segments.end()
                                                              : network->GetGraph().Segments.find(last ? piste.Segments.Last() : piste.Segments[0]);
                if (segment == network->GetGraph().Segments.end())
                    continue;
                const auto end = network->GetNodes().find(last ? segment->second.To : segment->second.From);
                if (end != network->GetNodes().end() && end->second.Kind == PisteNetwork::NodeKind::LiftStation)
                    stations.insert(end->first);
            }
            const Grade grade = GradeOf(*content, std::string_view(piste.Advertised));
            f32 along = 0.0f;
            for (const PisteNetwork::Id segment : piste.Segments)
            {
                const auto corridor = network->GetCorridors().find(segment);
                if (corridor == network->GetCorridors().end() || corridor->second.Samples.Num() < 2)
                    continue;
                Band band;
                band.Segment = segment;
                band.Start = along;
                band.Low = std::numeric_limits<f32>::max();
                band.High = std::numeric_limits<f32>::lowest();
                band.Color = grade.Color;
                band.Difficulty = grade.Difficulty;
                band.Open = availability(PisteNetwork::ElementKind::Segment, segment).State == PisteNetwork::Availability::Open;
                band.OnSnow = LiesOnSnow(Snow::Find(scene), corridor->second.Edge.ConstructionObject);
                for (const auto& sample : corridor->second.Samples)
                {
                    const GroundBandPoint point{ { static_cast<f32>(sample.Position.X) * 0.01f, static_cast<f32>(sample.Position.Z) * 0.01f },
                                                 static_cast<f32>(sample.Width) * 0.005f };
                    if (!band.Line.IsEmpty())
                        along += glm::distance(point.Position, band.Line.Last().Position);
                    band.Line.Add(point);
                    const f32 height = static_cast<f32>(sample.Height) * 0.01f;
                    band.Low = std::min(band.Low, height);
                    band.High = std::max(band.High, height);
                }
                if (marked.insert(segment).second)
                    bands.Add(std::move(band));
            }
        }
        TArray<Box> boxes;
        boxes.Reserve(bands.Num());
        for (const Band& band : bands)
            boxes.Add(BoundsOf(band));
        for (const PisteNetwork::Id station : stations)
        {
            const auto& at = network->GetNodes().at(station).Position;
            const glm::vec2 place(static_cast<f32>(at.X) * 0.01f, static_cast<f32>(at.Z) * 0.01f);
            for (i32 i = 0; i < bands.Num(); ++i)
            {
                // Not the ground alone: a line reaches back from the station by as much again.
                const glm::vec2 reach = 0.5f * (boxes[i].Max - boxes[i].Min);
                if (glm::all(glm::lessThanEqual(glm::abs(place - boxes[i].Min - reach), reach + kStationReach)))
                    bands[i].Stations.Add(place);
            }
        }
        for (i32 i = 0, count = bands.Num(); i < count; ++i)
        {
            for (i32 j = i + 1; j < count; ++j)
            {
                if (glm::all(glm::lessThan(boxes[i].Min, boxes[j].Max)) && glm::all(glm::lessThan(boxes[j].Min, boxes[i].Max)))
                {
                    bands[i].Neighbours.Add(j);
                    bands[j].Neighbours.Add(i);
                }
            }
        }
        return bands;
    }

    std::array<f32, kDetails> Strengths(f32 distance)
    {
        const f32 close = 1.0f - Smooth(kNearFrom, kNearTo, distance), distant = Smooth(kFarFrom, kFarTo, distance);
        return { close, 1.0f - close - distant, distant };
    }

    GroundBandStyle StyleOf(const Band& band, u32 detail)
    {
        GroundBandStyle style;
        // Snow that a machine or skis have pressed: darker and bluer than what fell beside it.
        constexpr glm::vec4 kPrepared{ 0.55f, 0.68f, 0.86f, 0.42f };
        constexpr glm::vec4 kSeam{ 0.45f, 0.56f, 0.72f, 0.42f };
        const f32 lines = band.Open ? 1.0f : 0.75f;
        switch (detail)
        {
            case 0:
                style.Edge = glm::vec4(band.Color, 0.85f * lines);
                style.EdgeWidth = 0.5f;
                style.Texel = 0.25f;
                style.CentreFill = 0.8f;
                style.FillFalloff = 3.0f;
                break;
            case 1:
                style.Edge = glm::vec4(band.Color, 0.9f * lines);
                style.EdgeWidth = 1.6f;
                style.Texel = 0.5f;
                style.CentreFill = 0.85f;
                style.FillFalloff = 4.0f;
                break;
            default:
                style.Edge = glm::vec4(band.Color, 0.95f * lines);
                style.EdgeWidth = 4.5f;
                style.Texel = 1.25f;
                style.CentreFill = 0.75f;
                style.FillFalloff = 7.0f;
                break;
        }
        if (!band.Open)
        {
            // Closed: broken lines round the snow as it lies.
            style.EdgeDash = std::max(5.0f, style.EdgeWidth * 7.0f);
            style.EdgeGap = std::max(4.0f, style.EdgeWidth * 5.0f);
        }
        else if (detail < 2)
        {
            style.Fill = kPrepared;
            // The passes that prepared it.
            style.Lane = kSeam;
            style.LaneWidth = 4.4f;
            style.LaneSeam = detail == 0 ? 0.4f : 0.7f;
        }
        else
        {
            style.Fill = glm::vec4(band.Color, 0.42f);
            f32 width = 0.0f;
            for (const GroundBandPoint& point : band.Line)
                width += 2.0f * std::max(point.HalfWidth, kLeastHalfWidth[detail]);
            width /= static_cast<f32>(std::max(band.Line.Num(), 1));
            style.Arrow = glm::vec4(band.Color, 0.9f);
            style.ArrowCount = band.Difficulty;
            style.ArrowSpacing = 160.0f;
            style.ArrowSize = std::clamp(0.7f * width, 11.0f, 26.0f);
            style.ArrowStroke = 0.24f * style.ArrowSize;
        }
        return style;
    }

    GroundMarkImage Bake(const TArray<Band>& bands, i32 index, u32 detail)
    {
        const Band& band = bands[index];
        const auto view = [](const TArray<GroundBandPoint>& line)
        { return std::span<const GroundBandPoint>(line.GetData(), static_cast<sizet>(line.Num())); };
        const TArray<GroundBandPoint> own = Widened(band.Line, detail);
        std::vector<TArray<GroundBandPoint>> lines;
        lines.reserve(static_cast<sizet>(band.Neighbours.Num()));
        std::vector<GroundBandNeighbour> neighbours;
        for (const i32 other : band.Neighbours)
        {
            lines.push_back(Widened(bands[other].Line, detail));
            neighbours.push_back({ view(lines.back()), other < index });
        }
        const GroundBandStyle style = StyleOf(band, detail);
        std::vector<GroundBandOpening> openings;
        for (const glm::vec2 station : band.Stations)
        {
            // As wide as the run is there, so that its round end has no line at all.
            f32 half = 0.0f, nearest = std::numeric_limits<f32>::max();
            for (const GroundBandPoint& point : own)
            {
                if (const f32 distance = glm::distance(point.Position, station); distance < nearest)
                {
                    nearest = distance;
                    half = point.HalfWidth;
                }
            }
            openings.push_back({ station, half + kStationSpare });
        }
        return BakeGroundBand(view(own), neighbours, style, BlendOf(band), band.Start, openings);
    }

    void Present(Scene& scene, World& world, bool draw)
    {
        OLO_PERF_SCOPE_AUTO("Kestrel.PisteMarks");
        if (const u64 source = SourceOf(scene); !world.Built || source != world.Source)
        {
            world.Bands = BuildBands(scene);
            world.Source = source;
            world.Built = true;
            std::unordered_set<u64> present;
            for (i32 i = 0; i < world.Bands.Num(); ++i)
            {
                const u64 segment = world.Bands[i].Segment, key = KeyOf(world.Bands, i);
                present.insert(segment);
                auto& marks = world.BySegment[segment];
                if (marks.Key == key)
                    continue;
                marks.Key = key;
                for (auto& image : marks.Images)
                    image = image == World::Image::None || image == World::Image::Failed ? World::Image::None : World::Image::Stale;
            }
            for (auto it = world.BySegment.begin(); it != world.BySegment.end();)
            {
                if (present.contains(it->first))
                {
                    ++it;
                    continue;
                }
                Remove(scene, it->second);
                it = world.BySegment.erase(it);
            }
        }
        if (!draw || world.Bands.IsEmpty())
            return;

        // Marks fade by their own distance, so one long view shows all three details at once.
        const auto camera = CameraPosition(scene);
        struct Missing
        {
            f32 Distance;
            i32 Band;
            u32 Detail;
            f32 Opacity;
        };
        TArray<Missing> missing;
        for (i32 i = 0; i < world.Bands.Num(); ++i)
        {
            const Band& band = world.Bands[i];
            auto& marks = world.BySegment.at(band.Segment);
            const f32 distance = camera ? DistanceTo(band, *camera) : 0.0f;
            const auto strengths = Strengths(distance);
            for (u32 detail = 0; detail < kDetails; ++detail)
            {
                const f32 opacity = strengths[detail] > 0.01f ? strengths[detail] : 0.0f;
                auto& image = marks.Images[detail];
                if (opacity > 0.0f && (image == World::Image::None || image == World::Image::Stale))
                    missing.Add({ distance, i, detail, opacity });
                if (image == World::Image::None || image == World::Image::Failed ||
                    (std::abs(opacity - marks.Opacity[detail]) < 0.004f && (opacity > 0.0f) == (marks.Opacity[detail] > 0.0f)))
                    continue;
                marks.Opacity[detail] = opacity;
                // Gone with its entity: made again when it is next wanted.
                if (!SetGroundMarkOpacity(scene, marks.Ids[detail], opacity))
                    image = World::Image::None;
            }
        }
        const i32 now = std::min(missing.Num(), kImagesPerFrame);
        std::partial_sort(missing.begin(), missing.begin() + now, missing.end(), [](const Missing& a, const Missing& b)
                          { return a.Distance < b.Distance; });
        const glm::vec3 origin = scene.AbsoluteToRebased(glm::vec3(0.0f));
        for (i32 i = 0; i < now; ++i)
        {
            const Missing& next = missing[i];
            const Band& band = world.Bands[next.Band];
            auto& marks = world.BySegment.at(band.Segment);
            const GroundMarkImage image = Bake(world.Bands, next.Band, next.Detail);
            std::string reason = "its line cannot be drawn";
            const auto texture = image.IsEmpty() ? Ref<Texture2D>{} : CreateGroundMarkTexture(image, reason);
            auto placement = PlacementOf(image, band.Low, band.High, BlendOf(band), kOrder[next.Detail]);
            placement.Centre += origin;
            placement.Opacity = next.Opacity;
            marks.Opacity[next.Detail] = next.Opacity;
            marks.Images[next.Detail] =
                texture && SetGroundMark(scene, marks.Ids[next.Detail], texture, placement) ? World::Image::Drawn : World::Image::Failed;
            if (marks.Images[next.Detail] == World::Image::Failed)
                OLO_CORE_ERROR("[Kestrel] The piste stretch {} is not marked on the snow: {}", band.Segment, reason);
        }
    }
} // namespace Kestrel::PisteMarks
