#pragma once

// Ground marks: a band along a line, or a round spot, drawn on the ground a scene shows
// (a piste, a planned road, a handle to drag). Guide: docs/guides/ground-marks.md.
//
// A mark is baked into a small image and projected straight down, so it lies on whatever
// faces up of the terrain below it, at any detail level and on displaced snow, and on nobody who
// stands there. Over no terrain it lies on whatever faces up in its box. It draws on
// every render path the decal pass serves. The entity is runtime-owned: a save never holds it.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class Entity;
    class Scene;
    class Texture2D;

    // How a mark meets the ground below it.
    enum class GroundMarkBlend : u8
    {
        // Laid over the lit picture, not lit itself: a tool's drawing, as clear at night as at noon.
        Paint,
        // Tints the ground, which keeps its own light and shadow: a mark that belongs to the world.
        // It can only darken. Weighted-blended transparency cannot tint, so with
        // RendererSettings::OITEnabled a dyed mark is composited as a dark paint.
        Dye
    };

    // One point of a band's centre line, in metres on the X/Z plane.
    struct GroundBandPoint
    {
        glm::vec2 Position{ 0.0f };
        f32 HalfWidth = 0.0f;
    };

    // Another band that reaches into this one, at a junction or as the next piece of the same line.
    // The edges follow the outline of all of them together, and each spot of ground is painted once.
    struct GroundBandNeighbour
    {
        std::span<const GroundBandPoint> Line;
        // The neighbour paints what both cover. Exactly one of two neighbours must say so of the other.
        bool OwnsSharedGround = false;
    };

    // A place the band leads into, such as a lift's station: no edge line within Radius of it, and
    // from there it comes back over half of that again. The fill stays.
    struct GroundBandOpening
    {
        glm::vec2 Position{ 0.0f };
        f32 Radius = 0.0f;
    };

    // Colours are linear RGB and coverage, lengths are metres.
    struct GroundBandStyle
    {
        glm::vec4 Fill{ 0.0f };
        // The fill's coverage in the middle, as a share of its coverage at the edge, reached
        // FillFalloff metres from the edge: a soft band rather than a flat one.
        f32 CentreFill = 1.0f;
        f32 FillFalloff = 0.0f;
        // The line along both edges, inside the band; dashes of EdgeDash with EdgeGap between them,
        // unbroken when EdgeGap is 0.
        glm::vec4 Edge{ 0.0f };
        f32 EdgeWidth = 0.0f;
        f32 EdgeDash = 0.0f;
        f32 EdgeGap = 0.0f;
        // Stripes along the line, LaneWidth apart, with a seam between them (0: none): the passes of a machine.
        glm::vec4 Lane{ 0.0f };
        f32 LaneWidth = 0.0f;
        f32 LaneSeam = 0.0f;
        // Groups of ArrowCount arrow heads pointing along the line, every ArrowSpacing metres (0: none).
        glm::vec4 Arrow{ 0.0f };
        f32 ArrowSpacing = 0.0f;
        f32 ArrowSize = 0.0f;
        f32 ArrowStroke = 0.0f;
        u32 ArrowCount = 1;
        // The image's detail. A long band gets a coarser one: see kGroundMarkMaxSide.
        f32 Texel = 0.25f;
    };

    struct GroundDiscStyle
    {
        glm::vec4 Fill{ 0.0f };
        glm::vec4 Rim{ 0.0f };
        // The rim's width as a share of the radius.
        f32 RimWidth = 0.25f;
    };

    inline constexpr u32 kGroundMarkMaxSide = 4096;
    inline constexpr u32 kGroundMarkMaxTexels = 4u << 20;

    // A baked mark: its image, and the rectangle it covers on the X/Z plane.
    struct GroundMarkImage
    {
        TerrainOverlayImage Pixels;
        glm::vec2 Centre{ 0.0f };
        // The X/Z direction of the image's +u; +v is that turned by 90 degrees, (-Axis.y, Axis.x).
        glm::vec2 Axis{ 1.0f, 0.0f };
        // Metres along u and along v.
        glm::vec2 Size{ 0.0f };

        [[nodiscard]] bool IsEmpty() const
        {
            return Pixels.Width == 0;
        }
    };

    // The band along `line`, with round ends. `start` is the distance along the whole line at its first
    // point, so dashes and arrows run on from piece to piece. Empty for fewer than two points, a
    // non-finite value or a width that is not positive.
    [[nodiscard]] GroundMarkImage BakeGroundBand(std::span<const GroundBandPoint> line, std::span<const GroundBandNeighbour> neighbours,
                                                 const GroundBandStyle& style, GroundMarkBlend blend, f32 start = 0.0f,
                                                 std::span<const GroundBandOpening> openings = {});

    // A round spot of radius 1 around the origin; scale it with GroundMarkPlacement::Size.
    [[nodiscard]] GroundMarkImage BakeGroundDisc(const GroundDiscStyle& style, GroundMarkBlend blend, u32 side = 128);

    // Uploads a baked mark. Not a scene change. Null, with `reason`, when it cannot.
    [[nodiscard]] Ref<Texture2D> CreateGroundMarkTexture(const GroundMarkImage& image, std::string& reason);

    struct GroundMarkPlacement
    {
        // The middle of the projection box in the scene's coordinates, and its extent: along the
        // image's u, up, and along its v. The box must hold the ground the mark covers.
        glm::vec3 Centre{ 0.0f };
        glm::vec2 Axis{ 1.0f, 0.0f };
        glm::vec3 Size{ 1.0f };
        GroundMarkBlend Blend = GroundMarkBlend::Paint;
        // Marks are drawn after every other decal, a higher order over a lower one (0 to 255).
        u8 Order = 0;
        // 0 draws nothing and costs no draw.
        f32 Opacity = 1.0f;

        [[nodiscard]] bool IsValid() const;
    };

    // A baked image's placement over ground between `low` and `high` along the band's middle, with
    // room for snow, for the ground between two readings and for a slope across the band.
    [[nodiscard]] GroundMarkPlacement PlacementOf(const GroundMarkImage& image, f32 low, f32 high, GroundMarkBlend blend, u8 order);

    // What the renderer needs of a mark besides its DecalComponent. Deliberately not a
    // `*Component`: it is never authored and never saved (see RuntimeOwnedTag).
    struct GroundMarkDraw
    {
        GroundMarkBlend Blend = GroundMarkBlend::Paint;
        u8 Order = 0;
    };

    // Creates or changes the mark with this ID. A null `texture` keeps the one it has; a new mark
    // needs one. A structural scene change: call it outside every registry iteration. A script goes through
    // Scene::ScriptSetGroundMark. Returns false, changing nothing, for an invalid
    // placement, a missing texture or an ID another kind of entity has.
    // `name` is a new mark's entity name; Scene::ScriptSetGroundMark gives a script's kScriptGroundMarkName,
    // so a picture can leave a tool's drawing out (ScenePresentationOverride::HiddenEntities).
    inline constexpr std::string_view kGroundMarkName = "Ground Mark";
    inline constexpr std::string_view kScriptGroundMarkName = "Script Ground Mark";
    bool SetGroundMark(Scene& scene, UUID id, const Ref<Texture2D>& texture, const GroundMarkPlacement& placement,
                       std::string_view name = kGroundMarkName);

    // Fades a mark without touching anything else. False when there is no such mark.
    bool SetGroundMarkOpacity(Scene& scene, UUID id, f32 opacity);
} // namespace OloEngine
