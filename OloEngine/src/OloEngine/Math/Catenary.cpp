#include "OloEnginePCH.h"

#include "OloEngine/Math/Catenary.h"
#include "OloEngine/Math/PortableMath.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <initializer_list>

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

        // The product of the factors without an intermediate overflow or
        // underflow: the mantissas multiplied (each in [0.5, 1)) and the binary
        // exponents summed, then scaled once. Scaling by a power of two is exact,
        // so the result is the plain product wherever that is representable.
        f64 Product(std::initializer_list<f64> factors)
        {
            f64 mantissa = 1.0;
            int exponent = 0;
            for (const f64 factor : factors)
            {
                int part = 0;
                mantissa *= std::frexp(factor, &part);
                exponent += part;
                mantissa = std::frexp(mantissa, &part);
                exponent += part;
            }
            return std::ldexp(mantissa, exponent);
        }

        // SinhOverX(big) − SinhOverX(m) for |m| ≤ big, given big² − m² as `gap`
        // (formed by the caller without cancellation): for a taut span the series
        // Σ (big^2k − m^2k) / (2k + 1)!, each difference a multiple of `gap`, so
        // the small result is not a difference of two values near 1.
        f64 SinhOverXDifference(f64 big, f64 m, f64 gap)
        {
            // Above 0.5, with c = |m|, d = big − c = gap / (big + c) (no
            // cancellation) and t its midpoint:
            //   (d / big)·(cosh(t)·SinhOverX(d / 2) − SinhOverX(c)),
            // since sinh(big) − sinh(c) = 2·cosh(t)·sinh(d / 2). The two terms in
            // the bracket differ by at least a few hundredths there, so it keeps
            // the difference however close c comes to big.
            if (big > 0.5)
            {
                const f64 c = std::abs(m);
                const f64 d = gap / (big + c);
                const f64 t = 0.5 * (big + c);
                const f64 coshT = PortableMath::Sinh(t) + PortableMath::Exp(-t); // cosh t = sinh t + e^-t
                return (d / big) * (coshT * SinhOverX(0.5 * d) - SinhOverX(c));
            }
            const f64 big2 = big * big;
            const f64 m2 = m * m;
            f64 inner = 1.0; // (big^2k − m^2k) / gap
            f64 power = 1.0; // m^2(k − 1)
            f64 factorial = 6.0;
            f64 total = 0.0;
            for (int k = 1; k < 40; ++k)
            {
                const f64 term = gap * inner / factorial;
                total += term;
                if (std::abs(term) <= std::abs(total) * 1.0e-18)
                    break;
                power *= m2;
                inner = big2 * inner + power;
                factorial *= static_cast<f64>((2 * k + 2) * (2 * k + 3));
            }
            return total;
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
        // At the right support itself (not near it) the height is the rise the
        // span was solved for, not one rebuilt from a rounded vertex.
        if (!(x < span.Horizontal) && !(x > span.Horizontal))
            return span.Rise;
        const f64 a = span.Parameter;
        return Product({ PortableMath::Sinh((x * 0.5 - span.Vertex) / a), SinhOverX((x * 0.5) / a), x });
    }

    f64 SagAt(const Span& span, f64 x)
    {
        // With s = x / 2a, S = L / 2a, m = 2s − S and sinh(w) = h / D, the sag is
        //   cosh(w)·sinh(S − s)·2a·sinh(s) + sinh(w)·(x − L / 2)·(SinhOverX(S) − SinhOverX(m)),
        // no difference of two nearly equal heights; S² − m² = 4s(S − s) feeds
        // the series for the second term's difference. 2a·sinh(s) is
        // x·SinhOverX(s), so 2a is never formed.
        const f64 a = span.Parameter;
        const f64 whole = (span.Horizontal * 0.5) / a;
        const f64 before = (x * 0.5) / a;
        const f64 after = ((span.Horizontal - x) * 0.5) / a;
        const f64 offset = (x - span.Horizontal * 0.5) / a;
        const f64 ratio = RiseOverChord(span.Horizontal, span.Rise, whole);
        const f64 level = Product({ Norm(1.0, ratio), PortableMath::Sinh(after), x, SinhOverX(before) });
        const f64 incline = Product({ ratio, x - span.Horizontal * 0.5, SinhOverXDifference(whole, offset, 4.0 * before * after) });
        return level + incline;
    }

    f64 MidspanSag(const Span& span)
    {
        // 2a·sinh²(u / 2)·cosh(w), u = L / 2a, sinh(w) = h / D; 2a·sinh(u / 2) is
        // (L / 2)·SinhOverX(u / 2), so 2a is never formed.
        const f64 half = (span.Horizontal * 0.5) / span.Parameter;
        const f64 quarter = half * 0.5;
        return Product({ span.Horizontal * 0.5, SinhOverX(quarter), PortableMath::Sinh(quarter), Norm(1.0, RiseOverChord(span.Horizontal, span.Rise, half)) });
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
        // The slack end is the slackest span Solve accepts, nudged inward only as
        // far as rounding needs.
        f64 slack = (horizontal * 0.5) / kMaxHalfSpanRatio;
        for (int i = 0; i < 64 && !Solve(horizontal, rise, slack); ++i)
            slack = std::nextafter(slack, std::numeric_limits<f64>::infinity());
        // L² / sag formed as L · (L / sag), and kept finite: the bracket only has to
        // hold the answer.
        f64 taut = std::min(std::max(horizontal, horizontal * (horizontal / sag)) * 16.0, std::numeric_limits<f64>::max());
        const auto most = sagFor(slack);
        if (!most || *most < sag)
            return std::nullopt;
        // A taut end Solve cannot use comes in toward the slack one.
        auto least = sagFor(taut);
        for (int i = 0; i < 200 && !least && taut / slack > 1.0 + 1.0e-15; ++i)
        {
            taut = std::sqrt(slack) * std::sqrt(taut);
            least = sagFor(taut);
        }
        // An inclined span sags more than a level one at the same parameter:
        // widen the taut end until it sags less than asked, by sixteenfold steps
        // that shrink near the largest parameter Solve accepts.
        f64 factor = 16.0;
        while (least && *least > sag && factor > 1.0 + 1.0e-12)
        {
            const f64 next = taut * factor;
            const auto nextSag = std::isfinite(next) ? sagFor(next) : std::nullopt;
            if (!nextSag)
            {
                factor = std::sqrt(factor);
                continue;
            }
            taut = next;
            least = nextSag;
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
