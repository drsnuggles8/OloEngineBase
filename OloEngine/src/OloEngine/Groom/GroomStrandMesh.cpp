#include "OloEnginePCH.h"
#include "OloEngine/Groom/GroomSoftIntersection.h"
#include "OloEngine/Groom/GroomStrandMesh.h"

#include "OloEngine/Groom/GroomAmbientDepth.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomLod.h"
#include "OloEngine/Groom/GroomShadowWidening.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <functional>
#include <limits>
#include <unordered_map>

namespace OloEngine
{
    namespace
    {
        // The curves this build will actually walk, as a stride over the whole
        // groom rather than a prefix of it.
        //
        // WHY A STRIDE. A prefix of a cooked groom is one contiguous range of
        // curves, and the cook sorts curves by group — so "the first 50 000"
        // is one side of the animal. The visible result is a coat with a bald
        // flank, which reads as a broken import rather than as a budget, and
        // is the exact failure GroomPreview already learned. A stride covers
        // the whole groom at lower density, which is what a budget should look
        // like.
        //
        // WHY THE STRIDE IS PER ROLE (issue #1251). One stride over everything
        // removes the same FRACTION of every coat layer, so a budget that halves
        // a coat also halves the sparse guard hairs that draw its outline — and
        // the animal loses its silhouette before it loses any of the fuzz. The
        // per-role strides below are solved so that the retained fraction of a
        // role is proportional to GroomCoatBudgetWeight(role), saturated at 1.
        // On a groom with no coat authoring every curve is Unassigned, every
        // weight is the same, and the solution is the single stride this code
        // computed before the roles existed.
        struct Selection
        {
            std::array<u32, GroomCoatRoleCount> Stride{};
            std::array<u32, GroomCoatRoleCount> Available{};
            u32 Selected = 0;
            u32 AvailableTotal = 0;
            u32 DroppedByCoat = 0;
            bool SegmentBudgetLimited = false;
            /// True when any group asks for clumping, so the build knows whether
            /// the clump prepass is worth a second walk over the groom.
            bool WantsClumping = false;

            Selection() noexcept
            {
                Stride.fill(1u);
            }
        };

        // A per-role counter, so "every Nth strand of this role" is a rule the
        // selection, the plan and the build all apply identically. They must:
        // a selection that disagreed with the build by one curve would deform a
        // strand that is not drawn and draw a strand that was not deformed.
        struct RoleWalk
        {
            std::array<u32, GroomCoatRoleCount> Taken{};

            [[nodiscard]] bool Take(GroomCoatRole role, const Selection& selection) noexcept
            {
                const auto index = static_cast<sizet>(role);
                const bool selected = (Taken[index] % selection.Stride[index]) == 0u;
                ++Taken[index];
                return selected;
            }
        };

        [[nodiscard]] u32 CountCurveSegments(const GroomCurveView& groom, u32 curveIndex) noexcept
        {
            const u32 points = groom.GetCurvePointCount(curveIndex);
            return points >= 2u ? points - 1u : 0u;
        }

        // What the COAT says about one curve, plus its role — the answer every
        // pass needs and the only place the evaluation is spelled out.
        struct CurveCoat
        {
            GroomCoatRole Role = GroomCoatRole::Unassigned;
            GroomCoatStrandParams Params{};
        };

        [[nodiscard]] CurveCoat CoatOfCurve(const GroomCurveView& groom, u32 curveIndex, const GroomCoatContext* coat)
        {
            CurveCoat result;
            if (coat == nullptr || !coat->IsActive())
            {
                return result;
            }
            const u16 groupId = groom.GetCurveGroupIds()[curveIndex];
            result.Role = coat->GroupDesc(groupId).GetRole();
            result.Params = EvaluateGroomCoatStrand(*coat, curveIndex, groom.GetRootUVs()[curveIndex], groupId);
            return result;
        }

        // Topology and the guides-only switch: the eligibility that existed
        // before the coat did. Kept separate from the coat's own Keep decision so
        // the stats can say which of the two removed a strand.
        [[nodiscard]] bool CurveIsEligible(const GroomCurveView& groom, u32 curveIndex,
                                           const GroomStrandBuildSettings& settings) noexcept
        {
            if (settings.GuidesOnly && !groom.IsGuide(curveIndex))
            {
                return false;
            }
            return groom.GetCurvePointCount(curveIndex) >= 2u;
        }

        [[nodiscard]] Selection SelectCurves(const GroomCurveView& groom, const GroomStrandBuildSettings& settings,
                                             const GroomCoatContext* coat)
        {
            Selection selection;

            std::array<u64, GroomCoatRoleCount> segmentsByRole{};
            const u32 curveCount = groom.GetCurveCount();
            for (u32 curve = 0; curve < curveCount; ++curve)
            {
                if (!CurveIsEligible(groom, curve, settings))
                {
                    continue;
                }
                const CurveCoat curveCoat = CoatOfCurve(groom, curve, coat);
                if (!curveCoat.Params.Keep)
                {
                    ++selection.DroppedByCoat;
                    continue;
                }
                if (curveCoat.Params.Clump > 0.0f)
                {
                    selection.WantsClumping = true;
                }
                const auto role = static_cast<sizet>(curveCoat.Role);
                ++selection.Available[role];
                ++selection.AvailableTotal;
                segmentsByRole[role] += CountCurveSegments(groom, curve);
            }

            if (selection.AvailableTotal == 0u)
            {
                return selection;
            }

            // ── The budget, as a fraction per role ───────────────────
            //
            // Find k in (0, 1] with sum_r count_r * min(1, k * w_r) == budget,
            // for BOTH budgets — strands, and segments expressed as an
            // equivalent strand count through each role's own mean strand
            // length. The tighter of the two answers wins.
            //
            // Bisection rather than a closed form: the saturation makes the sum
            // piecewise linear in k with a breakpoint per distinct weight, and
            // forty halvings of [0, 1] in f64 reach the exact answer to far
            // beyond the precision a u32 stride can express. It is forty
            // iterations of a five-element loop, once per build.
            const auto retainedFor = [](f64 k, sizet role)
            {
                const f64 weight = static_cast<f64>(GroomCoatBudgetWeight(static_cast<GroomCoatRole>(role)));
                return std::min(1.0, k * weight);
            };

            const auto solve = [&](auto&& costOfRole, f64 budget) -> f64
            {
                f64 total = 0.0;
                for (sizet role = 0; role < GroomCoatRoleCount; ++role)
                {
                    total += costOfRole(role);
                }
                if (total <= budget || total <= 0.0)
                {
                    return 1.0;
                }
                f64 lo = 0.0;
                f64 hi = 1.0;
                for (i32 iteration = 0; iteration < 40; ++iteration)
                {
                    const f64 mid = (lo + hi) * 0.5;
                    f64 spent = 0.0;
                    for (sizet role = 0; role < GroomCoatRoleCount; ++role)
                    {
                        spent += costOfRole(role) * retainedFor(mid, role);
                    }
                    if (spent > budget)
                    {
                        hi = mid;
                    }
                    else
                    {
                        lo = mid;
                    }
                }
                return lo;
            };

            const f64 strandK = solve([&selection](sizet role)
                                      { return static_cast<f64>(selection.Available[role]); },
                                      static_cast<f64>(std::max(1u, settings.MaxStrands)));
            const f64 segmentK = solve([&segmentsByRole](sizet role)
                                       { return static_cast<f64>(segmentsByRole[role]); },
                                       static_cast<f64>(std::max(1u, settings.MaxSegments)));

            // The SEGMENT budget is the one that actually sizes the buffer, so
            // when it is the binding one the stats say so — raising "Max
            // Strands" and seeing no change is otherwise indistinguishable from
            // a broken slider.
            selection.SegmentBudgetLimited = segmentK < strandK;
            const f64 k = std::min(strandK, segmentK);

            selection.Selected = 0;
            for (sizet role = 0; role < GroomCoatRoleCount; ++role)
            {
                const f64 fraction = retainedFor(k, role);
                // std::ceil, and the direction is load-bearing.
                //
                // The budget is an UPPER BOUND, so the stride must round the
                // retained fraction DOWN — which means rounding 1/fraction up.
                // Rounding to nearest looks more accurate and is not: 1/0.4 is
                // 2.5, which rounds to a stride of 2 and keeps half the role
                // where the solver had decided on four tenths. Across five roles
                // that overshot MaxStrands by about a third, and MaxStrands has
                // no hard cap downstream the way MaxSegments does — the build
                // enforces the segment budget exactly and simply believes the
                // strand one.
                //
                // Ceil also reproduces the pre-#1251 arithmetic EXACTLY on a
                // groom with no roles, where every weight is equal: the solver's
                // k is then budget/available, and ceil(1/k) is ceil(available/
                // budget), which is the stride the old code computed directly.
                // AGroomWithNoRolesBehavesExactlyAsItDidBefore asserts on that
                // number.
                //
                // THE TOLERANCE IS NOT COSMETIC. The bisection converges on `lo`,
                // the largest k it proved affordable, so it approaches the true
                // root FROM BELOW and never reaches it: for 500 strands into a
                // budget of 100 it returns 0.2 minus about 1e-12, whose inverse
                // is 5.000000000023, and a bare ceil makes that a stride of SIX.
                // Every budget would then thin by one more than it was asked to,
                // and the pre-#1251 parity test above would be off by one with no
                // visible symptom. A relative nudge of 1e-6 is orders of
                // magnitude above the bisection's error and orders of magnitude
                // below a stride step.
                const f64 inverse = 1.0 / std::max(fraction, 1e-9);
                const u32 stride =
                    fraction >= 1.0 ? 1u : std::max(1u, static_cast<u32>(std::ceil(inverse * (1.0 - 1e-6))));
                selection.Stride[role] = stride;
                selection.Selected += (selection.Available[role] + stride - 1u) / stride;
            }
            return selection;
        }

        // ── Clumping (issue #1251) ───────────────────────────────────
        //
        // A clump is a patch of the PELT, quantised in root UV, and its shape is
        // the mean growth vector (tip - root, after the length scale) of the
        // strands that grow in it. A strand is then pulled toward its own root
        // plus that vector — so roots never move and tips converge.
        //
        // COMPUTED OVER EVERY COAT-KEPT CURVE, NOT OVER THE SELECTED ONES, and
        // that is deliberate: the budget's stride is a distance/LOD decision, and
        // letting it into the clump mean would make a tuft change shape as the
        // camera walked toward it. Two walks over the groom rather than one, paid
        // once per cache miss.
        //
        // The accumulator is an unordered_map, which GroomCooker.h forbids
        // ITERATING to produce output. Nothing here iterates it — it is only ever
        // looked up by key — so the output order and every value in it are a pure
        // function of the groom.
        //
        // A CLUMP IS A PATCH OF PELT IN ONE GROUP: keyed by (group, cell), the key
        // the card cook clusters on (GroomLodBuilder's Member). Keyed by the cell
        // alone, every group growing from a cell pulled toward ONE mean -- a guard
        // coat's tufts were bent toward the undercoat under it, and a clumped mane
        // toward whatever short fur shared its chart cell.
        struct ClumpKey
        {
            u64 Cell = 0;
            u16 Group = 0;

            [[nodiscard]] bool operator==(const ClumpKey&) const = default;
        };

        struct ClumpKeyHash
        {
            [[nodiscard]] sizet operator()(const ClumpKey& key) const noexcept
            {
                // The group into the high bits through a golden-ratio multiply,
                // then a 64-bit finaliser: a cell key's two halves are small
                // signed integers, so an unmixed XOR would collide on
                // neighbouring cells of neighbouring groups.
                u64 h = key.Cell ^ (static_cast<u64>(key.Group) * 0x9E3779B97F4A7C15ull);
                h ^= h >> 33;
                h *= 0xFF51AFD7ED558CCDull;
                h ^= h >> 33;
                return static_cast<sizet>(h);
            }
        };

        using ClumpTable = std::unordered_map<ClumpKey, GroomCoatClumpAccum, ClumpKeyHash>;

        [[nodiscard]] ClumpKey ClumpKeyOf(const GroomCurveView& groom, u32 curveIndex, f32 cellSize) noexcept
        {
            return ClumpKey{ GroomCoatClumpCell(groom.GetRootUVs()[curveIndex], cellSize),
                             groom.GetCurveGroupIds()[curveIndex] };
        }

        /// The clump cell a coat groups its strands by: the coat's own, or the
        /// default cell for a coat with no authoring (only a wet coat clumps
        /// without one -- ComputeGroomClumpGrowth).
        [[nodiscard]] f32 ClumpCellSizeOf(const GroomCoatContext* coat) noexcept
        {
            return (coat != nullptr && coat->IsActive()) ? coat->Settings->ClumpCellSize
                                                         : GroomCoatSettings{}.ClumpCellSize;
        }

        /// Every eligible strand the coat keeps, its growth summed into its
        /// (cell, group) bucket. With `kept`, also which curves went in.
        [[nodiscard]] ClumpTable BuildClumpTable(const GroomCurveView& groom, const GroomStrandBuildSettings& settings,
                                                 const GroomCoatContext* coat, std::vector<u8>* kept = nullptr)
        {
            ClumpTable table;
            const bool active = coat != nullptr && coat->IsActive();
            const f32 cellSize = ClumpCellSizeOf(coat);
            const auto& points = groom.GetPoints();
            const u32 curveCount = groom.GetCurveCount();
            for (u32 curve = 0; curve < curveCount; ++curve)
            {
                if (!CurveIsEligible(groom, curve, settings))
                {
                    continue;
                }
                // The LENGTH-SCALED growth, so a clump of strands that were all
                // shortened converges at the shortened tips rather than reaching
                // for where the tips used to be. No coat: the cooked length.
                f32 length = 1.0f;
                if (active)
                {
                    const CurveCoat curveCoat = CoatOfCurve(groom, curve, coat);
                    if (!curveCoat.Params.Keep)
                    {
                        continue;
                    }
                    length = curveCoat.Params.Length;
                }
                const u32 first = groom.GetCurveFirstPoint(curve);
                const u32 count = groom.GetCurvePointCount(curve);
                GroomCoatClumpAccum& accum = table[ClumpKeyOf(groom, curve, cellSize)];
                accum.GrowthSum += (points[first + count - 1u] - points[first]) * length;
                ++accum.Count;
                if (kept != nullptr)
                {
                    (*kept)[curve] = 1u;
                }
            }
            return table;
        }

        [[nodiscard]] glm::vec3 ClumpGrowthFor(const ClumpTable& table, const GroomCurveView& groom, u32 curveIndex,
                                               f32 cellSize) noexcept
        {
            const auto it = table.find(ClumpKeyOf(groom, curveIndex, cellSize));
            return it != table.end() ? it->second.MeanGrowth() : glm::vec3(0.0f);
        }

        void FillRoleStats(GroomStrandMeshStats& stats, const Selection& selection) noexcept
        {
            for (sizet role = 0; role < GroomCoatRoleCount; ++role)
            {
                stats.AvailableByRole[role] = selection.Available[role];
                stats.StrideByRole[role] = selection.Stride[role];
            }
        }
    } // namespace

    void ComputeGroomClumpGrowth(const GroomCurveView& groom, const GroomStrandBuildSettings& settings,
                                 const GroomCoatContext* coat, std::vector<glm::vec3>& outGrowth)
    {
        const u32 curveCount = groom.GetCurveCount();
        outGrowth.assign(curveCount, glm::vec3(0.0f));
        // The coat's own clumps, the very table the dry build clumps with, so a
        // wet coat deepens the tufts it was groomed with.
        std::vector<u8> kept(curveCount, 0u);
        const ClumpTable table = BuildClumpTable(groom, settings, coat, &kept);
        const f32 cellSize = ClumpCellSizeOf(coat);
        for (u32 curve = 0; curve < curveCount; ++curve)
        {
            if (kept[curve] != 0u)
            {
                outGrowth[curve] = ClumpGrowthFor(table, groom, curve, cellSize);
            }
        }
    }

    GroomBuildSource GroomBuildSource::FromAsset(const GroomAsset& groom) noexcept
    {
        GroomBuildSource source;
        source.Curves = groom.GetCurveView();
        source.BaseCurveCount = groom.GetCurveCount();
        source.AmbientDepth = { groom.GetPointAmbientDepth().GetData(),
                                static_cast<sizet>(groom.GetPointAmbientDepth().Num()) };
        return source;
    }

    GroomBuildSource GroomBuildSource::FromLevel(const GroomAsset& base, const GroomLodLevel& level) noexcept
    {
        GroomBuildSource source;
        source.Curves = level.GetCurveView();
        source.SourceCurves = level.SourceCurves;
        // The BASE's count, deliberately: it is what the binding's
        // root-transform array and the guide influence table are sized by, and
        // what SourceCurves indexes into. GroomLodLevel::Validate has already
        // bounded every entry against it, on cook and on load.
        source.BaseCurveCount = base.GetCurveCount();
        source.BaseGroupRanges = base.GetGroupRanges();
        source.CoverageGrowth = { level.PointCoverageGrowth.GetData(), static_cast<sizet>(level.PointCoverageGrowth.Num()) };
        source.CoverageGrowthReach = GroomCardCoverageGrowthReach(base.GetCurveCount(), level.GetCurveCount());
        source.AmbientDepth = { level.PointAmbientDepth.GetData(), static_cast<sizet>(level.PointAmbientDepth.Num()) };
        return source;
    }

    void SelectGroomStrandCurves(const GroomBuildSource& source, const GroomStrandBuildSettings& settings,
                                 TArray<u32>& outCurves, const GroomCoatContext* coat)
    {
        outCurves.Reset();
        const GroomCurveView& groom = source.Curves;

        // Deliberately the SAME eligibility test and the SAME stride arithmetic
        // the build uses, reached through the same helpers rather than
        // reimplemented: a selection that disagreed with the build by one curve
        // would deform a strand that is not drawn and draw a strand that was
        // not deformed, and the second of those is a coat with one stiff hair
        // in it that no assertion would ever catch.
        const Selection selection = SelectCurves(groom, settings, coat);
        outCurves.Reserve(static_cast<i32>(selection.Selected));

        RoleWalk walk;
        u64 segments = 0;
        const u32 curveCount = groom.GetCurveCount();
        for (u32 curve = 0; curve < curveCount; ++curve)
        {
            if (!CurveIsEligible(groom, curve, settings))
            {
                continue;
            }
            const CurveCoat curveCoat = CoatOfCurve(groom, curve, coat);
            if (!curveCoat.Params.Keep)
            {
                continue;
            }
            if (walk.Take(curveCoat.Role, selection))
            {
                // And the SEGMENT BUDGET too, not only the stride. The stride
                // comes from an average strand length, so the build can run out
                // of budget before the last stride-aligned curve and emit
                // nothing for the rest -- while this list still named them. Every
                // such curve is then deformed (paying for a root evaluation and
                // a surface frame) for geometry that is never built, and the
                // binding preview draws a frame at a strand the viewport does
                // not contain.
                //
                // The test is `>=` BEFORE the curve is taken, which is the same
                // test BuildGroomStrandMesh makes at the top of its own curve
                // loop -- so the one curve that STRADDLES the cap is on both
                // lists (it is partly emitted, so it is really deformed) and
                // every curve after it is on neither.
                if (segments >= static_cast<u64>(settings.MaxSegments))
                {
                    break;
                }
                outCurves.Add(curve);
                segments += CountCurveSegments(groom, curve);
            }
        }
    }

    std::vector<f32> GroomCardFibreByGroup(const GroomAsset& base, const GroomLodLevel& level)
    {
        const u32 groups = base.GetGroupCount();
        const auto fibreByGroup = [groups](const GroomCurveView& curves)
        {
            std::vector<f64> area(groups, 0.0);
            const auto& points = curves.GetPoints();
            const auto& widths = curves.GetPointWidths();
            for (u32 curve = 0; curve < curves.GetCurveCount(); ++curve)
            {
                const u16 group = curves.GetCurveGroupIds()[curve];
                if (group >= groups)
                {
                    continue;
                }
                const u32 first = curves.GetCurveFirstPoint(curve);
                for (u32 i = 0; i + 1u < curves.GetCurvePointCount(curve); ++i)
                {
                    area[group] += static_cast<f64>(glm::length(points[first + i + 1u] - points[first + i])) * 0.5 *
                                   (static_cast<f64>(widths[first + i]) + static_cast<f64>(widths[first + i + 1u]));
                }
            }
            return area;
        };
        const std::vector<f64> baseArea = fibreByGroup(base.GetCurveView());
        const std::vector<f64> levelArea = fibreByGroup(level.GetCurveView());
        std::vector<f32> scaleByGroup(groups, 1.0f);
        for (u32 group = 0; group < groups; ++group)
        {
            const f64 scale = levelArea[group] > 0.0 ? baseArea[group] / levelArea[group] : 1.0;
            scaleByGroup[group] = std::isfinite(scale) && scale > 0.0 ? static_cast<f32>(scale) : 1.0f;
        }
        return scaleByGroup;
    }

    void GroomCardFibreScales(const GroomAsset& base, const GroomLodLevel& level, std::span<const f32> byGroup,
                              const GroomStrandBuildSettings& settings, const GroomCoatContext* coat,
                              std::vector<f32>& outPerSegment)
    {
        outPerSegment.clear();
        // The segments in the order the build emits them: the curves its
        // selection walks, each curve's segments in turn, up to the segment cap.
        const GroomBuildSource source = GroomBuildSource::FromLevel(base, level);
        TArray<u32> curves;
        SelectGroomStrandCurves(source, settings, curves, coat);
        for (const u32 curve : curves)
        {
            const u16 group = source.Curves.GetCurveGroupIds()[curve];
            const f32 scale = group < byGroup.size() ? byGroup[group] : 1.0f;
            const u32 segments = CountCurveSegments(source.Curves, curve);
            for (u32 s = 0; s < segments && outPerSegment.size() < settings.MaxSegments; ++s)
            {
                outPerSegment.push_back(scale);
            }
        }
    }

    void GroomCardFibreScales(const GroomAsset& base, const GroomLodLevel& level,
                              const GroomStrandBuildSettings& settings, const GroomCoatContext* coat,
                              std::vector<f32>& outPerSegment)
    {
        const std::vector<f32> byGroup = GroomCardFibreByGroup(base, level);
        GroomCardFibreScales(base, level, byGroup, settings, coat, outPerSegment);
    }

    GroomStrandMeshStats PlanGroomStrandMesh(const GroomBuildSource& source, const GroomStrandBuildSettings& settings,
                                             const GroomCoatContext* coat)
    {
        const GroomCurveView& groom = source.Curves;
        GroomStrandMeshStats stats;
        const Selection selection = SelectCurves(groom, settings, coat);
        stats.StrandsAvailable = selection.AvailableTotal;
        stats.StrandsSelected = selection.Selected;
        stats.StrandsDroppedByCoat = selection.DroppedByCoat;
        stats.SegmentBudgetLimited = selection.SegmentBudgetLimited;
        FillRoleStats(stats, selection);
        // The reported scalar stride is the one the LARGEST role pays, which is
        // the number an inspector showing a single "Stride" field should show: a
        // whisker group's stride of 1 says nothing about why the coat is thin.
        stats.Stride = *std::max_element(selection.Stride.begin(), selection.Stride.end());

        u64 segments = 0;
        RoleWalk walk;
        const u32 curveCount = groom.GetCurveCount();
        for (u32 curve = 0; curve < curveCount; ++curve)
        {
            if (!CurveIsEligible(groom, curve, settings))
            {
                continue;
            }
            const CurveCoat curveCoat = CoatOfCurve(groom, curve, coat);
            if (!curveCoat.Params.Keep)
            {
                continue;
            }
            if (walk.Take(curveCoat.Role, selection))
            {
                ++stats.SelectedByRole[static_cast<sizet>(curveCoat.Role)];
                // TRUNCATES MID-CURVE, exactly as BuildGroomStrandMesh does.
                // Refusing the whole curve instead would make the plan and the
                // build disagree whenever one curve straddles the cap: a groom
                // of one ten-segment curve with MaxSegments 5 would be planned
                // as 0 segments and 0 MiB — with no budget warning — while the
                // pass built 5. The inspector shows the PLAN on every frame, so
                // that divergence is a panel confidently describing a coat that
                // is not the one on screen.
                const u64 remaining = static_cast<u64>(settings.MaxSegments) - segments;
                const u64 wanted = CountCurveSegments(groom, curve);
                if (wanted > remaining)
                {
                    segments += remaining;
                    stats.SegmentBudgetLimited = true;
                    break;
                }
                segments += wanted;
            }
        }

        stats.SegmentCount = static_cast<u32>(segments);
        stats.VertexCount = stats.SegmentCount * 4u;
        stats.IndexCount = stats.SegmentCount * 6u;
        stats.VertexBytes = static_cast<u64>(stats.VertexCount) * sizeof(GroomStrandVertex);
        stats.IndexBytes = static_cast<u64>(stats.IndexCount) * sizeof(u32);
        return stats;
    }

    namespace
    {
        // What one emitted segment is made of BEFORE anything moves it: the two
        // centreline points through the coat's shape, curl and wave, their
        // parameters along the strand, their radii, their packed tints and the
        // segment's identity. Both builds below start from exactly this, which is
        // what makes the GPU-deformed stream (#1427) and the CPU-deformed one
        // describe the same strands.
        struct RestSegment
        {
            u32 Curve = 0;
            u32 SourceCurve = 0;
            u32 Segment = 0;
            glm::vec3 Rest0{ 0.0f };
            glm::vec3 Rest1{ 0.0f };
            f32 T0 = 0.0f;
            f32 T1 = 0.0f;
            f32 Radius0 = 0.0f;
            f32 Radius1 = 0.0f;
            // A card's coverage growth at each end (#1558), 1 on the strand tier.
            f32 Growth0 = 1.0f;
            f32 Growth1 = 1.0f;
            // The cooked ambient depth at each end (#1815), as the vertex lane
            // carries it; 0 where the curve set has none.
            f32 Ambient0 = 0.0f;
            f32 Ambient1 = 0.0f;
            f32 SegmentId = 0.0f;
            // The coat tint at each END (#1533): a strand runs from its root tint
            // to its tip tint, so the two corners at P0 carry one value and the
            // two at P1 another.
            f32 Tint0 = 0.0f;
            f32 Tint1 = 0.0f;
            // The curve's group and coat role, for the shadow caster's runs (#1533).
            u16 Group = 0;
            u8 Role = 0;
        };

        // The strand walk BuildGroomStrandMesh has always done — selection, the
        // coat's shape, the per-role strides and the exact segment budget — with
        // what happens to each segment handed to the caller.
        //
        // ONE WALK FOR BOTH BUILDS, never two copies of it. The rest stream and
        // the CPU-deformed stream must name the same strands in the same order
        // with the same segment budget, or the GPU path draws a coat the CPU
        // reference (and every test that compares against it) never built.
        //
        // `onCurve(curve, sourceCurve)` runs once per curve that will emit, before
        // its first segment; `onSegment(const RestSegment&)` runs per segment.
        // A CARD CARRIES ITS MEMBERS' MEAN JITTER, NOT ONE STRAND'S (#1428).
        //
        // The coat's length, width and shade jitter are per-strand draws of
        // +/- the amplitude. A card stands for the N strands of its cell, so the
        // quantity it should carry is the MEAN of their N draws, whose spread is
        // the amplitude over sqrt(N) -- about 4% of it on the long coat's cards.
        // Drawing a full per-strand jitter per card moved a whole cluster's
        // length together: the long cards' tips stood out of the coat as lone,
        // dense lumps in the self-shadow volume, their own fragments sat inside
        // that density, and the card tier's self-shadow darkened the coat 15%
        // more than the strands' did (the strands' jitter averages out within
        // every voxel). N is per group: the base groom's strands over the
        // level's cards.
        //
        // THE SAME HOLDS FOR CURL AND WAVE (#1533): N helices of independent
        // phase average to one of radius R/sqrt(N), so a card carries its
        // members' curl and wave amplitudes at the same scale, and a coat that
        // curls needs the scales even when it has no jitter at all.
        //
        // Only the WALK takes it. The selection (Plan, SelectGroomStrandCurves)
        // reads the raw coat, which is the same answer because neither jitter nor
        // curl ever decides Keep or Role; one that did would make the two
        // disagree.
        [[nodiscard]] const GroomCoatContext* CardTierCoat(const GroomBuildSource& source, const GroomCoatContext* coat,
                                                           GroomCoatContext& scratch, std::vector<f32>& scales)
        {
            if (coat == nullptr || !coat->IsActive() || source.BaseGroupRanges.empty())
            {
                return coat;
            }
            const GroomCoatSettings& settings = *coat->Settings;
            const bool jitters =
                settings.LengthJitter > 0.0f || settings.WidthJitter > 0.0f || settings.ShadeJitter > 0.0f;
            const bool curls = std::ranges::any_of(coat->Groups, [](const GroomCoatGroupDesc& desc)
                                                   { return desc.CurlRadius > 0.0f || desc.WaveAmplitude > 0.0f; });
            if (!jitters && !curls)
            {
                return coat;
            }
            const sizet groups = source.BaseGroupRanges.size();
            std::vector<u32> cards(groups, 0u);
            for (const u16 group : source.Curves.GetCurveGroupIds())
            {
                if (group < groups)
                {
                    ++cards[group];
                }
            }
            scales.assign(groups, 1.0f);
            for (sizet group = 0; group < groups; ++group)
            {
                const u32 strands = source.BaseGroupRanges[group].CurveCount;
                if (cards[group] > 0u && strands > cards[group])
                {
                    scales[group] = std::sqrt(static_cast<f32>(cards[group]) / static_cast<f32>(strands));
                }
            }
            scratch = *coat;
            scratch.JitterScales = scales;
            return &scratch;
        }

        template<typename OnCurve, typename OnSegment>
        void WalkStrandSegments(const GroomBuildSource& source, const GroomStrandBuildSettings& settings,
                                const GroomCoatContext* coat, GroomStrandMeshStats& stats, OnCurve&& onCurve,
                                OnSegment&& onSegment)
        {
            const GroomCurveView& groom = source.Curves;
            // Asked of the caller's coat, before the card tier's copy of it:
            // the question is what the entity authored.
            const bool coatDrawsTheAssetsFibre = GroomCoatDrawsTheAssetsFibre(coat);
            GroomCoatContext cardCoat;
            std::vector<f32> jitterScales;
            coat = CardTierCoat(source, coat, cardCoat, jitterScales);

            const Selection selection = SelectCurves(groom, settings, coat);
            stats.StrandsAvailable = selection.AvailableTotal;
            stats.StrandsSelected = selection.Selected;
            stats.StrandsDroppedByCoat = selection.DroppedByCoat;
            stats.SegmentBudgetLimited = selection.SegmentBudgetLimited;
            FillRoleStats(stats, selection);
            stats.Stride = *std::max_element(selection.Stride.begin(), selection.Stride.end());

            // Only when something actually asks to clump: the prepass is a whole
            // extra walk over the groom plus a hash-map insert per strand, and a
            // coat with no clumping is the common case.
            const ClumpTable clumps = selection.WantsClumping ? BuildClumpTable(groom, settings, coat) : ClumpTable{};
            const f32 clumpCellSize = ClumpCellSizeOf(coat);

            const auto& points = groom.GetPoints();
            const auto& widths = groom.GetPointWidths();
            // A span of another length is not this curve set's: read as none
            // rather than indexed. And a depth cooked from other fibre than this
            // build draws is not this coat's: left out, and said so.
            // A guides-only build draws a handful of the strands the cook
            // counted, over a coat volume binned from those few: the dense
            // coat's depth would darken them far past either.
            const bool ambientDepthPresent = !points.empty() && source.AmbientDepth.size() == points.size();
            const bool drawsTheCookedFibre = coatDrawsTheAssetsFibre && !settings.GuidesOnly;
            const bool ambientDepthCooked = ambientDepthPresent && drawsTheCookedFibre;
            stats.AmbientDepthWithheld = ambientDepthPresent && !drawsTheCookedFibre;
            if (stats.AmbientDepthWithheld)
            {
                // Said, once a process: a coat that quietly fell back to the
                // march would bring back at range the card/strand mismatch the
                // cook exists to remove, with nothing in the log to say why.
                static std::atomic<bool> s_Reported{ false };
                if (!s_Reported.exchange(true, std::memory_order_relaxed))
                {
                    OLO_CORE_INFO("GroomStrandMesh: a coat's cooked ambient depth is left out of its strand build ({}): "
                                  "it shadows the sky by the coat volume's march alone. Reported once a process; "
                                  "GroomStrandMeshStats::AmbientDepthWithheld says it per build (#1815)",
                                  settings.GuidesOnly ? "a guides-only build"
                                                      : "its GroomCoatComponent hides a role, overrides one, or binds a "
                                                        "region map");
                }
            }

            // Each role widened by the inverse of what its own stride kept
            // (#1428), so the coverage each role carries survives the step and
            // a role the budget did not thin is not widened at all.
            std::array<f32, GroomCoatRoleCount> roleCompensation{};
            // And how many strands each kept one stands for, uncapped (#1558): the
            // shader draws a sub-pixel strand at the coverage that many have.
            std::array<f32, GroomCoatRoleCount> roleStride{};
            for (sizet role = 0; role < GroomCoatRoleCount; ++role)
            {
                roleCompensation[role] = GroomRoleWidthCompensation(selection.Available[role], selection.Stride[role],
                                                                    settings.MaxWidthCompensation);
                roleStride[role] = GroomRoleStandsFor(selection.Available[role], selection.Stride[role]);
            }

            // One curve's REST polyline through the coat, rebuilt per curve into
            // the same storage (#1533): the curl and wave need the whole strand at
            // once, because the frame they follow is transported along it and
            // their phase runs on its arc length.
            TArray<glm::vec3> shaped;
            const auto& groupIds = groom.GetCurveGroupIds();

            RoleWalk walk;
            u32 emittedSegments = 0;
            const u32 curveCount = groom.GetCurveCount();
            for (u32 curve = 0; curve < curveCount; ++curve)
            {
                if (groom.GetCurvePointCount(curve) < 2u)
                {
                    ++stats.CurvesSkippedTooShort;
                    continue;
                }
                if (settings.GuidesOnly && !groom.IsGuide(curve))
                {
                    continue;
                }

                const CurveCoat curveCoat = CoatOfCurve(groom, curve, coat);
                if (!curveCoat.Params.Keep)
                {
                    continue;
                }
                if (!walk.Take(curveCoat.Role, selection))
                {
                    continue;
                }
                ++stats.SelectedByRole[static_cast<sizet>(curveCoat.Role)];

                // The budget is spent: every remaining curve would enter the segment
                // loop below and leave it on the first iteration having emitted
                // nothing. Leaving now is not only cheaper -- it stops
                // StrandsHeldAtRest counting strands that were never going to be
                // drawn, and it makes this loop stop on exactly the curve
                // SelectGroomStrandCurves stops on, which is the property the
                // deformer depends on.
                if (emittedSegments >= settings.MaxSegments)
                {
                    stats.SegmentBudgetLimited = true;
                    break;
                }

                const u32 first = groom.GetCurveFirstPoint(curve);
                const u32 count = groom.GetCurvePointCount(curve);
                const f32 invSpan = 1.0f / static_cast<f32>(count - 1u);

                // The BASE curve this one stands in for. Identity for the base
                // groom; for a cooked card it is the member strand whose rest frame
                // and guides the card borrows (issue #1252). Everything indexed by
                // the BINDING or by the guide influence table goes through it, and
                // everything indexed by this curve set's own geometry does not.
                const u32 sourceCurve = source.SourceCurve(curve);
                onCurve(curve, sourceCurve);

                // ── The coat's shape, in REST space, BEFORE the deformation ──
                //
                // That order is the whole of criterion 2. Length, clump, width,
                // curl and wave are functions of the root UV and the curve index,
                // applied to the asset's own points; the binding's root transform
                // is applied to the result. So a coat authored on a bind-pose pelt
                // arrives on a running animal transformed by the body and by
                // nothing else — the regional map cannot slide, and a curl cannot
                // unwind, because neither was ever consulted in a space the body
                // moves.
                const glm::vec3& curveRoot = points[first];
                const glm::vec3 clumpGrowth = curveCoat.Params.Clump > 0.0f
                                                  ? ClumpGrowthFor(clumps, groom, curve, clumpCellSize)
                                                  : glm::vec3(0.0f);
                shaped.SetNumUninitialized(static_cast<i32>(count), EAllowShrinking::No);
                for (u32 p = 0; p < count; ++p)
                {
                    const f32 t = static_cast<f32>(p) * invSpan;
                    shaped[static_cast<i32>(p)] = ApplyGroomCoatShape(curveRoot, points[first + p], t,
                                                                      curveCoat.Params.Length, curveCoat.Params.Clump,
                                                                      clumpGrowth);
                }
                // AFTER the length and clump: the helix winds about the strand the
                // coat shaped, and the root it never writes is the root the shape
                // kept exactly. A group with no curl skips it and emits the points
                // above untouched, which is what keeps it bit-identical to v3.
                if (curveCoat.Params.CurlsOrWaves())
                {
                    ApplyGroomCoatCurl(std::span<glm::vec3>(shaped.GetData(), count), curveCoat.Params);
                }

                // The tint, per END (#1533). A strand whose tip tint is its root
                // tint — every coat that authors no gradient — takes the one value
                // v3 packed for the whole strand, without evaluating the mix.
                const bool tintRuns = !Math::BitwiseEqual(curveCoat.Params.Tint, curveCoat.Params.TipTint);
                const f32 rootTint = PackGroomCoatTint(curveCoat.Params.Tint);

                for (u32 i = 0; i + 1u < count; ++i)
                {
                    if (emittedSegments >= settings.MaxSegments)
                    {
                        // Enforced exactly here rather than trusted from the
                        // stride: the stride is derived from an AVERAGE strand
                        // length, and a groom whose long strands happen to land on
                        // stride-aligned indices overshoots it. Stopping mid-groom
                        // is reported, never silent.
                        stats.SegmentBudgetLimited = true;
                        break;
                    }

                    RestSegment segment;
                    segment.Curve = curve;
                    segment.SourceCurve = sourceCurve;
                    segment.Segment = i;
                    segment.Rest0 = shaped[static_cast<i32>(i)];
                    segment.Rest1 = shaped[static_cast<i32>(i + 1u)];
                    // The SAME parameter the coat's shape term uses, so the guide
                    // sample and the length multiplier agree about where this point
                    // sits along the strand. It is also the root-to-tip ramp
                    // coordinate the ribbon carries.
                    segment.T0 = static_cast<f32>(i) * invSpan;
                    segment.T1 = static_cast<f32>(i + 1u) * invSpan;
                    // The cooked widths are DIAMETERS (the Alembic/USD
                    // convention); the halving happens exactly once, here. The
                    // coat's width multiplier rides along with it rather than being
                    // folded into the request's WidthScale, because that one is a
                    // per-GROOM unit-scale lever and this one is per strand.
                    const f32 widthScale = curveCoat.Params.Width * roleCompensation[static_cast<sizet>(curveCoat.Role)];
                    segment.Radius0 = widths[first + i] * 0.5f * widthScale;
                    segment.Radius1 = widths[first + i + 1u] * 0.5f * widthScale;
                    if (!source.CoverageGrowth.empty())
                    {
                        segment.Growth0 = GroomCardReachedGrowth(source.CoverageGrowth[first + i], source.CoverageGrowthReach);
                        segment.Growth1 =
                            GroomCardReachedGrowth(source.CoverageGrowth[first + i + 1u], source.CoverageGrowthReach);
                    }
                    else
                    {
                        segment.Growth0 = roleStride[static_cast<sizet>(curveCoat.Role)];
                        segment.Growth1 = segment.Growth0;
                    }
                    if (ambientDepthCooked)
                    {
                        segment.Ambient0 = GroomAmbientDepth::ToVertexLane(source.AmbientDepth[first + i]);
                        segment.Ambient1 = GroomAmbientDepth::ToVertexLane(source.AmbientDepth[first + i + 1u]);
                    }
                    segment.SegmentId = std::bit_cast<f32>(GroomSegmentIdentity(curve, i));
                    segment.Tint0 = tintRuns ? PackGroomCoatTintAt(curveCoat.Params, segment.T0) : rootTint;
                    segment.Tint1 = tintRuns ? PackGroomCoatTintAt(curveCoat.Params, segment.T1) : rootTint;
                    segment.Group = curve < groupIds.size() ? groupIds[curve] : u16{ 0 };
                    segment.Role = static_cast<u8>(curveCoat.Role);
                    onSegment(segment);

                    ++emittedSegments;
                }

                if (emittedSegments >= settings.MaxSegments)
                {
                    break;
                }
            }

            stats.SegmentCount = emittedSegments;
        }

        // One segment into its strand's caster summary (#1533), in REST space:
        // l * outer(t, t) is outer(d, d) / l for the segment d = Rest1 - Rest0.
        void AccumulateCasterStrand(GroomCasterStrand& strand, const RestSegment& segment) noexcept
        {
            strand.Group = segment.Group;
            strand.Role = segment.Role;
            const f32 radius = std::max(segment.Radius0, segment.Radius1);
            strand.BoundsMin = glm::min(strand.BoundsMin, glm::min(segment.Rest0, segment.Rest1) - glm::vec3(radius));
            strand.BoundsMax = glm::max(strand.BoundsMax, glm::max(segment.Rest0, segment.Rest1) + glm::vec3(radius));
            const glm::vec3 d = segment.Rest1 - segment.Rest0;
            const f32 length = glm::length(d);
            if (!(length > 0.0f) || !std::isfinite(length))
            {
                return;
            }
            const f32 inverse = 1.0f / length;
            strand.Length += length;
            strand.Moments[0] += d.x * d.x * inverse;
            strand.Moments[1] += d.y * d.y * inverse;
            strand.Moments[2] += d.z * d.z * inverse;
            strand.Moments[3] += d.x * d.y * inverse;
            strand.Moments[4] += d.x * d.z * inverse;
            strand.Moments[5] += d.y * d.z * inverse;
        }

        // Four corners and six indices for one segment, in the order every
        // consumer of the stream depends on: (-side at P0), (+side at P0),
        // (+side at P1), (-side at P1) — a quad, not a bowtie, because `Other`
        // gives all four the same tangent. GroomCoatShadow and the ray-tracing
        // proxy read the P0 and P1 corners back by these positions.
        //
        // `vertex` arrives with the lanes that do not vary per corner already
        // set; `atP0` and `atP1` fill the three position lanes that do, and the
        // radius, the side, the coordinates and the tint are set here from the
        // segment — the tint per END since #1533, like the radius.
        //
        // `firstVertex` is the stream index of outVertices[0]: zero for a stream
        // built whole, the vertices already sent on for a streamed one (#1608).
        template<typename AtP0, typename AtP1>
        void EmitSegmentQuad(std::vector<GroomStrandVertex>& outVertices, std::vector<u32>& outIndices,
                             GroomStrandVertex vertex, const RestSegment& segment, AtP0&& atP0, AtP1&& atP1,
                             u32 firstVertex = 0u)
        {
            const u32 base = firstVertex + static_cast<u32>(outVertices.size());

            atP0(vertex);
            vertex.Radius = segment.Radius0;
            vertex.CoverageGrowth = segment.Growth0;
            vertex.Tint = segment.Tint0;
            vertex.Side = -1.0f;
            vertex.Coords = { segment.T0, segment.Ambient0 };
            outVertices.push_back(vertex);

            vertex.Side = 1.0f;
            outVertices.push_back(vertex);

            atP1(vertex);
            vertex.Radius = segment.Radius1;
            vertex.CoverageGrowth = segment.Growth1;
            vertex.Tint = segment.Tint1;
            vertex.Side = 1.0f;
            vertex.Coords = { segment.T1, segment.Ambient1 };
            outVertices.push_back(vertex);

            vertex.Side = -1.0f;
            outVertices.push_back(vertex);

            outIndices.push_back(base + 0u);
            outIndices.push_back(base + 1u);
            outIndices.push_back(base + 2u);
            outIndices.push_back(base + 0u);
            outIndices.push_back(base + 2u);
            outIndices.push_back(base + 3u);
        }

        void FinishStreamStats(GroomStrandMeshStats& stats, u32 vertexCount, u32 indexCount, const glm::vec3& boundsMin,
                               const glm::vec3& boundsMax) noexcept
        {
            stats.VertexCount = vertexCount;
            stats.IndexCount = indexCount;
            stats.VertexBytes = static_cast<u64>(stats.VertexCount) * sizeof(GroomStrandVertex);
            stats.IndexBytes = static_cast<u64>(stats.IndexCount) * sizeof(u32);

            // The box is published only if something was emitted. The sentinel
            // (max, lowest) is a perfectly valid-looking box that contains
            // everything, and handing it to a culler as though it were a
            // measurement is how an empty groom becomes a groom that is never
            // culled.
            stats.BoundsValid = stats.SegmentCount != 0u;
            if (stats.BoundsValid)
            {
                stats.BoundsMin = boundsMin;
                stats.BoundsMax = boundsMax;
            }
        }
    } // namespace

    GroomStrandMeshStats BuildGroomStrandMesh(const GroomBuildSource& source,
                                              const GroomStrandBuildSettings& settings,
                                              std::vector<GroomStrandVertex>& outVertices, std::vector<u32>& outIndices,
                                              const GroomStrandDeformation* deformation, const GroomCoatContext* coat,
                                              const GroomStrandSimulation* simulation,
                                              std::vector<u32>* outStrandFirstIndex,
                                              std::vector<GroomCasterStrand>* outCasterStrands,
                                              std::vector<u32>* outStrandCurves)
    {
        // A simulation published with its stand-ins (#1589) is built from their
        // expansion, as the GPU draws it: sampling the simulated subset as it
        // stands would leave every left-out slot at rest. A caller with a
        // reusable expansion hands the expanded view, and this costs nothing.
        GroomGuideExpansion expansion;
        GroomStrandSimulation expanded;
        if (simulation != nullptr && simulation->StandIns != nullptr)
        {
            expanded = expansion.Expand(*simulation);
            simulation = &expanded;
        }
        outVertices.clear();
        outIndices.clear();
        if (outStrandFirstIndex != nullptr)
        {
            outStrandFirstIndex->clear();
        }
        if (outCasterStrands != nullptr)
        {
            outCasterStrands->clear();
        }
        if (outStrandCurves != nullptr)
        {
            outStrandCurves->clear();
        }

        // A deformation that does not span this groom is treated as ABSENT
        // rather than partially applied. Half a deformed coat is the plausible
        // wrong image #1249 exists to prevent; an undeformed one is visibly at
        // the bind pose, and the caller already counted the refusal that got it
        // here (GroomBindingRejectReason).
        // AGAINST THE BASE GROOM'S CURVE COUNT, not this curve set's. A cooked
        // LOD level has fewer curves than the groom it stands in for, and the
        // binding's root-transform array is sized by the BASE — so comparing
        // against the level's count would reject every deformation at card
        // range and the coat would detach from the body at exactly the distance
        // nobody is watching closely (issue #1252).
        const bool deformed = deformation != nullptr && deformation->IsUsable(source.BaseCurveCount);

        // Same rule, and for the same reason: a simulation that does not span
        // this groom is ABSENT rather than partially applied. Half a moving coat
        // is the plausible wrong image; a still one is visibly at its groomed
        // rest shape, and the stats below say how many strands that is.
        const bool simulated = simulation != nullptr && simulation->IsUsable(source.BaseCurveCount);

        const GroomStrandMeshStats plan = PlanGroomStrandMesh(source, settings, coat);
        outVertices.reserve(plan.VertexCount);
        outIndices.reserve(plan.IndexCount);

        glm::vec3 boundsMin{ std::numeric_limits<f32>::max() };
        glm::vec3 boundsMax{ std::numeric_limits<f32>::lowest() };

        // Per-curve state the segment callback reads. One lookup per CURVE, not
        // per point: the root transform is a property of the strand, and
        // re-reading it per segment would be the dominant cost of a long coat
        // for no change in the result.
        const GroomRootBinding* record = nullptr;
        const GroomRootTransform* transform = nullptr;
        bool curveSimulated = false;
        // A wet coat (#1615): the record the GPU path reads from its buffer,
        // applied here through the same function, and this curve's clump growth
        // in its root's bind frame.
        const GroomDeformWetRecord* wet =
            (deformed && deformation->Wet != nullptr && deformation->Wet->Frame.w > 0.5f) ? deformation->Wet : nullptr;
        glm::vec3 curveClump{ 0.0f };

        GroomStrandMeshStats stats;
        const auto onCurve = [&](u32 /*curve*/, u32 sourceCurve)
        {
            if (outStrandFirstIndex != nullptr)
            {
                outStrandFirstIndex->push_back(static_cast<u32>(outIndices.size()));
            }
            if (outCasterStrands != nullptr)
            {
                outCasterStrands->emplace_back();
            }
            if (outStrandCurves != nullptr)
            {
                outStrandCurves->push_back(sourceCurve);
            }
            record = nullptr;
            transform = nullptr;
            if (deformed)
            {
                record = &deformation->Binding->GetRoot(sourceCurve);
                transform = &deformation->RootTransforms[sourceCurve];
                curveClump = (wet != nullptr && sourceCurve < deformation->ClumpGrowth.size())
                                 ? glm::conjugate(record->RestRotation) * deformation->ClumpGrowth[sourceCurve]
                                 : glm::vec3(0.0f);
                if (!transform->Valid)
                {
                    // Held at rest, and counted, exactly as
                    // EvaluateGroomRootTransforms intends: a patch of coat that
                    // does not move is diagnosable, a patch that flies off is a
                    // bug report about the wrong subsystem.
                    ++stats.StrandsHeldAtRest;
                }
            }

            // The guide simulation's displacement, if this strand has one. Read
            // ONCE per curve rather than per point: the weights are a property of
            // the strand, and the per-point part is the parameter `t` below.
            curveSimulated = false;
            if (simulated)
            {
                // A strand counts as simulated when it names at least one guide
                // that this frame's budget actually moved — a predicate, never a
                // comparison of a displacement against zero.
                curveSimulated = HasGroomGuideInfluence(*simulation, sourceCurve);
                if (curveSimulated)
                {
                    ++stats.StrandsSimulated;
                }
                else
                {
                    ++stats.StrandsUnguided;
                }
            }
        };

        const auto onSegment = [&](const RestSegment& segment)
        {
            if (outCasterStrands != nullptr)
            {
                AccumulateCasterStrand(outCasterStrands->back(), segment);
            }
            const auto place = [&](const glm::vec3& restPoint, f32 t, bool previous)
            {
                glm::vec3 placed = restPoint;
                if (wet == nullptr && transform != nullptr)
                {
                    placed = ApplyGroomRootTransform(*record, *transform, restPoint, previous);
                }
                else if (transform != nullptr)
                {
                    // ApplyGroomRootTransform with the bind-local point wet in
                    // between, as GroomStrandDeform.glsl places it: the frame is
                    // this frame's (or last frame's) root, or the bind frame for
                    // a root held at rest -- the record the GPU path carries then.
                    const glm::vec3 local = glm::conjugate(record->RestRotation) * (restPoint - record->RestOrigin);
                    const bool valid = transform->Valid;
                    const glm::vec3 origin = valid ? (previous ? transform->PrevOrigin : transform->Origin) : record->RestOrigin;
                    const glm::quat rotation = valid ? (previous ? transform->PrevRotation : transform->Rotation)
                                                     : record->RestRotation;
                    placed = origin + rotation * GroomDeformWetLocal(*wet, origin, rotation, curveClump, local, t);
                }
                // ADDED TO the deformed rest position, never substituted for it.
                // The displacement is measured from that same position, so a
                // guide at rest contributes exactly zero and the coat is the one
                // #1251 built.
                if (curveSimulated)
                {
                    placed += SampleGroomGuideDisplacement(*simulation, segment.SourceCurve, t, previous);
                }
                return placed;
            };

            // The REST points from the asset THROUGH THE COAT (shape, curl and
            // wave), then the deformed pair this frame and the deformed pair
            // last frame. An undeformed groom takes the identity path through
            // `place`, and a groom with no coat takes the identity path through
            // the shape, so `p0 == rest0` and `prev0 == p0` and the emitted bytes
            // are what they were before #1249 and #1251.
            const glm::vec3 p0 = place(segment.Rest0, segment.T0, false);
            const glm::vec3 p1 = place(segment.Rest1, segment.T1, false);
            const glm::vec3 prev0 = place(segment.Rest0, segment.T0, true);
            const glm::vec3 prev1 = place(segment.Rest1, segment.T1, true);
            // Stored the same way for every corner of the quad so the
            // vertex shader derives ONE screen-space tangent per segment.
            // See GroomStrandVertex::Other for what goes wrong otherwise.
            const glm::vec3 delta = p1 - p0;

            // The box covers the RIBBON, not the centreline it is built
            // around. GroomStrand.glsl expands each segment sideways by
            // Radius, so a centreline-only box is smaller than the thing
            // drawn from it -- and a culler handed it removes strands that
            // are visibly on screen, at exactly the grazing angles where the
            // expansion is largest and a coat losing its silhouette is most
            // obvious.
            //
            // The expansion is isotropic because the sideways direction is
            // chosen per view: it is perpendicular to the segment and to the
            // eye vector, so no axis-aligned bound can be tighter than the
            // sphere swept along the centreline without knowing the camera.
            // A hair radius is a fraction of a millimetre against a body, so
            // this costs the culler nothing measurable.
            const f32 radius = std::max(segment.Radius0, segment.Radius1);
            const glm::vec3 expand{ radius };
            boundsMin = glm::min(boundsMin, glm::min(p0, p1) - expand);
            boundsMax = glm::max(boundsMax, glm::max(p0, p1) + expand);

            // Previous positions widen the box as well: the motion-vector
            // pass reads them through the same geometry, so a box that
            // holds only this frame's ribbon can cull a strand whose
            // previous position is still on screen.
            boundsMin = glm::min(boundsMin, glm::min(prev0, prev1) - expand);
            boundsMax = glm::max(boundsMax, glm::max(prev0, prev1) + expand);

            GroomStrandVertex vertex;
            vertex.SegmentId = segment.SegmentId;
            EmitSegmentQuad(
                outVertices, outIndices, vertex, segment,
                [&](GroomStrandVertex& v)
                {
                    v.Position = p0;
                    v.PrevPosition = prev0;
                    v.Other = p0 + delta;
                },
                [&](GroomStrandVertex& v)
                {
                    v.Position = p1;
                    v.PrevPosition = prev1;
                    v.Other = p1 + delta;
                });
        };

        WalkStrandSegments(source, settings, coat, stats, onCurve, onSegment);
        FinishStreamStats(stats, static_cast<u32>(outVertices.size()), static_cast<u32>(outIndices.size()), boundsMin,
                          boundsMax);
        return stats;
    }

    namespace
    {
        // A segment's rest points IN ITS ROOT'S BIND FRAME -- the half of
        // ApplyGroomRootTransform that does not change from frame to frame,
        // taken once with the same arithmetic that function uses, so the
        // per-frame half on the GPU is `Origin + Rotation * local` and nothing
        // else. ONE definition for the stream's vertices and for the pose
        // segments the coat bake evaluates, so the two cannot disagree.
        [[nodiscard]] GroomRestPoseSegment MakeRestPoseSegment(const GroomRootBinding& record, u32 rootSlot,
                                                               const RestSegment& segment) noexcept
        {
            const glm::quat inverseRest = glm::conjugate(record.RestRotation);
            GroomRestPoseSegment pose;
            pose.RootSlot = rootSlot;
            pose.Local0 = inverseRest * (segment.Rest0 - record.RestOrigin);
            pose.Local1 = inverseRest * (segment.Rest1 - record.RestOrigin);
            pose.T0 = segment.T0;
            pose.T1 = segment.T1;
            pose.Radius0 = segment.Radius0;
            pose.Radius1 = segment.Radius1;
            return pose;
        }
    } // namespace

    namespace
    {
        // Everything one rest walk writes (BuildGroomStrandRestMesh and its
        // streamed form share it). Without a Sink, Vertices receives the whole
        // stream; with one, it is a chunk of up to ChunkVertices that is sent on
        // and cleared whenever it fills (#1608).
        struct RestMeshOutputs
        {
            std::vector<GroomStrandVertex>& Vertices;
            std::vector<u32>& Indices;
            std::vector<u32>& RootCurves;
            GroomStrandVertexSink* Sink = nullptr;
            u32 ChunkVertices = 0;
            std::vector<GroomRestPoseSegment>* PoseSegments = nullptr;
            std::vector<u32>* StrandFirstIndex = nullptr;
            std::vector<GroomCasterStrand>* CasterStrands = nullptr;
            GroomRestStreamMeasures* Measures = nullptr;
        };

        GroomStrandMeshStats BuildRestMesh(const GroomBuildSource& source, const GroomStrandBuildSettings& settings,
                                           const GroomBindingAsset& binding, const GroomCoatContext* coat,
                                           RestMeshOutputs& out)
        {
            out.Vertices.clear();
            out.Indices.clear();
            out.RootCurves.clear();
            if (out.CasterStrands != nullptr)
            {
                out.CasterStrands->clear();
            }
            if (out.PoseSegments != nullptr)
            {
                out.PoseSegments->clear();
            }
            if (out.StrandFirstIndex != nullptr)
            {
                out.StrandFirstIndex->clear();
            }
            if (out.Measures != nullptr)
            {
                *out.Measures = GroomRestStreamMeasures{};
            }

            // The binding must span the BASE groom, for the reason
            // BuildGroomStrandMesh refuses a short deformation: a record read past
            // the end is not a coat at rest, it is a coat built from someone else's
            // triangle. The caller falls back to the CPU-deformed path, which then
            // refuses in turn and draws the coat at its bind pose — the diagnosable
            // answer, counted where the binding was attached.
            if (binding.GetRootCount() != source.BaseCurveCount)
            {
                return GroomStrandMeshStats{};
            }

            const GroomStrandMeshStats plan = PlanGroomStrandMesh(source, settings, coat);
            if (out.Sink != nullptr)
            {
                // The plan is the build's count (GroomStrandMeshTest pins it), so
                // the sink can size its destination before the first vertex.
                if (!out.Sink->Begin(plan.VertexCount))
                {
                    out.Measures->SinkFailed = true;
                    return GroomStrandMeshStats{};
                }
                out.Vertices.reserve(std::min(plan.VertexCount, out.ChunkVertices));
            }
            else
            {
                out.Vertices.reserve(plan.VertexCount);
            }
            out.Indices.reserve(plan.IndexCount);
            out.RootCurves.reserve(plan.StrandsSelected);
            if (out.PoseSegments != nullptr)
            {
                out.PoseSegments->reserve(plan.SegmentCount);
            }
            if (out.Measures != nullptr)
            {
                out.Measures->CasterSegments.reserve(plan.SegmentCount);
                out.Measures->LocalBoxes.reserve(plan.StrandsSelected);
            }

            glm::vec3 boundsMin{ std::numeric_limits<f32>::max() };
            glm::vec3 boundsMax{ std::numeric_limits<f32>::lowest() };

            const GroomRootBinding* record = nullptr;
            f32 rootSlot = 0.0f;
            u32 sentVertices = 0;
            const auto sendChunk = [&]
            {
                if (out.Sink == nullptr || out.Vertices.empty())
                {
                    return;
                }
                if (!out.Measures->SinkFailed && !out.Sink->Write(out.Vertices))
                {
                    out.Measures->SinkFailed = true;
                }
                sentVertices += static_cast<u32>(out.Vertices.size());
                out.Vertices.clear();
            };

            GroomStrandMeshStats stats;
            // Once the sink refused, nothing more is built: the result is
            // thrown away, and the walk only has to reach its end.
            const auto refused = [&]
            { return out.Measures != nullptr && out.Measures->SinkFailed; };
            const auto onCurve = [&](u32 /*curve*/, u32 sourceCurve)
            {
                if (refused())
                {
                    return;
                }
                if (out.StrandFirstIndex != nullptr)
                {
                    out.StrandFirstIndex->push_back(static_cast<u32>(out.Indices.size()));
                }
                if (out.CasterStrands != nullptr)
                {
                    out.CasterStrands->emplace_back();
                }
                if (out.Measures != nullptr)
                {
                    // CollectGroomCasterLocalBoxes's empty box.
                    constexpr f32 kBig = std::numeric_limits<f32>::max();
                    out.Measures->LocalBoxes.push_back(GroomCasterLocalBox{ glm::vec3(kBig), glm::vec3(-kBig) });
                }
                record = &binding.GetRoot(sourceCurve);
                // The slot is the index of this strand's per-frame record in the
                // deformation buffer. A FLOAT holding an integer rather than a
                // bit-cast u32: a small integer's bit pattern is a denormal, and a
                // vertex fetch is entitled to flush one to zero. Exact to 2^24
                // strands, which is past GroomLimits by two orders of magnitude.
                rootSlot = static_cast<f32>(out.RootCurves.size());
                out.RootCurves.push_back(sourceCurve);
            };

            const auto onSegment = [&](const RestSegment& segment)
            {
                if (refused())
                {
                    return;
                }
                if (out.CasterStrands != nullptr)
                {
                    AccumulateCasterStrand(out.CasterStrands->back(), segment);
                }
                // The rest points in the root's bind frame (MakeRestPoseSegment).
                const GroomRestPoseSegment pose = MakeRestPoseSegment(*record, static_cast<u32>(rootSlot), segment);
                const glm::vec3 local0 = pose.Local0;
                const glm::vec3 local1 = pose.Local1;

                // Bounds of the REST coat. A deformed coat's drawn box moves every
                // frame and nothing on this path measures it; the stats say what the
                // stream holds, which is the rest shape.
                const f32 radius = std::max(segment.Radius0, segment.Radius1);
                const glm::vec3 expand{ radius };
                boundsMin = glm::min(boundsMin, glm::min(segment.Rest0, segment.Rest1) - expand);
                boundsMax = glm::max(boundsMax, glm::max(segment.Rest0, segment.Rest1) + expand);

                // The GPU-deformed encoding of the SAME sixteen floats — see
                // GroomStrandVertex. Position is this corner's endpoint, Other is the
                // segment's OTHER endpoint, both bind-local; the three lanes that
                // hold last frame's centreline on the CPU path hold the root slot,
                // the other endpoint's parameter and which end this corner is.
                GroomStrandVertex vertex;
                vertex.SegmentId = segment.SegmentId;
                EmitSegmentQuad(
                    out.Vertices, out.Indices, vertex, segment,
                    [&](GroomStrandVertex& v)
                    {
                        v.Position = local0;
                        v.Other = local1;
                        v.PrevPosition = glm::vec3(rootSlot, segment.T1, 0.0f);
                    },
                    [&](GroomStrandVertex& v)
                    {
                        v.Position = local1;
                        v.Other = local0;
                        v.PrevPosition = glm::vec3(rootSlot, segment.T0, 1.0f);
                    },
                    sentVertices);

                if (out.Measures != nullptr)
                {
                    // What the stream's readers take from these four corners, with
                    // the arithmetic they use on them: BuildGroomCasterOrder's
                    // |Other - Position| and end radii, CollectGroomCasterLocalBoxes's
                    // radius-grown points, the pass's reach and widest radius.
                    GroomRestStreamMeasures& measures = *out.Measures;
                    measures.CasterSegments.push_back(
                        GroomCasterSegment{ glm::length(local1 - local0), segment.Radius0, segment.Radius1 });
                    GroomCasterLocalBox& box = measures.LocalBoxes.back();
                    const glm::vec3 radius0(std::max(segment.Radius0, 0.0f));
                    const glm::vec3 radius1(std::max(segment.Radius1, 0.0f));
                    box.Min = glm::min(box.Min, glm::min(local0 - radius0, local1 - radius1));
                    box.Max = glm::max(box.Max, glm::max(local0 + radius0, local1 + radius1));
                    AccumulateGroomRestReach(measures.MaxReachSquared, measures.MaxRadius, local0, segment.Radius0);
                    AccumulateGroomRestReach(measures.MaxReachSquared, measures.MaxRadius, local1, segment.Radius1);
                }

                if (out.PoseSegments != nullptr)
                {
                    out.PoseSegments->push_back(pose);
                }
                if (out.Sink != nullptr && out.Vertices.size() >= out.ChunkVertices)
                {
                    sendChunk();
                }
            };

            WalkStrandSegments(source, settings, coat, stats, onCurve, onSegment);
            sendChunk();
            FinishStreamStats(stats, sentVertices + static_cast<u32>(out.Vertices.size()),
                              static_cast<u32>(out.Indices.size()), boundsMin, boundsMax);
            if (out.Measures != nullptr && out.Measures->SinkFailed)
            {
                return GroomStrandMeshStats{};
            }
            return stats;
        }
    } // namespace

    GroomStrandMeshStats BuildGroomStrandRestMesh(const GroomBuildSource& source,
                                                  const GroomStrandBuildSettings& settings,
                                                  const GroomBindingAsset& binding,
                                                  std::vector<GroomStrandVertex>& outVertices,
                                                  std::vector<u32>& outIndices, std::vector<u32>& outRootCurves,
                                                  const GroomCoatContext* coat,
                                                  std::vector<GroomRestPoseSegment>* outPoseSegments,
                                                  std::vector<u32>* outStrandFirstIndex,
                                                  std::vector<GroomCasterStrand>* outCasterStrands)
    {
        RestMeshOutputs out{ .Vertices = outVertices,
                             .Indices = outIndices,
                             .RootCurves = outRootCurves,
                             .PoseSegments = outPoseSegments,
                             .StrandFirstIndex = outStrandFirstIndex,
                             .CasterStrands = outCasterStrands };
        return BuildRestMesh(source, settings, binding, coat, out);
    }

    GroomStrandMeshStats BuildGroomStrandRestMeshStreamed(const GroomBuildSource& source,
                                                          const GroomStrandBuildSettings& settings,
                                                          const GroomBindingAsset& binding, GroomStrandVertexSink& sink,
                                                          u32 chunkVertices, std::vector<u32>& outIndices,
                                                          std::vector<u32>& outRootCurves, GroomRestStreamMeasures& outMeasures,
                                                          const GroomCoatContext* coat, std::vector<u32>* outStrandFirstIndex,
                                                          std::vector<GroomCasterStrand>* outCasterStrands)
    {
        // Whole quads only, so a chunk never splits a segment's corners.
        std::vector<GroomStrandVertex> chunk;
        RestMeshOutputs out{ .Vertices = chunk,
                             .Indices = outIndices,
                             .RootCurves = outRootCurves,
                             .Sink = &sink,
                             .ChunkVertices = std::max(4u, chunkVertices / 4u * 4u),
                             .StrandFirstIndex = outStrandFirstIndex,
                             .CasterStrands = outCasterStrands,
                             .Measures = &outMeasures };
        return BuildRestMesh(source, settings, binding, coat, out);
    }

    GroomStrandMeshStats BuildGroomRestPoseSegments(const GroomBuildSource& source,
                                                    const GroomStrandBuildSettings& settings,
                                                    const GroomBindingAsset& binding, const GroomCoatContext* coat,
                                                    std::vector<GroomRestPoseSegment>& outPoseSegments)
    {
        outPoseSegments.clear();
        // The rest builder's refusal, for its reason (see BuildGroomStrandRestMesh).
        if (binding.GetRootCount() != source.BaseCurveCount)
        {
            return GroomStrandMeshStats{};
        }
        const GroomStrandMeshStats plan = PlanGroomStrandMesh(source, settings, coat);
        outPoseSegments.reserve(plan.SegmentCount);

        // THE SAME WALK, the same root slots in the same order and the same bind
        // arithmetic as BuildGroomStrandRestMesh -- and no ribbon vertices or
        // indices at all: a stream built without its pose segments gets them
        // here, on first use, without building and discarding a second copy of
        // the four-corner ribbon mesh the GPU already holds (#1533).
        const GroomRootBinding* record = nullptr;
        u32 rootSlot = 0;
        u32 curves = 0;
        GroomStrandMeshStats stats;
        WalkStrandSegments(
            source, settings, coat, stats,
            [&](u32 /*curve*/, u32 sourceCurve)
            {
                record = &binding.GetRoot(sourceCurve);
                rootSlot = curves++;
            },
            [&](const RestSegment& segment)
            { outPoseSegments.push_back(MakeRestPoseSegment(*record, rootSlot, segment)); });
        return stats;
    }

    // ── The shadow caster's order (#1533 E1) ────────────────────────────────

    namespace
    {
        // lowbias32 (Wellons' integer-hash search): every input bit reaches every
        // output bit, so neighbouring strands land nowhere near each other in the
        // order. A bijection on u32 -- xor-shifts and odd multiplies invert -- so
        // two strands never tie and the sort below is a strict order.
        [[nodiscard]] constexpr u32 CasterOrderHash(u32 x) noexcept
        {
            x ^= x >> 16u;
            x *= 0x7feb352du;
            x ^= x >> 15u;
            x *= 0x846ca68bu;
            x ^= x >> 16u;
            return x;
        }

        // BuildGroomCasterOrder over either form of a stream's segments:
        // `segmentAt(corner, out)` fills the segment whose first corner is
        // `corner` and returns false when the stream does not have it.
        template<typename SegmentAt>
        GroomCasterOrder BuildCasterOrder(SegmentAt&& segmentAt, std::span<const u32> indices,
                                          std::span<const u32> strandFirstIndex,
                                          std::span<const GroomCasterStrand> strandSummaries,
                                          std::vector<u32>* outStrandOrder)
        {
            GroomCasterOrder order;
            if (outStrandOrder != nullptr)
            {
                outStrandOrder->clear();
            }
            const sizet strands = strandFirstIndex.size();
            if (strands == 0u || indices.empty())
            {
                return order;
            }
            const auto strandEnd = [&](sizet strand) -> u32
            { return strand + 1u < strands ? strandFirstIndex[strand + 1u] : static_cast<u32>(indices.size()); };
            // A table that does not describe this stream gives no order at all: the
            // caller casts the stream whole rather than a subset of something else.
            for (sizet strand = 0; strand < strands; ++strand)
            {
                if (strandFirstIndex[strand] > strandEnd(strand) || strandEnd(strand) > indices.size())
                {
                    return order;
                }
            }
            // Summaries that do not describe these strands are not trusted: the
            // order is then the whole stream as one run, whose share is assumed.
            const bool summarised = strandSummaries.size() == strands;

            // THE RUN KEY: each strand's group, unless the groom has more groups than
            // a view should issue draws for, then its coat role; one key for all of
            // them without summaries.
            u32 distinctGroups = 0;
            if (summarised)
            {
                std::vector<bool> seen(static_cast<sizet>(std::numeric_limits<u16>::max()) + 1u, false);
                for (const GroomCasterStrand& summary : strandSummaries)
                {
                    if (!seen[summary.Group])
                    {
                        seen[summary.Group] = true;
                        ++distinctGroups;
                    }
                }
            }
            const bool byGroup = summarised && distinctGroups <= kGroomCasterMaxRuns;
            const auto keyOf = [&](sizet strand) -> u32
            {
                if (!summarised)
                {
                    return 0u;
                }
                return byGroup ? strandSummaries[strand].Group : strandSummaries[strand].Role;
            };

            // (key, hash) in one sortable word: sorted, the runs come out in key
            // order and each run's strands in the lowbias32 order of their own
            // indices -- with one key, the order every caller before the runs got.
            std::vector<std::pair<u64, u32>> keyed;
            keyed.reserve(strands);
            for (sizet strand = 0; strand < strands; ++strand)
            {
                keyed.emplace_back((static_cast<u64>(keyOf(strand)) << 32u) | CasterOrderHash(static_cast<u32>(strand)),
                                   static_cast<u32>(strand));
            }
            std::ranges::sort(keyed);
            if (outStrandOrder != nullptr)
            {
                outStrandOrder->reserve(keyed.size());
                for (const auto& [key, strand] : keyed)
                {
                    outStrandOrder->push_back(strand);
                }
            }

            // In doubles: two million segments of sub-millimetre radii lose digits
            // in a float sum.
            f64 radiusLength = 0.0;
            f64 length = 0.0;
            order.Indices.reserve(indices.size());
            for (sizet begin = 0; begin < keyed.size();)
            {
                const u64 key = keyed[begin].first >> 32u;
                sizet end = begin;
                while (end < keyed.size() && (keyed[end].first >> 32u) == key)
                {
                    ++end;
                }
                const sizet runStrands = end - begin;

                GroomCasterRun run;
                run.Group = static_cast<u16>(key);
                run.Role = summarised ? strandSummaries[keyed[begin].second].Role : u8{ 0 };
                run.FirstIndex = static_cast<u32>(order.Indices.size());
                run.Strands = static_cast<u32>(runStrands);
                run.MomentsKnown = summarised;
                glm::vec3 boundsMin{ std::numeric_limits<f32>::max() };
                glm::vec3 boundsMax{ std::numeric_limits<f32>::lowest() };
                f64 runRadiusLength = 0.0;
                f64 runLength = 0.0;
                std::array<f64, 6> moments{};
                sizet level = 1u;
                for (sizet placed = 0; placed < runStrands; ++placed)
                {
                    const u32 strand = keyed[begin + placed].second;
                    for (u32 index = strandFirstIndex[strand]; index < strandEnd(strand); index += 6u)
                    {
                        GroomCasterSegment segment;
                        if (!segmentAt(indices[index] / 4u * 4u, segment))
                        {
                            if (outStrandOrder != nullptr)
                            {
                                outStrandOrder->clear();
                            }
                            return GroomCasterOrder{};
                        }
                        const f64 l = segment.Length;
                        runRadiusLength += 0.5 * (static_cast<f64>(segment.Radius0) + static_cast<f64>(segment.Radius1)) * l;
                        runLength += l;
                    }
                    order.Indices.insert(order.Indices.end(), indices.begin() + strandFirstIndex[strand],
                                         indices.begin() + strandEnd(strand));
                    if (summarised)
                    {
                        const GroomCasterStrand& summary = strandSummaries[strand];
                        for (sizet m = 0; m < 6u; ++m)
                        {
                            moments[m] += summary.Moments[m];
                        }
                        if (summary.BoundsMin.x <= summary.BoundsMax.x)
                        {
                            boundsMin = glm::min(boundsMin, summary.BoundsMin);
                            boundsMax = glm::max(boundsMax, summary.BoundsMax);
                        }
                    }
                    // Every level this strand completes: level j holds the first
                    // ceil(j * n / levels) of the run's n strands, which is
                    // `placed + 1` exactly when j * n <= (placed + 1) * levels.
                    while (level <= kGroomCasterPrefixLevels &&
                           static_cast<u64>(level) * runStrands <= static_cast<u64>(placed + 1u) * kGroomCasterPrefixLevels)
                    {
                        run.Prefix[level] = static_cast<u32>(order.Indices.size()) - run.FirstIndex;
                        ++level;
                    }
                }
                run.MeanRadius = runLength > 0.0 ? static_cast<f32>(runRadiusLength / runLength) : 0.0f;
                run.TotalLength = static_cast<f32>(runLength);
                for (sizet m = 0; m < 6u; ++m)
                {
                    run.Moments[m] = static_cast<f32>(moments[m]);
                }
                if (boundsMin.x <= boundsMax.x)
                {
                    run.BoundsMin = boundsMin;
                    run.BoundsMax = boundsMax;
                }
                else
                {
                    // No segment gave the run a box: it is measured like an order
                    // without summaries.
                    run.MomentsKnown = false;
                }
                radiusLength += runRadiusLength;
                length += runLength;
                order.Runs.push_back(run);
                begin = end;
            }
            order.MeanRadius = length > 0.0 ? static_cast<f32>(radiusLength / length) : 0.0f;
            order.TotalLength = static_cast<f32>(length);
            return order;
        }
    } // namespace

    GroomCasterOrder BuildGroomCasterOrder(std::span<const GroomStrandVertex> vertices, std::span<const u32> indices,
                                           std::span<const u32> strandFirstIndex,
                                           std::span<const GroomCasterStrand> strandSummaries,
                                           std::vector<u32>* outStrandOrder)
    {
        // Each segment's four corners: two at P0 carrying Radius0 and two at P1
        // carrying Radius1, every one with Other - Position = the segment, in both
        // encodings (EmitSegmentQuad).
        return BuildCasterOrder(
            [&](u32 corner, GroomCasterSegment& out)
            {
                if (static_cast<sizet>(corner) + 2u >= vertices.size())
                {
                    return false;
                }
                out = GroomCasterSegment{ glm::length(vertices[corner].Other - vertices[corner].Position),
                                          vertices[corner].Radius, vertices[corner + 2u].Radius };
                return true;
            },
            indices, strandFirstIndex, strandSummaries, outStrandOrder);
    }

    GroomCasterOrder BuildGroomCasterOrder(std::span<const GroomCasterSegment> segments, std::span<const u32> indices,
                                           std::span<const u32> strandFirstIndex,
                                           std::span<const GroomCasterStrand> strandSummaries,
                                           std::vector<u32>* outStrandOrder)
    {
        return BuildCasterOrder(
            [&](u32 corner, GroomCasterSegment& out)
            {
                if (corner / 4u >= segments.size())
                {
                    return false;
                }
                out = segments[corner / 4u];
                return true;
            },
            indices, strandFirstIndex, strandSummaries, outStrandOrder);
    }

    u32 GroomCasterIndexCount(std::span<const u32> prefix, f32 fraction) noexcept
    {
        if (prefix.size() != kGroomCasterPrefixLevels + 1u)
        {
            return 0u;
        }
        // NaN and anything from 1 up cast the whole run; a subset never rounds
        // to nothing.
        if (!(fraction < 1.0f))
        {
            return prefix[kGroomCasterPrefixLevels];
        }
        const f32 levels = std::ceil(std::max(fraction, 0.0f) * static_cast<f32>(kGroomCasterPrefixLevels));
        const sizet level = std::clamp<sizet>(static_cast<sizet>(levels), 1u, kGroomCasterPrefixLevels);
        return prefix[level];
    }

    namespace
    {
        // The eigenvalues of a symmetric 3x3, largest first (Smith's closed
        // form, 1961): no iteration, and exact enough for a bound the share
        // margin already doubles.
        [[nodiscard]] glm::vec3 SymmetricEigenvalues(const glm::mat3& b) noexcept
        {
            const f32 p1 = (b[1][0] * b[1][0]) + (b[2][0] * b[2][0]) + (b[2][1] * b[2][1]);
            if (!(p1 > 0.0f))
            {
                glm::vec3 diagonal{ b[0][0], b[1][1], b[2][2] };
                std::sort(&diagonal.x, &diagonal.x + 3, std::greater<>());
                return diagonal;
            }
            const f32 q = (b[0][0] + b[1][1] + b[2][2]) / 3.0f;
            const f32 p2 = ((b[0][0] - q) * (b[0][0] - q)) + ((b[1][1] - q) * (b[1][1] - q)) +
                           ((b[2][2] - q) * (b[2][2] - q)) + (2.0f * p1);
            const f32 p = std::sqrt(p2 / 6.0f);
            if (!(p > 0.0f))
            {
                return glm::vec3(q);
            }
            const glm::mat3 normalised = (b - (glm::mat3(1.0f) * q)) * (1.0f / p);
            const f32 r = std::clamp(glm::determinant(normalised) * 0.5f, -1.0f, 1.0f);
            const f32 phi = std::acos(r) / 3.0f;
            const f32 largest = q + (2.0f * p * std::cos(phi));
            const f32 smallest = q + (2.0f * p * std::cos(phi + (2.0943951f))); // + 2 pi / 3
            return { largest, (3.0f * q) - largest - smallest, smallest };
        }

        // The smallest factor the linear part stretches any direction by:
        // the square root of the smallest eigenvalue of A^T A.
        [[nodiscard]] f32 SmallestStretch(const glm::mat3& linear) noexcept
        {
            const f32 smallest = SymmetricEigenvalues(glm::transpose(linear) * linear).z;
            return std::sqrt(std::max(smallest, 0.0f));
        }
    } // namespace

    GroomCasterRunDecision DecideGroomCasterRun(const GroomCasterRun& run, const GroomCasterPlacement& caster,
                                                const GroomCasterView& view) noexcept
    {
        GroomCasterRunDecision decision;
        decision.IndexCount = run.Prefix[kGroomCasterPrefixLevels];
        // No box, no texel to measure the run against: the whole run.
        if (decision.IndexCount == 0u || !(caster.CullMin.x <= caster.CullMax.x))
        {
            return decision;
        }
        const auto corner = [](const glm::vec3& lo, const glm::vec3& hi, u32 index)
        {
            return glm::vec3{ (index & 1u) ? hi.x : lo.x, (index & 2u) ? hi.y : lo.y, (index & 4u) ? hi.z : lo.z };
        };

        // THE DENSEST TEXELS the caster meets in this view: the most NDC per
        // metre over its posed cull box -- the nearest corner, under a
        // perspective map -- so the widening, and with it the share the margin
        // keeps, is never understated. A box reaching the light's plane has
        // texels down to nothing near the light, so it casts whole.
        f32 densest = 0.0f;
        for (u32 index = 0; index < 8u; ++index)
        {
            const glm::vec4 clip =
                view.ViewProjection * glm::vec4(corner(caster.CullMin, caster.CullMax, index) - view.Origin, 1.0f);
            if (!(clip.w > 1.0e-6f))
            {
                return decision;
            }
            densest = std::max(densest, GroomShadowNdcPerWorld(view.ViewProjection, clip.w));
        }

        // THE RUN'S FOOTPRINT: its box under the caster's transform, projected
        // and bounded in NDC, and the SPARSEST texels over it, which keep the
        // layer estimate low -- the smaller row scale at the box's deepest
        // corner (w is affine, so its largest is at a corner). A run without
        // moments has no box of its own and is measured against the caster's.
        f32 sparsest = std::numeric_limits<f32>::max();
        glm::vec2 ndcMin{ std::numeric_limits<f32>::max() };
        glm::vec2 ndcMax{ std::numeric_limits<f32>::lowest() };
        glm::vec3 centre{ 0.0f };
        for (u32 index = 0; index < 8u; ++index)
        {
            const glm::vec3 world =
                run.MomentsKnown ? glm::vec3(caster.Transform * glm::vec4(corner(run.BoundsMin, run.BoundsMax, index), 1.0f))
                                 : corner(caster.CullMin, caster.CullMax, index);
            const glm::vec4 clip = view.ViewProjection * glm::vec4(world - view.Origin, 1.0f);
            if (!(clip.w > 1.0e-6f))
            {
                return decision;
            }
            sparsest = std::min(sparsest, GroomShadowMinNdcPerWorld(view.ViewProjection, clip.w));
            const glm::vec2 ndc = glm::vec2(clip) / clip.w;
            ndcMin = glm::min(ndcMin, ndc);
            ndcMax = glm::max(ndcMax, ndc);
            centre += world * 0.125f;
        }
        const f32 footprintNdcArea = (ndcMax.x - ndcMin.x) * (ndcMax.y - ndcMin.y);

        // THE PROJECTED LENGTH, in world metres: bounded below from the run's
        // moments, ASSUMED at half the length (under the transform's mean axis)
        // without them or where the view gives no direction.
        //
        // ANY LINEAR TRANSFORM, not a similarity: a world segment A v seen along
        // d projects to |P_d A v| >= s_min(A) |P_u v|, with u = A^-1 d
        // normalised and s_min A's smallest stretch -- the moment bound taken
        // across u, in the groom's own space, times s_min. For a similarity
        // that is A's rotation and its scale.
        //
        // A PERSPECTIVE LIGHT gives each segment its own ray, and aggregate
        // moments cannot be read along more than one direction: a fan of
        // strands each on its own ray projects to nothing, while every single
        // direction sees most of it across (#1533 review). So the moments are
        // read along u_c, the ray to the box's centre, and every segment pays
        // for the angle between its own ray and u_c. A line's angle to a ray
        // differs from its angle to u_c by at most the angle between the two
        // rays, and |sin a - sin b| <= |a - b|, so
        //     sum l sin(t, u_i) >= (L - u_c^T M u_c) - alpha L,
        // with alpha the largest angle between u_c and the ray to any point of
        // the box. Seen from the light (a point, in the groom's space too) the
        // rays within an angle of u_c below 90 degrees fill a convex cone, so
        // when every corner's ray -- oriented away from the light -- is inside
        // it, so is the box, and alpha is the corners' largest. An
        // orthographic view's rays are parallel: alpha is zero and the bound
        // is the moments'.
        // A spread at or past 90 degrees, or a corner with no ray, credits
        // nothing. The run's own loss (strands of unknown orientation, the
        // simulation's shortening; GroomCasterPose.h) comes off last.
        //
        // In NDC the bound holds at the smaller row scale over the deepest
        // corner: an offset of length s across the ray at clip w moves NDC by
        // at least that scale times s, for the views shadows use (orthographic
        // or a symmetric perspective).
        f32 projectedLength = kGroomCasterProjectedLengthShare * run.TotalLength * caster.ObjectScale;
        if (run.MomentsKnown)
        {
            projectedLength = 0.0f;
            const glm::mat3 linear(caster.Transform);
            const f32 det = glm::determinant(linear);
            if (std::isfinite(det) && std::abs(det) > 1.0e-12f)
            {
                const glm::mat3 toLocal = glm::inverse(linear);
                const f32 stretch = SmallestStretch(linear);
                // Each ray oriented AWAY from the light -- along which clip w
                // grows -- so two rays' angle is theirs, not their lines'. An
                // orthographic view's w does not change; its rays are one line.
                const glm::vec3 wGradient{ view.ViewProjection[0][3], view.ViewProjection[1][3], view.ViewProjection[2][3] };
                const bool perspective = glm::length(wGradient) > 1.0e-12f;
                const auto localDirection = [&](const glm::vec3& point) -> glm::vec3
                {
                    glm::vec3 ray = GroomShadowProjectionDirection(view.ViewProjection, point - view.Origin);
                    if (perspective && glm::dot(ray, wGradient) < 0.0f)
                    {
                        ray = -ray;
                    }
                    const glm::vec3 local = toLocal * ray;
                    const f32 length = glm::length(local);
                    return length > 0.0f && std::isfinite(length) ? local / length : glm::vec3(0.0f);
                };
                const glm::vec3 axis = localDirection(centre);
                if (axis != glm::vec3(0.0f))
                {
                    f32 spread = 0.0f;
                    for (u32 index = 0; index < 8u; ++index)
                    {
                        const glm::vec3 world = glm::vec3(caster.Transform * glm::vec4(corner(run.BoundsMin, run.BoundsMax, index), 1.0f));
                        const glm::vec3 local = localDirection(world);
                        const f32 cosine = perspective ? glm::dot(local, axis) : std::abs(glm::dot(local, axis));
                        spread = local == glm::vec3(0.0f) ? 1.5707964f
                                                          : std::max(spread, std::acos(std::clamp(cosine, -1.0f, 1.0f)));
                    }
                    if (spread < 1.5707964f)
                    {
                        const f32 bound = GroomShadowProjectedLengthLowerBound(run.TotalLength, run.Moments, axis) -
                                          (spread * run.TotalLength) - std::max(run.ProjectedLengthLoss, 0.0f);
                        projectedLength = std::isfinite(bound) ? std::max(bound, 0.0f) * stretch : 0.0f;
                    }
                }
            }
        }

        // The width the strands are drawn at: the run's radii under the
        // per-groom scale and the transform's mean axis, as the shader has it.
        const f32 meanRadiusWorld = run.MeanRadius * caster.WidthScale * caster.ObjectScale;
        decision.ProjectedLength = projectedLength;
        decision.LengthNdcPerWorld = sparsest;
        decision.Layers = GroomShadowCasterLayersFromProjection(decision.ProjectedLength, meanRadiusWorld, sparsest,
                                                                view.ResolutionTexels, caster.MinWidthTexels,
                                                                footprintNdcArea);
        decision.Fraction = GroomShadowCasterFraction(meanRadiusWorld, densest, view.ResolutionTexels,
                                                      caster.MinWidthTexels, kGroomCasterCoverageMargin,
                                                      kGroomCasterMinFraction, decision.Layers, kGroomCasterMinLayers);
        decision.IndexCount = GroomCasterIndexCount(run.Prefix, decision.Fraction);
        return decision;
    }

    // ── The GroomAsset overloads ────────────────────────────────────────────
    //
    // Every call site that predates #1252 builds the BASE groom, so it says so
    // by passing the asset and gets the identity source map. Keeping them as
    // thin forwarders rather than making every caller assemble a
    // GroomBuildSource is what keeps the LOD change invisible to the debug
    // preview, the tests and the binding authoring tools.
    void SelectGroomStrandCurves(const GroomAsset& groom, const GroomStrandBuildSettings& settings,
                                 TArray<u32>& outCurves, const GroomCoatContext* coat)
    {
        SelectGroomStrandCurves(GroomBuildSource::FromAsset(groom), settings, outCurves, coat);
    }

    GroomStrandMeshStats PlanGroomStrandMesh(const GroomAsset& groom, const GroomStrandBuildSettings& settings,
                                             const GroomCoatContext* coat)
    {
        return PlanGroomStrandMesh(GroomBuildSource::FromAsset(groom), settings, coat);
    }

    GroomStrandMeshStats BuildGroomStrandMesh(const GroomAsset& groom, const GroomStrandBuildSettings& settings,
                                              std::vector<GroomStrandVertex>& outVertices, std::vector<u32>& outIndices,
                                              const GroomStrandDeformation* deformation, const GroomCoatContext* coat,
                                              const GroomStrandSimulation* simulation)
    {
        return BuildGroomStrandMesh(GroomBuildSource::FromAsset(groom), settings, outVertices, outIndices, deformation,
                                    coat, simulation);
    }

    GroomStrandMeshStats BuildGroomRestCentrelines(const GroomAsset& groom, const GroomStrandBuildSettings& settings,
                                                   const GroomCoatContext* coat,
                                                   std::vector<GroomRestCentreline>& outCentrelines)
    {
        outCentrelines.clear();
        const GroomBuildSource source = GroomBuildSource::FromAsset(groom);
        const GroomStrandMeshStats plan = PlanGroomStrandMesh(source, settings, coat);
        outCentrelines.reserve(plan.SegmentCount);
        GroomStrandMeshStats stats;
        WalkStrandSegments(
            source, settings, coat, stats, [](u32 /*curve*/, u32 /*sourceCurve*/) {},
            [&](const RestSegment& segment)
            {
                outCentrelines.push_back(
                    GroomRestCentreline{ segment.Rest0, segment.Rest1, segment.Radius0, segment.Radius1 });
            });
        stats.SegmentCount = static_cast<u32>(outCentrelines.size());
        return stats;
    }

    f32 GroomRoleStandsFor(u32 available, u32 stride) noexcept
    {
        if (available == 0u || stride <= 1u)
        {
            return 1.0f;
        }
        // The count the stride keeps, exactly as SelectCurves counts it.
        const u32 kept = (available + stride - 1u) / stride;
        return static_cast<f32>(available) / static_cast<f32>(kept);
    }

    f32 GroomRoleWidthCompensation(u32 available, u32 stride, f32 maxCompensation, bool* outCapped) noexcept
    {
        if (outCapped != nullptr)
        {
            *outCapped = false;
        }
        if (available == 0u || stride <= 1u)
        {
            return 1.0f;
        }
        // The count the stride keeps, exactly as SelectCurves counts it.
        const u32 kept = (available + stride - 1u) / stride;
        const f32 achieved = static_cast<f32>(kept) / static_cast<f32>(available);
        const f32 compensation = GroomLodWidthCompensation(achieved, maxCompensation);
        if (outCapped != nullptr)
        {
            // Relative, so the f32 division cannot report a role sitting
            // exactly at its need as one short of it. A cap of 1 asks for no
            // compensation at all (no LOD, or LOD off), and a role thinned by
            // the plain budget there is not "at the cap".
            *outCapped = compensation > 1.0f &&
                         static_cast<f32>(available) / static_cast<f32>(kept) > compensation * (1.0f + 1.0e-6f);
        }
        return compensation;
    }

    f32 GroomMaxRoleWidthCompensation(const GroomStrandMeshStats& stats, f32 maxCompensation,
                                      bool* outAnyCapped) noexcept
    {
        f32 largest = 1.0f;
        bool anyCapped = false;
        for (sizet role = 0; role < GroomCoatRoleCount; ++role)
        {
            bool capped = false;
            largest = std::max(largest, GroomRoleWidthCompensation(stats.AvailableByRole[role],
                                                                   stats.StrideByRole[role], maxCompensation, &capped));
            anyCapped = anyCapped || capped;
        }
        if (outAnyCapped != nullptr)
        {
            *outAnyCapped = anyCapped;
        }
        return largest;
    }
    GroomIntersectionDimensions MeasureGroomIntersectionDimensions(const GroomAsset& groom, const GroomCoatContext* coat,
                                                                   const glm::mat3& transform)
    {
        GroomStrandBuildSettings sample;
        sample.MaxStrands = 64u;
        sample.MaxSegments = 64u * GroomLimits::MaxPointsPerCurve;
        sample.MaxWidthCompensation = 1.0f;
        GroomStrandMeshStats stats;
        u32 curves = 0;
        f64 length = 0.0;
        f64 diameter = 0.0;
        WalkStrandSegments(GroomBuildSource::FromAsset(groom), sample, coat, stats, [](u32, u32) {}, [&](const RestSegment& segment)
                           {
            length += glm::length(transform * (segment.Rest1 - segment.Rest0));
            if (segment.Segment == 0u)
            {
                diameter += segment.Radius0 * 2.0f;
                ++curves;
            } });
        if (curves == 0u)
            return {};
        return { static_cast<f32>(diameter / curves), static_cast<f32>(length / curves), curves,
                 glm::transpose(transform) * transform };
    }
} // namespace OloEngine
