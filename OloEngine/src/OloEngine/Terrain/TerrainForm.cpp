#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainForm.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <stb_image/stb_image.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace OloEngine
{
    namespace
    {
        // Loads a square image of exactly `channels`. The flip latch is per-thread
        // state another loader may have left set.
        template<typename T, typename Loader>
        [[nodiscard]] bool LoadSquare(const std::filesystem::path& file, i32 channels, Loader load, TArray<T>& out, u32& side)
        {
            stbi_set_flip_vertically_on_load_thread(0);
            int width = 0, height = 0, found = 0;
            T* const pixels = load(file.string().c_str(), &width, &height, &found, channels);
            if (!pixels)
            {
                OLO_CORE_ERROR("TerrainForm: '{}' did not load: {}", file.string(), stbi_failure_reason());
                return false;
            }
            const bool fits = width == height && width >= 2 && width <= 8192 && found == channels;
            if (fits)
            {
                side = static_cast<u32>(width);
                out.SetNum(width * height * channels);
                std::memcpy(out.GetData(), pixels, static_cast<sizet>(out.Num()) * sizeof(T));
            }
            else
            {
                OLO_CORE_ERROR("TerrainForm: '{}' is {}x{} with {} channels; it must be square with {}", file.string(), width,
                               height, found, channels);
            }
            stbi_image_free(pixels);
            return fits;
        }

        [[nodiscard]] f32 DecodeSlope(u16 stored)
        {
            // build_form.py stores round(slope / range * 2047) + 2048 in the top twelve bits.
            return (static_cast<f32>(stored >> 4) - 2048.0f) / 2047.0f * TerrainForm::kSlopeRange;
        }

        // The maps are painted areas, not posts: a texel's value belongs to its centre.
        struct Bilinear
        {
            u32 X0, X1, Z0, Z1;
            f32 U, V;

            Bilinear(f32 x, f32 z, u32 side)
            {
                const f32 last = static_cast<f32>(side - 1);
                const f32 px = std::clamp(x * static_cast<f32>(side) - 0.5f, 0.0f, last);
                const f32 pz = std::clamp(z * static_cast<f32>(side) - 0.5f, 0.0f, last);
                X0 = static_cast<u32>(px);
                Z0 = static_cast<u32>(pz);
                X1 = std::min(X0 + 1, side - 1);
                Z1 = std::min(Z0 + 1, side - 1);
                U = px - static_cast<f32>(X0);
                V = pz - static_cast<f32>(Z0);
            }
            template<typename At>
            [[nodiscard]] glm::vec2 Read(At&& at) const
            {
                return glm::mix(glm::mix(at(X0, Z0), at(X1, Z0), U), glm::mix(at(X0, Z1), at(X1, Z1), U), V);
            }
        };

        [[nodiscard]] Ref<Texture2D> CreateMap(u32 side, ImageFormat format, void* pixels, u32 bytes)
        {
            TextureSpecification spec;
            spec.Width = side;
            spec.Height = side;
            spec.Format = format;
            spec.GenerateMips = true;
            auto texture = Texture2D::Create(spec);
            if (!texture || !texture->TrySetData(pixels, bytes))
            {
                OLO_CORE_ERROR("TerrainForm: a {0}x{0} map did not reach the GPU", side);
                return nullptr;
            }
            // It covers the tile once: the opposite edges must not blend.
            RenderCommand::SetTextureWrap(texture->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
            return texture;
        }
    } // namespace

    TerrainFormLayers TerrainFormLayers::Resolve(const TerrainFormSource& source, const TerrainMaterial& material)
    {
        const auto find = [&material](const std::string& name)
        {
            if (name.empty())
                return -1;
            for (u32 i = 0; i < material.GetLayerCount(); ++i)
            {
                if (material.GetLayer(i).Name.ToView() == name)
                    return static_cast<i32>(i);
            }
            OLO_CORE_ERROR("TerrainForm: the terrain has no layer named '{}'; the recipe's share for it is not drawn", name);
            return -1;
        };
        TerrainFormLayers layers{ find(source.RockLayer), find(source.ScreeLayer), -1 };
        if (source.Ground)
        {
            // Not an error: a terrain may be given its bare ground later than its form.
            for (u32 i = 0; i < material.GetLayerCount(); ++i)
            {
                if (material.GetLayer(i).Name.ToView() == source.Ground->TurfLayer)
                    layers.Turf = static_cast<i32>(i);
            }
            if (layers.Turf < 0)
                OLO_CORE_WARN("TerrainForm: the terrain has no layer named '{}'; its layers are drawn at every distance, without open ground", source.Ground->TurfLayer);
        }
        return layers;
    }

    Ref<TerrainForm> TerrainForm::Load(const std::filesystem::path& relief, const std::filesystem::path& shares,
                                       const std::filesystem::path& cover)
    {
        OLO_PROFILE_FUNCTION();

        auto form = Ref<TerrainForm>::Create();
        if (!relief.empty() && !LoadSquare(relief, 2, stbi_load_16, form->m_Relief, form->m_ReliefSide))
            return nullptr;
        if (!LoadSquare(shares, 4, stbi_load, form->m_Shares, form->m_SharesSide))
            return nullptr;
        if (!cover.empty() && !LoadSquare(cover, 4, stbi_load, form->m_Cover, form->m_CoverSide))
            return nullptr;
        return form;
    }

    f32 TerrainForm::Kept(f32 heightChangeMetres)
    {
        return 1.0f - glm::smoothstep(kUntouchedMetres, kGradedMetres, std::abs(heightChangeMetres));
    }

    f32 TerrainForm::KeptAt(u32 x, u32 z, u32 side) const
    {
        if (m_Kept.IsEmpty())
            return 1.0f;
        const u32 own = m_ReliefSide != 0 ? m_ReliefSide : m_SharesSide;
        const u32 keptX = static_cast<u32>((u64{ x } * 2 + 1) * own / (u64{ side } * 2));
        const u32 keptZ = static_cast<u32>((u64{ z } * 2 + 1) * own / (u64{ side } * 2));
        return static_cast<f32>(m_Kept[static_cast<i32>(keptZ * own + keptX)]) / 255.0f;
    }

    void TerrainForm::Follow(std::span<const f32> heights, std::span<const f32> surveyed, u32 resolution, f32 heightScale,
                             glm::uvec4 bounds)
    {
        OLO_PROFILE_FUNCTION();

        const sizet posts = static_cast<sizet>(resolution) * resolution;
        if (resolution < 2 || heights.size() != posts || surveyed.size() != posts || bounds.x >= bounds.z ||
            bounds.y >= bounds.w || bounds.z > resolution || bounds.w > resolution)
        {
            OLO_CORE_ERROR("TerrainForm: the edited region does not fit the height field");
            return;
        }
        const u32 side = m_ReliefSide != 0 ? m_ReliefSide : m_SharesSide;
        if (m_Kept.IsEmpty())
            m_Kept.Init(255, side * side);

        // Every texel whose centre has a changed post at a corner of its cell.
        const f32 perPost = static_cast<f32>(side) / static_cast<f32>(resolution - 1);
        const auto low = [&](u32 post)
        { return static_cast<u32>(std::max(0.0f, std::floor((static_cast<f32>(post) - 1.0f) * perPost))); };
        const auto high = [&](u32 post)
        { return std::min(side, static_cast<u32>(std::ceil(static_cast<f32>(post) * perPost)) + 1); };
        const u32 x0 = low(bounds.x), z0 = low(bounds.y), x1 = high(bounds.z), z1 = high(bounds.w);

        const auto change = [&](u32 x, u32 z)
        {
            const sizet i = static_cast<sizet>(z) * resolution + x;
            return (heights[i] - surveyed[i]) * heightScale;
        };
        for (u32 z = z0; z < z1; ++z)
        {
            const f32 pz = (static_cast<f32>(z) + 0.5f) / perPost;
            const u32 row = std::min(static_cast<u32>(pz), resolution - 2);
            for (u32 x = x0; x < x1; ++x)
            {
                const f32 px = (static_cast<f32>(x) + 0.5f) / perPost;
                const u32 col = std::min(static_cast<u32>(px), resolution - 2);
                // The largest change of the four posts, not their mean: a cut on one
                // side and a fill on the other must not cancel out.
                const f32 most = std::max({ std::abs(change(col, row)), std::abs(change(col + 1, row)),
                                            std::abs(change(col, row + 1)), std::abs(change(col + 1, row + 1)) });
                m_Kept[static_cast<i32>(z * side + x)] = static_cast<u8>(std::lround(Kept(most) * 255.0f));
            }
        }

        if (m_ReliefMap)
        {
            const u32 width = x1 - x0;
            const u32 depth = z1 - z0;
            TArray<f32> region;
            region.SetNum(static_cast<i32>(width * depth * 2));
            for (u32 z = 0; z < depth; ++z)
            {
                for (u32 x = 0; x < width; ++x)
                {
                    const i32 texel = static_cast<i32>((z0 + z) * side + x0 + x);
                    const f32 kept = static_cast<f32>(m_Kept[texel]) / 255.0f;
                    const i32 to = static_cast<i32>((z * width + x) * 2);
                    region[to] = DecodeSlope(m_Relief[texel * 2]) * kept;
                    region[to + 1] = DecodeSlope(m_Relief[texel * 2 + 1]) * kept;
                }
            }
            m_ReliefMap->SubImage(x0, z0, width, depth, region.GetData(), static_cast<u32>(region.Num() * sizeof(f32)));
            if (!m_ReliefMap->RegenerateMips())
                OLO_CORE_ERROR("TerrainForm: the relief of graded ground is still drawn from afar: its mip chain was not rebuilt");
        }

        // The same ground in the other two maps. Their texels are not the relief's.
        const auto refresh = [&](Ref<Texture2D> map, u32 mapSide, auto&& texelAt)
        {
            if (!map)
                return;
            const u32 left = x0 * mapSide / side, top = z0 * mapSide / side;
            const u32 width = std::min(mapSide, (x1 * mapSide + side - 1) / side) - left;
            const u32 depth = std::min(mapSide, (z1 * mapSide + side - 1) / side) - top;
            TArray<glm::u8vec4> region;
            region.SetNum(static_cast<i32>(width * depth));
            for (u32 z = 0; z < depth; ++z)
                for (u32 x = 0; x < width; ++x)
                    region[static_cast<i32>(z * width + x)] = texelAt(left + x, top + z);
            map->SubImage(left, top, width, depth, region.GetData(), static_cast<u32>(region.Num() * sizeof(glm::u8vec4)));
            if (!map->RegenerateMips())
                OLO_CORE_ERROR("TerrainForm: graded ground still shows its old rock or heath from afar: a mip chain was not rebuilt");
        };
        refresh(m_SharesMap, m_SharesSide, [this](u32 x, u32 z)
                { return SharesTexel(x, z); });
        refresh(m_CoverMap, m_CoverSide, [this](u32 x, u32 z)
                { return CoverTexel(x, z); });
    }

    glm::vec2 TerrainForm::SharesAt(f32 x, f32 z) const
    {
        return Bilinear(x, z, m_SharesSide).Read([this](u32 col, u32 row)
                                                 {
            const i32 texel = static_cast<i32>((row * m_SharesSide + col) * 4);
            return glm::vec2(m_Shares[texel], m_Shares[texel + 1]) * (KeptAt(col, row, m_SharesSide) / 255.0f); });
    }

    glm::vec2 TerrainForm::ReliefAt(f32 x, f32 z) const
    {
        if (m_ReliefSide == 0)
            return glm::vec2(0.0f);
        return Bilinear(x, z, m_ReliefSide).Read([this](u32 col, u32 row)
                                                 {
            const i32 texel = static_cast<i32>((row * m_ReliefSide + col) * 2);
            return glm::vec2(DecodeSlope(m_Relief[texel]), DecodeSlope(m_Relief[texel + 1])) * KeptAt(col, row, m_ReliefSide); });
    }

    glm::u8vec4 TerrainForm::SharesTexel(u32 x, u32 z) const
    {
        const u8* const texel = m_Shares.GetData() + static_cast<sizet>(z * m_SharesSide + x) * 4;
        const f32 kept = KeptAt(x, z, m_SharesSide);
        return { static_cast<u8>(std::lround(static_cast<f32>(texel[0]) * kept)), static_cast<u8>(std::lround(static_cast<f32>(texel[1]) * kept)),
                 texel[2], static_cast<u8>(std::lround(128.0f + (static_cast<f32>(texel[3]) - 128.0f) * kept)) };
    }

    f32 TerrainForm::DriftAt(f32 x, f32 z) const
    {
        const Bilinear at(x, z, m_SharesSide);
        const auto read = [this](u32 col, u32 row)
        { return static_cast<f32>(SharesTexel(col, row).a) / 255.0f; };
        return glm::mix(glm::mix(read(at.X0, at.Z0), read(at.X1, at.Z0), at.U), glm::mix(read(at.X0, at.Z1), read(at.X1, at.Z1), at.U), at.V);
    }

    glm::u8vec4 TerrainForm::CoverTexel(u32 x, u32 z) const
    {
        const u8* const texel = m_Cover.GetData() + static_cast<sizet>(z * m_CoverSide + x) * 4;
        const f32 kept = KeptAt(x, z, m_CoverSide);
        const auto keep = [kept](u8 value)
        { return static_cast<u8>(std::lround(static_cast<f32>(value) * kept)); };
        return { texel[0], keep(texel[1]), keep(texel[2]), keep(texel[3]) };
    }

    glm::vec4 TerrainForm::CoverAt(f32 x, f32 z) const
    {
        if (m_CoverSide == 0)
            return glm::vec4(0.0f);
        const Bilinear at(x, z, m_CoverSide);
        const auto read = [this](u32 col, u32 row)
        { return glm::vec4(CoverTexel(col, row)) / 255.0f; };
        return glm::mix(glm::mix(read(at.X0, at.Z0), read(at.X1, at.Z0), at.U), glm::mix(read(at.X0, at.Z1), read(at.X1, at.Z1), at.U), at.V);
    }

    bool TerrainForm::UploadToGPU()
    {
        OLO_PROFILE_FUNCTION();

        if (m_ReliefSide != 0 && !m_ReliefMap)
        {
            // Floats: both backends pack a half-float texture's data themselves.
            TArray<f32> slopes;
            slopes.SetNum(m_Relief.Num());
            const i32 texels = static_cast<i32>(m_ReliefSide * m_ReliefSide);
            for (i32 i = 0; i < texels; ++i)
            {
                const f32 kept = m_Kept.IsEmpty() ? 1.0f : static_cast<f32>(m_Kept[i]) / 255.0f;
                slopes[i * 2] = DecodeSlope(m_Relief[i * 2]) * kept;
                slopes[i * 2 + 1] = DecodeSlope(m_Relief[i * 2 + 1]) * kept;
            }
            m_ReliefMap = CreateMap(m_ReliefSide, ImageFormat::RG16F, slopes.GetData(), static_cast<u32>(slopes.Num() * sizeof(f32)));
        }
        const auto upload = [](u32 side, auto&& texelAt)
        {
            TArray<glm::u8vec4> texels;
            texels.SetNum(static_cast<i32>(side * side));
            for (u32 z = 0; z < side; ++z)
                for (u32 x = 0; x < side; ++x)
                    texels[static_cast<i32>(z * side + x)] = texelAt(x, z);
            return CreateMap(side, ImageFormat::RGBA8, texels.GetData(), static_cast<u32>(texels.Num() * sizeof(glm::u8vec4)));
        };
        if (!m_SharesMap)
            m_SharesMap = upload(m_SharesSide, [this](u32 x, u32 z)
                                 { return SharesTexel(x, z); });
        if (m_CoverSide != 0 && !m_CoverMap)
            m_CoverMap = upload(m_CoverSide, [this](u32 x, u32 z)
                                { return CoverTexel(x, z); });
        return m_SharesMap && (m_ReliefSide == 0 || m_ReliefMap) && (m_CoverSide == 0 || m_CoverMap);
    }

    void TerrainForm::Apply(glm::vec2 shares, const TerrainFormLayers& layers, std::array<f32, MAX_TERRAIN_LAYERS>& weights)
    {
        const auto valid = [](i32 layer)
        { return layer >= 0 && layer < static_cast<i32>(MAX_TERRAIN_LAYERS); };
        const bool hasRock = valid(layers.Rock);
        const bool hasScree = valid(layers.Scree) && layers.Scree != layers.Rock;
        if (!hasRock && !hasScree)
            return;

        const f32 rock = hasRock ? std::clamp(shares.x, 0.0f, 1.0f) : 0.0f;
        const f32 scree = hasScree ? std::clamp(shares.y, 0.0f, 1.0f - rock) : 0.0f;
        f32 rest = 0.0f;
        i32 ground = -1; // the first layer that is neither
        for (i32 i = 0; i < static_cast<i32>(MAX_TERRAIN_LAYERS); ++i)
        {
            if ((hasRock && i == layers.Rock) || (hasScree && i == layers.Scree))
                continue;
            ground = ground < 0 ? i : ground;
            rest += weights[static_cast<sizet>(i)];
        }
        const f32 left = 1.0f - rock - scree;
        const f32 scale = rest > 1e-4f ? left / rest : 0.0f;
        for (f32& weight : weights)
            weight *= scale;
        // The rules saw nothing here but rock or scree, and the survey sees less of it.
        if (rest <= 1e-4f)
            weights[static_cast<sizet>(ground)] = left;
        if (hasRock)
            weights[static_cast<sizet>(layers.Rock)] = rock;
        if (hasScree)
            weights[static_cast<sizet>(layers.Scree)] = scree;
    }
} // namespace OloEngine
