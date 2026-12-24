#pragma once

// A toboggan run in KestrelStart.olo's own valley (#2185), for the tests and the pictures: from the
// forest west of the First Descent down to its foot, clear of the road and the village.

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/FunAreas/KestrelFunRuns.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace Kestrel::Tests
{
    // 820 m of zigzag that falls 97 m, with waves on two of its stretches.
    inline FunRuns::BuildCommand ValleyRun(const OloEngine::Scene& scene)
    {
        constexpr std::array<std::array<i32, 2>, 13> kPoints{ { { 3361, -3334 }, { 3307, -3294 }, { 3370, -3270 }, { 3316, -3230 }, { 3380, -3206 }, { 3326, -3166 }, { 3389, -3143 }, { 3335, -3102 }, { 3399, -3079 }, { 3345, -3038 }, { 3409, -3015 }, { 3355, -2974 }, { 3418, -2951 } } };
        FunRuns::BuildCommand run;
        run.Definition = OloEngine::ContentRef::FromId("kestrel.run.toboggan");
        run.Count = static_cast<u32>(kPoints.size());
        for (u32 i = 0; i < run.Count; ++i)
        {
            run.Points[i] = { kPoints[i][0] * 100, kPoints[i][1] * 100 };
            run.WallsCm[i] = i == 0 || i + 1 == run.Count ? 0 : 125;
        }
        run.WavesCm[7] = run.WavesCm[10] = 30;
        std::ranges::copy(std::string_view("Larch run"), run.Name.begin());
        run.QuotedCost = Construction::GetRunPreview(scene, run).Cost;
        return run;
    }
} // namespace Kestrel::Tests
