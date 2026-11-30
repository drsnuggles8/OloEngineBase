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
// four-byte code (GroomAmbientDepth::Pack):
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
//   * THE FAR TAUS (#1898), the coat BEHIND the fibre: under dual scattering
//     TT and half the residual are lit from the far side. The far side of a
//     direction is the opposite direction, so each is the coat's crossings
//     along every direction's opposite, averaged at the SAME weights: the
//     views that see the point, looking through it. Two of them, because the
//     march they stand for is two different marches:
//       - FAR TAU, for a coat volume that holds NO body (the default pose
//         bake): the coat alone through the whole volume, on through the
//         animal to the coat on its other side, as that march runs;
//       - FAR TAU TO THE BODY, for one that holds it (a rest bake over a bound
//         surface): the coat as far as the rebuilt skin stops the ray, as that
//         march stops, with the body's own shadow left to the body texel.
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

#include <bit>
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
        // Four bytes, and the bit pattern of the float lane that carries it to
        // the GPU (GroomStrandVertex::Coords.y):
        //
        //   bits  0..7   tau, 255 steps
        //   bits  8..15  far tau (a pose bake's), 255 steps
        //   bits 16..22  far tau to the body (a rest bake's), 127 steps
        //   bits 23..30  64 + the resolve length's code (1..127)
        //   bit  31      0
        //
        // THE RESOLVE LENGTH SITS IN THE FLOAT'S EXPONENT, AND THAT IS WHY IT
        // HAS SEVEN BITS. A lane is read back by bit pattern, but a vertex
        // pipeline may flush a denormal to zero and a NaN has no bits a driver
        // must keep (GroomCoat.h's PackGroomCoatTint met both). An exponent of
        // 65..191 is always a normal number, so every cooked code survives,
        // and that leaves 31 of the 32 bits. Zero, the float 0.0, is NOT
        // COOKED: a zeroed lane is the fallback, and so is any exponent of 64
        // or less.
        //
        // A TAU is stored as 1 - exp(-tau): what the shader makes of it is a
        // transmittance, and this spends the codes evenly on that rather than
        // on depths past which nothing is left. The last code is kMaxTau,
        // where exp(-(1 - e^-4) tau) is 0.4% of the sky.
        //
        // THE RESOLVE LENGTH is logarithmic, twelve codes an octave from 1 mm:
        // code 127 is 1.4 m. It is rounded UP to its code, so a decoded length
        // is never under the cooked one (at most 6% over) and the gate it sets
        // never opens early.
        inline constexpr f32 kMaxTau = 5.5f;
        inline constexpr f32 kMinResolveLength = 1.0e-3f;
        inline constexpr f32 kResolveCodesPerOctave = 12.0f;
        inline constexpr u32 kResolveCodeMax = 127;
        inline constexpr u32 kFarToBodyCodeMax = 127;
        inline constexpr u32 kLaneExponentBias = 64;

        /// The kappa the visibility weights are taken at: the engine's default
        /// (GroomCoatShadowComponent::m_Kappa). Tau itself is geometric and the
        /// shader applies the coat's own kappa to it.
        inline constexpr f32 kReferenceKappa = 4.0f;

        /// `steps` is the code's full scale: 255 for a byte, 127 for the seven
        /// bits of the far tau to the body.
        [[nodiscard]] u8 EncodeTau(f32 tau, u32 steps = 255) noexcept;
        [[nodiscard]] f32 DecodeTau(u8 code, u32 steps = 255) noexcept;
        /// 1..127; never 0, which is the "not cooked" mark.
        [[nodiscard]] u8 EncodeResolveLength(f32 length) noexcept;
        /// 0 for code 0.
        [[nodiscard]] f32 DecodeResolveLength(u8 code) noexcept;

        using Code = u32;
        /// What a code takes in a cooked file.
        inline constexpr sizet kCodeBytes = sizeof(Code);

        [[nodiscard]] Code Pack(f32 tau, f32 resolveLength, f32 farTau = 0.0f, f32 farTauToBody = 0.0f) noexcept;
        [[nodiscard]] constexpr u32 ResolveCode(Code packed) noexcept
        {
            const u32 exponent = (packed >> 23u) & 0xFFu;
            return exponent > kLaneExponentBias ? exponent - kLaneExponentBias : 0u;
        }
        [[nodiscard]] constexpr bool IsCooked(Code packed) noexcept
        {
            return (packed >> 31u) == 0u && ResolveCode(packed) >= 1u && ResolveCode(packed) <= kResolveCodeMax;
        }
        /// True for zero and for every cooked code: nothing else is one.
        [[nodiscard]] constexpr bool IsCode(Code packed) noexcept
        {
            return packed == 0u || IsCooked(packed);
        }
        [[nodiscard]] f32 Tau(Code packed) noexcept;
        [[nodiscard]] f32 ResolveLength(Code packed) noexcept;
        [[nodiscard]] f32 FarTau(Code packed) noexcept;
        [[nodiscard]] f32 FarTauToBody(Code packed) noexcept;

        /// The value GroomStrandVertex::Coords.y carries: the code's own bits.
        /// A cooked code is a normal float, and zero is zero. The vertex stage
        /// reads the bits back (oloGroomAmbientDepthUnpack); no arithmetic is
        /// ever done on it as a float.
        [[nodiscard]] constexpr f32 ToVertexLane(Code packed) noexcept
        {
            return std::bit_cast<f32>(packed);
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
            /// The far sides' transmittances, at the sample's own weight, and
            /// unweighted for the mean no sample sees.
            f64 SumFarT = 0.0;
            f64 SumFar = 0.0;
            f64 SumFarToBodyT = 0.0;
            f64 SumFarToBody = 0.0;
            u32 Count = 0;

            /// `resolveLength` and the far taus ride along at the same weight (a
            /// card's are its members' means); pass 0 where there is none.
            void Add(f64 tau, f64 resolveLength = 0.0, f64 farTau = 0.0, f64 farTauToBody = 0.0) noexcept;
            /// The same, for a sample whose transmittances are already known:
            /// a direction the body stops as well as the coat. A sample with
            /// no far side passes 1, the open sky.
            void AddTransmittance(f64 transmittance, f64 resolveLength = 0.0, f64 farTransmittance = 1.0,
                                  f64 farToBodyTransmittance = 1.0) noexcept;
            [[nodiscard]] f32 Tau() const noexcept;
            [[nodiscard]] f32 ResolveLength() const noexcept;
            [[nodiscard]] f32 FarTau() const noexcept;
            [[nodiscard]] f32 FarTauToBody() const noexcept;
        };

        // ── The cook ────────────────────────────────────────────────────────

        struct BakeSettings
        {
            /// The reference volume (groom-card-coverage.md rule 8).
            u32 Resolution = 128;
            f32 StepVoxels = 0.5f;
            /// Directions around each strand point, evenly spread over the turn.
            /// An even count: each direction's far side is the one opposite it.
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
            f64 MeanFarTau = 0.0;
            f64 MeanFarTauToBody = 0.0;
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
        [[nodiscard]] bool Bake(const GroomAsset& groom, const BakeSettings& settings, TArray<Code>& outCodes,
                                std::string& outReason, BakeStats* outStats = nullptr);

        /// A curve's cooked depths and resolve length at parameter `t` in
        /// [0, 1] over control-point index (the parameter GroomLodBuilder's
        /// SampleCurve and the strand vertex use), decoded and interpolated.
        struct Sample
        {
            f32 Tau = 0.0f;
            f32 ResolveLength = 0.0f;
            f32 FarTau = 0.0f;
            f32 FarTauToBody = 0.0f;
        };
        [[nodiscard]] Sample SampleCurve(std::span<const Code> curveCodes, f32 t) noexcept;

        /// True when `codes` is a whole cooked array: `pointCount` entries,
        /// every one a cooked code. An empty array is not cooked and not
        /// corrupt; the callers that accept one test for it first.
        [[nodiscard]] bool ValidateCodes(std::span<const Code> codes, u64 pointCount, std::string& outReason);
    } // namespace GroomAmbientDepth
} // namespace OloEngine
