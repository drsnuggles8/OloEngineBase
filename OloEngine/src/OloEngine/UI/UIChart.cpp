#include "OloEnginePCH.h"
#include "OloEngine/UI/UIChart.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace OloEngine
{
    void BuildUIChart(std::span<const f64> values, bool bars, TArray<UIChartQuad>& output)
    {
        using Count = TArray<UIChartQuad>::SizeType;
        const sizet count = values.size();
        output.Empty();
        if (count == 0 || !std::in_range<Count>(count))
        {
            return;
        }

        f64 low = bars ? 0.0 : std::numeric_limits<f64>::max();
        f64 high = bars ? 0.0 : std::numeric_limits<f64>::lowest();
        for (const f64 value : values)
        {
            if (std::isfinite(value))
            {
                low = std::min(low, value);
                high = std::max(high, value);
            }
        }

        // Halve before subtracting when opposite extremes could overflow.
        // Normal ranges retain their precision down to subnormal samples.
        constexpr f64 halfMax = std::numeric_limits<f64>::max() * 0.5;
        const f64 scale = low < -halfMax || high > halfMax ? 0.5 : 1.0;
        const auto y = [low, high, scale](f64 value) -> f32
        {
            if (!(high > low))
            {
                return 0.5f;
            }
            return static_cast<f32>((high * scale - value * scale) / (high * scale - low * scale));
        };

        output.Reserve(static_cast<Count>(count));
        if (bars)
        {
            const f32 baseline = y(0.0);
            const f64 width = 1.0 / static_cast<f64>(count);
            for (sizet i = 0; i < count; ++i)
            {
                if (!std::isfinite(values[i]))
                {
                    continue;
                }
                const f32 top = y(values[i]);
                const f64 x = static_cast<f64>(i);
                // Leave one tenth of the time slot free on each side.
                output.Add(UIChartQuad{ { static_cast<f32>((x + 0.1) * width), std::min(top, baseline) },
                                        { static_cast<f32>((x + 0.9) * width), std::max(top, baseline) } });
            }
            return;
        }

        glm::vec2 previous{};
        for (sizet i = 0; i < count; ++i)
        {
            if (!std::isfinite(values[i]))
            {
                continue;
            }
            const f32 x = count > 1 ? static_cast<f32>(i) / static_cast<f32>(count - 1) : 0.5f;
            const glm::vec2 point{ x, y(values[i]) };
            if (i > 0 && std::isfinite(values[i - 1]))
            {
                output.Add(UIChartQuad{ previous, point });
            }
            else if (i + 1 == count || !std::isfinite(values[i + 1]))
            {
                output.Add(UIChartQuad{ point, point });
            }
            previous = point;
        }
    }
} // namespace OloEngine
