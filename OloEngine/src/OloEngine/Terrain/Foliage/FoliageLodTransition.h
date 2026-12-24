#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <cmath>

// FoliageLodTransition.h — the transition math a foliage instance climbs the
// mesh -> card -> impostor -> culled ladder by (issue #1237).
//
// GLSL twin: OloEditor/assets/shaders/include/FoliageLodTransition.glsl, which
// carries the SAME functions with the same names in camelCase. The two are
// pinned against each other by
// OloEngine/tests/Rendering/FoliageLodTransitionContractTest.cpp, which
// evaluates the C++ side and asserts the contracts the shader relies on; a
// drift shows up there and in the evidence captures, never as a compile error.
//
// ── What this file is for, stated as the image it fixes ──────────────────────
//
// Before it, every plant in a layer changed representation at the SAME
// authored distance. Walking towards a meadow you therefore see a RING sweep
// across it — every blade within one metre of the threshold swapping shape in
// the same frame — and past the impostor band a hard alpha cut-off deletes the
// far field along a line. That is the "visibly abrupt fade behavior" the issue
// names, and it is a property of every instance sharing one threshold, not of
// the threshold being in the wrong place.
//
// Three things here answer it, and each is a pure function of its arguments so
// the vertex stages, the cull kernel and the CPU tests cannot disagree:
//
//   1. **Per-instance decorrelation.** `TransitionDistance` spreads a layer's
//      single authored threshold over a band, deterministically per plant. The
//      MEAN is still the authored number — a layer's hand-over happens where
//      the author said, it just stops happening all at once.
//   2. **Hysteresis.** The same function moves the edge outward for a receding
//      viewer and inward for an approaching one, so a plant holds the
//      representation it has.
//   3. **Coverage-preserving density reduction.** `DensityKeepFraction` thins
//      the layer with distance; `CoverageCompensation` grows the survivors by
//      exactly the factor that keeps the layer's apparent coverage constant,
//      so a thinned meadow reads as the same meadow rather than as a balding
//      one.
//
// ── The anti-oscillation guarantee, and its limit ────────────────────────────
//
// `Receding` is the sign of the distance derivative (`dist >= prevDist`), not a
// stored latch: the foliage instance stream carries no persistent per-plant
// state, and the previous main-eye position the UBO already carries
// (`u_PrevMeshViewPos`) is the memory available to every stage for free.
//
// One frame of memory cannot beat a camera that oscillates with a period of
// exactly two frames — such a camera flips the representation of any plant
// whose threshold lies inside its travel, whatever the hysteresis. What
// decorrelation buys is that this is no longer the WHOLE LAYER: the plants at
// risk are the ones whose personal threshold falls inside the oscillation, so
// the flipping fraction is bounded by `2 * amplitude / TransitionSpread`. With
// the authored spread an order of magnitude above camera jitter that is a
// handful of plants rather than a ring, and the test asserts exactly that
// bound rather than claiming an absolute guarantee this design does not have.

namespace OloEngine::FoliageLod
{
    // Below this the hash axis is treated as fully consumed; guards the
    // reciprocal square root in CoverageCompensation.
    inline constexpr f32 kMinKeepFraction = 1.0f / 256.0f;

    // The least fade width a SOLID fade shrinks a plant over (issue #2204). At 0
    // a thinned plant would vanish whole.
    inline constexpr f32 kMinSolidFadeWidth = 0.02f;

    // The per-instance draw in [0, 1) every function here takes comes from the tree table
    // (FoliageTreeTable::Hash): an integer hash of the plant's packed position, so the cull,
    // every vertex stage and the CPU get the same number for the same plant whatever their
    // float arithmetic does.

    // @brief This instance's own distance for a transition whose authored
    // threshold is `nominal`.
    //
    // @param nominal    the authored threshold, in world units
    // @param offset01   this instance's own draw in [0, 1)
    // @param spread     world units the per-instance offsets spread over; 0
    //                   restores the pre-#1237 behaviour exactly (every plant
    //                   on the authored number)
    // @param hysteresisOffset  the world-unit shift from HysteresisOffset; one
    //                   value for every edge of a band, so the band SLIDES
    //                   rather than changing width
    //
    // The spread is CENTRED: offsets run over [-spread/2, +spread/2], so the
    // mean transition distance is `nominal` and a layer authored for a 30 m
    // hand-over still hands over at 30 m on average. An off-centre spread
    // would quietly move every authored ladder the moment the feature was
    // switched on, which is the one thing a transition-smoothing change must
    // not do.
    [[nodiscard]] inline f32 TransitionDistance(f32 nominal, f32 offset01, f32 spread, f32 hysteresisOffset)
    {
        const f32 base = nominal + spread * (offset01 - 0.5f) + hysteresisOffset;
        // Clamped at zero: a spread wider than twice the threshold, or a
        // hysteresis offset larger than it, would otherwise hand a negative
        // distance to a smoothstep.
        return glm::max(base, 0.0f);
    }

    // @brief The hysteresis shift, in WORLD UNITS, for a band whose near edge
    // is `bandStart`: outward while the viewer retreats, inward while it
    // approaches.
    //
    // An ABSOLUTE offset, applied identically to both edges, rather than a
    // factor applied to each. A factor scales the band's WIDTH by (1 +- h) as
    // well as moving it, so a plant's hand-over would take ~17% longer walking
    // away than walking in at a hysteresis of 0.08 — a different feature from
    // the one this is, and one that contradicts the "slides bodily" guarantee
    // the band's callers rely on. Keyed on the band's near edge so the shift is
    // proportional to the distance the ladder actually works at.
    [[nodiscard]] inline f32 HysteresisOffset(f32 bandStart, bool receding, f32 hysteresis)
    {
        const f32 magnitude = glm::max(bandStart, 0.0f) * hysteresis;
        return receding ? magnitude : -magnitude;
    }

    // @brief The fraction of a layer's instances still drawn at `dist`.
    //
    // 1 up to `start`, falling smoothly to `minFraction` at `end` and holding
    // there. Smooth rather than linear because the DERIVATIVE is what the eye
    // reads at a boundary: a piecewise-linear keep fraction has a visible
    // crease at both ends, which is the same defect as the hard band this
    // replaces, moved.
    //
    // `minFraction` is a floor rather than zero: the far field is what gives a
    // hill its silhouette, and thinning it to nothing is a worse image than
    // any amount of popping. Culling stays the job of ViewDistance.
    [[nodiscard]] inline f32 DensityKeepFraction(f32 dist, f32 start, f32 end, f32 minFraction)
    {
        const f32 floorFraction = glm::clamp(minFraction, kMinKeepFraction, 1.0f);
        if (!(end > start))
            return (dist >= start) ? floorFraction : 1.0f;
        const f32 t = glm::clamp((dist - start) / (end - start), 0.0f, 1.0f);
        const f32 s = t * t * (3.0f - 2.0f * t); // smoothstep
        return glm::mix(1.0f, floorFraction, s);
    }

    // @brief The share of the hash axis a thinned instance fades out over.
    //
    // A keep fraction alone is a hard per-instance switch: the plant whose
    // hash the falling threshold crosses vanishes in one frame, which is the
    // pop this whole file exists to remove — just per plant instead of per
    // ring. `fadeFraction` is the width, in hash units, of the ramp.
    //
    // THE RAMP SITS ABOVE THE THRESHOLD, not below it: a plant is fully opaque
    // while its hash is under `keep` and fades out over `[keep, keep + width)`.
    // Below was the first attempt and it is wrong at the top of the range —
    // with the ramp under the threshold, a keep fraction of 1 (which is what
    // every distance inside DensityLodStartDistance produces) still leaves the
    // highest-hashed `width` of the layer partially transparent. The layer
    // would be thinned before the density band even began, and the contract
    // test's "inside the start distance nothing is thinned" caught it.
    [[nodiscard]] inline f32 DensityFadeWidth(f32 fadeFraction)
    {
        return glm::clamp(fadeFraction, 0.0f, 1.0f);
    }

    // @brief This instance's density fade: 1 while its hash is under the keep
    // threshold, ramping to 0 across the fade band above it, 0 beyond.
    [[nodiscard]] inline f32 DensityInstanceAlpha(f32 hash01, f32 keepFraction, f32 fadeFraction)
    {
        if (hash01 < keepFraction)
            return 1.0f;
        const f32 width = DensityFadeWidth(fadeFraction);
        if (width <= 0.0f)
            return 0.0f;
        return glm::clamp(1.0f - (hash01 - keepFraction) / width, 0.0f, 1.0f);
    }

    // @brief The keep fraction the layer EFFECTIVELY draws, counting the
    // partially-faded instances at their fade value.
    //
    // With hashes uniform on [0, 1) the expected covered fraction is the
    // integral of the alpha above: `keep` fully opaque, plus the part of the
    // ramp that fits under 1. Writing `u = min(1 - keep, width)`, that is
    // `keep + u - u^2 / (2 * width)`.
    //
    // It is NOT simply `keep`, and that is what the compensation below has to
    // invert. Compensating by `keep` alone over-grows the survivors by the
    // whole fade band, which reads as a distant layer that is slightly too
    // dense — the kind of half-right that survives a screenshot.
    [[nodiscard]] inline f32 EffectiveKeepFraction(f32 keepFraction, f32 fadeFraction)
    {
        const f32 k = glm::clamp(keepFraction, 0.0f, 1.0f);
        const f32 width = DensityFadeWidth(fadeFraction);
        if (width <= 0.0f)
            return glm::max(k, kMinKeepFraction);
        const f32 u = glm::min(1.0f - k, width);
        return glm::max(k + u - (u * u) / (2.0f * width), kMinKeepFraction);
    }

    // @brief The same for a SOLID fade (issue #2204), where a plant at fade t is
    // drawn at t times its size and covers t * t of its area: the integral of the
    // square of the ramp.
    [[nodiscard]] inline f32 SolidEffectiveKeepFraction(f32 keepFraction, f32 fadeFraction)
    {
        const f32 k = glm::clamp(keepFraction, 0.0f, 1.0f);
        const f32 width = glm::max(DensityFadeWidth(fadeFraction), kMinSolidFadeWidth);
        const f32 rest = 1.0f - glm::min(1.0f - k, width) / width;
        return glm::max(k + width * (1.0f - rest * rest * rest) / 3.0f, kMinKeepFraction);
    }

    // @brief The linear scale a surviving instance is grown by so the layer's
    // apparent coverage is the coverage it had undthinned.
    //
    // Coverage is a SUM OF AREAS, so halving the population needs each
    // survivor to cover twice the area, which is sqrt(2) in linear size. That
    // is the whole relation: `effectiveKeep * compensation^2 == 1`, and the
    // contract test asserts it over a sweep rather than at one point.
    //
    // `maxScale` caps it, and the cap is not a detail: at the density floor
    // the uncapped factor is 1/sqrt(minFraction), which for a floor of 1/64 is
    // 8x — a blade of grass drawn eight times its authored size reads as a
    // different plant, and past a point growing the survivors stops looking
    // like the same field at all. Beyond the cap the layer genuinely does thin
    // out, and that is the honest trade rather than a silently clamped one:
    // the editor shows the achieved compensation next to the cap.
    [[nodiscard]] inline f32 CoverageCompensation(f32 keepFraction, f32 fadeFraction, f32 maxScale)
    {
        const f32 effective = EffectiveKeepFraction(keepFraction, fadeFraction);
        const f32 uncapped = 1.0f / std::sqrt(effective);
        return glm::clamp(uncapped, 1.0f, glm::max(maxScale, 1.0f));
    }

    // @brief This plant's authored-mesh share at `dist`: 1 up close, 0 past
    // the band, cross-fading between.
    //
    // C++ twin of foliageMeshCoverage in FoliageInstanceGeometry.glsl. It lives
    // here rather than there because the DECORRELATED form below needs it and
    // because a CPU test is the only place the hand-over can be evaluated over
    // a whole layer at once — which is what "how many plants change shape in
    // one frame" is a count of.
    [[nodiscard]] inline f32 MeshCoverage(f32 dist, f32 bandStart, f32 bandEnd)
    {
        if (bandEnd <= 0.0f)
            return 0.0f;
        // A zero-width or inverted band would make the smoothstep undefined;
        // widen it to a millimetre so the hand-over degenerates to a hard
        // switch instead. Same guard, same constant, as the GLSL twin.
        const f32 end = glm::max(bandEnd, bandStart + 1e-3f);
        const f32 t = glm::clamp((dist - bandStart) / (end - bandStart), 0.0f, 1.0f);
        return 1.0f - t * t * (3.0f - 2.0f * t);
    }

    // @brief The same hand-over, decorrelated per instance and hysteretic.
    // Twin of foliageMeshCoverageLod. The band keeps its authored WIDTH and
    // slides bodily by this plant's own offset.
    [[nodiscard]] inline f32 MeshCoverageLod(f32 dist, f32 prevDist, f32 bandStart, f32 bandEnd, f32 offset01,
                                             f32 spread, f32 hysteresis)
    {
        if (bandEnd <= 0.0f)
            return 0.0f;
        // ONE offset for both edges — that is what makes the band slide rather
        // than stretch, and it is why HysteresisOffset is computed here from
        // the near edge instead of inside TransitionDistance from each edge.
        const f32 shift = HysteresisOffset(bandStart, dist >= prevDist, hysteresis);
        return MeshCoverage(dist, TransitionDistance(bandStart, offset01, spread, shift),
                            TransitionDistance(bandEnd, offset01, spread, shift));
    }

    // The three levels a layer can draw (#2093), as FoliageUBO::MeshParams.x carries them.
    // Anything above 0.5 is a mesh to the shaders that only ask that.
    inline constexpr f32 kPictureLevel = 0.0f; // the card or the impostor
    inline constexpr f32 kNearLevel = 1.0f;
    inline constexpr f32 kMiddleLevel = 2.0f;

    // @brief How a plant's pixels are shared between the levels: `Near` go to the near
    // mesh, `Mesh` to either mesh, the rest to the picture. Twin of foliageMeshShares.
    //
    // Inside the near-to-middle band the picture gets nothing whatever the far band says,
    // so the three never need one dither value twice and the shares always add up to one.
    // Without a middle level (`middleEnd` 0) the near mesh has all of the mesh's share.
    struct MeshShares
    {
        f32 Near = 0.0f;
        f32 Mesh = 0.0f;
    };
    [[nodiscard]] inline MeshShares SharesAt(f32 dist, f32 prevDist, f32 middleStart, f32 middleEnd, f32 meshStart,
                                             f32 meshEnd, f32 offset01, f32 spread, f32 hysteresis)
    {
        const f32 mesh = MeshCoverageLod(dist, prevDist, meshStart, meshEnd, offset01, spread, hysteresis);
        // A zero mesh band is a draw without meshes, whatever the layer has: a cards-only shadow
        // view (#1580) gives every plant to the picture.
        if (!(middleEnd > 0.0f) || !(meshEnd > 0.0f))
            return { mesh, mesh };
        const f32 nearShare = MeshCoverageLod(dist, prevDist, middleStart, middleEnd, offset01, spread, hysteresis);
        return { nearShare, nearShare > 0.0f ? 1.0f : mesh };
    }

    // @brief What a draw of `level` carries to its fragments as v_MeshCoverage. Twin of
    // foliageLevelShare: the near mesh its own share, the picture the meshes' share it
    // leaves out, and the middle mesh 1 + the near share while there is one ("keep what
    // the near mesh drops"), else the meshes' share.
    [[nodiscard]] inline f32 LevelShare(f32 level, const MeshShares& shares)
    {
        if (level < 0.5f)
            return shares.Mesh;
        if (level < 1.5f)
            return shares.Near;
        return shares.Near > 0.0f ? 1.0f + shares.Near : shares.Mesh;
    }

    // @brief Does a draw keep the pixel whose dither value is `dither`? Twin of
    // foliageLodKeep over the value LevelShare returns.
    [[nodiscard]] inline bool LevelKeeps(bool isMesh, f32 share, f32 dither)
    {
        if (share > 1.0f)
            return dither >= share - 1.0f;
        if (share <= 0.0f)
            return !isMesh;
        if (share >= 1.0f)
            return isMesh;
        return isMesh ? dither < share : dither >= share;
    }

    // ── The solid fade (issue #2204) ─────────────────────────────────────────
    //
    // A stochastic fade drops a share of a plant's PIXELS and leaves a temporal
    // resolve to average the holes away. Without one the holes are the picture:
    // a see-through rim around every tree in the mesh/card band, and every tree
    // in the far fade partly missing, with the camera standing still. A solid
    // fade never draws a plant with holes. Thinned out or at the end of its view
    // distance, it shrinks away; in the band, a line sweeps it with the whole
    // mesh on one side and the whole card on the other.

    // @brief The share of the layer that has not reached its far end: 1 up to
    // `fadeStart`, 0 from `viewDistance` on, the curve the ground takes on a
    // forest's colour by. A layer without a view distance never ends.
    [[nodiscard]] inline f32 SolidFarShare(f32 dist, f32 fadeStart, f32 viewDistance)
    {
        if (!(viewDistance > 0.0f))
            return 1.0f;
        if (!(viewDistance > fadeStart))
            return (dist < viewDistance) ? 1.0f : 0.0f;
        const f32 t = glm::clamp((dist - fadeStart) / (viewDistance - fadeStart), 0.0f, 1.0f);
        return 1.0f - t * t * (3.0f - 2.0f * t);
    }

    // Half the plane the hand-over's line crosses, in units of the plant's size:
    // past the corner (0.87) of its box ([-0.5, 0.5] x [0, 1]) seen from any side.
    inline constexpr f32 kSweepReach = 0.9f;
    // Both sides keep a strip this wide along the line: an overlap of two opaque,
    // depth-tested shapes costs nothing, a gap would be a cut through the plant.
    inline constexpr f32 kSweepOverlap = 0.01f;

    // @brief Where the view ray through `worldPos` meets the plane the far card
    // stands on (through the plant's centre, facing `eye`): its height there, in
    // units of the plant's size, 0 at the centre. A mesh vertex and a card
    // fragment on one view ray get the same number, which is what makes the two
    // draws agree on the line.
    [[nodiscard]] inline f32 SweepCoordinate(glm::vec3 worldPos, glm::vec3 base, glm::vec3 eye, f32 size)
    {
        const glm::vec3 centre = base + glm::vec3(0.0f, 0.5f * size, 0.0f);
        const glm::vec3 z = glm::normalize(eye - centre);
        const glm::vec3 up = std::abs(z.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 y = glm::cross(z, glm::normalize(glm::cross(up, z)));
        const glm::vec3 ray = worldPos - eye;
        const f32 t = glm::dot(centre - eye, z) / glm::min(glm::dot(ray, z), -1.0e-4f);
        return glm::dot(eye + ray * t - centre, y) / glm::max(size, 1.0e-4f);
    }

    // @brief Which side of the line that height is on: 0.5 on it, more on the
    // mesh's side. A plant wholly inside or outside the band is one draw's.
    [[nodiscard]] inline f32 SweepMargin(f32 meshShare, f32 coordinate)
    {
        if (meshShare >= 1.0f)
            return 2.0f;
        if (meshShare <= 0.0f)
            return -1.0f;
        return 0.5f + glm::mix(-kSweepReach, kSweepReach, meshShare) - coordinate;
    }

    // What a middle mesh inside the near-to-middle band adds to its margin (#2093): it is on
    // the far side of that band's line, where the near mesh is not.
    inline constexpr f32 kSweepFarSide = 1000.0f;

    // @brief What a draw of a SOLID layer carries as v_MeshCoverage, from the share LevelShare gave
    // it and its vertex's height on the plane. Twin of foliageHandover.
    [[nodiscard]] inline f32 SolidHandover(f32 levelShare, f32 coordinate)
    {
        const f32 margin = glm::clamp(SweepMargin(levelShare > 1.0f ? levelShare - 1.0f : levelShare, coordinate), -100.0f, 100.0f);
        return levelShare > 1.0f ? kSweepFarSide + margin : margin;
    }

    // @brief Does this draw keep the pixel whose margin it carries?
    [[nodiscard]] inline bool SweepKeep(bool isAuthoredMesh, f32 margin)
    {
        if (margin > 0.5f * kSweepFarSide)
            return margin - kSweepFarSide <= 0.5f + kSweepOverlap;
        return isAuthoredMesh ? margin >= 0.5f - kSweepOverlap : margin <= 0.5f + kSweepOverlap;
    }

    // @brief The far card's normal lane, FoliageUBO::MeshParams.w (#1533): 0 is a
    // legacy card (instance yaw, +Y normal, the x/z `scale` stretch); a value in
    // [1, 2] says the card is the layer mesh's bake, which the vertex stages
    // face to the eye and scale like the mesh, and carries the elevation of the
    // mesh's mean front-facing normal as 2 (lane - 1) - 1. Encoded so the zero
    // a default-constructed UBO uploads is the legacy card, never a mesh's.
    [[nodiscard]] inline f32 CardNormalLane(f32 tilt)
    {
        const f32 t = std::isfinite(tilt) ? glm::clamp(tilt, -0.95f, 0.95f) : 0.0f;
        return 1.0f + (0.5f * (t + 1.0f));
    }

    // @brief The farthest a plant's pivot can be from the viewer and still have
    // authored-mesh coverage (#1533): MeshCoverageLod's far edge at its largest,
    // with the plant's spread offset at the top of its range and the receding
    // hysteresis shift. FoliageGPUCuller admits exactly the plants inside it into
    // a mesh level, so a plant the level leaves out is one every mesh draw
    // would have collapsed. Padded because the two sides round differently: the cull
    // measures from the terrain-local eye, the vertex stage render-relative.
    // 0 for a layer with no mesh band.
    [[nodiscard]] inline f32 MeshRegionReach(f32 bandStart, f32 bandEnd, f32 spread, f32 hysteresis)
    {
        if (!(bandEnd > 0.0f))
            return 0.0f;
        const f32 end = glm::max(bandEnd, bandStart + 1e-3f);
        const f32 reach = end + (0.5f * glm::max(spread, 0.0f)) + (glm::max(bandStart, 0.0f) * glm::max(hysteresis, 0.0f));
        return (reach * 1.001f) + 0.05f;
    }

    // @brief The nearest a plant's root can be to the viewer and still have a pixel on the FAR
    // side of a hand-over (#2092): the band's near edge with the spread at the bottom of its
    // range and the approaching hysteresis shift, padded like MeshRegionReach. The cull
    // leaves a plant nearer than this out of the coarser level's draw.
    [[nodiscard]] inline f32 MeshRegionStart(f32 bandStart, f32 bandEnd, f32 spread, f32 hysteresis)
    {
        if (!(bandEnd > 0.0f))
            return 0.0f;
        const f32 start = glm::max(bandStart, 0.0f);
        const f32 nearest = start - (0.5f * glm::max(spread, 0.0f)) - (start * glm::max(hysteresis, 0.0f));
        return glm::max((nearest * 0.999f) - 0.05f, 0.0f);
    }

    // @brief Every authored density-LOD number, sanitised once so the shader
    // side and the cull side read the same thing.
    //
    // A layer arrives here from YAML, from a save game or from the editor, and
    // each of those is an untrusted float per CLAUDE.md. The cheapest place to
    // be sure a NaN never reaches a smoothstep — where it silently empties a
    // layer — is one struct every consumer builds through.
    struct Params
    {
        bool Enabled = false;
        // Resolve a partial fade stochastically in the passes that have no
        // alpha to blend — the G-Buffer and the shadow depth pass. Separate
        // from Enabled: see the GLSL twin's note on the packed bitfield.
        bool StochasticCoverage = false;
        // Never draw a plant with holes in it (issue #2204): see "The solid fade"
        // above. Takes the lit passes over from StochasticCoverage, which then only
        // still dissolves the shadows at the end of a shorter caster range.
        bool SolidFade = false;
        f32 Start = 30.0f;
        f32 End = 80.0f;
        f32 MinFraction = 0.25f;
        f32 FadeFraction = 0.15f;
        f32 MaxScale = 2.0f;
        f32 TransitionSpread = 0.0f;
        f32 Hysteresis = 0.0f;

        // Identity: with this the math below is a no-op at every distance, and
        // that is what a layer authored before #1237 deserializes to.
        [[nodiscard]] static Params Identity()
        {
            return Params{};
        }
    };

    // @brief Sanitise authored numbers into something the shaders can trust.
    // Never rejects a layer — a bad value takes the neutral answer, which for
    // every field here is "this feature is off".
    // @brief The switches packed as the float bitfield FoliageUBO's
    // LodTransition0.x carries. ONE definition, so the three UBO-fill sites
    // cannot pack it three ways.
    [[nodiscard]] inline f32 PackFlags(const Params& p)
    {
        return (p.Enabled ? 1.0f : 0.0f) + (p.StochasticCoverage ? 2.0f : 0.0f) + (p.SolidFade ? 4.0f : 0.0f);
    }

    [[nodiscard]] inline Params Sanitise(const Params& in)
    {
        Params out;
        out.Enabled = in.Enabled;
        out.StochasticCoverage = in.StochasticCoverage;
        out.SolidFade = in.SolidFade;
        out.Start = std::isfinite(in.Start) ? glm::max(in.Start, 0.0f) : 30.0f;
        out.End = std::isfinite(in.End) ? glm::max(in.End, out.Start) : glm::max(80.0f, out.Start);
        out.MinFraction = std::isfinite(in.MinFraction) ? glm::clamp(in.MinFraction, kMinKeepFraction, 1.0f)
                                                        : 0.25f;
        out.FadeFraction = std::isfinite(in.FadeFraction) ? glm::clamp(in.FadeFraction, 0.0f, 1.0f) : 0.15f;
        out.MaxScale = std::isfinite(in.MaxScale) ? glm::clamp(in.MaxScale, 1.0f, 8.0f) : 2.0f;
        out.TransitionSpread = std::isfinite(in.TransitionSpread) ? glm::clamp(in.TransitionSpread, 0.0f, 500.0f)
                                                                  : 0.0f;
        out.Hysteresis = std::isfinite(in.Hysteresis) ? glm::clamp(in.Hysteresis, 0.0f, 0.5f) : 0.0f;
        return out;
    }

    // @brief How much of a plant is drawn as it shrinks on the screen (#2093): 1 until it is
    // within kScreenFade of the least height it is drawn at, 0 from there on. Twin of
    // foliageScreenSizeAlpha.
    //
    // `reach` is how many metres away a plant one metre tall reaches that height, from
    // ScreenReach; 0 = no limit. It multiplies the thinning alpha, so a plant that has shrunk away
    // is dropped by the cull and dissolved by the draws exactly as a thinned one is. Under a solid
    // fade it is a factor on the plant's size instead (foliagePlantFadeAt).
    inline constexpr f32 kScreenFade = 0.7f;
    [[nodiscard]] inline f32 ScreenSizeAlpha(f32 dist, f32 plantHeight, f32 reach)
    {
        if (!(reach > 0.0f))
            return 1.0f;
        const f32 gone = glm::max(reach * plantHeight, 1e-3f);
        return 1.0f - glm::smoothstep(kScreenFade * gone, gone, dist);
    }

    // @brief `pixelScale` is how many pixels an object one metre tall covers one metre away
    // (Renderer3D::GetCullPixelScale), 0 for a view where size does not depend on distance.
    [[nodiscard]] inline f32 ScreenReach(f32 pixelScale, f32 minScreenHeight)
    {
        return pixelScale > 0.0f && minScreenHeight > 0.0f && std::isfinite(pixelScale) ? pixelScale / minScreenHeight : 0.0f;
    }

    // @brief The per-instance density result at one distance: what to multiply
    // the plant's alpha by, and what to multiply its size by.
    struct InstanceDensity
    {
        f32 Alpha = 1.0f;
        f32 ScaleCompensation = 1.0f;

        [[nodiscard]] bool IsCulled() const
        {
            return Alpha <= 0.0f;
        }
    };

    // @brief Evaluate the density LOD for one plant. THE function both the
    // vertex stages and FoliagePlantMark.comp call — the cull drops a row
    // exactly when this says Alpha is 0, so a plant the cull removed is one
    // the draw would have drawn fully transparent and never one that was still
    // visible.
    [[nodiscard]] inline InstanceDensity EvaluateDensity(const Params& params, f32 hash01, f32 dist)
    {
        InstanceDensity out;
        if (!params.Enabled)
            return out;

        const f32 keep = DensityKeepFraction(dist, params.Start, params.End, params.MinFraction);
        if (params.SolidFade)
        {
            out.Alpha = DensityInstanceAlpha(hash01, keep, glm::max(params.FadeFraction, kMinSolidFadeWidth));
            out.ScaleCompensation = glm::clamp(1.0f / std::sqrt(SolidEffectiveKeepFraction(keep, params.FadeFraction)),
                                               1.0f, glm::max(params.MaxScale, 1.0f));
            return out;
        }
        out.Alpha = DensityInstanceAlpha(hash01, keep, params.FadeFraction);
        out.ScaleCompensation = CoverageCompensation(keep, params.FadeFraction, params.MaxScale);
        return out;
    }

    // @brief How large a plant of a SOLID layer still is at `dist`, 1 whole to 0
    // gone (issue #2204). One threshold for thinning and for the far end, so a
    // plant shrinks once, and at any distance only the plants inside the fade
    // width are smaller than authored. At the far end the threshold sits one fade
    // width below zero, so the plant with the lowest hash is gone by then too.
    [[nodiscard]] inline f32 SolidShare(const Params& params, f32 hash01, f32 dist, f32 fadeStart, f32 viewDistance)
    {
        const f32 width = glm::max(params.FadeFraction, kMinSolidFadeWidth);
        const f32 keep = params.Enabled ? DensityKeepFraction(dist, params.Start, params.End, params.MinFraction) : 1.0f;
        const f32 farShare = SolidFarShare(dist, fadeStart, viewDistance);
        return DensityInstanceAlpha(hash01, keep * farShare - width * (1.0f - farShare), width);
    }

    // @brief The share of a layer's ground cover its drawn plants still give at `dist`: thinning with
    // its growth, the fade at the end of the layer, and the plants too small to draw. The
    // canopy layer takes the rest (ForestCanopy::Parameters).
    [[nodiscard]] inline f32 DrawnCover(const Params& lod, f32 fadeStart, f32 viewDistance, f32 minHeight, f32 maxHeight,
                                        f32 reach, f32 dist)
    {
        f32 cover = 1.0f;
        if (lod.SolidFade)
        {
            // The mean of size * size over the layer's hashes, times the growth, as SolidShare shrinks them.
            constexpr i32 kHashes = 32;
            f32 sum = 0.0f;
            for (i32 i = 0; i < kHashes; ++i)
            {
                const f32 share = SolidShare(lod, (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kHashes), dist, fadeStart, viewDistance);
                sum += share * share;
            }
            const f32 grown = EvaluateDensity(lod, 0.0f, dist).ScaleCompensation;
            cover = glm::min(sum / static_cast<f32>(kHashes) * grown * grown, 1.0f);
        }
        else if (lod.Enabled)
        {
            const f32 keep = DensityKeepFraction(dist, lod.Start, lod.End, lod.MinFraction);
            const f32 grown = CoverageCompensation(keep, lod.FadeFraction, lod.MaxScale);
            cover = glm::min(EffectiveKeepFraction(keep, lod.FadeFraction) * grown * grown, 1.0f);
        }
        if (!lod.SolidFade)
            cover *= viewDistance > fadeStart ? 1.0f - glm::smoothstep(fadeStart, viewDistance, dist) : (dist < viewDistance ? 1.0f : 0.0f);
        // Heights are uniform between the two, and a plant covers ground with the square of its own.
        constexpr i32 kSteps = 6;
        f32 drawn = 0.0f;
        f32 all = 0.0f;
        for (i32 i = 0; i < kSteps; ++i)
        {
            const f32 height = glm::mix(minHeight, maxHeight, (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kSteps));
            const f32 shown = ScreenSizeAlpha(dist, height, reach);
            drawn += height * height * (lod.SolidFade ? shown * shown : shown);
            all += height * height;
        }
        return all > 0.0f ? cover * drawn / all : cover;
    }
} // namespace OloEngine::FoliageLod
