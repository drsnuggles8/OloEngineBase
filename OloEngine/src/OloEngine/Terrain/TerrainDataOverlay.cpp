#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace OloEngine
{
    namespace
    {
        // The overlay decal's tag. It is a direct child of the terrain it covers.
        constexpr std::string_view kOverlayTag = "Terrain Data Overlay";

        u8 ToByte(f32 value)
        {
            return static_cast<u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        }

        // Linear [0, 1] to sRGB-encoded [0, 1]: the image is uploaded as sRGB.
        f32 EncodeSrgb(f32 linear)
        {
            linear = std::clamp(linear, 0.0f, 1.0f);
            return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
        }

        bool IsMark(TerrainOverlayPattern pattern, u32 x, u32 y, u32 period, u32 width)
        {
            const u32 diagonal = (x + y) % period;
            const u32 antiDiagonal = (x + period - (y % period)) % period;
            switch (pattern)
            {
                case TerrainOverlayPattern::Diagonal:
                    return diagonal < width;
                case TerrainOverlayPattern::AntiDiagonal:
                    return antiDiagonal < width;
                case TerrainOverlayPattern::CrossHatch:
                    return diagonal < width || antiDiagonal < width;
                case TerrainOverlayPattern::Dots:
                {
                    // A square dot of side `width` in the middle of each period cell.
                    const u32 start = (period - width) / 2;
                    const u32 px = x % period;
                    const u32 py = y % period;
                    return px >= start && px < start + width && py >= start && py < start + width;
                }
                case TerrainOverlayPattern::Horizontal:
                    return y % period < width;
                case TerrainOverlayPattern::Vertical:
                    return x % period < width;
                case TerrainOverlayPattern::Solid:
                case TerrainOverlayPattern::Count:
                    break;
            }
            return false;
        }

        // The overlay is the runtime-owned decal child with the overlay's tag: an
        // authored child decal of the same name is never reused or removed.
        std::optional<Entity> FindOverlay(const Scene& scene, Entity terrain)
        {
            if (!terrain || terrain.GetScene() != &scene)
                return std::nullopt;
            for (const UUID child : terrain.Children())
            {
                const auto entity = scene.TryGetEntityWithUUID(child);
                if (entity && entity->HasComponent<DecalComponent>() && entity->GetComponent<TagComponent>().Tag == kOverlayTag &&
                    scene.IsRuntimeOwned(*entity))
                    return entity;
            }
            return std::nullopt;
        }
        // The local heights the terrain's surface spans, lowest first: its samples' real range
        // (erosion and SetHeights may leave [0, 1]) times the height scale, which may be
        // negative. A terrain whose GPU heights are not yet mirrored is read back once here;
        // a range that is still unknown is a refusal, not a guess.
        std::optional<glm::vec2> OverlayHeightSpan(Entity terrain, std::string& reason)
        {
            const auto& surface = terrain.GetComponent<TerrainComponent>();
            const f32 scale = surface.m_HeightScale;
            if (!std::isfinite(scale))
            {
                reason = "the terrain's height scale is not finite";
                return std::nullopt;
            }
            // No data yet (a script showing an overlay before the terrain's first frame,
            // or between a regenerate and its rebuild): a provisional box over the nominal
            // [0, HeightScale], which RefreshTerrainOverlays grows over the real heights
            // as soon as they arrive.
            const Ref<TerrainData>& data = surface.m_TerrainData;
            if (!data)
                return glm::vec2(std::min(0.0f, scale), std::max(0.0f, scale));
            std::optional<glm::vec2> range = data->GetHeightRange();
            if (!range)
            {
                (void)data->GetHeightData(); // the sync point: mirrors the GPU heights
                range = data->GetHeightRange();
            }
            if (!range || !std::isfinite(range->x) || !std::isfinite(range->y))
            {
                reason = "the terrain's height range is not known (its GPU heights could not be read back)";
                return std::nullopt;
            }
            const glm::vec2 samples = *range;
            const f32 a = samples.x * scale;
            const f32 b = samples.y * scale;
            return glm::vec2(std::min(a, b), std::max(a, b));
        }
    } // namespace

    std::string_view DescribePattern(TerrainOverlayPattern pattern)
    {
        switch (pattern)
        {
            case TerrainOverlayPattern::Solid:
                return "solid";
            case TerrainOverlayPattern::Diagonal:
                return "diagonal stripes";
            case TerrainOverlayPattern::AntiDiagonal:
                return "reverse diagonal stripes";
            case TerrainOverlayPattern::CrossHatch:
                return "cross-hatch";
            case TerrainOverlayPattern::Dots:
                return "dots";
            case TerrainOverlayPattern::Horizontal:
                return "horizontal stripes";
            case TerrainOverlayPattern::Vertical:
                return "vertical stripes";
            case TerrainOverlayPattern::Count:
                break;
        }
        return "unknown";
    }

    TerrainOverlayField TerrainOverlayField::Empty(u32 width, u32 height)
    {
        TerrainOverlayField field;
        // The count must fit the array's i32 index: a larger field is refused, not wrapped.
        if (width == 0 || height == 0 || static_cast<u64>(width) * height > static_cast<u64>(std::numeric_limits<i32>::max()))
            return field;
        field.Width = width;
        field.Height = height;
        field.Classes.Init(kTerrainOverlayNoData, static_cast<i32>(width * height));
        return field;
    }

    bool TerrainOverlayField::IsValid() const
    {
        return Width > 0 && Height > 0 && static_cast<u64>(Classes.Num()) == static_cast<u64>(Width) * Height;
    }

    TerrainOverlayField ClassifyScalarField(u32 width, u32 height, std::span<const f32> values, std::span<const f32> upperBounds)
    {
        if (width == 0 || height == 0 || values.size() != static_cast<sizet>(width) * height ||
            upperBounds.size() >= kTerrainOverlayMaxClasses)
            return {};
        for (sizet i = 0; i < upperBounds.size(); ++i)
        {
            if (!std::isfinite(upperBounds[i]) || (i > 0 && !(upperBounds[i - 1] < upperBounds[i])))
                return {};
        }

        TerrainOverlayField field = TerrainOverlayField::Empty(width, height);
        if (!field.IsValid())
            return {};
        for (sizet i = 0; i < values.size(); ++i)
        {
            const f32 value = values[i];
            if (!std::isfinite(value))
                continue;
            const auto band = std::lower_bound(upperBounds.begin(), upperBounds.end(), value);
            field.Classes[static_cast<i32>(i)] = static_cast<u8>(band - upperBounds.begin());
        }
        return field;
    }

    TArray<f32> ResampleScalarField(std::span<const f32> values, u32 width, u32 height, u32 newWidth, u32 newHeight)
    {
        TArray<f32> result;
        if (width == 0 || height == 0 || newWidth == 0 || newHeight == 0 || values.size() != static_cast<sizet>(width) * height ||
            static_cast<u64>(newWidth) * newHeight > static_cast<u64>(std::numeric_limits<i32>::max()))
            return result;
        result.SetNumUninitialized(static_cast<i32>(newWidth * newHeight));
        const auto at = [&](u32 x, u32 y)
        { return values[static_cast<sizet>(y) * width + x]; };
        // A sample with no weight is left out entirely, so no data spreads only where it counts.
        const auto lerp = [](f32 a, f32 b, f32 t)
        {
            if (!(t > 0.0f))
                return a;
            if (!(t < 1.0f))
                return b;
            return a + (b - a) * t;
        };
        for (u32 y = 0; y < newHeight; ++y)
        {
            const f32 sy = std::clamp((static_cast<f32>(y) + 0.5f) * static_cast<f32>(height) / static_cast<f32>(newHeight) - 0.5f, 0.0f,
                                      static_cast<f32>(height - 1));
            const auto y0 = static_cast<u32>(sy);
            const u32 y1 = std::min(y0 + 1, height - 1);
            const f32 fy = sy - static_cast<f32>(y0);
            for (u32 x = 0; x < newWidth; ++x)
            {
                const f32 sx = std::clamp((static_cast<f32>(x) + 0.5f) * static_cast<f32>(width) / static_cast<f32>(newWidth) - 0.5f, 0.0f,
                                          static_cast<f32>(width - 1));
                const auto x0 = static_cast<u32>(sx);
                const u32 x1 = std::min(x0 + 1, width - 1);
                const f32 fx = sx - static_cast<f32>(x0);
                result[static_cast<i32>(y * newWidth + x)] = lerp(lerp(at(x0, y0), at(x1, y0), fx), lerp(at(x0, y1), at(x1, y1), fx), fy);
            }
        }
        return result;
    }

    bool PaintStrip(TerrainOverlayField& field, glm::vec2 from, glm::vec2 to, f32 fromHalfWidth, f32 toHalfWidth, u8 classIndex,
                    const glm::mat2& cellToMetric)
    {
        if (!field.IsValid() || !std::isfinite(from.x) || !std::isfinite(from.y) || !std::isfinite(to.x) || !std::isfinite(to.y) ||
            !std::isfinite(fromHalfWidth) || !std::isfinite(toHalfWidth) || fromHalfWidth < 0.0f || toHalfWidth < 0.0f)
            return false;
        const f32 determinant = glm::determinant(cellToMetric);
        if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12f)
            return false;
        // The reach in cells: a metric distance r covers at most r times the longest
        // column of the inverse map along either cell axis.
        const glm::mat2 metricToCell = glm::inverse(cellToMetric);
        const f32 cellsPerUnit = std::max(glm::length(metricToCell[0]), glm::length(metricToCell[1])) * 1.4142136f;
        const f32 reach = std::max(fromHalfWidth, toHalfWidth) * cellsPerUnit;
        if (!std::isfinite(reach))
            return false;
        const glm::vec2 low = glm::min(from, to) - reach;
        const glm::vec2 high = glm::max(from, to) + reach;
        const auto first = glm::ivec2(glm::clamp(glm::floor(low), glm::vec2(0.0f), glm::vec2(field.Width - 1, field.Height - 1)));
        const auto last = glm::ivec2(glm::clamp(glm::floor(high), glm::vec2(0.0f), glm::vec2(field.Width - 1, field.Height - 1)));
        if (high.x < 0.0f || high.y < 0.0f || low.x >= static_cast<f32>(field.Width) || low.y >= static_cast<f32>(field.Height))
            return true;

        // Every distance in metric units: the strip's axis and each cell centre mapped.
        const glm::vec2 start = cellToMetric * from;
        const glm::vec2 along = cellToMetric * (to - from);
        const f32 lengthSquared = glm::dot(along, along);
        for (i32 y = first.y; y <= last.y; ++y)
        {
            for (i32 x = first.x; x <= last.x; ++x)
            {
                const glm::vec2 centre = cellToMetric * glm::vec2(static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f);
                const f32 t = lengthSquared > 0.0f ? std::clamp(glm::dot(centre - start, along) / lengthSquared, 0.0f, 1.0f) : 0.0f;
                const glm::vec2 nearest = start + along * t;
                const f32 halfWidth = fromHalfWidth + (toHalfWidth - fromHalfWidth) * t;
                const glm::vec2 offset = centre - nearest;
                if (glm::dot(offset, offset) <= halfWidth * halfWidth)
                    field.Classes[y * static_cast<i32>(field.Width) + x] = classIndex;
            }
        }
        return true;
    }

    TerrainOverlayBakeSettings DefaultTerrainOverlayBakeSettings(const TerrainOverlayField& field)
    {
        TerrainOverlayBakeSettings settings;
        const u32 side = std::max(field.Width, field.Height);
        // A two-texel border on each side can erase a narrow strip completely.
        // Preserve the supplied detail for mostly transparent maps, capping
        // the upload at 4096 square. Dense area maps keep their class outlines.
        if (side > settings.Resolution && field.IsValid() &&
            std::ranges::count(field.Classes, kTerrainOverlayNoData) > field.Classes.Num() / 2)
        {
            settings.Resolution = std::min(side, 4096u);
            settings.OutlineWidth = 0;
            settings.Opacity = 0.94f;
        }
        return settings;
    }

    TerrainOverlayImage BakeTerrainOverlay(const TerrainOverlayField& field, const TerrainOverlayLegend& legend)
    {
        return BakeTerrainOverlay(field, legend, DefaultTerrainOverlayBakeSettings(field));
    }

    TerrainOverlayImage BakeTerrainOverlay(const TerrainOverlayField& field, const TerrainOverlayLegend& legend,
                                           const TerrainOverlayBakeSettings& settings)
    {
        const u32 resolution = settings.Resolution;
        if (!field.IsValid() || resolution == 0 || resolution > 8192 || settings.PatternPeriod == 0 ||
            settings.PatternWidth == 0 || settings.PatternWidth >= settings.PatternPeriod)
            return {};
        // Clamping keeps a NaN a NaN, so every value that becomes a byte is checked first.
        const auto finite = [](glm::vec3 v)
        { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
        if (!std::isfinite(settings.Opacity) || !std::isfinite(settings.MarkOpacity) || !std::isfinite(settings.OutlineOpacity) ||
            !std::isfinite(settings.MarkDarkening) || !std::isfinite(settings.MarkLightening) || !std::isfinite(settings.MarkLightenBelow) ||
            !finite(settings.OutlineColor))
            return {};
        for (const TerrainOverlayClass& entry : legend.Classes)
        {
            if (!finite(entry.Color))
                return {};
        }

        const auto classCount = static_cast<u32>(std::min<i32>(legend.Classes.Num(), static_cast<i32>(kTerrainOverlayMaxClasses)));
        struct Encoded
        {
            std::array<u8, 3> Base;
            std::array<u8, 3> Mark;
            TerrainOverlayPattern Pattern;
        };
        TArray<Encoded> palette;
        palette.Reserve(static_cast<i32>(classCount));
        for (u32 i = 0; i < classCount; ++i)
        {
            const auto& entry = legend.Classes[static_cast<i32>(i)];
            const glm::vec3 color = glm::clamp(entry.Color, glm::vec3(0.0f), glm::vec3(1.0f));
            const f32 luminance = glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
            const glm::vec3 mark = luminance < settings.MarkLightenBelow
                                       ? glm::mix(color, glm::vec3(1.0f), std::clamp(settings.MarkLightening, 0.0f, 1.0f))
                                       : color * (1.0f - std::clamp(settings.MarkDarkening, 0.0f, 1.0f));
            palette.Add({ { ToByte(EncodeSrgb(color.r)), ToByte(EncodeSrgb(color.g)), ToByte(EncodeSrgb(color.b)) },
                          { ToByte(EncodeSrgb(mark.r)), ToByte(EncodeSrgb(mark.g)), ToByte(EncodeSrgb(mark.b)) },
                          entry.Pattern });
        }
        const std::array<u8, 3> outline{ ToByte(EncodeSrgb(settings.OutlineColor.r)), ToByte(EncodeSrgb(settings.OutlineColor.g)),
                                         ToByte(EncodeSrgb(settings.OutlineColor.b)) };
        const u8 baseAlpha = ToByte(settings.Opacity);
        const u8 markAlpha = ToByte(settings.MarkOpacity);
        const u8 outlineAlpha = ToByte(settings.OutlineOpacity);

        // The class under each texel centre, once.
        TArray<u8> classes;
        classes.Init(kTerrainOverlayNoData, static_cast<i32>(resolution * resolution));
        for (u32 y = 0; y < resolution; ++y)
        {
            const u32 cy = std::min(field.Height - 1, static_cast<u32>((static_cast<u64>(y) * 2 + 1) * field.Height / (2ull * resolution)));
            for (u32 x = 0; x < resolution; ++x)
            {
                const u32 cx = std::min(field.Width - 1, static_cast<u32>((static_cast<u64>(x) * 2 + 1) * field.Width / (2ull * resolution)));
                const u8 value = field.At(cx, cy);
                classes[static_cast<i32>(y * resolution + x)] = value < classCount ? value : kTerrainOverlayNoData;
            }
        }

        TerrainOverlayImage image;
        image.Width = resolution;
        image.Height = resolution;
        image.Rgba.Init(0, static_cast<i32>(resolution * resolution * 4));
        const auto classAt = [&](i64 x, i64 y) -> u8
        {
            if (x < 0 || y < 0 || x >= resolution || y >= resolution)
                return kTerrainOverlayNoData;
            return classes[static_cast<i32>(y * resolution + x)];
        };
        // Each texel's distance along its row and column to the nearest texel of another
        // class (the edge counts as one), in four linear passes, so the cost does not grow
        // with the outline width.
        TArray<u32> nearest;
        nearest.Init(std::numeric_limits<u32>::max(), static_cast<i32>(resolution * resolution));
        {
            TArray<u32> run;
            run.Init(0, static_cast<i32>(resolution));
            for (u32 y = 0; y < resolution; ++y)
            {
                u32 left = 0;
                for (u32 x = 0; x < resolution; ++x)
                {
                    const auto i = static_cast<i32>(y * resolution + x);
                    left = (x > 0 && classes[i - 1] == classes[i]) ? left + 1 : 1;
                    nearest[i] = left;
                }
                u32 right = 0;
                for (u32 x = resolution; x-- > 0;)
                {
                    const auto i = static_cast<i32>(y * resolution + x);
                    right = (x + 1 < resolution && classes[i + 1] == classes[i]) ? right + 1 : 1;
                    nearest[i] = std::min(nearest[i], right);
                }
            }
            for (u32 y = 0; y < resolution; ++y)
            {
                for (u32 x = 0; x < resolution; ++x)
                {
                    const auto i = static_cast<i32>(y * resolution + x);
                    run[static_cast<i32>(x)] = (y > 0 && classes[i - static_cast<i32>(resolution)] == classes[i]) ? run[static_cast<i32>(x)] + 1 : 1;
                    nearest[i] = std::min(nearest[i], run[static_cast<i32>(x)]);
                }
            }
            for (u32 y = resolution; y-- > 0;)
            {
                for (u32 x = 0; x < resolution; ++x)
                {
                    const auto i = static_cast<i32>(y * resolution + x);
                    run[static_cast<i32>(x)] =
                        (y + 1 < resolution && classes[i + static_cast<i32>(resolution)] == classes[i]) ? run[static_cast<i32>(x)] + 1 : 1;
                    nearest[i] = std::min(nearest[i], run[static_cast<i32>(x)]);
                }
            }
        }
        for (u32 y = 0; y < resolution; ++y)
        {
            for (u32 x = 0; x < resolution; ++x)
            {
                const u8 value = classAt(x, y);
                u8* texel = &image.Rgba[static_cast<i32>((y * resolution + x) * 4)];
                if (value == kTerrainOverlayNoData)
                    continue;

                // A boundary texel: a different class (or uncovered terrain) within
                // the outline width along either axis.
                const bool boundary = nearest[static_cast<i32>(y * resolution + x)] <= settings.OutlineWidth;
                const Encoded& entry = palette[value];
                const bool mark = IsMark(entry.Pattern, x, y, settings.PatternPeriod, settings.PatternWidth);
                const std::array<u8, 3>& rgb = boundary ? outline : (mark ? entry.Mark : entry.Base);
                texel[0] = rgb[0];
                texel[1] = rgb[1];
                texel[2] = rgb[2];
                texel[3] = boundary ? outlineAlpha : (mark ? markAlpha : baseAlpha);
            }
        }

        // Uncovered texels keep alpha 0 but take the base colour of the nearest covered
        // texel's class (not its outline or mark),
        // so bilinear filtering and the mip chain blend a class with its own colour, not
        // with black: thin corridors would otherwise darken with distance. One
        // breadth-first pass from every covered texel.
        const auto texels = static_cast<i32>(resolution * resolution);
        TArray<i32> frontier;
        frontier.Reserve(texels);
        // The class each texel's colour comes from; NoData until reached.
        TArray<u8> source = classes;
        for (i32 i = 0; i < texels; ++i)
        {
            if (classes[i] != kTerrainOverlayNoData)
                frontier.Add(i);
        }
        const auto side = static_cast<i32>(resolution);
        for (i32 head = 0; head < frontier.Num(); ++head)
        {
            const i32 at = frontier[head];
            const i32 x = at % side;
            const i32 y = at / side;
            const std::array<std::pair<i32, i32>, 4> neighbours{ { { x - 1, y }, { x + 1, y }, { x, y - 1 }, { x, y + 1 } } };
            for (const auto& [nx, ny] : neighbours)
            {
                if (nx < 0 || ny < 0 || nx >= side || ny >= side)
                    continue;
                const i32 next = ny * side + nx;
                if (source[next] != kTerrainOverlayNoData)
                    continue;
                source[next] = source[at];
                const auto& base = palette[source[at]].Base;
                std::memcpy(&image.Rgba[next * 4], base.data(), 3);
                frontier.Add(next);
            }
        }
        return image;
    }

    Ref<Texture2D> CreateTerrainOverlayTexture(const TerrainOverlayImage& image, std::string& reason)
    {
        if (image.Width == 0 || image.Height == 0 || static_cast<u64>(image.Rgba.Num()) != static_cast<u64>(image.Width) * image.Height * 4)
        {
            reason = "the overlay image is empty or malformed";
            return nullptr;
        }
        TextureSpecification specification;
        specification.Width = image.Width;
        specification.Height = image.Height;
        specification.Format = ImageFormat::RGBA8;
        specification.GenerateMips = true;
        specification.SRGB = true;
        // A backend may throw when it cannot allocate the image (Vulkan's VkCheck): this
        // is the checked boundary, so every failure becomes a reason and the overlay on
        // screen stays as it was.
        try
        {
            Ref<Texture2D> texture = Texture2D::Create(specification);
            if (!texture)
            {
                reason = "could not create the overlay texture (no renderer?)";
                return nullptr;
            }
            if (!texture->TrySetData(const_cast<u8*>(image.Rgba.GetData()), static_cast<u32>(image.Rgba.Num())))
            {
                reason = "the overlay texture's upload failed";
                return nullptr;
            }
            return texture;
        }
        catch (const std::exception& error)
        {
            // Logged at error level as well: a backend fault (a lost device) must not
            // pass as an overlay's quiet reason.
            OLO_CORE_ERROR("CreateTerrainOverlayTexture: the backend failed: {}", error.what());
            reason = std::string("could not create the overlay texture: ") + error.what();
            return nullptr;
        }
    }

    bool CanPlaceTerrainOverlay(Entity terrain, const TerrainOverlayPresentation& presentation, std::string& reason)
    {
        if (!terrain || !terrain.HasComponent<TerrainComponent>())
        {
            reason = "the entity is not a terrain";
            return false;
        }
        const auto& surface = terrain.GetComponent<TerrainComponent>();
        const glm::vec3 extent{ surface.m_WorldSizeX, surface.m_HeightScale, surface.m_WorldSizeZ };
        const f32 margin = presentation.HeightMargin;
        if (!std::isfinite(extent.x) || !std::isfinite(extent.y) || !std::isfinite(extent.z) || extent.x <= 0.0f || extent.z <= 0.0f)
        {
            reason = "the terrain's size is not finite and positive";
            return false;
        }
        if (!std::isfinite(margin) || margin < 0.0f || !std::isfinite(presentation.Brightness) || presentation.Brightness < 0.0f ||
            !std::isfinite(presentation.NormalThreshold))
        {
            reason = "the overlay's presentation settings are not finite and non-negative";
            return false;
        }
        return OverlayHeightSpan(terrain, reason).has_value();
    }

    bool PlaceTerrainOverlay(Scene& scene, Entity terrain, const Ref<Texture2D>& texture, const TerrainOverlayPresentation& presentation)
    {
        std::string reason;
        if (!CanPlaceTerrainOverlay(terrain, presentation, reason))
        {
            OLO_CORE_ERROR("PlaceTerrainOverlay: {}", reason);
            return false;
        }
        if (!texture)
        {
            OLO_CORE_ERROR("PlaceTerrainOverlay: no overlay texture");
            return false;
        }
        if (terrain.GetScene() != &scene)
        {
            OLO_CORE_ERROR("PlaceTerrainOverlay: the terrain belongs to another scene");
            return false;
        }
        const std::optional<glm::vec2> heights = OverlayHeightSpan(terrain, reason);
        if (!heights)
        {
            OLO_CORE_ERROR("PlaceTerrainOverlay: {}", reason);
            return false;
        }
        const auto& surface = terrain.GetComponent<TerrainComponent>();
        const glm::vec2 extent{ surface.m_WorldSizeX, surface.m_WorldSizeZ };
        const f32 margin = presentation.HeightMargin;

        Entity overlay;
        if (const auto existing = FindOverlay(scene, terrain))
        {
            overlay = *existing;
        }
        else
        {
            overlay = scene.CreateEntity(std::string(kOverlayTag));
            // Presentation only: a save never restores it, and the game shows it again on demand.
            scene.MarkRuntimeOwned(overlay);
            overlay.SetParent(terrain);
            overlay.AddComponent<DecalComponent>();
        }

        // The terrain spans local [0, size] in x and z, and its surface the height span in y.
        // The decal box is centred on that and spans it, plus the margin in y.
        auto& transform = overlay.GetComponent<TransformComponent>();
        transform.Translation = glm::vec3(extent.x * 0.5f, (heights->x + heights->y) * 0.5f, extent.y * 0.5f);
        transform.SetRotationEuler(glm::vec3(0.0f));
        transform.Scale = glm::vec3(1.0f);
        auto& decal = overlay.GetComponent<DecalComponent>();
        decal.m_AlbedoTexture = texture;
        decal.m_Size = glm::vec3(extent.x, (heights->y - heights->x) + 2.0f * margin, extent.y);
        decal.m_Color = glm::vec4(glm::vec3(presentation.Brightness), 1.0f);
        decal.m_FadeDistance = 0.0f;
        decal.m_NormalAngleThreshold = std::clamp(presentation.NormalThreshold, 0.0f, 1.0f);
        decal.m_Mode = DecalMode::Albedo;
        // Composited over the lit scene on every path, so it reads the same on all of them.
        decal.m_Transparent = true;
        return true;
    }

    bool ShowTerrainOverlay(Scene& scene, Entity terrain, const TerrainOverlayImage& image, const TerrainOverlayPresentation& presentation)
    {
        std::string reason;
        const Ref<Texture2D> texture = CreateTerrainOverlayTexture(image, reason);
        if (!texture)
        {
            OLO_CORE_ERROR("ShowTerrainOverlay: {}", reason);
            return false;
        }
        return PlaceTerrainOverlay(scene, terrain, texture, presentation);
    }

    void HideTerrainOverlay(Scene& scene, Entity terrain)
    {
        // Through the hierarchy-aware destroy, which unlinks it from the terrain's children.
        if (const auto overlay = FindOverlay(scene, terrain))
            scene.DestroyEntityAndChildren(*overlay);
    }

    bool IsTerrainOverlayShown(const Scene& scene, Entity terrain)
    {
        return FindOverlay(scene, terrain).has_value();
    }

    void RefreshTerrainOverlays(Scene& scene)
    {
        auto overlays = scene.GetAllEntitiesWith<DecalComponent, TagComponent>();
        for (const auto handle : overlays)
        {
            if (overlays.get<TagComponent>(handle).Tag != kOverlayTag)
                continue;
            Entity overlay{ handle, &scene };
            if (!scene.IsRuntimeOwned(overlay))
                continue;
            const auto terrain = scene.TryGetEntityWithUUID(overlay.GetParentUUID());
            if (!terrain || !terrain->HasComponent<TerrainComponent>())
                continue;
            const Ref<TerrainData>& data = terrain->GetComponent<TerrainComponent>().m_TerrainData;
            const f32 scale = terrain->GetComponent<TerrainComponent>().m_HeightScale;
            // Only a known range: never a readback per frame. While the GPU alone has the
            // heights (an edit in progress) the box stays as it is until they are mirrored.
            const std::optional<glm::vec2> range = data ? data->GetHeightRange() : std::nullopt;
            if (!range || !std::isfinite(range->x) || !std::isfinite(range->y) || !std::isfinite(scale))
                continue;
            const f32 low = std::min(range->x * scale, range->y * scale);
            const f32 high = std::max(range->x * scale, range->y * scale);
            auto& decal = overlay.GetComponent<DecalComponent>();
            const f32 centre = overlay.GetComponent<TransformComponent>().Translation.y;
            const f32 half = decal.m_Size.y * 0.5f;
            if (low >= centre - half && high <= centre + half)
                continue;
            // Grown about its centre, so only the size changes (read directly at
            // submission; the transform and its world cache stay as they are).
            const f32 margin = TerrainOverlayPresentation{}.HeightMargin;
            decal.m_Size.y = 2.0f * std::max(centre - (low - margin), (high + margin) - centre);
        }
    }
} // namespace OloEngine
