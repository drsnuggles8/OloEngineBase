#pragma once

// A toboggan run in KestrelStart.olo's own valley (#2185), for the tests and the pictures: from the
// forest west of the First Descent down to the first lift, clear of the road and the village.

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/FunAreas/KestrelFunRuns.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace Kestrel::Tests
{
    // 634 m that fall 90 m, with waves on one stretch: leads across the slope and never gets faster than
    // 34 km/h, so hardly anybody tips over. The straight way down from here is far too steep for a sled.
    inline FunRuns::BuildCommand ValleyRun(const OloEngine::Scene& scene)
    {
        constexpr std::array<std::array<i32, 2>, 9> kPoints{ { { 3145, -3159 }, { 3203, -3181 }, { 3131, -3079 }, { 3217, -3019 }, { 3289, -3038 }, { 3328, -3030 }, { 3365, -2986 }, { 3447, -2980 }, { 3427, -2855 } } };
        FunRuns::BuildCommand run;
        run.Definition = OloEngine::ContentRef::FromId("kestrel.run.toboggan");
        run.Count = static_cast<u32>(kPoints.size());
        for (u32 i = 0; i < run.Count; ++i)
        {
            run.Points[i] = { kPoints[i][0] * 100, kPoints[i][1] * 100 };
            run.WallsCm[i] = i == 0 || i + 1 == run.Count ? 0 : 125;
        }
        run.WavesCm[2] = 30;
        std::ranges::copy(std::string_view("Larch run"), run.Name.begin());
        run.QuotedCost = Construction::GetRunPreview(scene, run).Cost;
        return run;
    }
} // namespace Kestrel::Tests
