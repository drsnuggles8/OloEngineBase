#include "OloEnginePCH.h"

#include "OloEngine/Snow/SnowRelief.h"

#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Task/ParallelFor.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace OloEngine::SnowRelief
{
    namespace
    {
        u32 Hash(u32 x, u32 y, u32 seed)
        {
            u32 h = x * 0x8DA6B343u ^ y * 0xD8163841u ^ seed * 0xCB1AB31Fu;
            h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
            h = (h ^ (h >> 12)) * 0x297A2D39u;
            return h ^ (h >> 15);
        }

        f32 Random(u32 x, u32 y, u32 seed)
        {
            return static_cast<f32>(Hash(x, y, seed) >> 8) / 16777216.0f;
        }

        // Gradient noise in about [-1, 1] that repeats after `cells` cells, at
        // tile coordinate `uv` in [0, 1).
        f32 Noise(glm::vec2 uv, glm::ivec2 cells, u32 seed)
        {
            const glm::vec2 p = uv * glm::vec2(cells);
            const glm::vec2 base = glm::floor(p);
            const glm::vec2 f = p - base;
            const auto corner = [&](i32 dx, i32 dy)
            {
                const auto wrap = [](i32 value, i32 count)
                { return static_cast<u32>(((value % count) + count) % count); };
                const u32 x = wrap(static_cast<i32>(base.x) + dx, cells.x);
                const u32 y = wrap(static_cast<i32>(base.y) + dy, cells.y);
                const f32 angle = Random(x, y, seed) * glm::two_pi<f32>();
                return std::cos(angle) * (f.x - static_cast<f32>(dx)) + std::sin(angle) * (f.y - static_cast<f32>(dy));
            };
            const glm::vec2 s = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
            return 1.5f * std::lerp(std::lerp(corner(0, 0), corner(1, 0), s.x), std::lerp(corner(0, 1), corner(1, 1), s.x), s.y);
        }

        // Waves of whole periods per tile in every direction, about as strong as Noise.
        // Lattice noise lines its bumps up with the tile, and on wide smooth snow in a
        // low sun that shows as a pattern of squares.
        struct Waves
        {
            static constexpr u32 kCount = 28;
            std::array<glm::vec2, kCount> Turns;
            std::array<f32, kCount> Phase;

            // Wavelengths of 1/`low` to 1/`high` of a tile.
            Waves(f32 low, f32 high, u32 seed)
            {
                for (u32 i = 0, tries = 0; i < kCount; ++tries)
                {
                    const f32 angle = glm::two_pi<f32>() * Random(tries, 0, seed);
                    const f32 length = std::lerp(low, high, Random(tries, 1, seed));
                    const glm::vec2 turns = glm::round(length * glm::vec2(std::cos(angle), std::sin(angle)));
                    if (const f32 rounded = glm::length(turns); rounded < low || rounded > high)
                        continue;
                    Turns[i] = glm::two_pi<f32>() * turns;
                    Phase[i++] = glm::two_pi<f32>() * Random(tries, 2, seed);
                }
            }

            f32 operator()(glm::vec2 uv) const
            {
                f32 sum = 0.0f;
                for (u32 i = 0; i < kCount; ++i)
                    sum += std::cos(glm::dot(Turns[i], uv) + Phase[i]);
                return 0.1f * sum;
            }
        };

        f32 Soft(glm::vec2 uv)
        {
            static const Waves s_Swells(1.4f, 3.7f, 1);
            static const Waves s_Humps(3.7f, 8.0f, 2);
            static const Waves s_Lumps(9.0f, 20.0f, 3);
            static const Waves s_Grain(30.0f, 60.0f, 4);
            return 0.230f * s_Swells(uv) + 0.095f * s_Humps(uv) + 0.012f * s_Lumps(uv) + 0.0020f * s_Grain(uv);
        }

        f32 Wind(glm::vec2 uv)
        {
            const f32 bend = Noise(uv, { 3, 4 }, 11);
            // Sharp crests, long in the wind's direction, leaning downwind.
            const glm::vec2 warped = uv + glm::vec2(0.02f * bend, 0.018f * bend);
            const f32 lean = Noise(warped, { 4, 13 }, 12);
            const f32 crest = 1.0f - std::min(1.0f, 1.6f * std::abs(Noise(warped + glm::vec2(-0.02f * lean, 0.0f), { 4, 13 }, 12)));
            const f32 fine = 1.0f - std::min(1.0f, 1.6f * std::abs(Noise(warped, { 11, 34 }, 13)));
            // Ripples across the wind, in patches.
            const f32 drift = Noise(uv, { 9, 13 }, 14);
            const f32 ripple = Noise(uv + glm::vec2(0.012f, 0.006f) * drift, { 70, 22 }, 16);
            const f32 patch = std::clamp(0.1f + 1.6f * Noise(uv, { 4, 4 }, 15), 0.0f, 1.0f);
            return 0.085f * crest * crest + 0.020f * fine * fine + 0.012f * ripple * patch + 0.03f * bend;
        }

        // Bowls with sharp rims between them.
        f32 Cups(glm::vec2 uv, i32 cells, u32 seed)
        {
            const glm::vec2 p = uv * static_cast<f32>(cells) + 0.35f * glm::vec2(Noise(uv, { 9, 9 }, seed + 5), Noise(uv, { 9, 9 }, seed + 6));
            const glm::ivec2 base(glm::floor(p));
            f32 nearest = 4.0f;
            for (i32 y = -1; y <= 1; ++y)
            {
                for (i32 x = -1; x <= 1; ++x)
                {
                    const glm::ivec2 cell = base + glm::ivec2(x, y);
                    const auto wx = static_cast<u32>((cell.x + cells) % cells);
                    const auto wy = static_cast<u32>((cell.y + cells) % cells);
                    const glm::vec2 offset = p - glm::vec2(cell) - glm::vec2(Random(wx, wy, seed), Random(wx, wy, seed + 1));
                    nearest = std::min(nearest, glm::dot(offset, offset));
                }
            }
            return std::min(1.0f, 1.5f * nearest);
        }

        f32 Pits(glm::vec2 uv)
        {
            return 0.034f * Cups(uv, 15, 31) * (0.6f + 0.8f * Noise(uv, { 5, 5 }, 41)) + 0.012f * Cups(uv, 37, 51) +
                   0.003f * Noise(uv, { 70, 70 }, 33) + 0.03f * Noise(uv, { 3, 3 }, 34);
        }

        f32 Chop(glm::vec2 uv)
        {
            return 0.10f * Noise(uv, { 9, 7 }, 22) + 0.060f * Noise(uv, { 17, 13 }, 23) + 0.018f * Noise(uv, { 43, 37 }, 25) +
                   0.005f * Noise(uv, { 90, 80 }, 24);
        }

        // Skiers' lines down the tile, swinging from side to side. Each comes back
        // to where it entered, so the tile repeats.
        void AddLines(TArray<f32>& heights, u32 size)
        {
            constexpr u32 kLines = 26;
            const f32 tile = kTileMetres[static_cast<u32>(Layer::Tracks)];
            const f32 texel = tile / static_cast<f32>(size);
            const auto count = static_cast<i32>(size);
            for (u32 line = 0; line < kLines; ++line)
            {
                const auto random = [line](u32 index)
                { return Random(line, index, 21); };
                const f32 start = (static_cast<f32>(line) + random(0)) / static_cast<f32>(kLines) * tile;
                const f32 turns = 2.0f + std::floor(4.0f * random(2));
                const f32 swing = (1.2f + 3.4f * random(1)) / turns;
                const f32 wobble = 0.35f * random(3);
                const f32 phase = random(4) * glm::two_pi<f32>();
                const f32 second = random(5) * glm::two_pi<f32>();
                const f32 half = 0.10f + 0.14f * random(6);
                const f32 depth = 0.045f + 0.05f * random(7);
                for (u32 row = 0; row < size; ++row)
                {
                    const f32 t = glm::two_pi<f32>() * (static_cast<f32>(row) + 0.5f) / static_cast<f32>(size);
                    const f32 centre = start + swing * std::sin(turns * t + phase) + wobble * std::sin((turns + 1.0f) * t + second);
                    const f32 slope = (swing * turns * std::cos(turns * t + phase) + wobble * (turns + 1.0f) * std::cos((turns + 1.0f) * t + second)) *
                                      glm::two_pi<f32>() / tile;
                    // Cut deepest in the bend, with the snow thrown to its outside.
                    const f32 bend = -std::sin(turns * t + phase);
                    const f32 load = 0.35f + 0.65f * std::abs(bend);
                    const f32 width = half * std::sqrt(1.0f + slope * slope);
                    const auto middle = static_cast<i32>(std::floor(centre / texel));
                    const auto reach = static_cast<i32>(std::ceil(4.0f * width / texel));
                    for (i32 dx = -reach; dx <= reach; ++dx)
                    {
                        const f32 across = ((static_cast<f32>(middle + dx) + 0.5f) * texel - centre) / width;
                        if (std::abs(across) > 4.0f)
                            continue;
                        const f32 bank = (std::abs(across) - 1.8f) / 0.75f;
                        const f32 thrown = across * bend < 0.0f ? 0.55f : 0.19f;
                        const i32 column = ((middle + dx) % count + count) % count;
                        heights[static_cast<i32>(row) * count + column] +=
                            depth * load * (thrown * std::exp(-bank * bank) - std::exp(-across * across));
                    }
                }
            }
        }

        // Short curved cuts across the slope: what is left where many people turned.
        void AddCuts(TArray<f32>& heights, u32 size)
        {
            constexpr u32 kCuts = 330;
            const f32 tile = kTileMetres[static_cast<u32>(Layer::Tracks)];
            const f32 texel = tile / static_cast<f32>(size);
            const auto count = static_cast<i32>(size);
            for (u32 cut = 0; cut < kCuts; ++cut)
            {
                const auto random = [cut](u32 index)
                { return Random(cut, index, 61); };
                const glm::vec2 centre(random(0) * tile, random(1) * tile);
                const f32 side = random(2) < 0.5f ? 1.0f : -1.0f;
                const f32 angle = side * (0.35f + 0.95f * random(3));
                const f32 length = 0.6f + 1.7f * random(4);
                const f32 curve = side * (0.10f + 0.25f * random(5));
                const f32 width = 0.07f + 0.13f * random(6);
                const f32 depth = 0.02f + 0.055f * random(7);
                const glm::vec2 along(std::sin(angle), std::cos(angle));
                const glm::vec2 across(along.y, -along.x);
                const f32 radius = length + std::abs(curve) * length * length + 6.0f * width;
                const auto reach = static_cast<i32>(std::ceil(radius / texel));
                const glm::ivec2 middle(glm::floor(centre / texel));
                for (i32 dy = -reach; dy <= reach; ++dy)
                {
                    for (i32 dx = -reach; dx <= reach; ++dx)
                    {
                        const glm::vec2 offset = (glm::vec2(middle + glm::ivec2(dx, dy)) + 0.5f) * texel - centre;
                        const f32 a = glm::dot(offset, along);
                        const f32 s = (glm::dot(offset, across) - curve * a * a) / width * side;
                        if (std::abs(a) >= length || std::abs(s) >= 6.0f)
                            continue;
                        const f32 fade = 1.0f - (a / length) * (a / length);
                        const f32 bank = (s - 2.0f) / 1.1f;
                        const i32 column = ((middle.x + dx) % count + count) % count;
                        const i32 row = ((middle.y + dy) % count + count) % count;
                        heights[row * count + column] += depth * fade * (0.8f * std::exp(-bank * bank) - std::exp(-s * s));
                    }
                }
            }
        }
    } // namespace

    TArray<u16> Bake(Layer layer, u32 size)
    {
        OLO_PROFILE_FUNCTION();
        TArray<f32> heights;
        heights.SetNumUninitialized(static_cast<i32>(size * size));
        ParallelFor("SnowRelief", static_cast<i32>(size), 16, [&](i32 row)
                    {
                        for (u32 column = 0; column < size; ++column)
                        {
                            const glm::vec2 uv = (glm::vec2(static_cast<f32>(column), static_cast<f32>(row)) + 0.5f) / static_cast<f32>(size);
                            f32 height = 0.0f;
                            switch (layer)
                            {
                                case Layer::Soft:
                                    height = Soft(uv);
                                    break;
                                case Layer::Wind:
                                    height = Wind(uv);
                                    break;
                                case Layer::Tracks:
                                    height = Chop(uv);
                                    break;
                                case Layer::Pits:
                                    height = Pits(uv);
                                    break;
                                case Layer::Count:
                                    break;
                            }
                            heights[row * static_cast<i32>(size) + static_cast<i32>(column)] = height;
                        } });
        if (layer == Layer::Tracks)
        {
            AddLines(heights, size);
            AddCuts(heights, size);
        }

        const auto [low, high] = std::minmax_element(heights.begin(), heights.end());
        const f32 lowest = *low;
        const f32 range = std::max(*high - lowest, 1e-6f);
        const f32 perMetre = static_cast<f32>(size) / (2.0f * kTileMetres[static_cast<u32>(layer)]);
        TArray<u16> pixels;
        pixels.SetNumUninitialized(static_cast<i32>(4 * size * size));
        const auto at = [&](u32 x, u32 y)
        { return heights[static_cast<i32>((y % size) * size + x % size)]; };
        for (u32 y = 0; y < size; ++y)
        {
            for (u32 x = 0; x < size; ++x)
            {
                glm::vec2 slope(at(x + 1, y) - at(x + size - 1, y), at(x, y + 1) - at(x, y + size - 1));
                slope *= perMetre / kMaxSlope;
                // Clamp the vector, not its parts, so alpha never disagrees with it.
                if (const f32 length = glm::length(slope); length > 1.0f)
                    slope /= length;
                u16* pixel = pixels.GetData() + 4 * (static_cast<sizet>(y) * size + x);
                pixel[0] = glm::packHalf1x16(slope.x);
                pixel[1] = glm::packHalf1x16(slope.y);
                pixel[2] = glm::packHalf1x16((at(x, y) - lowest) / range);
                pixel[3] = glm::packHalf1x16(glm::dot(slope, slope));
            }
        }
        return pixels;
    }

    namespace
    {
        struct Resident
        {
            Ref<Texture2DArray> Texture;
            bool Failed = false; // reported once
        };
        Resident s_Relief;
    } // namespace

    RHI::ResourceHandle GetTexture()
    {
        if (!s_Relief.Texture && !s_Relief.Failed)
        {
            Texture2DArraySpecification spec;
            spec.Width = kSize;
            spec.Height = kSize;
            spec.Layers = static_cast<u32>(Layer::Count);
            spec.Format = Texture2DArrayFormat::RGBA16F;
            spec.GenerateMipmaps = true;
            spec.RepeatWrap = true;
            spec.MaxAnisotropy = 8.0f;
            s_Relief.Texture = Texture2DArray::Create(spec);
            if (!s_Relief.Texture)
            {
                s_Relief.Failed = true;
                OLO_CORE_ERROR("SnowRelief: could not create the relief texture; snow is drawn without its fine shape");
                return {};
            }
            for (u32 layer = 0; layer < spec.Layers; ++layer)
                s_Relief.Texture->SetLayerData(layer, Bake(static_cast<Layer>(layer)).GetData(), kSize, kSize);
            s_Relief.Texture->GenerateMipmaps();
        }
        return s_Relief.Texture ? s_Relief.Texture->GetRHIHandle() : RHI::ResourceHandle{};
    }

    void Shutdown()
    {
        s_Relief = {};
    }
} // namespace OloEngine::SnowRelief
