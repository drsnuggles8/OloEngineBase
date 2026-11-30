#pragma once

// =============================================================================
// GroomAmbientDepth — a coat's ambient self-occlusion, cooked. Issue #1815.
//
// WHAT IT IS FOR. The strand pass shadows the sky by marching the coat volume
// from each fragment along its eye-facing normal (GroomStrand.glsl, the ambient
// block). That march samples the coat at the MIDPOINT of each step, so it sees
// the coat around the fragment only while half a step is shorter than the coat
// is deep. At the shipped coat-shadow LOD a horse's volume is 16^3 or 8^3 at
// the hand-over with a three-voxel step: the first sample lands half a metre
// from a mane three centimetres thick, and what the march returns is where its
// midpoints happened to fall. Cards and strands bake different volumes there,
// so the card tier kept up to 2.2x its strands' sky.
//
// WHAT IS COOKED, per point of the base groom and of every LOD level, in one
// u16 (GroomAmbientDepth::Pack):
//
//   * TAU, the ambient optical depth: the fibre crossings between the point and
//     the open sky, as a CONVERGED volume march reads them (128^3, half-voxel
//     steps: the reference groom-card-coverage.md rule 8 judges a
//     representation on), over the directions around the strand, weighted
//     toward the ones that see the sky best. The eye-facing normal is nearly
//     the view direction, so a direction that sees the sky well is one the
//     point is seen from, and a fragment a view shows is one that view sees
//     well: VisibilityMean, at the weight BakeSettings::DirectionWeight was
//     measured to.
//
//     THE MARCH IS THE SHADER'S OWN (GroomCoatShadow::SampleDensityVolume),
//     its step bound included: a ray with more than 32 voxels of volume ahead
//     is stepped at its span over kMaxCoatMarchSteps, not at half a voxel. The
//     converged frame the tiers are judged against is bounded the same way,
//     so the cooked depth is that frame's answer, not a finer one's.
//
//     THE BODY IS REBUILT FROM THE ROOTS. A groom carries no body, and around
//     a fibre lying on the skin half the directions point into it: with
//     nothing there they read as open sky, and a root came out shallower than
//     the strand above it whatever the coat's density. So the cook fits a
//     plane to each patch of roots, oriented by the way the hair grows out of
//     it, and a direction whose ray goes under that plane sees no sky and
//     counts for nothing. A patch that is not a plane -- a thin leg, a lone
//     strip of roots -- has none, and its points are cooked as if nothing
//     were behind them.
//
//   * RESOLVE LENGTH, the march step past which the volume no longer resolves
//     the coat around the point: twice the mean distance of the fibre that
//     occludes it, over the same directions at the same weights. A march
//     samples at the midpoint of each step, so a longer step puts its first
//     sample past the fibre it is there to count.
//
// A CARD'S VALUE IS ITS MEMBERS': their mean weighted by what each sees, over
// the strands the card stands for, at each point's parameter
// (GroomLodBuilder::BuildCardLevel). That is the card guide's rule 15 without a
// volume, so the two tiers agree by construction wherever the cooked term is
// used.
//
// THE GATE (Gate, twin of oloGroomAmbientDepthGate in GroomStrand.glsl): the
// cooked depth replaces the march only where the march step is longer than the
// point's resolve length, ramping to all of it at twice that. A converged
// volume's step is half a voxel of the grid this was cooked on, and no resolve
// length is shorter than one voxel of it, so a converged cell never takes the
// cooked term.
//
// A groom with no cooked depth (built in memory, never through the cook)
// carries zeros, which read as "not cooked": the gate is 0 and the march is
// today's.
// =============================================================================

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <span>
#include <string>

namespace OloEngine
{
    class GroomAsset;
    struct GroomCoatGroupDesc;

    namespace GroomAmbientDepth
    {
        // ── The code ────────────────────────────────────────────────────────
        //
        // u16: the low byte is tau, the high byte the resolve length. A high
        // byte of zero means NOT COOKED, so a zeroed lane is the fallback and
        // every cooked point has a non-zero code.
        //
        // TAU is stored as 1 - exp(-tau), in 255 steps: what the shader makes
        // of it is a transmittance, and this spends the codes evenly on that
        // rather than on depths past which nothing is left. The last code is
        // kMaxTau, where exp(-(1 - e^-4) tau) is 0.4% of the sky.
        //
        // RESOLVE LENGTH is logarithmic, sixteen codes an octave from 0.1 mm:
        // code 255 is 6 m, and one code is 4.4%, far inside the gate's ramp.
        inline constexpr f32 kMaxTau = 5.5f;
        inline constexpr f32 kMinResolveLength = 1.0e-4f;
        inline constexpr f32 kResolveCodesPerOctave = 16.0f;

        /// The kappa the visibility weights are taken at: the engine's default
        /// (GroomCoatShadowComponent::m_Kappa). Tau itself is geometric and the
        /// shader applies the coat's own kappa to it.
        inline constexpr f32 kReferenceKappa = 4.0f;

        [[nodiscard]] u8 EncodeTau(f32 tau) noexcept;
        [[nodiscard]] f32 DecodeTau(u8 code) noexcept;
        /// 1..255; never 0, which is the "not cooked" mark.
        [[nodiscard]] u8 EncodeResolveLength(f32 length) noexcept;
        /// 0 for code 0.
        [[nodiscard]] f32 DecodeResolveLength(u8 code) noexcept;

        [[nodiscard]] u16 Pack(f32 tau, f32 resolveLength) noexcept;
        [[nodiscard]] constexpr bool IsCooked(u16 packed) noexcept
        {
            return (packed >> 8u) != 0u;
        }
        [[nodiscard]] f32 Tau(u16 packed) noexcept;
        [[nodiscard]] f32 ResolveLength(u16 packed) noexcept;

        /// The value GroomStrandVertex::Coords.y carries: the code as a float,
        /// exact (a u16 is far inside a float's 24 integer bits). The vertex
        /// stage splits it back (oloGroomAmbientDepthUnpack).
        [[nodiscard]] constexpr f32 ToVertexLane(u16 packed) noexcept
        {
            return static_cast<f32>(packed);
        }

        // ── The gate and the blend (twins of GroomStrand.glsl's) ────────────

        /// How much of the cooked depth a fragment takes: 0 while the march
        /// step is no longer than the resolve length, 1 from twice it, linear
        /// between. 0 for a point that is not cooked (resolveLength <= 0) and
        /// for a march that does not run (marchStep <= 0).
        [[nodiscard]] f32 Gate(f32 marchStep, f32 resolveLength) noexcept;

        /// The optical depth the ambient term attenuates by: the march's where
        /// the gate is 0, the cooked one (times the groom's width scale, which
        /// scales every fibre's cross-section and so every crossing count)
        /// where it is 1.
        [[nodiscard]] f32 BlendTau(f32 marchedTau, f32 cookedTau, f32 widthScale, f32 gate) noexcept;

        // ── The visibility-weighted mean ────────────────────────────────────
        //
        // Over samples of one point's sky -- its directions, or a card's
        // members -- each weighted by its own transmittance at kReferenceKappa:
        // sum(T^2) / sum(T), returned as the tau whose transmittance at that
        // kappa it is. Order-independent up to f64 rounding; callers add in a
        // fixed order so a cook is reproducible.
        struct VisibilityMean
        {
            /// The exponent on a sample's transmittance in its weight: 1 is the
            /// visibility-weighted mean, 0 the plain mean, and a larger one
            /// leans further toward the sample that sees the sky best.
            f64 Weight = 1.0;
            f64 SumT = 0.0;
            f64 SumTT = 0.0;
            f64 SumLengthT = 0.0;
            f64 SumLength = 0.0;
            u32 Count = 0;

            /// `resolveLength` rides along at the same weight (a card's is its
            /// members' mean); pass 0 where there is none.
            void Add(f64 tau, f64 resolveLength = 0.0) noexcept;
            /// The same, for a sample whose transmittance is already known: a
            /// direction the body stops as well as the coat.
            void AddTransmittance(f64 transmittance, f64 resolveLength = 0.0) noexcept;
            [[nodiscard]] f32 Tau() const noexcept;
            [[nodiscard]] f32 ResolveLength() const noexcept;
        };

        // ── The cook ────────────────────────────────────────────────────────

        struct BakeSettings
        {
            /// The reference volume (groom-card-coverage.md rule 8).
            u32 Resolution = 128;
            f32 StepVoxels = 0.5f;
            /// Directions around each strand point, evenly spread over the turn.
            u32 Directions = 8;
            /// VisibilityMean::Weight over those directions. MEASURED, against
            /// the converged march the cooked depth stands for: a fragment a
            /// view shows is one that view sees well, so the depth it is drawn
            /// with there leans toward its best direction's, past its mean over
            /// the views that see it at all. The acceptance horses' strands at
            /// the shipped coat-shadow LOD, over what their converged volume
            /// gives them, eight views a coat: 0.86-0.95 at a weight of 1,
            /// 0.92-1.07 at 3, 0.94-1.14 at 8, 0.95-1.17 at 32
            /// (groom-card-coverage-details.md rule 11).
            f32 DirectionWeight = 3.0f;
            /// The volume is binned from at most this many segments, a stride
            /// over curves whose radii carry what it dropped: a dog's 11M
            /// segments would be 350 MiB of scratch for a 128^3 grid that eight
            /// segments a voxel already fill.
            u32 MaxSegments = 4'000'000;
        };

        struct BakeStats
        {
            u32 Points = 0;
            u32 SegmentsBinned = 0;
            u32 Stride = 1;
            glm::ivec3 Dimensions{ 0 };
            f32 VoxelLength = 0.0f;
            /// The body rebuilt from the roots: the root patches that fitted a
            /// plane, out of those that hold a root, and the points cooked
            /// without a body rather than fully occluded: the ones that start
            /// under the skin, and the ones it stops in every direction.
            u32 SkinPatches = 0;
            u32 RootPatches = 0;
            u32 PointsInsideBody = 0;
            /// Means over the points, for the cook's log and the tests.
            f64 MeanTau = 0.0;
            f64 MeanTransmittance = 0.0;
            f64 MeanResolveLength = 0.0;
        };

        /// One code per point of `groom`'s base curves, in point order. The
        /// groom's per-group coat description (density, width, length) is
        /// applied, as the strand build applies it under an active coat that
        /// overrides nothing. The entity's own coat component is not known
        /// here: a build whose coat draws other fibre leaves the codes out of
        /// its stream (GroomCoatDrawsTheAssetsFibre).
        ///
        /// Pure and deterministic: the same groom and settings give the same
        /// codes whatever the task count.
        [[nodiscard]] bool Bake(const GroomAsset& groom, const BakeSettings& settings, TArray<u16>& outCodes,
                                std::string& outReason, BakeStats* outStats = nullptr);

        /// A curve's cooked tau and resolve length at parameter `t` in [0, 1]
        /// over control-point index (the parameter GroomLodBuilder's SampleCurve
        /// and the strand vertex use), decoded and interpolated.
        struct Sample
        {
            f32 Tau = 0.0f;
            f32 ResolveLength = 0.0f;
        };
        [[nodiscard]] Sample SampleCurve(std::span<const u16> curveCodes, f32 t) noexcept;

        /// True when `codes` is a whole cooked array: `pointCount` entries,
        /// every one cooked. An empty array is not cooked and not corrupt; the
        /// callers that accept one test for it first.
        [[nodiscard]] bool ValidateCodes(std::span<const u16> codes, u64 pointCount, std::string& outReason);
    } // namespace GroomAmbientDepth
} // namespace OloEngine
