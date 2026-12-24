#include "OloEnginePCH.h"
#include "OloEngine/Terrain/GroundMark.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/ParallelFor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string_view>

namespace OloEngine
{
    namespace
    {
        constexpr std::string_view kMarkTag = "Ground Mark";

        glm::vec2 Across(glm::vec2 v)
        {
            return { -v.y, v.x };
        }

        // How much of a texel lies on the positive side of an edge `metres` away.
        f32 Cover(f32 metres, f32 texel)
        {
            return std::clamp(0.5f + metres / texel, 0.0f, 1.0f);
        }

        f32 SmoothStep(f32 from, f32 to, f32 x)
        {
            const f32 t = to > from ? std::clamp((x - from) / (to - from), 0.0f, 1.0f) : (x >= to ? 1.0f : 0.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        struct Nearest
        {
            f32 Edge = std::numeric_limits<f32>::max(); // signed metres to the band's edge, negative inside
            f32 Along = 0.0f;                           // metres along the centre line
            f32 Side = 0.0f;                            // signed metres from the centre line
            f32 Aside = 0.0f;                           // metres from the centre line carried on straight past its ends
        };

        struct Piece
        {
            glm::vec2 From, Delta;
            f32 Length, InverseSquare, FromWidth, WidthDelta, Start;
            bool First = false, Last = false; // of the whole line
        };

        bool Valid(std::span<const GroundBandPoint> line)
        {
            return line.size() >= 2 && std::ranges::all_of(line, [](const GroundBandPoint& point)
                                                           { return Math::IsFinite(point.Position) && std::isfinite(point.HalfWidth) && point.HalfWidth > 0.0f; });
        }

        TArray<Piece> PiecesOf(std::span<const GroundBandPoint> line, f32 start)
        {
            TArray<Piece> pieces;
            pieces.Reserve(static_cast<i32>(line.size()));
            for (sizet i = 1; i < line.size(); ++i)
            {
                const glm::vec2 delta = line[i].Position - line[i - 1].Position;
                const f32 length = glm::length(delta);
                pieces.Add({ line[i - 1].Position, delta, length, length > 0.0f ? 1.0f / (length * length) : 0.0f, line[i - 1].HalfWidth,
                             line[i].HalfWidth - line[i - 1].HalfWidth, start, i == 1, i + 1 == line.size() });
                start += length;
            }
            return pieces;
        }

        Nearest Measure(const TArray<Piece>& pieces, glm::vec2 point)
        {
            Nearest best;
            for (const Piece& piece : pieces)
            {
                const glm::vec2 offset = point - piece.From;
                const f32 along = glm::dot(offset, piece.Delta) * piece.InverseSquare;
                const f32 t = std::clamp(along, 0.0f, 1.0f);
                const glm::vec2 out = offset - t * piece.Delta;
                const f32 distance = glm::length(out);
                const f32 edge = distance - (piece.FromWidth + t * piece.WidthDelta);
                if (edge < best.Edge)
                {
                    const bool past = (along < 0.0f && piece.First) || (along > 1.0f && piece.Last);
                    best = { edge, piece.Start + t * piece.Length, glm::dot(out, Across(piece.Delta)) < 0.0f ? -distance : distance,
                             past ? glm::length(offset - along * piece.Delta) : distance };
                }
            }
            return best;
        }

        // How fast the distance to a line's edge can change from one metre to the next: 1, and more
        // where the band widens.
        f32 Steepness(const TArray<Piece>& pieces)
        {
            f32 most = 0.0f;
            for (const Piece& piece : pieces)
                most = std::max(most, piece.Length > 0.0f ? std::abs(piece.WidthDelta) / piece.Length : 0.0f);
            return 1.0f + most;
        }

        // The pieces that can be the nearest one anywhere within `radius` of `centre`, and the least
        // distance to the edge there. A long line costs a tile only the two or three pieces beside it.
        f32 Gather(const TArray<Piece>& pieces, f32 steepness, glm::vec2 centre, f32 radius, TArray<Piece>& found)
        {
            found.Reset();
            TArray<f32> edges;
            edges.Reserve(pieces.Num());
            f32 least = std::numeric_limits<f32>::max();
            for (const Piece& piece : pieces)
            {
                const glm::vec2 offset = centre - piece.From;
                const f32 t = std::clamp(glm::dot(offset, piece.Delta) * piece.InverseSquare, 0.0f, 1.0f);
                edges.Add(glm::length(offset - t * piece.Delta) - (piece.FromWidth + t * piece.WidthDelta));
                least = std::min(least, edges.Last());
            }
            const f32 slack = steepness * radius;
            for (i32 i = 0; i < pieces.Num(); ++i)
            {
                if (edges[i] <= least + 2.0f * slack)
                    found.Add(pieces[i]);
            }
            return least - slack;
        }

        // Colour over colour, both with their own coverage.
        struct Paint
        {
            glm::vec3 Color{ 0.0f };
            f32 Alpha = 0.0f;

            void Over(const glm::vec4& color, f32 share)
            {
                const f32 alpha = std::clamp(color.a * share, 0.0f, 1.0f);
                const f32 total = alpha + Alpha * (1.0f - alpha);
                if (total > 0.0f)
                    Color = (glm::vec3(color) * alpha + Color * (Alpha * (1.0f - alpha))) / total;
                Alpha = total;
            }
        };

        // Linear [0, 1] to an sRGB byte: the images are uploaded as sRGB. A table, because a band has
        // hundreds of thousands of texels.
        u8 ToSrgb(f32 linear)
        {
            constexpr i32 kSteps = 4096;
            static const auto s_Table = []
            {
                std::array<u8, kSteps + 1> table{};
                for (i32 i = 0; i <= kSteps; ++i)
                {
                    const f32 x = static_cast<f32>(i) / static_cast<f32>(kSteps);
                    const f32 encoded = x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
                    table[static_cast<sizet>(i)] = static_cast<u8>(std::lround(encoded * 255.0f));
                }
                return table;
            }();
            return s_Table[static_cast<sizet>(std::lround(std::clamp(linear, 0.0f, 1.0f) * static_cast<f32>(kSteps)))];
        }

        void Store(u8* texel, const Paint& paint, f32 cover, GroundMarkBlend blend)
        {
            const f32 alpha = std::clamp(paint.Alpha * cover, 0.0f, 1.0f);
            // A dye is blended premultiplied: ground * (1 - alpha) + ground * color * alpha.
            const glm::vec3 color = blend == GroundMarkBlend::Dye ? paint.Color * alpha : paint.Color;
            for (i32 c = 0; c < 3; ++c)
                texel[c] = ToSrgb(color[c]);
            texel[3] = static_cast<u8>(std::lround(alpha * 255.0f));
        }

        bool Finite(const GroundBandStyle& style)
        {
            return Math::IsFinite(style.Fill) && Math::IsFinite(style.Edge) && Math::IsFinite(style.Lane) && Math::IsFinite(style.Arrow) &&
                   std::isfinite(style.CentreFill) && std::isfinite(style.FillFalloff) && std::isfinite(style.EdgeWidth) &&
                   std::isfinite(style.EdgeDash) && std::isfinite(style.EdgeGap) && std::isfinite(style.LaneWidth) &&
                   std::isfinite(style.LaneSeam) && std::isfinite(style.ArrowSpacing) && std::isfinite(style.ArrowSize) &&
                   std::isfinite(style.ArrowStroke) && std::isfinite(style.Texel) && style.Texel > 0.0f;
        }

        bool IsMark(const Scene& scene, Entity entity)
        {
            return scene.IsRuntimeOwned(entity) && entity.HasComponent<GroundMarkDraw>() && entity.HasComponent<DecalComponent>();
        }
    } // namespace

    GroundMarkImage BakeGroundBand(std::span<const GroundBandPoint> line, std::span<const GroundBandNeighbour> neighbours,
                                   const GroundBandStyle& style, GroundMarkBlend blend, f32 start, std::span<const GroundBandOpening> openings)
    {
        GroundMarkImage image;
        if (!Valid(line) || !Finite(style) || !std::isfinite(start) ||
            !std::ranges::all_of(neighbours, [](const GroundBandNeighbour& other)
                                 { return Valid(other.Line); }) ||
            !std::ranges::all_of(openings, [](const GroundBandOpening& opening)
                                 { return Math::IsFinite(opening.Position) && std::isfinite(opening.Radius); }))
            return image;

        // The rectangle around the band, turned along it so a slanted band does not pay for its box.
        const glm::vec2 chord = line.back().Position - line.front().Position;
        const f32 reach = glm::length(chord);
        image.Axis = reach > 1.0e-3f ? chord / reach : glm::vec2(1.0f, 0.0f);
        const glm::vec2 across = Across(image.Axis);
        glm::vec2 low(std::numeric_limits<f32>::max()), high(std::numeric_limits<f32>::lowest());
        for (const GroundBandPoint& point : line)
        {
            const glm::vec2 at(glm::dot(point.Position, image.Axis), glm::dot(point.Position, across));
            low = glm::min(low, at - point.HalfWidth);
            high = glm::max(high, at + point.HalfWidth);
        }
        // Two uncovered texels all round: the image's border never shows.
        const glm::vec2 extent = high - low;
        const auto most = static_cast<f32>(kGroundMarkMaxSide - 8);
        const f32 texel = std::max({ style.Texel, extent.x / most, extent.y / most,
                                     std::sqrt(extent.x * extent.y / static_cast<f32>(kGroundMarkMaxTexels)) });
        const auto width = static_cast<u32>(std::ceil(extent.x / texel)) + 4u;
        const auto height = static_cast<u32>(std::ceil(extent.y / texel)) + 4u;
        image.Size = glm::vec2(static_cast<f32>(width), static_cast<f32>(height)) * texel;
        const glm::vec2 middle = (low + high) * 0.5f;
        image.Centre = image.Axis * middle.x + across * middle.y;

        const TArray<Piece> own = PiecesOf(line, start);
        TArray<TArray<Piece>> others;
        for (const GroundBandNeighbour& other : neighbours)
            others.Add(PiecesOf(other.Line, 0.0f));

        image.Pixels.Width = width;
        image.Pixels.Height = height;
        image.Pixels.Rgba.Init(0, static_cast<i32>(width * height * 4));
        const glm::vec2 corner = image.Centre - 0.5f * (image.Axis * image.Size.x + across * image.Size.y);
        const f32 ownSteepness = Steepness(own);
        TArray<f32> steepness;
        for (const TArray<Piece>& other : others)
            steepness.Add(Steepness(other));

        const auto shade = [&](u8* out, glm::vec2 at, const TArray<Piece>& nearOwn, const TArray<TArray<Piece>>& nearOthers)
        {
            const Nearest here = Measure(nearOwn, at);
            f32 cover = Cover(-here.Edge, texel);
            // The outline of this band and its neighbours together.
            f32 outline = here.Edge;
            // The passes run on from one piece of a line to the next, so near a join the nearest centre line
            // counts, whoever it belongs to: a pass measured from this piece alone would turn back round its end.
            f32 pass = here.Aside;
            bool shared = false;
            for (i32 i = 0; i < nearOthers.Num() && cover > 0.0f; ++i)
            {
                if (nearOthers[i].IsEmpty())
                    continue;
                const Nearest there = Measure(nearOthers[i], at);
                const f32 edge = there.Edge;
                outline = std::min(outline, edge);
                if (edge < 0.0f)
                {
                    pass = std::min(shared ? pass : std::abs(here.Side), std::abs(there.Side));
                    shared = true;
                }
                if (neighbours[static_cast<sizet>(i)].OwnsSharedGround)
                    cover *= Cover(edge, texel);
            }
            if (cover <= 0.0f)
                return;
            const f32 inside = -outline;

            Paint paint;
            paint.Over(style.Fill, 1.0f - (1.0f - style.CentreFill) * SmoothStep(0.0f, style.FillFalloff, inside));
            const f32 aside = std::abs(here.Side);
            if (style.LaneWidth > 0.0f)
            {
                const f32 lane = pass / style.LaneWidth;
                const f32 seam = std::abs(lane - std::round(lane)) * style.LaneWidth;
                if (static_cast<i32>(lane) % 2 == 1)
                    paint.Over(style.Lane, 0.4f);
                if (lane > 0.5f)
                    paint.Over(style.Lane, Cover(style.LaneSeam * 0.5f - seam, texel));
            }
            if (style.ArrowSpacing > 0.0f && style.ArrowSize > 0.0f && aside < style.ArrowSize * 0.5f)
            {
                // An arrow head is two strokes that fall back by 0.8 metres a metre to the side.
                constexpr f32 kSlope = 0.8f;
                const f32 group = here.Along - (std::floor(here.Along / style.ArrowSpacing) + 0.5f) * style.ArrowSpacing;
                f32 nearest = std::numeric_limits<f32>::max();
                for (u32 i = 0; i < style.ArrowCount; ++i)
                {
                    const f32 tip = (static_cast<f32>(i) - 0.5f * (static_cast<f32>(style.ArrowCount) - 1.0f)) * style.ArrowSize * 0.55f;
                    nearest = std::min(nearest, std::abs(group - tip + kSlope * aside) / std::sqrt(1.0f + kSlope * kSlope));
                }
                paint.Over(style.Arrow, Cover(style.ArrowStroke * 0.5f - nearest, texel));
            }
            if (style.EdgeWidth > 0.0f)
            {
                f32 share = Cover(style.EdgeWidth - inside, texel);
                if (style.EdgeGap > 0.0f && style.EdgeDash > 0.0f)
                {
                    const f32 period = style.EdgeDash + style.EdgeGap;
                    const f32 phase = here.Along - std::floor(here.Along / period) * period;
                    share *= Cover(style.EdgeDash * 0.5f - std::abs(phase - style.EdgeDash * 0.5f), texel);
                }
                for (const GroundBandOpening& opening : openings)
                    share *= opening.Radius > 0.0f ? SmoothStep(opening.Radius, 1.5f * opening.Radius, glm::distance(at, opening.Position)) : 1.0f;
                paint.Over(style.Edge, share);
            }
            Store(out, paint, cover, blend);
        };

        constexpr u32 kTile = 16;
        const f32 radius = 0.7072f * static_cast<f32>(kTile) * texel;
        ParallelFor("GroundBand", static_cast<i32>((height + kTile - 1) / kTile), 1, [&](i32 tileRow)
                    {
            TArray<Piece> nearOwn;
            TArray<TArray<Piece>> nearOthers;
            nearOthers.SetNum(others.Num());
            const u32 top = static_cast<u32>(tileRow) * kTile, bottom = std::min(top + kTile, height);
            for (u32 left = 0; left < width; left += kTile)
            {
                const auto place = [&](f32 x, f32 y)
                { return corner + image.Axis * (x * texel) + across * (y * texel); };
                constexpr f32 kMiddle = 0.5f * static_cast<f32>(kTile);
                const glm::vec2 centre = place(static_cast<f32>(left) + kMiddle, static_cast<f32>(top) + kMiddle);
                if (Gather(own, ownSteepness, centre, radius, nearOwn) > texel)
                    continue;
                for (i32 i = 0; i < others.Num(); ++i)
                {
                    // A neighbour that stays outside this tile shapes nothing in it.
                    if (Gather(others[i], steepness[i], centre, radius, nearOthers[i]) > texel)
                        nearOthers[i].Reset();
                }
                for (u32 y = top; y < bottom; ++y)
                {
                    for (u32 x = left, end = std::min(left + kTile, width); x < end; ++x)
                        shade(&image.Pixels.Rgba[static_cast<i32>((y * width + x) * 4)],
                              place(static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f), nearOwn, nearOthers);
                }
            } });
        return image;
    }

    GroundMarkImage BakeGroundDisc(const GroundDiscStyle& style, GroundMarkBlend blend, u32 side)
    {
        GroundMarkImage image;
        if (side < 8 || side > kGroundMarkMaxSide || !Math::IsFinite(style.Fill) || !Math::IsFinite(style.Rim) || !std::isfinite(style.RimWidth))
            return image;
        const f32 texel = 2.0f / static_cast<f32>(side - 4);
        image.Size = glm::vec2(static_cast<f32>(side) * texel);
        image.Pixels.Width = image.Pixels.Height = side;
        image.Pixels.Rgba.Init(0, static_cast<i32>(side * side * 4));
        const f32 half = static_cast<f32>(side) * 0.5f;
        for (u32 y = 0; y < side; ++y)
        {
            for (u32 x = 0; x < side; ++x)
            {
                const f32 inside = 1.0f - glm::length((glm::vec2(static_cast<f32>(x), static_cast<f32>(y)) + 0.5f - half) * texel);
                const f32 cover = Cover(inside, texel);
                if (cover <= 0.0f)
                    continue;
                Paint paint;
                paint.Over(style.Fill, 1.0f);
                paint.Over(style.Rim, Cover(style.RimWidth - inside, texel));
                Store(&image.Pixels.Rgba[static_cast<i32>((y * side + x) * 4)], paint, cover, blend);
            }
        }
        return image;
    }

    Ref<Texture2D> CreateGroundMarkTexture(const GroundMarkImage& image, std::string& reason)
    {
        return CreateTerrainOverlayTexture(image.Pixels, reason);
    }

    bool GroundMarkPlacement::IsValid() const
    {
        return Math::IsFinite(Centre) && Math::IsFinite(Axis) && Math::IsFinite(Size) && std::isfinite(Opacity) &&
               glm::length(Axis) > 1.0e-3f && glm::all(glm::greaterThan(Size, glm::vec3(0.0f)));
    }

    GroundMarkPlacement PlacementOf(const GroundMarkImage& image, f32 low, f32 high, GroundMarkBlend blend, u8 order)
    {
        // The heights are the centre line's: across a slope of 45 degrees the edges lie half the
        // width higher and lower.
        const f32 room = 12.0f + std::min(0.5f * std::min(image.Size.x, image.Size.y), 100.0f);
        GroundMarkPlacement placement;
        placement.Centre = { image.Centre.x, (low + high) * 0.5f, image.Centre.y };
        placement.Axis = image.Axis;
        placement.Size = { image.Size.x, high - low + 2.0f * room, image.Size.y };
        placement.Blend = blend;
        placement.Order = order;
        return placement;
    }

    bool SetGroundMark(Scene& scene, UUID id, const Ref<Texture2D>& texture, const GroundMarkPlacement& placement)
    {
        if (static_cast<u64>(id) == 0 || !placement.IsValid())
        {
            OLO_CORE_ERROR("SetGroundMark: the mark has no ID or an invalid placement");
            return false;
        }
        Entity mark;
        if (const auto existing = scene.TryGetEntityWithUUID(id))
        {
            if (!IsMark(scene, *existing))
            {
                OLO_CORE_ERROR("SetGroundMark: entity {} is not a ground mark", static_cast<u64>(id));
                return false;
            }
            mark = *existing;
        }
        else
        {
            if (!texture)
            {
                OLO_CORE_ERROR("SetGroundMark: a new mark needs a texture");
                return false;
            }
            mark = scene.CreateEntityWithUUID(id, std::string(kMarkTag));
            scene.MarkRuntimeOwned(mark);
            auto& decal = mark.AddComponent<DecalComponent>();
            decal.m_FadeDistance = 0.0f;
            // Everything that faces up at all, steep slopes included; not walls.
            decal.m_NormalAngleThreshold = TerrainOverlayPresentation{}.NormalThreshold;
            decal.m_Mode = DecalMode::Albedo;
            decal.m_Transparent = true;
            mark.AddComponent<GroundMarkDraw>();
        }
        auto& transform = mark.GetComponent<TransformComponent>();
        transform.Translation = placement.Centre;
        // A turn about +Y by a takes local X to (cos a, -sin a) on the X/Z plane.
        const glm::vec2 axis = glm::normalize(placement.Axis);
        transform.SetRotationEuler({ 0.0f, std::atan2(-axis.y, axis.x), 0.0f });
        auto& decal = mark.GetComponent<DecalComponent>();
        if (texture)
            decal.m_AlbedoTexture = texture;
        decal.m_Size = placement.Size;
        mark.GetComponent<GroundMarkDraw>() = { placement.Blend, placement.Order };
        return SetGroundMarkOpacity(scene, id, placement.Opacity);
    }

    bool SetGroundMarkOpacity(Scene& scene, UUID id, f32 opacity)
    {
        auto mark = scene.TryGetEntityWithUUID(id);
        if (!mark || !IsMark(scene, *mark) || !std::isfinite(opacity))
            return false;
        opacity = std::clamp(opacity, 0.0f, 1.0f);
        // A dye's image is premultiplied, so its colour fades with its coverage.
        const bool dye = mark->GetComponent<GroundMarkDraw>().Blend == GroundMarkBlend::Dye;
        mark->GetComponent<DecalComponent>().m_Color = glm::vec4(glm::vec3(dye ? opacity : 1.0f), opacity);
        return true;
    }
} // namespace OloEngine
