#pragma once

#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace OloEngine
{
    // Positions are in canvas units relative to the body below the fixed header.
    // Slot i draws sorted row First + i at i * RowHeight - Offset.
    struct UIRowWindow
    {
        u32 First = 0;
        u32 Count = 0;
        f32 Scroll = 0.0f;
        f32 Offset = 0.0f;
        f32 RowHeight = 0.0f;
        f32 ViewportHeight = 0.0f;

        // The viewport and every row include the top edge and exclude the bottom.
        [[nodiscard]] std::optional<u32> Hit(f32 y) const
        {
            if (Count == 0 || !std::isfinite(y) || y < 0.0f || y >= ViewportHeight)
            {
                return std::nullopt;
            }
            const f64 slot = (static_cast<f64>(y) + Offset) / RowHeight;
            if (slot >= Count)
            {
                return std::nullopt; // Empty space below a short list.
            }
            return First + static_cast<u32>(slot);
        }
    };

    [[nodiscard]] inline UIRowWindow ComputeUIRowWindow(u32 rows, f32 rowHeight, f32 viewportHeight, f32 scroll)
    {
        if (rows == 0 || !std::isfinite(rowHeight) || rowHeight <= 0.0f ||
            !std::isfinite(viewportHeight) || viewportHeight <= 0.0f || !std::isfinite(scroll))
        {
            return {};
        }

        // Widen before multiplying or dividing. Even finite inputs can overflow
        // an f32 extent or produce a visible count outside the range of u32.
        const f64 height = rowHeight;
        const f64 limit = std::max(0.0, rows * height - viewportHeight);
        const f64 clamped = std::clamp(static_cast<f64>(scroll), 0.0, limit);
        const auto first = static_cast<u32>(std::min(clamped / height, static_cast<f64>(rows - 1)));
        f32 offset = static_cast<f32>(std::max(0.0, clamped - first * height));
        // A very small viewport can leave less than one float step of a row.
        if (offset >= rowHeight)
        {
            offset = std::nextafter(rowHeight, 0.0f);
        }
        const f64 visible = std::ceil((static_cast<f64>(offset) + viewportHeight) / height);
        const auto count = static_cast<u32>(std::min(visible, static_cast<f64>(rows - first)));
        return { first, count, static_cast<f32>(clamped), offset, rowHeight, viewportHeight };
    }
} // namespace OloEngine
