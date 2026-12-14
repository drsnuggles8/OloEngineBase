#include "OloEnginePCH.h"
#include "ForestCanopy.h"

#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainTile.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        constexpr f32 kCrownRadiusRatio = 0.31f;

        ForestImage EmptyImage(u32 size)
        {
            ForestImage image;
            if (size > 0 && size <= 4096)
            {
                image.Size = size;
                image.Pixels.Init(0, size * size * 4);
            }
            return image;
        }

        void Store(u8* pixel, glm::vec3 color, f32 cover)
        {
            const glm::vec4 value{ color * cover, cover };
            for (i32 channel = 0; channel < 4; ++channel)
                pixel[channel] = std::isfinite(value[channel])
                                     ? static_cast<u8>(255.0f * std::clamp(value[channel], 0.0f, 1.0f) + 0.5f)
                                     : 0;
        }

        Ref<Texture2D> Upload(ForestImage image)
        {
            if (image.Pixels.IsEmpty())
                return {};
            TextureSpecification spec;
            spec.Width = spec.Height = image.Size;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = true;
            auto texture = Texture2D::Create(spec);
            if (!texture || !texture->TrySetData(image.Pixels.GetData(), static_cast<u32>(image.Pixels.Num())))
            {
                OLO_CORE_ERROR("Canopy texture upload failed at {} x {}", image.Size, image.Size);
                return {};
            }
            RenderCommand::SetTextureWrap(texture->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
            return texture;
        }
    } // namespace

    ForestImage ForestImage::FromTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                                       const ForestPlacements& trees,
                                       std::span<const ForestCorridor> clearings)
    {
        auto image = EmptyImage(size);
        if (!image.Size || !std::isfinite(extent.x) || !std::isfinite(extent.y) || !(extent.x > 0.0f && extent.y > 0.0f))
            return {};
        const auto step = extent / static_cast<f32>(size);
        if (!(step.x > 0.0f && step.y > 0.0f))
            return {};
        const auto texel = [step, size](glm::vec2 p)
        {
            return glm::ivec2(glm::clamp(p / step, glm::vec2(0), glm::vec2(size - 1)));
        };
        if (trees.Num() != layers.Num())
            return {};
        i32 index = 0;
        for (const auto& placements : trees)
        {
            const auto& layer = layers[index++];
            for (const auto& tree : placements)
            {
                const auto& row = tree.m_Row;
                const auto root = glm::vec2(row.PositionScale.x, row.PositionScale.z);
                const f32 radius = kCrownRadiusRatio * row.PositionScale.w * row.RotationHeight.y;
                if (!(radius > 0.0f) || !std::isfinite(radius) || !std::isfinite(root.x) || !std::isfinite(root.y) ||
                    IsForestCleared(clearings, root))
                    continue;
                const auto lo = texel(root - radius);
                const auto hi = texel(root + radius);
                for (i32 y = lo.y; y <= hi.y; ++y)
                    for (i32 x = lo.x; x <= hi.x; ++x)
                    {
                        const auto point = (glm::vec2(x, y) + 0.5f) * step;
                        const f32 d = glm::distance(point, root) / radius;
                        if (d >= 1.0f || IsForestCleared(clearings, point))
                            continue;
                        auto* pixel = image.Pixels.GetData() + (y * size + x) * 4;
                        const f32 cover = 1.0f - glm::smoothstep(0.55f, 1.0f, d);
                        if (cover * 255.0f > pixel[3])
                        {
                            // Crown centres see more sky than the skirt. The
                            // varying tip brightness survives mip filtering.
                            const f32 light = 0.55f + 1.15f * (1.0f - d) * (1.0f - d);
                            Store(pixel, layer.BaseColor * light, cover);
                        }
                    }
            }
        }
        return image;
    }

    ForestImage ForestImage::FromHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                         const TArray<FoliageLayer>& layers, const ForestMask& mask,
                                         std::span<const ForestCorridor> clearings)
    {
        auto image = EmptyImage(size);
        const auto& heights = tile.GetHeightData();
        const auto resolution = tile.GetResolution();
        if (!image.Size || resolution < 2 || heights.IsEmpty())
            return {};
        for (u32 z = 0; z < size; ++z)
            for (u32 x = 0; x < size; ++x)
            {
                const auto uv = (glm::vec2(x, z) + 0.5f) / static_cast<f32>(size);
                const auto point = origin + uv * glm::vec2(dimensions);
                const f32 weight = mask.Weight(point);
                if (weight <= 0.0f || IsForestCleared(clearings, point))
                    continue;
                const f32 height = TerrainData::SampleHeight(heights, resolution, uv.x, uv.y);
                const auto normal = TerrainData::SampleNormal(heights, resolution, uv.x, uv.y, dimensions.x, dimensions.y, dimensions.z);
                glm::vec3 color(0);
                f32 area = 0.0f;
                for (const auto& layer : layers)
                {
                    if (!layer.Enabled || !(layer.Density > 0.0f))
                        continue;
                    const f32 habitat = FoliagePlacement::HabitatSuitability(layer, height * dimensions.z, height, normal.y);
                    const f32 r = kCrownRadiusRatio * 0.25f * (layer.MinHeight + layer.MaxHeight) * (layer.MinScale + layer.MaxScale);
                    // Integral of the soft disc above is about 1.92 r².
                    const f32 contribution = weight * habitat * layer.Density * 1.92f * r * r;
                    area += contribution;
                    color += layer.BaseColor * contribution;
                }
                // Independent overlapping crowns cover a fraction 1-exp(-area).
                if (area > 0.0f)
                    Store(image.Pixels.GetData() + (z * size + x) * 4, color * (0.86f / area), 1.0f - std::exp(-area));
            }
        return image;
    }

    bool ForestCanopy::Prepare(const TerrainData& terrain, glm::vec3 dimensions,
                               const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                               const TArray<Ref<TerrainTile>>& tiles, bool refuseUpload)
    {
        const auto& recipe = terrain.GetRecipe();
        if (!recipe || !recipe->Forest || layers.IsEmpty())
        {
            m_Maps.clear();
            m_CentreId = 0;
            m_HeightRevision = 0;
            m_ClearingRevision = 0;
            m_ClearsHorizon = false;
            m_Start = m_End = 0.0f;
            return true;
        }
        const u64 centreId = terrain.GetRuntimeId();
        const auto clearings = terrain.GetForestClearings();
        const bool clearingChanged = m_ClearingRevision != terrain.GetClearingRevision();
        // Interior construction changes only the central map. Keep all
        // horizon uploads unless either projection crosses the rim, the
        // habitat changes, or a grade might have moved a shared post.
        const bool exterior = std::ranges::any_of(clearings, [dimensions](const ForestCorridor& cut)
                                                  {
            const auto lo = glm::min(cut.From, cut.To) - 0.5f * cut.Width;
            const auto hi = glm::max(cut.From, cut.To) + 0.5f * cut.Width;
            return lo.x < 0 || lo.y < 0 || hi.x > dimensions.x || hi.y > dimensions.y; });
        if (!m_Maps.contains(centreId) || (clearingChanged && (exterior || m_ClearsHorizon)) ||
            m_HeightRevision != terrain.GetHeightRevision() || !Math::BitwiseEqual(m_Dimensions, dimensions) ||
            !(layers == m_Layers) || !(*recipe->Forest == m_Mask))
        {
            m_Maps.clear();
        }
        else
        {
            std::unordered_set<u64> activeIds;
            activeIds.reserve(static_cast<sizet>(tiles.Num()) + 1u);
            activeIds.insert(centreId);
            for (const auto& tile : tiles)
            {
                if (const auto data = tile ? tile->GetTerrainData() : nullptr)
                    activeIds.insert(data->GetRuntimeId());
            }
            std::erase_if(m_Maps, [&activeIds](const auto& entry)
                          { return !activeIds.contains(entry.first); });
        }
        m_Maps.erase(centreId);
        m_CentreId = centreId;
        m_Layers = layers;
        m_Mask = *recipe->Forest;
        m_Dimensions = dimensions;
        m_HeightRevision = terrain.GetHeightRevision();
        m_ClearingRevision = terrain.GetClearingRevision();
        m_ClearsHorizon = exterior;
        m_Start = m_End = 0.0f;
        for (const auto& layer : layers)
        {
            if (layer.Enabled && layer.Density > 0.0f && layer.ViewDistance > m_End)
            {
                m_Start = std::max(0.0f, layer.FadeStartDistance);
                m_End = layer.ViewDistance;
            }
        }
        m_End = std::max(m_End, m_Start + 1.0f);
        auto image = ForestImage::FromTrees(4096, glm::vec2(dimensions), layers, trees, clearings);
        if (auto map = refuseUpload ? Ref<Texture2D>{} : Upload(std::move(image)))
            m_Maps.emplace(centreId, std::move(map));
        else
            return false;
        for (const auto& tile : tiles)
        {
            const auto data = tile ? tile->GetTerrainData() : nullptr;
            if (data && !m_Maps.contains(data->GetRuntimeId()))
            {
                const auto origin = glm::vec2(tile->WorldOrigin.x, tile->WorldOrigin.z);
                if (auto map = Upload(ForestImage::FromHabitat(256, *data, origin, dimensions,
                                                               layers, *recipe->Forest, clearings)))
                    m_Maps.emplace(data->GetRuntimeId(), std::move(map));
                else
                    return false;
            }
        }
        return true;
    }

    Ref<Texture2D> ForestCanopy::Find(const TerrainData* tile) const
    {
        if (!tile)
            return {};
        if (const auto it = m_Maps.find(tile->GetRuntimeId()); it != m_Maps.end())
            return it->second;
        return {};
    }

    bool ForestCanopy::HasSameVisibleSurface(const ForestCanopy& other) const
    {
        if (m_Maps.empty() && other.m_Maps.empty())
            return true;
        if (m_Maps.size() != other.m_Maps.size() ||
            m_CentreId != other.m_CentreId ||
            m_HeightRevision != other.m_HeightRevision ||
            m_ClearingRevision != other.m_ClearingRevision ||
            !Math::BitwiseEqual(m_Dimensions, other.m_Dimensions) ||
            !Math::BitwiseEqual(m_Start, other.m_Start) ||
            !Math::BitwiseEqual(m_End, other.m_End) ||
            !(m_Layers == other.m_Layers))
        {
            return false;
        }
        for (const auto& [id, texture] : m_Maps)
        {
            const auto it = other.m_Maps.find(id);
            if (it == other.m_Maps.end())
                return false;
            if (id != m_CentreId && texture != it->second)
                return false;
        }
        return true;
    }
} // namespace OloEngine
