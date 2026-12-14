#pragma once

// Transcendental functions that give the same bits on every platform, for
// simulation state that is saved, replayed and compared across Windows and Linux
// (a game's authoritative rules, its state digest). The C library's exp, log,
// sinh and sin are only required to be close, and MSVC's and glibc's differ in
// the last bit for some inputs; these use only IEEE-754 operations that are
// correctly rounded everywhere (+, -, *, /, sqrt) and exact ones (floor,
// remainder, ldexp, frexp), in a fixed order. Accuracy is a few ULP, which is
// plenty for game rules; use the C library where only presentation reads the
// result.
//
// They assume no fused multiply-add contraction, as the rest of the engine's
// deterministic arithmetic does (the default on x86-64).

#include "OloEngine/Core/Base.h"

namespace OloEngine::PortableMath
{
    // e^x. +infinity above about 709.78, 0 below about -745. NaN for NaN.
    [[nodiscard]] f64 Exp(f64 x);
    // The natural logarithm. NaN for x < 0 or NaN, -infinity for 0.
    [[nodiscard]] f64 Log(f64 x);
    [[nodiscard]] f64 Sinh(f64 x);
    [[nodiscard]] f64 Asinh(f64 x);
    // Sine of an angle in radians, for |x| <= kMaxSinArgument (about 160,000
    // turns, far beyond any game angle); NaN outside it rather than a wrong phase.
    inline constexpr f64 kMaxSinArgument = 1.0e6;
    [[nodiscard]] f64 Sin(f64 x);
} // namespace OloEngine::PortableMath
