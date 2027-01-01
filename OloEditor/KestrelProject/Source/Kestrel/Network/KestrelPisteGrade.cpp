#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteGrade.h"

#include "OloEngine/Content/ContentDatabase.h"

#include <algorithm>
#include <cmath>

namespace Kestrel::PisteNetwork
{
    using namespace OloEngine;

    namespace
    {
        // Heights are whole centimetres: what is drawn at a limit is within it.
        constexpr f64 kTolerance = 0.05;
    } // namespace

    GradeReading SteepestStretch(std::span<const GradePoint> run, f64 metres)
    {
        GradeReading worst;
        if (run.size() < 2)
            return worst;
        const f64 first = run.front().Along, last = run.back().Along, stretch = std::min(metres, last - first);
        if (!(stretch > 0.0))
            return worst;
        sizet low = 0, high = 0;
        const auto heightAt = [&](f64 along, sizet& hint)
        {
            while (hint + 2 < run.size() && run[hint + 1].Along < along)
                ++hint;
            const GradePoint &a = run[hint], &b = run[hint + 1];
            return b.Along > a.Along ? std::lerp(a.Height, b.Height, std::clamp((along - a.Along) / (b.Along - a.Along), 0.0, 1.0)) : b.Height;
        };
        f64 from = 0.0;
        const auto look = [&](f64 start)
        {
            const f64 percent = 100.0 * std::abs(heightAt(start + stretch, high) - heightAt(start, low)) / stretch;
            if (percent > worst.Percent)
            {
                worst.Percent = percent;
                from = start;
            }
        };
        // The mean over a moving stretch is at its most where one of its ends is on a sample. Both lists ascend, so
        // the reading goes through the run once for each.
        for (const GradePoint& point : run)
        {
            if (point.Along + stretch <= last)
                look(point.Along);
        }
        low = high = 0;
        for (const GradePoint& point : run)
        {
            if (point.Along - stretch >= first)
                look(point.Along - stretch);
        }
        const f64 middle = from + 0.5 * stretch;
        worst.At = static_cast<i32>(std::ranges::min_element(run, {}, [&](const GradePoint& point)
                                                             { return std::abs(point.Along - middle); }) -
                                    run.begin());
        return worst;
    }

    GradeReading ReadGrade(const ContentDefinition& rule, std::span<const GradePoint> run)
    {
        const f64 most = rule.GetNumber("MaxGradientPercent").value_or(0.0);
        GradeReading sustained = SteepestStretch(run, rule.GetNumber("SustainedMetres").value_or(0.0));
        sustained.Fits = sustained.Percent <= most + kTolerance;
        if (!sustained.Fits)
            return sustained;
        GradeReading brief = SteepestStretch(run, rule.GetNumber("ShortMetres").value_or(0.0));
        brief.Fits = brief.Percent <= std::max(most, rule.GetNumber("ShortGradientPercent").value_or(0.0)) + kTolerance;
        return brief.Fits ? sustained : brief;
    }
} // namespace Kestrel::PisteNetwork
