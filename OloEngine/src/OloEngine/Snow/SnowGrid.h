#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Snow/Snowpack.h"

#include <span>

namespace OloEngine::Snowpack
{
    // Geometry is in units of one fine cell. A tile owns one column or
    // kSide² independent columns. No parent remains active after subdivision.
    class Grid
    {
      public:
        static constexpr i32 kSide = 4;
        static constexpr i32 kChildren = kSide * kSide;

        struct Cell
        {
            Column Snow;
            i32 X = 0;
            i32 Z = 0;
            i32 Width = kSide;
            // Scratch for the two-phase wind exchange. Zero between steps.
            i32 Incoming = 0;
            i32 Outgoing = 0;
        };

        Grid() = default;
        explicit Grid(i32 tilesAcross);

        [[nodiscard]] i32 Resolution() const
        {
            return m_TilesAcross * kSide;
        }
        [[nodiscard]] i32 TileCount() const
        {
            return m_Extra.Num();
        }
        [[nodiscard]] i32 Size() const
        {
            return m_Cells.Num();
        }
        [[nodiscard]] bool Refined(i32 tile) const
        {
            return m_Extra[tile] >= 0;
        }
        [[nodiscard]] i32 Index(i32 x, i32 z) const;
        [[nodiscard]] std::span<Cell> Cells()
        {
            return { m_Cells.GetData(), static_cast<sizet>(Size()) };
        }
        [[nodiscard]] std::span<const Cell> Cells() const
        {
            return { m_Cells.GetData(), static_cast<sizet>(Size()) };
        }
        [[nodiscard]] Cell& operator[](i32 index)
        {
            return m_Cells[index];
        }
        [[nodiscard]] const Cell& operator[](i32 index) const
        {
            return m_Cells[index];
        }
        [[nodiscard]] i64 IntegratedMass() const;

        // Between steps only. Indices stay valid, references do not.
        bool Refine(i32 tile);

        // Call once per source. dx/dz are signed grid steps in [-1,1].
        // Only a downwind slope with a larger lee projection receives snow.
        void Drift(i32 source, i32 dx, i32 dz, i32 wind, std::span<const i32> lee, const Parameters& model = {});
        void FinishDrift();

      private:
        i32 m_TilesAcross = 0;
        TArray<i32> m_Extra;
        TArray<Cell> m_Cells;
    };
} // namespace OloEngine::Snowpack
