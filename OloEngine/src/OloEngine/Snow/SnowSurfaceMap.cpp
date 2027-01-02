#include "OloEnginePCH.h"

#include "OloEngine/Snow/SnowSurfaceMap.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Texture.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>

namespace OloEngine
{
    namespace
    {
        // The picture moves at 10 Hz: below what an eye reads as steps, and a
        // tenth of the uploads a per-frame ease would make.
        constexpr f32 kStepSeconds = 0.1f;
        constexpr f32 kEasePerSecond = 2.2f;

        // One count for all maps, so a consumer that remembers a revision also sees
        // that the map behind it was replaced.
        u64 NextRevision()
        {
            static std::atomic<u64> s_Last{ 0 };
            return ++s_Last;
        }

        u8 EncodeShare(f32 value)
        {
            return std::isfinite(value) ? static_cast<u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)) : u8{ 0 };
        }

        // Every channel of a cell, for code that treats them alike.
        constexpr std::array kChannels{
            &SnowSurfaceMap::Cell::Depth, &SnowSurfaceMap::Cell::Powder, &SnowSurfaceMap::Cell::Wet, &SnowSurfaceMap::Cell::Ice,
            &SnowSurfaceMap::Cell::Groomed, &SnowSurfaceMap::Cell::Worn, &SnowSurfaceMap::Cell::Wind, &SnowSurfaceMap::Cell::Canopy
        };

        // Cubic B-spline weights of the four cells around a coordinate, as
        // include/SnowSurfaceMap.glsl weighs them.
        std::array<f32, 4> SplineWeights(f32 t)
        {
            const f32 t2 = t * t;
            const f32 t3 = t2 * t;
            return { (1.0f - 3.0f * t + 3.0f * t2 - t3) / 6.0f, (4.0f - 6.0f * t2 + 3.0f * t3) / 6.0f,
                     (1.0f + 3.0f * t + 3.0f * t2 - 3.0f * t3) / 6.0f, t3 / 6.0f };
        }
    } // namespace

    SnowSurfaceMap::Cell SnowSurfaceMap::Encode(const State& state)
    {
        const f32 depth = std::isfinite(state.DepthMetres) ? std::clamp(state.DepthMetres / kMaxDepthMetres, 0.0f, 1.0f) : 0.0f;
        Cell cell;
        cell.Depth = EncodeShare(std::sqrt(depth));
        // Any snow at all stays distinguishable from bare ground.
        if (depth > 0.0f && cell.Depth == 0)
            cell.Depth = 1;
        cell.Powder = EncodeShare(state.Powder);
        cell.Wet = EncodeShare(state.Wet);
        cell.Ice = EncodeShare(state.Ice);
        cell.Groomed = EncodeShare(state.Groomed);
        cell.Worn = EncodeShare(state.Worn);
        cell.Wind = EncodeShare(state.Wind);
        cell.Canopy = EncodeShare(state.Canopy);
        return cell;
    }

    SnowSurfaceMap::State SnowSurfaceMap::Decode(const Cell& cell)
    {
        const auto share = [](u8 value)
        { return static_cast<f32>(value) / 255.0f; };
        const f32 root = share(cell.Depth);
        return { root * root * kMaxDepthMetres, share(cell.Powder), share(cell.Wet), share(cell.Ice),
                 share(cell.Groomed), share(cell.Worn), share(cell.Wind), share(cell.Canopy) };
    }

    bool SnowSurfaceMap::Configure(u32 columns, u32 rows, glm::vec2 origin, glm::vec2 edgeU, glm::vec2 edgeV)
    {
        const f32 determinant = edgeU.x * edgeV.y - edgeU.y * edgeV.x;
        const bool finite = std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(determinant);
        if (columns == 0 || rows == 0 || columns > kMaxSide || rows > kMaxSide || !finite || std::abs(determinant) < 1e-6f)
            return false;
        // The inverse of [edgeU edgeV], applied to (point - origin).
        const glm::vec2 rowU = glm::vec2(edgeV.y, -edgeV.x) / determinant;
        const glm::vec2 rowV = glm::vec2(-edgeU.y, edgeU.x) / determinant;
        const glm::vec3 worldToU(rowU, -glm::dot(rowU, origin));
        const glm::vec3 worldToV(rowV, -glm::dot(rowV, origin));
        if (columns != m_Columns || rows != m_Rows)
        {
            m_Columns = columns;
            m_Rows = rows;
            m_Target.Reset();
            m_Target.SetNum(static_cast<i32>(columns * rows));
            m_Presented = m_Target;
            m_Settled = true;
            m_StateDirty = true;
            m_Revision = NextRevision();
        }
        m_Origin = origin;
        m_EdgeU = edgeU;
        m_EdgeV = edgeV;
        m_WorldToU = worldToU;
        m_WorldToV = worldToV;
        return true;
    }

    bool SnowSurfaceMap::SetTarget(std::span<const Cell> cells)
    {
        if (cells.empty() || cells.size() != static_cast<sizet>(m_Columns) * m_Rows)
            return false;
        std::ranges::copy(cells, m_Target.GetData());
        m_Settled = std::ranges::equal(cells, GetPresented());
        return true;
    }

    void SnowSurfaceMap::Settle()
    {
        if (m_Settled)
            return;
        m_Presented = m_Target;
        m_Settled = true;
        m_StateDirty = true;
        m_Revision = NextRevision();
        m_SinceStep = 0.0f;
    }

    void SnowSurfaceMap::Advance(f32 seconds)
    {
        if (m_Settled || !std::isfinite(seconds) || seconds <= 0.0f)
            return;
        m_SinceStep += seconds;
        if (m_SinceStep < kStepSeconds)
            return;
        const f32 share = 1.0f - std::exp(-kEasePerSecond * m_SinceStep);
        m_SinceStep = 0.0f;
        bool settled = true;
        for (i32 i = 0; i < m_Presented.Num(); ++i)
        {
            for (const auto channel : kChannels)
            {
                u8& shown = m_Presented[i].*channel;
                const i32 left = static_cast<i32>(m_Target[i].*channel) - shown;
                if (left == 0)
                    continue;
                // At least one step, or the last few would never arrive.
                const i32 step = std::max(1, static_cast<i32>(std::lround(share * static_cast<f32>(std::abs(left)))));
                shown = static_cast<u8>(shown + (left > 0 ? step : -step));
                settled = settled && step == std::abs(left);
            }
        }
        m_Settled = settled;
        m_StateDirty = true;
        m_Revision = NextRevision();
    }

    void SnowSurfaceMap::SetRuns(std::span<const Run> runs, u32 resolution)
    {
        m_RunsDirty = true;
        m_Runs.Reset();
        m_RunColumns = 0;
        m_RunRows = 0;
        const f32 width = glm::length(m_EdgeU);
        const f32 height = glm::length(m_EdgeV);
        if (runs.empty() || resolution == 0 || m_Columns == 0)
            return;
        if (resolution > kMaxSide)
        {
            OLO_CORE_ERROR("SnowSurfaceMap: a run map of {} texels is over the limit of {}; no run is drawn", resolution, kMaxSide);
            return;
        }
        const f32 longer = std::max(width, height);
        m_RunColumns = std::max(1u, static_cast<u32>(std::lround(static_cast<f32>(resolution) * width / longer)));
        m_RunRows = std::max(1u, static_cast<u32>(std::lround(static_cast<f32>(resolution) * height / longer)));
        const glm::vec2 texelU = m_EdgeU / static_cast<f32>(m_RunColumns);
        const glm::vec2 texelV = m_EdgeV / static_cast<f32>(m_RunRows);
        const f32 texel = std::max(glm::length(texelU), glm::length(texelV));
        // A filtered read inside the run must touch only texels that know it.
        const f32 margin = 2.5f * texel;
        // No nearer than the furthest edge distance kept below, or a coarse map drops the
        // texels around a run and a filtered read finds the run between them.
        m_Runs.Init(glm::vec4(0.0f, 0.0f, -std::max(kRunFar, margin), 0.0f), static_cast<i32>(m_RunColumns * m_RunRows));
        const glm::vec2 perMetreU(m_WorldToU.x * static_cast<f32>(m_RunColumns), m_WorldToU.y * static_cast<f32>(m_RunColumns));
        const glm::vec2 perMetreV(m_WorldToV.x * static_cast<f32>(m_RunRows), m_WorldToV.y * static_cast<f32>(m_RunRows));
        const auto toTexel = [&](glm::vec2 point)
        {
            const glm::vec3 p(point, 1.0f);
            return glm::vec2(glm::dot(m_WorldToU, p) * static_cast<f32>(m_RunColumns),
                             glm::dot(m_WorldToV, p) * static_cast<f32>(m_RunRows));
        };
        u32 number = 0;
        for (const Run& run : runs)
        {
            // Golden-ratio steps: neighbouring runs get clearly different seeds.
            const f32 number01 = std::max(glm::fract(static_cast<f32>(++number) * 0.61803399f), 0.01f);
            const f32 seed = run.Trodden ? 2.0f + number01 : run.Combed ? number01
                                                                        : -number01;
            const i32 count = std::min(run.Points.Num(), run.HalfWidths.Num());
            for (i32 i = 1; i < count; ++i)
            {
                const glm::vec2 from = run.Points[i - 1];
                const glm::vec2 delta = run.Points[i] - from;
                const f32 squared = glm::dot(delta, delta);
                const f32 startWidth = run.HalfWidths[i - 1];
                const f32 endWidth = run.HalfWidths[i];
                if (!(squared > 1e-6f) || !std::isfinite(squared) || !(startWidth > 0.0f) || !(endWidth > 0.0f))
                    continue;
                const f32 reach = std::max(startWidth, endWidth) + margin;
                const glm::vec2 a = toTexel(from);
                const glm::vec2 b = toTexel(run.Points[i]);
                const glm::vec2 pad(glm::length(perMetreU) * reach, glm::length(perMetreV) * reach);
                const glm::ivec2 low = glm::max(glm::ivec2(glm::floor(glm::min(a, b) - pad)), glm::ivec2(0));
                const glm::ivec2 high = glm::min(glm::ivec2(glm::ceil(glm::max(a, b) + pad)),
                                                 glm::ivec2(static_cast<i32>(m_RunColumns), static_cast<i32>(m_RunRows)) - 1);
                const glm::vec2 left = glm::vec2(-delta.y, delta.x) / std::sqrt(squared);
                for (i32 z = low.y; z <= high.y; ++z)
                {
                    for (i32 x = low.x; x <= high.x; ++x)
                    {
                        const glm::vec2 point = m_Origin + texelU * (static_cast<f32>(x) + 0.5f) + texelV * (static_cast<f32>(z) + 0.5f);
                        const f32 along = std::clamp(glm::dot(point - from, delta) / squared, 0.0f, 1.0f);
                        const glm::vec2 offset = point - (from + delta * along);
                        const f32 distance = glm::length(offset);
                        const f32 half = std::lerp(startWidth, endWidth, along);
                        const f32 edge = half - distance;
                        glm::vec4& stored = m_Runs[z * static_cast<i32>(m_RunColumns) + x];
                        // The run this texel lies deepest inside, or least far outside.
                        if (edge < -margin || edge <= stored.z)
                            continue;
                        stored = { glm::dot(offset, left) < 0.0f ? -distance : distance, half, edge, seed };
                    }
                }
            }
        }
    }

    void SnowSurfaceMap::SetOutside(f32 lowestY, f32 highestY, const std::array<f32, 8>& depthMetres, const State& typical)
    {
        if (!std::isfinite(lowestY) || !std::isfinite(highestY) || !(highestY > lowestY))
            return;
        // Through the cell encoding, which bounds every share.
        const State bounded = Decode(Encode(typical));
        const glm::vec2 range(lowestY, highestY);
        const glm::vec3 shares(bounded.Powder, bounded.Wet, bounded.Canopy);
        std::array<f32, 8> depths{};
        for (sizet i = 0; i < depths.size(); ++i)
            depths[i] = std::isfinite(depthMetres[i]) ? std::clamp(depthMetres[i], 0.0f, kMaxDepthMetres) : 0.0f;
        // A game may call this every frame.
        if (Math::BitwiseEqual(range, m_OutsideRange) && Math::BitwiseEqual(shares, m_OutsideTypical) &&
            Math::BitwiseEqual(depths, m_OutsideDepth))
            return;
        m_OutsideRange = range;
        m_OutsideTypical = shares;
        m_OutsideDepth = depths;
        m_Revision = NextRevision();
    }

    std::optional<glm::vec2> SnowSurfaceMap::ToMap(glm::vec2 worldXZ) const
    {
        const glm::vec3 p(worldXZ, 1.0f);
        const glm::vec2 uv(glm::dot(m_WorldToU, p), glm::dot(m_WorldToV, p));
        if (m_Columns == 0 || !(uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f))
            return std::nullopt;
        return uv;
    }

    SnowSurfaceMap::State SnowSurfaceMap::SampleState(glm::vec2 worldXZ) const
    {
        const auto uv = ToMap(worldXZ);
        return uv ? SampleCells(*uv) : State{};
    }

    f32 SnowSurfaceMap::SampleDepth(glm::vec3 world) const
    {
        const glm::vec3 p(world.x, world.z, 1.0f);
        const glm::vec2 uv(glm::dot(m_WorldToU, p), glm::dot(m_WorldToV, p));
        const glm::vec2 beyond = glm::max(glm::max(-uv, uv - 1.0f), glm::vec2(0.0f)) *
                                 glm::vec2(static_cast<f32>(m_Columns), static_cast<f32>(m_Rows));
        const f32 outside = glm::smoothstep(0.0f, kOutsideBlendCells, glm::length(beyond));
        if (m_Columns == 0 || !(outside < 1.0f)) // not a number is outside too
            return SampleOutside(world.y);
        const f32 depth = SampleCells(uv).DepthMetres;
        return outside > 0.0f ? std::lerp(depth, SampleOutside(world.y), outside) : depth;
    }

    SnowSurfaceMap::State SnowSurfaceMap::SampleCells(glm::vec2 uv) const
    {
        const glm::vec2 cell = uv * glm::vec2(static_cast<f32>(m_Columns), static_cast<f32>(m_Rows)) - 0.5f;
        const glm::vec2 base = glm::floor(cell);
        const auto across = SplineWeights(cell.x - base.x);
        const auto down = SplineWeights(cell.y - base.y);
        std::array<f32, kChannels.size()> sums{};
        for (i32 z = 0; z < 4; ++z)
        {
            for (i32 x = 0; x < 4; ++x)
            {
                const i32 column = std::clamp(static_cast<i32>(base.x) + x - 1, 0, static_cast<i32>(m_Columns) - 1);
                const i32 row = std::clamp(static_cast<i32>(base.y) + z - 1, 0, static_cast<i32>(m_Rows) - 1);
                const Cell& read = m_Presented[row * static_cast<i32>(m_Columns) + column];
                for (sizet c = 0; c < kChannels.size(); ++c)
                    sums[c] += across[x] * down[z] * static_cast<f32>(read.*kChannels[c]) / 255.0f;
            }
        }
        // A spline smooths across cells, so on its own it would lay snow on a bare
        // one. The plain interpolation is exact at a cell's centre and bounds it.
        const auto depthAt = [&](i32 x, i32 z)
        {
            const i32 column = std::clamp(static_cast<i32>(base.x) + x, 0, static_cast<i32>(m_Columns) - 1);
            const i32 row = std::clamp(static_cast<i32>(base.y) + z, 0, static_cast<i32>(m_Rows) - 1);
            return static_cast<f32>(m_Presented[row * static_cast<i32>(m_Columns) + column].Depth) / 255.0f;
        };
        const f32 plain = std::lerp(std::lerp(depthAt(0, 0), depthAt(1, 0), cell.x - base.x),
                                    std::lerp(depthAt(0, 1), depthAt(1, 1), cell.x - base.x), cell.y - base.y);
        sums[0] = std::min(sums[0], 1.6f * plain);
        return { sums[0] * sums[0] * kMaxDepthMetres, sums[1], sums[2], sums[3], sums[4], sums[5], sums[6], sums[7] };
    }

    SnowSurfaceMap::RunSample SnowSurfaceMap::SampleRun(glm::vec2 worldXZ) const
    {
        const auto uv = ToMap(worldXZ);
        if (!uv || m_Runs.IsEmpty())
            return {};
        const glm::vec2 texel = *uv * glm::vec2(static_cast<f32>(m_RunColumns), static_cast<f32>(m_RunRows)) - 0.5f;
        const glm::vec2 base = glm::floor(texel);
        const glm::vec2 t = texel - base;
        const auto read = [&](i32 x, i32 z)
        {
            const i32 column = std::clamp(static_cast<i32>(base.x) + x, 0, static_cast<i32>(m_RunColumns) - 1);
            const i32 row = std::clamp(static_cast<i32>(base.y) + z, 0, static_cast<i32>(m_RunRows) - 1);
            return m_Runs[row * static_cast<i32>(m_RunColumns) + column];
        };
        const glm::vec4 a = read(0, 0);
        const glm::vec4 b = read(1, 0);
        const glm::vec4 c = read(0, 1);
        const glm::vec4 d = read(1, 1);
        const glm::vec4 value = glm::mix(glm::mix(a, b, t.x), glm::mix(c, d, t.x), t.y);
        // |lateral| has its true kink at the centre line, which the filtered
        // edge distance rounds off. How much is bounded: filtering |x| over cells
        // of diagonal D adds at most (D - |x|)^2 / 2D. A larger difference is the
        // false centre line that appears where the nearest run changes; there the
        // distance does not change by a metre a metre, and nothing is added. At a run's own end
        // it does not either, but there the four texels are of one run: each has its own seed.
        const f32 diagonal = std::numbers::sqrt2_v<f32> * glm::length(m_EdgeU) / static_cast<f32>(m_RunColumns);
        const glm::vec2 gradient = std::lerp(b.x - a.x, d.x - c.x, t.y) * static_cast<f32>(m_RunColumns) * glm::vec2(m_WorldToU) +
                                   std::lerp(c.x - a.x, d.x - b.x, t.x) * static_cast<f32>(m_RunRows) * glm::vec2(m_WorldToV);
        const auto [least, most] = std::minmax({ a.w, b.w, c.w, d.w });
        const f32 trust = most - least > 1e-3f ? 1.0f - glm::smoothstep(0.1f, 0.35f, std::abs(glm::length(gradient) - 1.0f)) : 1.0f;
        const f32 kink = trust * std::max(diagonal - std::abs(value.x), 0.0f);
        return { value.x, value.y, std::min(value.y - std::abs(value.x), value.z + kink * kink / (2.0f * diagonal)), value.w };
    }

    void SnowSurfaceMap::SetCombFront(glm::vec2 worldXZ, glm::vec2 heading)
    {
        const auto run = SampleRun(worldXZ);
        // Beside every run, or on one no machine works: nothing to hide.
        const bool combed = run.Edge > 0.0f && run.Seed > 0.0f && run.Seed < 1.0f;
        m_CombFront = combed && Math::IsFinite(heading) ? glm::vec4(worldXZ, std::atan2(heading.x, heading.y), run.Seed) : glm::vec4(0.0f);
    }

    f32 SnowSurfaceMap::SampleOutside(f32 worldY) const
    {
        if (std::isnan(worldY))
            return 0.0f;
        const f32 t = std::clamp((worldY - m_OutsideRange.x) / std::max(m_OutsideRange.y - m_OutsideRange.x, 1e-3f), 0.0f, 1.0f) * 7.0f;
        const auto index = std::min(static_cast<sizet>(t), sizet{ 6 });
        return std::lerp(m_OutsideDepth[index], m_OutsideDepth[index + 1], t - static_cast<f32>(index));
    }

    f32 SnowSurfaceMap::Coverage(f32 depthMetres, f32 halfCoverDepth, f32 noise)
    {
        if (!(depthMetres > 0.0f))
            return 0.0f;
        // Hollows whiten with a dusting, tufts and stones need a real fall. The
        // band is narrow because a snow patch has an outline, not a fade: the
        // noise breaks the edge up, the depth decides where it runs.
        const f32 half = std::max(halfCoverDepth, 1e-4f) * std::lerp(0.15f, 1.85f, std::clamp(noise, 0.0f, 1.0f));
        const f32 t = std::clamp((depthMetres / half - 0.88f) / 0.24f, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    bool SnowSurfaceMap::Upload()
    {
        OLO_PROFILE_FUNCTION();
        if (m_Columns == 0)
            return false;
        const auto ensure = [](Ref<Texture2D>& texture, u32 width, u32 height, ImageFormat format)
        {
            if (texture && texture->GetWidth() == width && texture->GetHeight() == height)
                return true;
            TextureSpecification spec;
            spec.Width = width;
            spec.Height = height;
            spec.Format = format;
            spec.GenerateMips = false;
            texture = Texture2D::Create(spec);
            return texture != nullptr;
        };
        if (m_StateDirty)
        {
            // Two images side by side: depth, powder, wet, ice on the left;
            // groomed, worn, wind, canopy on the right.
            const u32 width = 2 * m_Columns;
            if (!ensure(m_StateTexture, width, m_Rows, ImageFormat::RGBA8))
            {
                OLO_CORE_ERROR("SnowSurfaceMap: could not create the {}x{} state texture", width, m_Rows);
                return false;
            }
            TArray<u8> pixels;
            pixels.SetNumUninitialized(static_cast<i32>(4 * width * m_Rows));
            for (u32 row = 0; row < m_Rows; ++row)
            {
                for (u32 column = 0; column < m_Columns; ++column)
                {
                    const Cell& cell = m_Presented[static_cast<i32>(row * m_Columns + column)];
                    u8* left = pixels.GetData() + 4 * (static_cast<sizet>(row) * width + column);
                    u8* right = left + 4 * static_cast<sizet>(m_Columns);
                    const std::array<u8, 4> cover{ cell.Depth, cell.Powder, cell.Wet, cell.Ice };
                    const std::array<u8, 4> use{ cell.Groomed, cell.Worn, cell.Wind, cell.Canopy };
                    std::ranges::copy(cover, left);
                    std::ranges::copy(use, right);
                }
            }
            m_StateTexture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));
            m_StateDirty = false;
        }
        if (m_RunsDirty)
        {
            glm::vec4 none(0.0f, 0.0f, -kRunFar, 0.0f);
            const bool empty = m_Runs.IsEmpty();
            const u32 width = empty ? 1u : m_RunColumns;
            const u32 height = empty ? 1u : m_RunRows;
            if (!ensure(m_RunTexture, width, height, ImageFormat::RGBA16F))
            {
                OLO_CORE_ERROR("SnowSurfaceMap: could not create the {}x{} run texture", width, height);
                return false;
            }
            m_RunTexture->SetData(empty ? static_cast<void*>(&none) : static_cast<void*>(m_Runs.GetData()),
                                  width * height * static_cast<u32>(sizeof(glm::vec4)));
            m_RunsDirty = false;
        }
        return true;
    }

    RHI::ResourceHandle SnowSurfaceMap::GetStateHandle() const
    {
        return m_StateTexture ? m_StateTexture->GetRHIHandle() : RHI::ResourceHandle{};
    }

    RHI::ResourceHandle SnowSurfaceMap::GetRunHandle() const
    {
        return m_RunTexture ? m_RunTexture->GetRHIHandle() : RHI::ResourceHandle{};
    }
} // namespace OloEngine
