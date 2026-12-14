#include "OloEnginePCH.h"

#include "OloEngine/Snow/SnowGrid.h"

#include <algorithm>

namespace OloEngine::Snowpack
{
    Grid::Grid(i32 tilesAcross)
    {
        if (tilesAcross <= 0 || tilesAcross > 1024)
            return;
        m_TilesAcross = tilesAcross;
        m_Extra = TArray<i32>(tilesAcross * tilesAcross, -1);
        m_Cells.SetNum(m_Extra.Num());
        for (i32 i = 0, count = Size(); i < count; ++i)
        {
            m_Cells[i].X = (i % tilesAcross) * kSide;
            m_Cells[i].Z = (i / tilesAcross) * kSide;
        }
    }

    i32 Grid::Index(i32 x, i32 z) const
    {
        if (x < 0 || z < 0 || x >= Resolution() || z >= Resolution())
            return -1;
        const i32 tile = x / kSide + z / kSide * m_TilesAcross;
        const i32 offset = x % kSide + (z % kSide) * kSide;
        return offset == 0 || !Refined(tile) ? tile : m_Extra[tile] + offset - 1;
    }

    i64 Grid::IntegratedMass() const
    {
        i64 total = 0;
        for (const Cell& cell : m_Cells)
            total += static_cast<i64>(cell.Snow.Mass()) * cell.Width * cell.Width;
        return total;
    }

    bool Grid::Refine(i32 tile)
    {
        if (tile < 0 || tile >= TileCount() || Refined(tile))
            return false;
        // These are concentrations and intensive values. A copy to each
        // equal-area child preserves both mass and the entire local history.
        m_Cells[tile].Width = 1;
        const Cell first = m_Cells[tile];
        m_Extra[tile] = m_Cells.AddDefaulted(kChildren - 1);
        for (i32 offset = 1; offset < kChildren; ++offset)
        {
            Cell& child = m_Cells[m_Extra[tile] + offset - 1];
            child = first;
            child.X += offset % kSide;
            child.Z += offset / kSide;
        }
        return true;
    }

    void Grid::Drift(i32 source, i32 dx, i32 dz, i32 wind, std::span<const i32> lee, const Parameters& model)
    {
        if (source < 0 || source >= Size() || lee.size() < static_cast<sizet>(Size()))
            return;
        Cell& cell = m_Cells[source];
        const i32 loose = Driftable(cell.Snow, wind, model);
        if (loose == 0 || cell.Outgoing > 0)
            return;
        const auto edge = [&](i32 start, i32 direction)
        { return start + (direction == 0 ? cell.Width / 2 : direction < 0 ? -1
                                                                          : cell.Width); };
        const i32 target = Index(edge(cell.X, dx), edge(cell.Z, dz));
        if (target < 0 || lee[target] <= 0 || lee[target] <= lee[source])
            return;
        Cell& dest = m_Cells[target];
        // Exchange only whole units representable on both sides. A narrow
        // contact cannot funnel an entire coarse tile into one fine cell.
        const i32 limit = std::min(loose, kMaxMass - dest.Snow.Mass() - dest.Incoming);
        const i32 shared = limit * std::min(cell.Width * cell.Width, dest.Width * dest.Width);
        const i32 quantum = std::max(cell.Width * cell.Width, dest.Width * dest.Width);
        const i32 moved = shared / quantum * quantum;
        cell.Outgoing = moved / (cell.Width * cell.Width);
        dest.Incoming += moved / (dest.Width * dest.Width);
    }

    void Grid::FinishDrift()
    {
        for (Cell& cell : m_Cells)
        {
            cell.Snow.Fresh -= cell.Outgoing;
            if (cell.Incoming > 0)
                Deposit(cell.Snow, cell.Incoming, 0, 180);
            cell.Outgoing = 0;
            cell.Incoming = 0;
        }
    }
} // namespace OloEngine::Snowpack
