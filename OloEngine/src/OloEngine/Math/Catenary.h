#pragma once

// A rope, cable or chain hanging under its own weight between two supports:
// the catenary y = a·cosh((x − x0) / a) + c in the vertical plane through the
// supports. `a` is the catenary parameter, the horizontal tension over the
// rope's weight per metre, in metres: a large parameter is a taut rope, a small
// one a slack rope. Sag at the middle of a level span of length L is
// a·(cosh(L / 2a) − 1), close to L² / 8a for a taut rope.
//
// Everything is closed form in f64, with the sinh-product identities that stay
// exact for a taut rope (a ≫ L), and the transcendental calls are the engine's
// PortableMath, so the answer is the same bits on every platform (a game may
// make it authoritative state) and costs a handful of series evaluations. Useful for ski lifts, power
// lines, cable cars, suspension bridges' main cables and hanging props.

#include "OloEngine/Core/Base.h"

#include <optional>

namespace OloEngine::Catenary
{
    // One span: the rope from a left support at (0, 0) to a right support at
    // (Horizontal, Rise), hanging with catenary parameter Parameter. Build it
    // with Solve.
    struct Span
    {
        f64 Horizontal = 0.0;
        f64 Rise = 0.0;
        f64 Parameter = 0.0;
        // The horizontal position of the curve's vertex, its lowest point were
        // the rope extended past the supports. It lies outside [0, Horizontal]
        // when the rope rises or falls all the way.
        f64 Vertex = 0.0;
    };

    // The span between supports `horizontal` apart (> 0) with the right one
    // `rise` above the left (negative: below), for a catenary parameter (> 0).
    // Empty for an input that is not finite, not positive, or so slack that the
    // curve overflows f64 (horizontal / parameter above about 1400).
    [[nodiscard]] std::optional<Span> Solve(f64 horizontal, f64 rise, f64 parameter);

    // The rope's height at horizontal position x, relative to the left support.
    [[nodiscard]] f64 HeightAt(const Span& span, f64 x);

    // How far the rope hangs below the straight chord between the supports at x:
    // zero at the supports, positive between them. A closed form, not a
    // difference of two heights, so a sag far below the rise is kept.
    [[nodiscard]] f64 SagAt(const Span& span, f64 x);

    // The sag at mid-span, from the closed form 2a·sinh²(L / 4a)·sqrt(1 + (h / D)²)
    // (D = 2a·sinh(L / 2a)) rather than as a difference of two heights, so a
    // sag far smaller than the rise is kept.
    [[nodiscard]] f64 MidspanSag(const Span& span);

    // The rope's length between the supports.
    [[nodiscard]] f64 Length(const Span& span);

    // The rope's lowest point between the supports (inclusive): its horizontal
    // position and its height relative to the left support.
    struct LowPoint
    {
        f64 X = 0.0;
        f64 Height = 0.0;
    };
    [[nodiscard]] LowPoint Lowest(const Span& span);

    // The rope's slope dy/dx at x.
    [[nodiscard]] f64 SlopeAt(const Span& span, f64 x);

    // The catenary parameter at which the rope hangs `sag` below the chord at
    // mid-span (x = horizontal / 2): the inverse of MidspanSag for a design sag.
    // Empty unless horizontal and sag are positive and finite.
    [[nodiscard]] std::optional<f64> ParameterForMidspanSag(f64 horizontal, f64 rise, f64 sag);
} // namespace OloEngine::Catenary
