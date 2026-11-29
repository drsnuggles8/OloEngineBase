#pragma once

// Pure JSON shaping behind olo_groom_budget_stats (issue #1258).
//
// WHY THIS TOOL EXISTS. Verifying the multi-animal budget on a live editor meant
// grepping OloEngine.log for `GroomRenderPass: built strand geometry ... (stride
// N)` lines and counting them by hand, because the pass's own counters and the
// population scheduler's decisions were not reachable from outside the process.
// That works — the strand build IS logged — but it only shows the builds that
// MISSED the geometry cache, so a steady-state frame reports nothing at all and
// the numbers you get depend on how long the session has been running.
//
// TWO BLOCKS, AND THE SPLIT IS THE POINT. `groom` is what the pass DREW this
// frame; `animalBudget` is what the scheduler DECIDED before it. A reader
// looking at a thinned coat needs both, because the same picture is produced by
// "the budget coarsened this animal" and by "the budget never saw this animal"
// — and those have completely different fixes. AnimalsConsidered == 0 next to a
// thinned coat means the coat's own distance ladder did it and the population
// budget is not involved.
//
// Every count here describes the LAST FRAME. Unlike the deformation stats
// beside it there are no session totals: the scheduler holds no rare deliberate
// events, and its one "something is wrong" signal (budgetExceeded) is a property
// of the frame you are looking at rather than of the session.

#include "MCP/McpStatsSnapshot.h"

#include <array>
#include <string>
#include <vector>

namespace OloEngine::MCP::GroomBudgetStats
{
    using Json = nlohmann::json;

    struct RepresentationRow
    {
        std::string Name;
        u32 Grooms = 0;
        u32 Strands = 0;
        u64 Bytes = 0;
    };

    struct AnimalAxisRow
    {
        std::string Name;
        f32 DesiredCostUnits = 0.0f;
        f32 ScheduledCostUnits = 0.0f;
        f32 BudgetUnits = 0.0f;
        f32 ShareOfScheduled = 0.0f;
    };

    struct Snapshot
    {
        StatsSnapshot::State State;

        // ── What the pass drew ────────────────────────────────────────
        u32 GroomsSubmitted = 0;
        u32 StrandsDrawn = 0;
        u32 SegmentsDrawn = 0;
        u32 GroomsOnSelectedTier = 0;
        u32 GroomsFellBack = 0;
        u32 RepresentationChanges = 0;
        u32 CrossFading = 0;       // #1612, #1628: coats drawing both sides of a hand-over or halving
        u32 CrossFadesRefused = 0; // #1612, #1628: hand-overs and halvings hard-switched for want of a slot
        u32 GroomsAtCompensationCap = 0;
        f32 MaxWidthCompensation = 1.0f;
        std::string DominantFallbackReason = "None";
        std::vector<RepresentationRow> Representations;

        // ── The strand cache (#1431) ─────────────────────────────────
        u64 CachedBytes = 0;
        u32 CachedGrooms = 0;
        u64 CacheBudgetBytes = 0;
        u64 CacheOverBudgetBytes = 0;
        u32 CacheEvictions = 0;
        // The budget enforced by demotion (#1660).
        u32 CacheDemotedCoats = 0;
        u32 CacheDemotions = 0;
        u32 CacheDemotionReleases = 0;
        u32 CacheUndemotable = 0;
        u64 CacheUncoveredBytes = 0;
        u64 CacheTransientBytes = 0;
        u64 CachePendingBytes = 0;
        u32 CacheDemotionsUnobeyed = 0;
        // What the pass holds, by allocation (#1533): LOGICAL bytes, not a
        // driver VRAM reading. The five GPU rows sum to CachedBytes (coat
        // volumes included); the CPU rows are retained host arrays by capacity
        // and sit outside the budget.
        struct MemoryBreakdown
        {
            u64 StrandVertexBytes = 0;
            u64 StrandIndexBytes = 0;
            u64 CasterIndexBytes = 0;
            u64 DeformBufferBytes = 0;
            u64 CoatVolumeBytes = 0;
            u64 CpuPoseSegmentBytes = 0;
            u64 CpuDeformMirrorBytes = 0;
            u64 CpuBakeInputBytes = 0;
            u64 CpuRootTableBytes = 0;
            u64 CpuScratchBytes = 0;
            u32 RestStreams = 0;
            u32 Entries = 0;
        };
        MemoryBreakdown Memory;

        // ── Coat self-shadowing (#1248, #1426) ───────────────────────
        u32 CoatShadowed = 0;
        u32 CoatFallback = 0;
        u32 CoatUnshadowedByChoice = 0;
        std::string CoatDominantFallbackReason = "None";
        u32 CoatRebuilds = 0;
        u32 CoatDeformedRebakes = 0;
        f32 CoatMaxDriftVoxels = 0.0f;
        u64 CoatBakeMicroseconds = 0;
        // The bake split by stage (#1445), so a live cell says which part of a
        // slow bake is slow -- binning, or the upload (#1594).
        u64 CoatBakeSegmentMicroseconds = 0;
        u64 CoatBakeBinMicroseconds = 0;
        u64 CoatBakePackMicroseconds = 0;
        u64 CoatBakeUploadMicroseconds = 0;
        u64 CoatBakeBodyMicroseconds = 0;
        u32 CoatResolutionInForce = 0;
        u64 CoatResidentBytes = 0;
        // Shared rest bakes and the per-frame rebuild budget (#1594).
        u32 CoatSharedBakesReused = 0;
        u32 CoatSharedVolumes = 0;
        u32 CoatRebuildBudget = 0;
        u32 CoatRebuildsDeferred = 0;
        u32 CoatRebuildsForced = 0;
        u32 CoatRestWalksReused = 0;
        u32 CoatMaxRestBakeStride = 0;
        u32 CoatDrawnFromDeferredVolume = 0;
        u32 CoatRebuildsWaiting = 0;
        u32 CoatOldestRebuildWaitFrames = 0;
        // The bake-time budget drift rebakes are paced by (#1818).
        u64 CoatBakeBudgetMicroseconds = 0;
        u32 CoatDriftRebakesDeferred = 0;
        u32 CoatDriftRebakesForcedOverBudget = 0;
        f32 CoatMaxDeferredDriftVoxels = 0.0f;
        u32 CoatDriftRebakesSettled = 0;

        // ── Scene-shadow casting (#1323, #1533 E1) ─────────────────────
        u32 GroomsAskedToCast = 0;
        u32 GroomsCasting = 0;
        u32 CascadeDraws = 0;
        u32 AtlasDraws = 0;
        u32 VirtualShadowLevelDraws = 0;
        u32 VirtualShadowLocalLayerDraws = 0; // #1592: lamps the VSM serves
        u32 VirtualShadowLocalLights = 0;     // the lamps those layers served
        u64 SegmentsCast = 0;
        u64 SegmentsWhole = 0;

        // ── What the scheduler decided ────────────────────────────────
        bool BudgetEnabled = false;
        u32 AnimalsConsidered = 0;
        u32 AnimalsAtDesired = 0;
        u32 AnimalsCoarsened = 0;
        u32 AnimalsCapHeld = 0;
        u32 AnimalsHeldByHysteresis = 0;
        u32 HeroesConsidered = 0;
        u32 HeroesCoarsened = 0;
        u32 MaxStarvedFrames = 0;
        u32 AnimalsAtVisibilityFloor = 0;
        u32 AnimalsAtPoseStepCap = 0;
        u32 StepChanges = 0;
        u32 DrawCalls = 0;
        f32 DrawCallCostUnits = 0.0f;
        f32 EstimatedCostUnits = 0.0f;
        f32 FrameBudgetUnits = 0.0f;
        bool BudgetExceeded = false;
        std::vector<AnimalAxisRow> Axes;

        // ── The frame-time window (#1258 criterion 4) ─────────────────
        u32 FrameSamples = 0;
        f32 P50Ms = 0.0f;
        f32 P95Ms = 0.0f;
        f32 P99Ms = 0.0f;
        f32 MaxMs = 0.0f;
        f32 MeanMs = 0.0f;
        u32 OverBudgetFrames = 0;
        f32 FrameBudgetMs = 0.0f;
    };

    [[nodiscard("this builds the response; it does not send it")]] inline Json BuildReport(const Snapshot& snapshot)
    {
        Json out = StatsSnapshot::ToJson(snapshot.State);
        if (StatsSnapshot::Status(snapshot.State) != "ready")
            return out;

        Json representations = Json::array();
        for (const RepresentationRow& row : snapshot.Representations)
        {
            representations.push_back(Json{
                { "representation", row.Name },
                { "grooms", row.Grooms },
                { "strands", row.Strands },
                { "bytes", row.Bytes },
            });
        }

        out["groom"] = Json{
            { "groomsSubmitted", snapshot.GroomsSubmitted },
            { "strandsDrawn", snapshot.StrandsDrawn },
            { "segmentsDrawn", snapshot.SegmentsDrawn },
            { "groomsOnSelectedTier", snapshot.GroomsOnSelectedTier },
            { "groomsFellBack", snapshot.GroomsFellBack },
            // A counter that stays near groomsSubmitted IS thrashing — the
            // representation is changing almost every frame for almost every
            // coat, which the hold and the hysteresis exist to prevent.
            { "representationChanges", snapshot.RepresentationChanges },
            // #1612: a fading coat draws both tiers through complementary
            // masks; a refusal is a hand-over the cross-fade budget hard-switched.
            { "crossFading", snapshot.CrossFading },
            { "crossFadesRefused", snapshot.CrossFadesRefused },
            { "groomsAtCompensationCap", snapshot.GroomsAtCompensationCap },
            { "maxWidthCompensation", snapshot.MaxWidthCompensation },
            { "dominantFallbackReason", snapshot.DominantFallbackReason },
            { "byRepresentation", representations },
        };

        // The log says "strand cache over budget" once on entry and once per
        // material growth (#1431); this is the same fact every frame.
        // overBudgetBytes non-zero means every resident entry was in use and
        // nothing could be evicted — every groom is still drawn.
        out["strandCache"] = Json{
            { "cachedBytes", snapshot.CachedBytes },
            { "cachedGrooms", snapshot.CachedGrooms },
            { "budgetBytes", snapshot.CacheBudgetBytes },
            { "overBudgetBytes", snapshot.CacheOverBudgetBytes },
            { "evictions", snapshot.CacheEvictions },
            // #1660: the budget holds by drawing the farthest strand-tier coats
            // on cards. demotedCoats are drawn on cards for it now; demotions
            // and demotionReleases are this frame's changes; undemotable counts
            // strand-tier coats in use with no card level or LOD; and
            // uncoveredBytes is the overage no demotion could cover -- the only
            // case the log still says "over its budget".
            { "demotedCoats", snapshot.CacheDemotedCoats },
            { "demotions", snapshot.CacheDemotions },
            { "demotionReleases", snapshot.CacheDemotionReleases },
            { "undemotable", snapshot.CacheUndemotable },
            { "uncoveredBytes", snapshot.CacheUncoveredBytes },
            // An overage that demoted nobody this frame: covered by tiers
            // fading out (pendingBytes), or not yet held long enough to.
            { "transientBytes", snapshot.CacheTransientBytes },
            { "pendingBytes", snapshot.CachePendingBytes },
            // Demotions dropped because the coat still drew strands as its own
            // tier: its producer did not demote it.
            { "demotionsUnobeyed", snapshot.CacheDemotionsUnobeyed },
            { "memory",
              Json{
                  { "accounting", "logical bytes requested, not driver-reported VRAM; cpu rows by capacity" },
                  { "gpu",
                    Json{ { "strandVertexBytes", snapshot.Memory.StrandVertexBytes },
                          { "strandIndexBytes", snapshot.Memory.StrandIndexBytes },
                          { "casterIndexBytes", snapshot.Memory.CasterIndexBytes },
                          { "deformBufferBytes", snapshot.Memory.DeformBufferBytes },
                          { "coatVolumeBytes", snapshot.Memory.CoatVolumeBytes } } },
                  { "cpu",
                    Json{ { "poseSegmentBytes", snapshot.Memory.CpuPoseSegmentBytes },
                          { "deformMirrorBytes", snapshot.Memory.CpuDeformMirrorBytes },
                          { "bakeInputBytes", snapshot.Memory.CpuBakeInputBytes },
                          { "rootTableBytes", snapshot.Memory.CpuRootTableBytes },
                          { "scratchBytes", snapshot.Memory.CpuScratchBytes } } },
                  { "restStreams", snapshot.Memory.RestStreams },
                  { "entries", snapshot.Memory.Entries },
              } },
        };

        // Whether a coat asked for self-shadowing got it, and -- for a coat
        // bound to a moving body (#1426) -- what following the pose cost this
        // frame. `shadowed` is the live half of a Vulkan cell's evidence: the
        // headless suite cannot run on Vulkan, so this is the only place the
        // decision can be read there.
        out["coatShadow"] = Json{
            { "shadowed", snapshot.CoatShadowed },
            { "fallback", snapshot.CoatFallback },
            { "unshadowedByChoice", snapshot.CoatUnshadowedByChoice },
            { "dominantFallbackReason", snapshot.CoatDominantFallbackReason },
            { "rebuilds", snapshot.CoatRebuilds },
            { "deformedRebakes", snapshot.CoatDeformedRebakes },
            { "maxDriftVoxels", snapshot.CoatMaxDriftVoxels },
            { "bakeMicroseconds", snapshot.CoatBakeMicroseconds },
            { "bakeSegmentMicroseconds", snapshot.CoatBakeSegmentMicroseconds },
            { "bakeBinMicroseconds", snapshot.CoatBakeBinMicroseconds },
            { "bakePackMicroseconds", snapshot.CoatBakePackMicroseconds },
            { "bakeUploadMicroseconds", snapshot.CoatBakeUploadMicroseconds },
            { "bakeBodyMicroseconds", snapshot.CoatBakeBodyMicroseconds },
            { "resolutionInForce", snapshot.CoatResolutionInForce },
            { "residentBytes", snapshot.CoatResidentBytes },
            // #1594: rest bakes taken from another coat, the shared bakes
            // resident, and the rebuild budget -- deferred rebuilds this frame,
            // coats drawn from a deferred (stale) volume, and the queue.
            { "sharedBakesReused", snapshot.CoatSharedBakesReused },
            { "sharedVolumes", snapshot.CoatSharedVolumes },
            { "rebuildBudget", snapshot.CoatRebuildBudget },
            { "rebuildsDeferred", snapshot.CoatRebuildsDeferred },
            { "rebuildsForced", snapshot.CoatRebuildsForced },
            { "restWalksReused", snapshot.CoatRestWalksReused },
            { "maxRestBakeStride", snapshot.CoatMaxRestBakeStride },
            { "drawnFromDeferredVolume", snapshot.CoatDrawnFromDeferredVolume },
            { "rebuildsWaiting", snapshot.CoatRebuildsWaiting },
            { "oldestRebuildWaitFrames", snapshot.CoatOldestRebuildWaitFrames },
            // #1818: the frame's bake-time budget; drift rebakes that waited
            // on it (lagging at most the stale bound), those forced past the
            // stale bound over it, and the worst drift a waiting coat carried.
            { "bakeBudgetMicroseconds", snapshot.CoatBakeBudgetMicroseconds },
            { "driftRebakesDeferred", snapshot.CoatDriftRebakesDeferred },
            { "driftRebakesForcedOverBudget", snapshot.CoatDriftRebakesForcedOverBudget },
            { "maxDeferredDriftVoxels", snapshot.CoatMaxDeferredDriftVoxels },
            // A waiting coat that stopped moving bakes once to be exact again.
            { "driftRebakesSettled", snapshot.CoatDriftRebakesSettled },
        };

        // What the coats cast into the scene's shadow maps. segmentsCast over
        // segmentsWhole is the caster subset's saving (#1533 E1): each view
        // casts the share of a coat its width floor allows, and equal means
        // every view cast whole coats.
        out["sceneShadow"] = Json{
            { "groomsAskedToCast", snapshot.GroomsAskedToCast },
            { "groomsCasting", snapshot.GroomsCasting },
            { "cascadeDraws", snapshot.CascadeDraws },
            { "atlasDraws", snapshot.AtlasDraws },
            { "virtualShadowLevelDraws", snapshot.VirtualShadowLevelDraws },
            { "virtualShadowLocalLayerDraws", snapshot.VirtualShadowLocalLayerDraws },
            { "virtualShadowLocalLights", snapshot.VirtualShadowLocalLights },
            { "segmentsCast", snapshot.SegmentsCast },
            { "segmentsWhole", snapshot.SegmentsWhole },
        };

        Json axes = Json::array();
        for (const AnimalAxisRow& row : snapshot.Axes)
        {
            axes.push_back(Json{
                { "axis", row.Name },
                { "desiredCostUnits", row.DesiredCostUnits },
                { "scheduledCostUnits", row.ScheduledCostUnits },
                { "budgetUnits", row.BudgetUnits },
                { "shareOfScheduled", row.ShareOfScheduled },
            });
        }

        out["animalBudget"] = Json{
            // FIRST, because it is the question every other number here is
            // conditional on. `false` means nothing below was decided by the
            // population budget at all, and a thinned coat is its own distance
            // ladder's doing.
            { "enabled", snapshot.BudgetEnabled },
            { "animalsConsidered", snapshot.AnimalsConsidered },
            { "animalsAtDesired", snapshot.AnimalsAtDesired },
            { "animalsCoarsened", snapshot.AnimalsCoarsened },
            { "animalsCapHeld", snapshot.AnimalsCapHeld },
            { "animalsHeldByHysteresis", snapshot.AnimalsHeldByHysteresis },
            // The hero contract as a number rather than a claim: with
            // ProtectHero set, heroesCoarsened must be 0.
            { "heroesConsidered", snapshot.HeroesConsidered },
            { "heroesCoarsened", snapshot.HeroesCoarsened },
            // PRESSURE, not unfairness — it grows for every animal when nothing
            // can be served. The unfairness condition is relative (a same-role
            // peer at its desired step while this one is below it).
            { "maxStarvedFrames", snapshot.MaxStarvedFrames },
            { "animalsAtVisibilityFloor", snapshot.AnimalsAtVisibilityFloor },
            { "animalsAtPoseStepCap", snapshot.AnimalsAtPoseStepCap },
            { "stepChanges", snapshot.StepChanges },
            { "drawCalls", snapshot.DrawCalls },
            { "drawCallCostUnits", snapshot.DrawCallCostUnits },
            { "estimatedCostUnits", snapshot.EstimatedCostUnits },
            { "frameBudgetUnits", snapshot.FrameBudgetUnits },
            // Every animal that could give way is at its cap and the frame
            // still does not fit. The hero is left at full rate rather than
            // quietly softened, so this is the only way that state is visible.
            { "budgetExceeded", snapshot.BudgetExceeded },
            { "byAxis", axes },
        };

        out["frameTime"] = Json{
            { "samples", snapshot.FrameSamples },
            { "meanMs", snapshot.MeanMs },
            { "p50Ms", snapshot.P50Ms },
            { "p95Ms", snapshot.P95Ms },
            { "p99Ms", snapshot.P99Ms },
            { "maxMs", snapshot.MaxMs },
            // A COUNT beside the percentiles: at a 600-sample window p99 is six
            // frames, so the percentile alone cannot tell one bad frame from
            // six — and six is a visible stutter while one is not.
            { "overBudgetFrames", snapshot.OverBudgetFrames },
            { "budgetMs", snapshot.FrameBudgetMs },
        };
        return out;
    }
} // namespace OloEngine::MCP::GroomBudgetStats
