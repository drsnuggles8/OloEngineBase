#include "OloEnginePCH.h"
#include "ForestCanopy.h"

#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainTile.h"

#include <glm/gtc/constants.hpp>
#include <stb_image/stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        constexpr f32 kCrownRadiusRatio = 0.31f;
        constexpr f32 kCrownSmoothStart = 0.42f;
        constexpr f32 kCrownLobe5Amp = 0.18f;
        constexpr f32 kCrownLobe9Amp = 0.08f;
        constexpr f32 kCrownMaxStarFactor = 1.0f + kCrownLobe5Amp + kCrownLobe9Amp;

        // Closed-form polar integral of (1 - smoothstep(kCrownSmoothStart, 1, r / (R * star(theta))))
        // over an isolated scalloped crown footprint, in units of R^2 (~1.6683).
        // Shared between FromTrees and FromHabitat so horizon coverage matches the tree rasterizer.
        constexpr f32 kCrownAreaFactor = []() constexpr
        {
            constexpr f32 a = kCrownSmoothStart;
            constexpr f32 w = 1.0f - a;
            constexpr f32 angularMeanSq =
                1.0f + 0.5f * (kCrownLobe5Amp * kCrownLobe5Amp + kCrownLobe9Amp * kCrownLobe9Amp);
            constexpr f32 radialIntegral = 0.5f * a * a + w * (0.5f * a + 0.15f * w);
            return 2.0f * glm::pi<f32>() * angularMeanSq * radialIntegral;
        }();

        struct ResolvedCrownColor
        {
            glm::vec3 Color{ 1.0f };
            bool HasVisibleTexels = true;
        };

        f32 SrgbByteToLinear(u8 byte)
        {
            const f32 c = static_cast<f32>(byte) / 255.0f;
            return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }

        std::string LowerAscii(std::string_view text)
        {
            std::string out(text);
            for (char& ch : out)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return out;
        }

        std::string TrimAscii(std::string_view text)
        {
            sizet begin = 0;
            sizet end = text.size();
            while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
                ++begin;
            while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
                --end;
            return std::string(text.substr(begin, end - begin));
        }

        std::filesystem::path FindFoliageAlbedoForMesh(const std::filesystem::path& meshFile)
        {
            if (meshFile.empty() || LowerAscii(meshFile.extension().string()) != ".obj")
                return {};
            std::ifstream obj(meshFile);
            if (!obj)
                return {};
            std::string line;
            std::filesystem::path mtlPath;
            std::unordered_set<std::string> usedMaterials;
            while (std::getline(obj, line))
            {
                std::istringstream iss(line);
                std::string keyword;
                if (!(iss >> keyword))
                    continue;
                if (keyword == "mtllib" && mtlPath.empty())
                {
                    std::string rest;
                    std::getline(iss, rest);
                    const std::string mtlName = TrimAscii(rest);
                    if (!mtlName.empty())
                        mtlPath = (meshFile.parent_path() / mtlName).lexically_normal();
                }
                else if (keyword == "usemtl")
                {
                    std::string rest;
                    std::getline(iss, rest);
                    const std::string matName = TrimAscii(rest);
                    if (!matName.empty())
                        usedMaterials.insert(matName);
                }
            }
            if (mtlPath.empty())
                return {};
            std::ifstream mtl(mtlPath);
            if (!mtl)
                return {};
            std::string currentMat;
            std::filesystem::path chosen;
            std::filesystem::path fallback;
            while (std::getline(mtl, line))
            {
                std::istringstream iss(line);
                std::string keyword;
                if (!(iss >> keyword))
                    continue;
                if (keyword == "newmtl")
                {
                    std::string rest;
                    std::getline(iss, rest);
                    currentMat = TrimAscii(rest);
                }
                else if (keyword == "map_Kd")
                {
                    if (!usedMaterials.empty() && !usedMaterials.contains(currentMat))
                        continue;
                    std::string rest;
                    std::getline(iss, rest);
                    const std::string texName = TrimAscii(rest);
                    if (texName.empty())
                        continue;
                    const auto texPath = (mtlPath.parent_path() / texName).lexically_normal();
                    const std::string lowerMat = LowerAscii(currentMat);
                    const std::string lowerTex = LowerAscii(texName);
                    const bool isBark = lowerMat.find("bark") != std::string::npos ||
                                        lowerMat.find("trunk") != std::string::npos ||
                                        lowerTex.find("bark") != std::string::npos ||
                                        lowerTex.find("trunk") != std::string::npos;
                    if (!isBark && chosen.empty())
                        chosen = texPath;
                    else if (fallback.empty())
                        fallback = texPath;
                }
            }
            return !chosen.empty() ? chosen : fallback;
        }

        ResolvedCrownColor MeanOpaqueLinearAlbedo(const std::filesystem::path& imagePath, f32 alphaCutoff)
        {
            if (imagePath.empty())
                return { glm::vec3(1.0f), true };
            std::error_code ec;
            const auto fileSize = std::filesystem::file_size(imagePath, ec);
            const auto writeTime = std::filesystem::last_write_time(imagePath, ec);
            if (ec || fileSize == 0)
                return { glm::vec3(1.0f), true };

            struct CachedMean
            {
                u64 Size = 0;
                std::filesystem::file_time_type Mtime{};
                f32 Cutoff = 0.0f;
                ResolvedCrownColor Resolved{};
            };
            static std::mutex s_CacheMutex;
            static std::unordered_map<std::string, CachedMean> s_Cache;
            const std::string key = imagePath.generic_string();
            const f32 cutoff = std::isfinite(alphaCutoff) ? std::clamp(alphaCutoff, 0.0f, 1.0f) : 0.5f;
            {
                std::scoped_lock lock(s_CacheMutex);
                if (const auto it = s_Cache.find(key);
                    it != s_Cache.end() && it->second.Size == fileSize && it->second.Mtime == writeTime &&
                    Math::BitwiseEqual(it->second.Cutoff, cutoff))
                {
                    return it->second.Resolved;
                }
            }

            int width = 0, height = 0, channels = 0;
            stbi_uc* pixels = stbi_load(imagePath.string().c_str(), &width, &height, &channels, 4);
            if (!pixels || width <= 0 || height <= 0)
                return { glm::vec3(1.0f), true };

            glm::dvec3 sum(0.0);
            u64 count = 0;
            const u64 total = static_cast<u64>(width) * static_cast<u64>(height);
            for (u64 i = 0; i < total; ++i)
            {
                const u8* p = pixels + i * 4u;
                // Match GPU unorm8 alpha test (tex.a < cutoff) without integer truncation.
                if (static_cast<f32>(p[3]) / 255.0f < cutoff)
                    continue;
                sum.r += SrgbByteToLinear(p[0]);
                sum.g += SrgbByteToLinear(p[1]);
                sum.b += SrgbByteToLinear(p[2]);
                ++count;
            }
            stbi_image_free(pixels);

            const ResolvedCrownColor resolved = count > 0
                                                    ? ResolvedCrownColor{ glm::vec3(sum / static_cast<f64>(count)), true }
                                                    : ResolvedCrownColor{ glm::vec3(0.0f), false };
            {
                std::scoped_lock lock(s_CacheMutex);
                s_Cache[key] = CachedMean{ fileSize, writeTime, cutoff, resolved };
            }
            return resolved;
        }

        // Effective linear crown colour for a species layer: multiplies its
        // authored BaseColor by the mean opaque albedo of its foliage texture
        // when the mesh carries a material library (so textured conifers with
        // neutral BaseColor still project their true evergreen+snow crown hue
        // onto the distant canopy map, while untextured layers keep BaseColor).
        // A decoded texture with zero texels surviving AlphaCutoff returns
        // HasVisibleTexels = false so both rasterizers skip its contribution,
        // matching the near foliage shader's discard.
        ResolvedCrownColor ResolveLayerCrownColor(const FoliageLayer& layer)
        {
            if (layer.MeshPath.IsEmpty())
                return { layer.BaseColor, true };
            const auto meshFile = ResolveContentPath(layer.MeshPath.ToView());
            const auto texPath = FindFoliageAlbedoForMesh(meshFile);
            if (texPath.empty())
                return { layer.BaseColor, true };
            const auto mean = MeanOpaqueLinearAlbedo(texPath, layer.AlphaCutoff);
            if (!mean.HasVisibleTexels)
                return { glm::vec3(0.0f), false };
            return { layer.BaseColor * mean.Color, true };
        }

        glm::vec4 PackCrownColor(const ResolvedCrownColor& resolved)
        {
            return glm::vec4(resolved.Color, resolved.HasVisibleTexels ? 1.0f : 0.0f);
        }

        TArray<glm::vec4> ResolveAllCrownColors(const TArray<FoliageLayer>& layers)
        {
            TArray<glm::vec4> out;
            out.Reserve(layers.Num());
            for (const auto& layer : layers)
                out.Add(PackCrownColor(ResolveLayerCrownColor(layer)));
            return out;
        }

        bool SameCrownColors(const TArray<glm::vec4>& lhs, const TArray<glm::vec4>& rhs)
        {
            if (lhs.Num() != rhs.Num())
                return false;
            for (i32 i = 0; i < lhs.Num(); ++i)
            {
                if (!Math::BitwiseEqual(lhs[i], rhs[i]))
                    return false;
            }
            return true;
        }

        ForestImage BakeTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                              const TArray<glm::vec4>& crownColors, const ForestPlacements& trees,
                              std::span<const ForestCorridor> clearings);

        ForestImage BakeHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                const TArray<FoliageLayer>& layers, const TArray<glm::vec4>& crownColors,
                                const ForestMask& mask, std::span<const ForestCorridor> clearings);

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
        ForestImage BakeTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                              const TArray<glm::vec4>& crownColors, const ForestPlacements& trees,
                              std::span<const ForestCorridor> clearings)
        {
            auto image = EmptyImage(size);
            if (!image.Size || !std::isfinite(extent.x) || !std::isfinite(extent.y) ||
                !(extent.x > 0.0f && extent.y > 0.0f))
                return {};
            const auto step = extent / static_cast<f32>(size);
            if (!(step.x > 0.0f && step.y > 0.0f))
                return {};
            const auto texel = [step, size](glm::vec2 p)
            {
                return glm::ivec2(glm::clamp(p / step, glm::vec2(0), glm::vec2(size - 1)));
            };
            if (trees.Num() != layers.Num() || crownColors.Num() != layers.Num())
                return {};
            // Keep the baked canopy sun-independent: directional lighting and
            // shading are evaluated dynamically against the live sun/moon in
            // TerrainLayerSampling.glsl via the coverage-gradient normal relief,
            // so moving time-of-day light never conflicts with baked highlights or
            // fixed cast shadows.
            i32 index = 0;
            for (const auto& placements : trees)
            {
                const auto& layer = layers[index];
                const glm::vec4 packedCrown = crownColors[index++];
                if (packedCrown.a < 0.5f)
                    continue;
                const glm::vec3 crownBase(packedCrown);
                const glm::vec3 baseSafe = glm::max(layer.BaseColor, glm::vec3(1.0e-4f));
                for (const auto& tree : placements)
                {
                    const auto& row = tree.m_Row;
                    const auto root = glm::vec2(row.PositionScale.x, row.PositionScale.z);
                    const f32 height = row.RotationHeight.y;
                    const f32 yaw = row.RotationHeight.x;
                    const f32 radius = kCrownRadiusRatio * row.PositionScale.w * height;
                    if (!(radius > 0.0f) || !std::isfinite(radius) || !std::isfinite(root.x) ||
                        !std::isfinite(root.y) || IsForestCleared(clearings, root))
                        continue;
                    const glm::vec3 relTint =
                        glm::clamp(glm::vec3(row.ColorAlpha) / baseSafe, glm::vec3(0.5f), glm::vec3(1.5f));
                    const f32 heightBoost = glm::mix(0.84f, 1.14f, std::clamp((height - 9.0f) / 14.0f, 0.0f, 1.0f));
                    const glm::vec3 treeColor = crownBase * relTint * heightBoost;
                    const f32 reach = radius * (kCrownMaxStarFactor + 0.02f);
                    const auto lo = texel(root - reach);
                    const auto hi = texel(root + reach);
                    for (i32 y = lo.y; y <= hi.y; ++y)
                        for (i32 x = lo.x; x <= hi.x; ++x)
                        {
                            const auto point = (glm::vec2(x, y) + 0.5f) * step;
                            if (IsForestCleared(clearings, point))
                                continue;
                            auto* pixel = image.Pixels.GetData() + (y * size + x) * 4;
                            const glm::vec2 delta = point - root;
                            const f32 dist = glm::length(delta);
                            const f32 angle = std::atan2(delta.y, delta.x) - yaw;
                            // Scalloped 5-lobe conifer whorl outline rather than a flat polka dot.
                            const f32 star = 1.0f + kCrownLobe5Amp * std::cos(5.0f * angle) +
                                             kCrownLobe9Amp * std::cos(9.0f * angle + 1.1f);
                            const f32 d = dist / (radius * star);
                            if (d < 1.0f)
                            {
                                const f32 cover = 1.0f - glm::smoothstep(kCrownSmoothStart, 1.0f, d);
                                if (cover * 255.0f > pixel[3])
                                {
                                    // Isotropic apex-to-skirt ambient self-occlusion (sun-independent).
                                    const f32 apex = (1.0f - d) * (1.0f - d);
                                    const f32 crownAo = 0.72f + 0.28f * apex;
                                    Store(pixel, treeColor * crownAo, cover);
                                }
                            }
                        }
                }
            }
            return image;
        }

        ForestImage BakeHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                const TArray<FoliageLayer>& layers, const TArray<glm::vec4>& crownColors,
                                const ForestMask& mask, std::span<const ForestCorridor> clearings)
        {
            auto image = EmptyImage(size);
            const auto& heights = tile.GetHeightData();
            const auto resolution = tile.GetResolution();
            if (!image.Size || resolution < 2 || heights.IsEmpty() || crownColors.Num() != layers.Num())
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
                    const auto normal =
                        TerrainData::SampleNormal(heights, resolution, uv.x, uv.y, dimensions.x, dimensions.y, dimensions.z);
                    glm::vec3 color(0);
                    f32 area = 0.0f;
                    for (i32 layerIdx = 0; layerIdx < layers.Num(); ++layerIdx)
                    {
                        const auto& layer = layers[layerIdx];
                        if (!layer.Enabled || !(layer.Density > 0.0f) || crownColors[layerIdx].a < 0.5f)
                            continue;
                        const f32 habitat = FoliagePlacement::HabitatSuitability(layer, height * dimensions.z, height, normal.y);
                        const f32 r =
                            kCrownRadiusRatio * 0.25f * (layer.MinHeight + layer.MaxHeight) * (layer.MinScale + layer.MaxScale);
                        const f32 contribution = weight * habitat * layer.Density * kCrownAreaFactor * r * r;
                        area += contribution;
                        color += glm::vec3(crownColors[layerIdx]) * contribution;
                    }
                    // Independent overlapping crowns cover a fraction 1-exp(-area).
                    if (area > 0.0f)
                        Store(image.Pixels.GetData() + (z * size + x) * 4, color * (0.86f / area), 1.0f - std::exp(-area));
                }
            return image;
        }
    } // namespace

    ForestImage ForestImage::FromTrees(u32 size, glm::vec2 extent, const TArray<FoliageLayer>& layers,
                                       const ForestPlacements& trees,
                                       std::span<const ForestCorridor> clearings)
    {
        return BakeTrees(size, extent, layers, ResolveAllCrownColors(layers), trees, clearings);
    }

    ForestImage ForestImage::FromHabitat(u32 size, const TerrainData& tile, glm::vec2 origin, glm::vec3 dimensions,
                                         const TArray<FoliageLayer>& layers, const ForestMask& mask,
                                         std::span<const ForestCorridor> clearings)
    {
        return BakeHabitat(size, tile, origin, dimensions, layers, ResolveAllCrownColors(layers), mask, clearings);
    }

    bool ForestCanopy::Prepare(const TerrainData& terrain, glm::vec3 dimensions,
                               const TArray<FoliageLayer>& layers, const ForestPlacements& trees,
                               const TArray<Ref<TerrainTile>>& tiles, bool refuseUpload)
    {
        const auto& recipe = terrain.GetRecipe();
        if (!recipe || !recipe->Forest || layers.IsEmpty())
        {
            m_Maps.clear();
            m_ResolvedCrownColors.Reset();
            m_CentreId = 0;
            m_HeightRevision = 0;
            m_ClearingRevision = 0;
            m_ClearsHorizon = false;
            m_Start = m_End = 0.0f;
            return true;
        }
        const auto resolvedColors = ResolveAllCrownColors(layers);
        const u64 centreId = terrain.GetRuntimeId();
        const auto clearings = terrain.GetForestClearings();
        const bool clearingChanged = m_ClearingRevision != terrain.GetClearingRevision();
        // Interior construction changes only the central map. Keep all
        // horizon uploads unless either projection crosses the rim, the
        // habitat changes, a resolved foliage crown texture changes, or a
        // grade might have moved a shared post.
        const bool exterior = std::ranges::any_of(clearings, [dimensions](const ForestCorridor& cut)
                                                  {
            const auto lo = glm::min(cut.From, cut.To) - 0.5f * cut.Width;
            const auto hi = glm::max(cut.From, cut.To) + 0.5f * cut.Width;
            return lo.x < 0 || lo.y < 0 || hi.x > dimensions.x || hi.y > dimensions.y; });
        if (!m_Maps.contains(centreId) || (clearingChanged && (exterior || m_ClearsHorizon)) ||
            m_HeightRevision != terrain.GetHeightRevision() || !Math::BitwiseEqual(m_Dimensions, dimensions) ||
            !(layers == m_Layers) || !SameCrownColors(resolvedColors, m_ResolvedCrownColors) ||
            !(*recipe->Forest == m_Mask))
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
        m_ResolvedCrownColors = resolvedColors;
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
        auto image = BakeTrees(4096, glm::vec2(dimensions), layers, resolvedColors, trees, clearings);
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
                if (auto map = Upload(BakeHabitat(256, *data, origin, dimensions,
                                                  layers, resolvedColors, *recipe->Forest, clearings)))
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
            !(m_Layers == other.m_Layers) ||
            !SameCrownColors(m_ResolvedCrownColors, other.m_ResolvedCrownColors))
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
