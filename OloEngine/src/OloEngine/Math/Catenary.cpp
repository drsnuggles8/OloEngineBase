#include "OloEnginePCH.h"

#include "OloEngine/Math/Catenary.h"
#include "OloEngine/Math/PortableMath.h"

#include <algorithm>
#include <cmath>

namespace OloEngine::Catenary
{
    namespace
    {
        // sinh overflows f64 a little above 710; keep every argument well below.
        constexpr f64 kMaxHalfSpanRatio = 700.0;
    } // namespace

    std::optional<Span> Solve(f64 horizontal, f64 rise, f64 parameter)
    {
        if (!std::isfinite(horizontal) || !std::isfinite(rise) || !std::isfinite(parameter) || horizontal <= 0.0 || parameter <= 0.0)
            return std::nullopt;
        const f64 half = horizontal / (2.0 * parameter);
        if (half > kMaxHalfSpanRatio)
            return std::nullopt;
        // The supports' height difference fixes the vertex: with D = 2a·sinh(L / 2a),
        // h = D·sinh((L − 2·x0) / 2a), so x0 = L / 2 − a·asinh(h / D).
        const f64 chord = 2.0 * parameter * PortableMath::Sinh(half);
        const f64 vertex = horizontal * 0.5 - parameter * PortableMath::Asinh(rise / chord);
        if (!std::isfinite(vertex))
            return std::nullopt;
        return Span{ horizontal, rise, parameter, vertex };
    }

    f64 HeightAt(const Span& span, f64 x)
    {
        // a·(cosh((x − x0) / a) − cosh(x0 / a)) as a product of sinh terms, exact
        // for a taut rope where the cosh difference would cancel.
        const f64 a = span.Parameter;
        return 2.0 * a * PortableMath::Sinh((x - 2.0 * span.Vertex) / (2.0 * a)) * PortableMath::Sinh(x / (2.0 * a));
    }

    f64 SagAt(const Span& span, f64 x)
    {
        return span.Rise * (x / span.Horizontal) - HeightAt(span, x);
    }

    f64 Length(const Span& span)
    {
        const f64 chord = 2.0 * span.Parameter * PortableMath::Sinh(span.Horizontal / (2.0 * span.Parameter));
        return std::sqrt(span.Rise * span.Rise + chord * chord);
    }

    LowPoint Lowest(const Span& span)
    {
        if (span.Vertex <= 0.0)
            return { 0.0, 0.0 };
        if (span.Vertex >= span.Horizontal)
            return { span.Horizontal, span.Rise };
        return { span.Vertex, HeightAt(span, span.Vertex) };
    }

    f64 SlopeAt(const Span& span, f64 x)
    {
        return PortableMath::Sinh((x - span.Vertex) / span.Parameter);
    }

    std::optional<f64> ParameterForMidspanSag(f64 horizontal, f64 rise, f64 sag)
    {
        if (!std::isfinite(horizontal) || !std::isfinite(rise) || !std::isfinite(sag) || horizontal <= 0.0 || sag <= 0.0)
            return std::nullopt;
        const auto sagFor = [&](f64 parameter) -> std::optional<f64>
        {
            const auto span = Solve(horizontal, rise, parameter);
            return span ? std::optional(SagAt(*span, horizontal * 0.5)) : std::nullopt;
        };
        // The sag falls as the parameter grows: bracket it, then bisect in log space.
        f64 slack = horizontal / (2.0 * kMaxHalfSpanRatio) * 1.0001;
        f64 taut = std::max(horizontal, horizontal * horizontal / sag) * 16.0;
        const auto most = sagFor(slack);
        const auto least = sagFor(taut);
        if (!most || !least || *most < sag || *least > sag)
            return std::nullopt;
        for (int i = 0; i < 200 && taut / slack > 1.0 + 1.0e-15; ++i)
        {
            const f64 middle = std::sqrt(slack * taut);
            const auto value = sagFor(middle);
            if (!value)
                return std::nullopt;
            (*value > sag ? slack : taut) = middle;
        }
        return std::sqrt(slack * taut);
    }
} // namespace OloEngine::Catenary
