#include "OloEnginePCH.h"

#include "OloEngine/Math/Catenary.h"
#include "OloEngine/Math/PortableMath.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace OloEngine::Catenary
{
    namespace
    {
        // sinh overflows f64 a little above 710; keep every argument well below.
        constexpr f64 kMaxHalfSpanRatio = 700.0;

        // sinh(x) / x, its limit 1 at 0: the chord 2a·sinh(L / 2a) as L·SinhOverX(L / 2a),
        // which never forms 2a (a taut rope's parameter may be near the f64 limit).
        f64 SinhOverX(f64 x)
        {
            return std::abs(x) < 1.0e-8 ? 1.0 + x * x / 6.0 : PortableMath::Sinh(x) / x;
        }

        // sqrt(p² + q²) without squaring a huge or tiny operand.
        f64 Norm(f64 p, f64 q)
        {
            const f64 scale = std::max(std::abs(p), std::abs(q));
            if (!(scale > 0.0))
                return 0.0;
            if (std::isinf(scale))
                return scale;
            const f64 a = p / scale;
            const f64 b = q / scale;
            return scale * std::sqrt(a * a + b * b);
        }

        // h / D, the rise over the chord D = 2a·sinh(L / 2a) = L·SinhOverX(half):
        // directly while D is a finite positive number, else as (h / L) / SinhOverX.
        f64 RiseOverChord(f64 horizontal, f64 rise, f64 half)
        {
            const f64 chord = horizontal * SinhOverX(half);
            if (std::isfinite(chord) && chord > 0.0)
                return rise / chord;
            return (rise / horizontal) / SinhOverX(half);
        }

        // a·b·c in an order that overflows only where the product does: the
        // largest times the smallest first.
        f64 Product(f64 a, f64 b, f64 c)
        {
            if (std::abs(a) < std::abs(b))
                std::swap(a, b);
            if (std::abs(b) < std::abs(c))
                std::swap(b, c);
            if (std::abs(a) < std::abs(b))
                std::swap(a, b);
            return (a * c) * b;
        }
    } // namespace

    std::optional<Span> Solve(f64 horizontal, f64 rise, f64 parameter)
    {
        if (!std::isfinite(horizontal) || !std::isfinite(rise) || !std::isfinite(parameter) || horizontal <= 0.0 || parameter <= 0.0)
            return std::nullopt;
        const f64 half = (horizontal * 0.5) / parameter;
        if (!std::isfinite(half) || half > kMaxHalfSpanRatio)
            return std::nullopt;
        // The supports' height difference fixes the vertex: with D = 2a·sinh(L / 2a),
        // h = D·sinh((L − 2·x0) / 2a), so x0 = L / 2 − a·asinh(h / D).
        const f64 vertex = horizontal * 0.5 - parameter * PortableMath::Asinh(RiseOverChord(horizontal, rise, half));
        if (!std::isfinite(vertex))
            return std::nullopt;
        return Span{ horizontal, rise, parameter, vertex };
    }

    f64 HeightAt(const Span& span, f64 x)
    {
        // a·(cosh((x − x0) / a) − cosh(x0 / a)) as a product of sinh terms, exact
        // for a taut rope where the cosh difference would cancel.
        // 2a·sinh(x / 2a) written as x·SinhOverX(x / 2a), so 2a is never formed.
        const f64 a = span.Parameter;
        return Product(PortableMath::Sinh((x * 0.5 - span.Vertex) / a), SinhOverX((x * 0.5) / a), x);
    }

    f64 SagAt(const Span& span, f64 x)
    {
        return span.Rise * (x / span.Horizontal) - HeightAt(span, x);
    }

    f64 MidspanSag(const Span& span)
    {
        // 2a·sinh²(u / 2)·cosh(w), u = L / 2a, sinh(w) = h / D; 2a·sinh(u / 2) is
        // (L / 2)·SinhOverX(u / 2), so 2a is never formed.
        const f64 half = (span.Horizontal * 0.5) / span.Parameter;
        const f64 quarter = half * 0.5;
        return Product(span.Horizontal * 0.5 * SinhOverX(quarter), PortableMath::Sinh(quarter),
                       Norm(1.0, RiseOverChord(span.Horizontal, span.Rise, half)));
    }

    f64 Length(const Span& span)
    {
        const f64 chord = span.Horizontal * SinhOverX((span.Horizontal * 0.5) / span.Parameter);
        return Norm(span.Rise, chord);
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
            return span ? std::optional(MidspanSag(*span)) : std::nullopt;
        };
        // The sag falls as the parameter grows: bracket it, then bisect in log space.
        f64 slack = (horizontal * 0.5) / kMaxHalfSpanRatio * 1.0001;
        // L² / sag formed as L · (L / sag), and kept finite: the bracket only has to
        // hold the answer.
        f64 taut = std::min(std::max(horizontal, horizontal * (horizontal / sag)) * 16.0, std::numeric_limits<f64>::max());
        const auto most = sagFor(slack);
        if (!most || *most < sag)
            return std::nullopt;
        // An inclined span sags more than a level one at the same parameter:
        // widen the taut end until it sags less than asked.
        auto least = sagFor(taut);
        while (least && *least > sag && taut < 1.0e300)
        {
            taut *= 16.0;
            least = sagFor(taut);
        }
        if (!least || *least > sag)
            return std::nullopt;
        for (int i = 0; i < 200 && taut / slack > 1.0 + 1.0e-15; ++i)
        {
            // The geometric mean without the product, which can overflow.
            const f64 middle = std::sqrt(slack) * std::sqrt(taut);
            const auto value = sagFor(middle);
            if (!value)
                return std::nullopt;
            (*value > sag ? slack : taut) = middle;
        }
        return std::sqrt(slack) * std::sqrt(taut);
    }
} // namespace OloEngine::Catenary
