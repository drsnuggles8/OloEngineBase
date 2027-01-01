#pragma once

// How steep a piste is, for its colour (#24 of the playtest of 1 January). Everything that says how steep a
// piste is reads this: the tool while it is drawn, the colour it gets, the overlay and the piste's panel.
//
// The norms (OENORM S 4611, DIN 32912) let a blue piste fall by 25 % and a red one by 40 % "with the exception of
// short stretches". So two things are measured along the line a guest skis: the mean over a sustained stretch,
// and the mean over a short one, which may be steeper but not by any amount. Both lengths and both limits are
// the PisteRule's (PisteRules.olocontent).

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <span>

namespace OloEngine
{
    struct ContentDefinition;
}

namespace Kestrel::PisteNetwork
{
    // One sample of a piste's line, from its start.
    struct GradePoint
    {
        f64 Along = 0.0;  // metres
        f64 Height = 0.0; // metres
        i32 Section = 0;
        glm::dvec2 At{ 0.0 };
    };

    struct GradeReading
    {
        f64 Percent = 0.0;
        i32 At = 0; // the sample in the middle of that stretch
        bool Fits = true;
    };

    // The steepest mean over any `metres` of the run, or over all of a shorter one. Up counts as down.
    [[nodiscard]] GradeReading SteepestStretch(std::span<const GradePoint> run, f64 metres);

    // How steep the run is for this PisteRule: its steepest sustained stretch or, where only a short one is too
    // steep for it, that one.
    [[nodiscard]] GradeReading ReadGrade(const OloEngine::ContentDefinition& rule, std::span<const GradePoint> run);
} // namespace Kestrel::PisteNetwork
