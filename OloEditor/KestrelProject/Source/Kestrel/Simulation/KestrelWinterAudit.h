#pragma once

// The first winter of a new game, day by day (#2169): how much snow lies on the
// first run, on the upper mountain and in every altitude band, and how much money
// the resort has. The first-winter fixture runs it over many seeds, to see when a
// player can first ski and whether the opening money lasts until then.

#include <nlohmann/json_fwd.hpp>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::WinterAudit
{
    // After every engine step: one row a day, the first time the clock is past the
    // hour before the lifts open. Fills metrics["winter"], arrays of one value a day:
    //   day            days since the world's start date
    //   run_mm         mean snow depth along the First Descent run
    //   bands_mm       median snow depth in each altitude band
    //   bands_white    share of each band's area, in thousandths, under 5 cm or more
    //   cash_minor     cash in the resort's book
    //   runs_open      runs with the snow they need (KestrelRunSnow.h)
    //   opens_in_days  what the first closed run's panel estimates; 0 for none
    void Observe(const OloEngine::Scene& scene, nlohmann::json& metrics);
    // Adds "visitors" and "result_minor": every closed business day's guests and
    // running result, from the first day on.
    void Inspect(const OloEngine::Scene& scene, nlohmann::json& metrics, nlohmann::json& invariants);
    // Whether every observed day was one without an open run.
    [[nodiscard]] bool NoRunEverOpened(const nlohmann::json& metrics);
} // namespace Kestrel::WinterAudit
