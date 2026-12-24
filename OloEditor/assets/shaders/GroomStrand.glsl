//--------------------------
// - OloEngine -
// Groom strand visibility (issue #1246)
//
// Expands a cooked groom's curve segments into screen-facing ribbons with a
// one-pixel minimum width and a compensating alpha, then resolves that alpha
// either with a hard cutoff (OpaqueRibbon) or with a hashed stochastic test
// (StochasticAlpha). Which of the two runs is decided on the CPU by
// SelectGroomComposition and arrives as u_GroomMode; the shader never selects.
//
// FIBRE SCATTERING (#1247) IS OPT-IN, AND ITS ABSENCE IS #1246's PICTURE.
// With u_GroomFibreModes.x == 0 this shader is exactly the visibility pass it
// was: a neutral albedo modulated by a geometric root-to-tip ramp, so every
// coverage measurement #1246 made is still a measurement of coverage alone and
// every capture it committed still means what it meant. With the fibre
// material present the same fragment is lit by the scene's lights and its
// environment through the BCSDF in include/GroomFibreCommon.glsl.
//
// A STRAND HAS NO SURFACE NORMAL, so none of this is the usual surface
// shading. The model takes the strand TANGENT and the two directions, and
// depends on their azimuth DIFFERENCE about that tangent — which is what lets
// it run on a screen-facing ribbon, a shape with no meaningful binormal to
// give it. v_ViewNormal below is still written for SSAO, and is still not what
// the lighting uses.
// --------------------------

#type vertex
#version 450 core

#include "include/GroomStrandCommon.glsl"
#include "include/GroomQuat.glsl"
#include "include/GroomStrandDeform.glsl"
#include "include/GroomAmbientDepth.glsl"

// The depth prepass (#1533 E1) draws every coat twice with this program and
// shades the second draw at depth EQUAL, so the two draws must put each vertex
// at the same depth to the bit. One program with the same inputs already does
// on every driver seen; this makes it the language's promise, not the driver's.
invariant gl_Position;

#ifdef OLO_VULKAN
// ADR 0011 §5: the Vulkan backend declares no vertex input state at all, so
// every attribute is pulled from the engine-wide vertex SSBO by index. The
// float stride below must match GroomStrandVertex in
// OloEngine/Groom/GroomStrandMesh.h — 16 floats, 64 bytes. It was 12 until
// #1249 added the previous-frame centreline; GroomStrandMeshTest pins the C++
// size and this stride is the other half of that contract.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
	float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;   // this vertex's centreline point, object space
layout(location = 1) in vec3 a_Other;      // this point plus the segment delta (P1-P0), object space
layout(location = 2) in float a_Side;      // -1 or +1: which edge of the ribbon
layout(location = 3) in float a_Radius;    // object-space RADIUS here (the cooked width is a diameter)
layout(location = 4) in vec2 a_Coords;     // x = root-to-tip parameter, y = the point's cooked ambient depth code (#1815)
layout(location = 5) in float a_SegmentId;   // uintBitsToFloat of the stochastic-hash segment identity
layout(location = 6) in float a_Tint;       // packed coat tint, see oloGroomUnpackTint
layout(location = 7) in vec3 a_PrevPosition; // this centreline point as it was LAST frame, object space
layout(location = 8) in float a_CoverageGrowth; // a card's summed over covered width, 1 on strands (#1558)
#endif

// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// ONE block, on the shared PASS-LOCAL slot, declared IDENTICALLY in both
// stages.
//
// Two things are load-bearing here and both were learned the hard way:
//
//   * IDENTICAL MEMBER NAMES ACROSS STAGES. A uniform block of the same name
//     in two stages of one program must match field for field. Renaming the
//     fields one stage does not read to the underscore-prefixed "deliberately
//     unused" form fails the LINK with "struct fields mismatch between shaders
//     for uniform" — and compiling the stages separately with glslc cannot see
//     it, because it is a cross-stage interface rule that only linking checks.
//
//   * IT IS NOT UBO_MODEL. A UniformBuffer claims its binding point at
//     CONSTRUCTION and nothing rebinds it afterwards, so sharing binding 3 with
//     the engine's per-draw model UBO means whichever was constructed last owns
//     the slot: the strand pass read the scene's matrices, and every later pass
//     would have read the strand pass's. UBO_USER_0 is the slot whose contract
//     is that its occupant rebinds and refills it, which is exactly this.
layout(std140, binding = 7) uniform GroomStrandParams {
	mat4 u_GroomModel;
	mat4 u_GroomPrevModel;
	vec4 u_GroomColor;       // rgb = neutral albedo, a unused
	ivec4 u_GroomIDs;        // x = EntityID, y = bound body ID (-1 absent)
    vec4 u_GroomViewport;    // xy = width/height in pixels, z = card coverage growth blend, w = strand width cap
	vec4 u_GroomRampWidth;   // x = ramp floor, y = width scale, z = object scale, w = alpha cutoff
	ivec4 u_GroomModeFrame;  // x = composition mode, y = frame index, z = stochastic seed, w = depth prepass
	// Fibre scattering (#1247). The DERIVED GroomFibreParams, mirrored lane for
	// lane from UBOStructures::GroomStrandParamsUBO — see that struct for why
	// they are derived on the CPU rather than here.
	vec4 u_GroomFibreSigmaEta; // rgb = sigma_a, w = eta
	vec4 u_GroomFibreLobe;     // x = V[0], y = azimuthal scale, z = intensity, w = IBL intensity
	vec4 u_GroomFibreSinAlpha; // xyz = sin(2^k alpha)
	vec4 u_GroomFibreCosAlpha; // xyz = cos(2^k alpha)
	ivec4 u_GroomFibreModes;   // x = lit, y = h-quadrature order, z = debug mode, w = diagnostic substitutions
	// Coat self-shadowing (#1248). Mirrored lane for lane from
	// UBOStructures::GroomStrandParamsUBO. These go up INACTIVE
	// (u_GroomCoatModes.x == 0) and only a draw with a built, bound volume
	// turns them on, so every way the bake can fail leaves this shader on the
	// unshadowed branch by construction.
	mat4 u_GroomCoatWorldToObject; // RIGID world -> groom object space
	vec4 u_GroomCoatBoundsMin;     // xyz = volume min (object space), w = kappa
	vec4 u_GroomCoatInvExtent;     // xyz = 1/(max-min), w = march step in world metres
	// x = effective CoatShadowMode; y = receives the scene shadow (#1323);
	// z = the object box above is valid for the scene-shadow receiver offset
	// (set for a CASTER, volume or not); w = a bitfield (#1533, only a
	// GPU-deformed draw sets it): 1 the volume is the coat AT REST and is
	// marched from v_CoatRestPos along the direction v_CoatRestFrame turns back,
	// 2 it also holds the BODY (OLO_GROOM_COAT_HOLDS_BODY).
	ivec4 u_GroomCoatModes;
	// GPU strand deformation (#1427). Mirrored lane for lane from
	// UBOStructures::GroomStrandParamsUBO; include/GroomStrandDeform.glsl reads
	// them. Mode 0 (the default every unbound groom draws with) means the
	// stream is final and neither lane is read.
	ivec4 u_GroomDeformModes;      // x = mode, y = simulated, z = roots, w = guide slots
	ivec4 u_GroomDeformBases;      // x = root base, y = slot base, z = displacement base, w = displacements

	// Dual scattering (#1533): what the coat's other fibres pass on. The .w
	// density factors are ZERO unless this draw has a built, bound coat
	// volume, so a coat without one shades exactly as #1247/#1248 did.
	vec4 u_GroomFibreForwardScatter; // rgb = a_f, w = d_f
	vec4 u_GroomFibreBackScatter;    // rgb = A_b, w = d_b
	vec4 u_GroomFibreBackLobe;       // x = shift, y = width (radians of theta_h), zw unused

	// The per-strand pigment (#1558): mirrored lane for lane from
	// UBOStructures::GroomStrandParamsUBO. .w is 0 unless the coat's pigment
	// mode is BaseColorPerStrand, and then neither is read.
	vec4 u_GroomFibrePigment;         // rgb = the base colour each strand's tint multiplies, w = 1 per strand
	vec4 u_GroomFibrePigmentTable[8]; // sigma_a at 32 albedos, 2^-10 to 1 (GroomFibreParams::PigmentTable)
    vec4 u_GroomSoftIntersection; // world distance, protected root, water available, reserved
	// The scene's ambient ladder (#1618), DeferredLightingPass::AmbientLadderControls:
	// x = the IBL rung is available, y = the probe rung (DDGI / baked SH) is on, zw unused.
	vec4 u_GroomAmbient;
	// Wetness (#1615). u_GroomWetState: x = rain, y = the soaked line in metres
	// above the coat's origin, z = the band either side of it, w = 1 when any
	// of the coat is wet -- 0 leaves the strand exactly as it was.
	// u_GroomWetResponse: x = absorption, y = longitudinal and z = azimuthal
	// roughness scale at full wetness. u_GroomWetHeight.xyz: the world-up row
	// of the coat's transform, so an object-space point p stands dot(p, xyz)
	// metres above the coat's origin.
	vec4 u_GroomWetState;
	vec4 u_GroomWetResponse;
	vec4 u_GroomWetHeight;
	// The LOD cross-fade mask (#1612): x = the incoming tier's share t, y = the
	// role (0 none, 1 incoming, 2 outgoing). See oloGroomCrossFadeKeeps.
	vec4 u_GroomCrossFade;
};

layout(location = 0) out vec2 v_Coords;
layout(location = 1) out float v_Alpha;
layout(location = 2) flat out uint v_SegmentId;
layout(location = 3) out vec4 v_ClipCurr;
layout(location = 4) out vec4 v_ClipPrev;
layout(location = 5) out vec3 v_ViewNormal;
// Fibre scattering (#1247). All three are in the RENDER-RELATIVE world space
// u_ViewProjection and the light UBO already live in (issue #429), so nothing
// downstream has to shift anything back.
layout(location = 6) out vec3 v_WorldPos;
layout(location = 7) out vec3 v_WorldTangent;
// Surface -> eye, UNNORMALISED so it interpolates correctly across the ribbon.
layout(location = 8) out vec3 v_WorldView;
// The coat tint (#1251), UNPACKED HERE, per vertex. Not flat since #1533: the
// strand runs from its root tint to its tip tint, the P0 and P1 corners carry
// the two ends of each segment, and the rasterizer interpolates the COLOUR along
// the ribbon. Only the unpacked value may interpolate — the packed lane is a bit
// pattern, and arithmetic on it would be noise.
layout(location = 9) out vec3 v_CoatTint;
// A coat BAKED AT REST (#1533): this point where it rests, in groom object
// space, and the turn its root has made since the bind, as the quaternion that
// takes a direction on the posed coat back to the rest coat. On any other draw
// the posed point and the identity, which the fragment stage never reads.
layout(location = 10) out vec3 v_CoatRestPos;
layout(location = 11) flat out vec4 v_CoatRestFrame;
// The ribbon's half-width in world metres: the radius of the tube it stands
// for, which the coat-shadow march starts outside of (see oloGroomCoatTauAndBody).
layout(location = 12) out float v_TubeRadius;
// The coat's wetness at this point (#1615), from its height above the coat's
// origin against the soaked line: legs get wet before the back.
layout(location = 13) out float v_Wetness;
// The lock's own radius in world metres, before the pixel-coverage widenings
// (#1558) that v_TubeRadius carries: what the ambient march measures a card's
// lock by (oloGroomLockHalfTransmittance, #1625).
layout(location = 14) out float v_LockRadius;
// The point's COOKED ambient depth (#1815, #1898), unpacked here per vertex: x
// the optical depth between it and the open sky, y the march step past which
// the coat volume no longer resolves the coat around it, z the optical depth
// of the coat behind it; zero where the groom cooked none. Only the unpacked
// three may interpolate: the lane is a code.
layout(location = 15) out vec3 v_AmbientDepth;

// The width bands of summed width `summed` cover when spread over a region
// `span` wide (their extent plus one pixel), each drawn at alpha width/pixel
// and composited as independent layers: span (1 - exp(-summed / span)) (#1558).
float oloGroomOverlapCoverage(float summed, float span)
{
	return span * (1.0 - exp(-summed / max(span, 1.0e-9)));
}

// How much wider a card covers at a pixel one unit wide than it was cooked at a
// footprint `phi` units wide, given its cooked width and its members' summed
// width in the same units: (E + 1)(1 - exp(-S / (E + 1))) over the cooked
// width, where the extent E >= 0 is the one that reproduces the cooked width at
// phi. A cooked width under the compact (E = 0) curve -- the cook's directional
// average can land there -- scales that curve instead. Clamped to [1, S / C0].
float oloGroomCardCoverageWiden(float cooked, float summed, float phi)
{
	float compact = oloGroomOverlapCoverage(summed, phi);
	float now;
	if (cooked <= compact)
	{
		now = oloGroomOverlapCoverage(summed, 1.0) * (cooked / max(compact, 1.0e-9));
	}
	else
	{
		// Solve span (1 - exp(-S / span)) = C0 for span = E + phi, which rises
		// from `compact` at span = phi toward S: bisection in log span.
		float lo = log(phi);
		float hi = log(max(phi, summed * summed / max(2.0 * (summed - cooked), 1.0e-9)) * 4.0);
		for (int i = 0; i < 24; ++i)
		{
			float mid = 0.5 * (lo + hi);
			if (oloGroomOverlapCoverage(summed, exp(mid)) < cooked)
			{
				lo = mid;
			}
			else
			{
				hi = mid;
			}
		}
		float extent = max(exp(0.5 * (lo + hi)) - phi, 0.0);
		now = oloGroomOverlapCoverage(summed, extent + 1.0);
	}
	return clamp(now / max(cooked, 1.0e-9), 1.0, summed / max(cooked, 1.0e-9));
}

// How much wider a thinned strand is drawn than it was built (#1558): built
// `drawn` pixels wide, its own width times min(standsFor, cap). Thinner than a
// pixel, the standsFor strands it replaces, each drawn at alpha its own width,
// cover 1 - (1 - own)^standsFor of a pixel -- never more than one, so the cap
// does not apply. Wider, the build's capped widening holds, continued from one
// pixel. The CPU twin is GroomStrandStrideWiden.
float oloGroomStrandStrideWiden(float drawn, float standsFor, float cap)
{
	float applied = clamp(standsFor, 1.0, max(cap, 1.0));
	float own = drawn / applied;
	float covered = 1.0 - pow(1.0 - min(own, 1.0), standsFor) + max(own - 1.0, 0.0) * applied;
	return covered / max(drawn, 1.0e-9);
}

void main()
{
#ifdef OLO_PULLED_VERTEX
	int base = gl_VertexIndex * 16;
	vec3 a_Position = vec3(b_Vertices.v[base + 0], b_Vertices.v[base + 1], b_Vertices.v[base + 2]);
	vec3 a_Other = vec3(b_Vertices.v[base + 3], b_Vertices.v[base + 4], b_Vertices.v[base + 5]);
	float a_Side = b_Vertices.v[base + 6];
	float a_Radius = b_Vertices.v[base + 7];
	vec2 a_Coords = vec2(b_Vertices.v[base + 8], b_Vertices.v[base + 9]);
	float a_SegmentId = b_Vertices.v[base + 10];
	float a_Tint = b_Vertices.v[base + 11];
	vec3 a_PrevPosition = vec3(b_Vertices.v[base + 12], b_Vertices.v[base + 13], b_Vertices.v[base + 14]);
	float a_CoverageGrowth = b_Vertices.v[base + 15];
#endif

	// The three object-space points everything below is built from. On a
	// final stream (mode 0: every unbound groom, and the CPU-deformed
	// reference path) they are the attributes, unchanged.
	vec3 position = a_Position;
	vec3 other = a_Other;
	vec3 prevPosition = a_PrevPosition;
	vec3 coatRestPos = a_Position;
	vec4 coatRestFrame = vec4(0.0, 0.0, 0.0, 1.0);
	if (u_GroomDeformModes.x == 1)
	{
		// A BOUND coat, deformed here (#1427). The stream holds this corner's
		// endpoint and the segment's other endpoint in the root's bind frame,
		// and the lanes that are last frame's centreline on a final stream
		// hold x = root slot, y = the other endpoint's parameter, z = 1 at P1.
		// See GroomStrandVertex in GroomStrandMesh.h.
		//
		// Both endpoints are deformed, so `other` is re-derived exactly the
		// way BuildGroomStrandMesh writes it: this point plus the segment's
		// P1 - P0, the same for all four corners, so the quad is not a bowtie.
		OloGroomDeformLayout deform = oloGroomDeformLayout(u_GroomDeformModes, u_GroomDeformBases);
		uint root = uint(a_PrevPosition.x + 0.5);
		float tSelf = a_Coords.x;
		float tOther = a_PrevPosition.y;
		bool atP1 = a_PrevPosition.z > 0.5;
		vec3 self = oloGroomDeformPoint(deform, root, a_Position, tSelf, false);
		vec3 otherEnd = oloGroomDeformPoint(deform, root, a_Other, tOther, false);
		vec3 segmentDelta = atP1 ? (self - otherEnd) : (otherEnd - self);
		position = self;
		other = self + segmentDelta;
		// Last frame's centreline point comes from last frame's root transform
		// and last frame's guide displacements — never from this frame's
		// position — so the velocity is the strand's own motion.
		//
		// THE DEPTH PREPASS (u_GroomModeFrame.w, #1533 E1) needs only the
		// position: it writes depth and nothing else, so it skips last frame's
		// deformation and the rest lookup below. Neither feeds gl_Position, so
		// the two draws still meet at depth EQUAL.
		bool depthOnly = u_GroomModeFrame.w != 0;
		prevPosition = depthOnly ? position : oloGroomDeformPoint(deform, root, a_Position, tSelf, true);

		// Where this point RESTS, and the turn since the bind (#1533): a coat
		// baked at rest is looked up there, in the direction the root has
		// turned back. Local to the root, so rigid with it -- exact for all the
		// body carries, and the simulation's displacement is not in it: a
		// swinging lock is shadowed by the neighbours it was groomed among.
		if (!depthOnly && (u_GroomCoatModes.w & 1) != 0) // the coat is baked at rest
		{
			vec3 bindOrigin;
			vec4 bindRotation;
			oloGroomDeformBindFrame(deform, root, bindOrigin, bindRotation);
			coatRestPos = bindOrigin + oloGroomQuatRotate(bindRotation, a_Position);
			coatRestFrame =
			    oloGroomQuatMul(bindRotation, oloGroomQuatConjugate(oloGroomDeformRootRotation(deform, root)));
		}
	}

	vec4 worldCurr = u_GroomModel * vec4(position, 1.0);
	vec4 worldOther = u_GroomModel * vec4(other, 1.0);
	vec4 clipCurr = u_ViewProjection * worldCurr;
	vec4 clipOther = u_ViewProjection * worldOther;

	// A vertex at or behind the eye has no screen position, so the whole
	// ribbon is collapsed rather than projected through a near-zero w — which
	// would throw a strand across the frame. The CPU model drops the same
	// segments (ProjectionStats::SegmentsDroppedBehindCamera), so the two stay
	// comparable at the frame edges where this bites.
	if (clipCurr.w <= 1e-6 || clipOther.w <= 1e-6)
	{
		gl_Position = vec4(0.0, 0.0, 2.0, 1.0); // beyond the far plane: clipped away
		v_Coords = vec2(0.0);
		v_Alpha = 0.0;
		v_SegmentId = 0u;
		v_ClipCurr = vec4(0.0, 0.0, 0.0, 1.0);
		v_ClipPrev = vec4(0.0, 0.0, 0.0, 1.0);
		v_ViewNormal = vec3(0.0, 0.0, 1.0);
		v_WorldPos = vec3(0.0);
		v_WorldTangent = vec3(1.0, 0.0, 0.0);
		v_WorldView = vec3(0.0, 0.0, 1.0);
		v_CoatTint = vec3(1.0);
		v_CoatRestPos = vec3(0.0);
		v_CoatRestFrame = vec4(0.0, 0.0, 0.0, 1.0);
		v_TubeRadius = 0.0;
		v_Wetness = 0.0;
		v_LockRadius = 0.0;
		v_AmbientDepth = vec3(0.0);
		return;
	}

	vec2 viewport = max(u_GroomViewport.xy, vec2(1.0));
	vec2 screenCurr = (clipCurr.xy / clipCurr.w * 0.5 + 0.5) * viewport;
	vec2 screenOther = (clipOther.xy / clipOther.w * 0.5 + 0.5) * viewport;

	vec2 delta = screenOther - screenCurr;
	float deltaLength = length(delta);
	// A segment whose two ends land on the same pixel still has a direction to
	// widen along; +X is as good as any and keeps the quad non-degenerate.
	vec2 tangent = deltaLength > 1e-5 ? delta / deltaLength : vec2(1.0, 0.0);
	vec2 normal = vec2(-tangent.y, tangent.x);

	float radiusWorld = a_Radius * u_GroomRampWidth.y * u_GroomRampWidth.z;
	v_LockRadius = radiusWorld;
	float halfWidthPixels = radiusWorld * oloGroomPixelsPerUnitAtUnitW(u_Projection, viewport.y) / clipCurr.w;
	// A CARD FOLLOWS ITS MEMBERS' COVERAGE AS THE COAT SHRINKS (#1558). Bands
	// of summed width S spread over an extent E, each drawn a pixel f wide at
	// alpha w/f, cover about (E + f)(1 - exp(-S / (E + f))): the union of the
	// spread lock while a pixel is smaller than it, one pixel's Poisson
	// coverage once the pixel outgrows it, S in the limit. The cooked width C0
	// is that at the cook's footprint, which fixes E; the card is then widened
	// to the same curve at this pixel, capped at S. In this pixel's units:
	// S = growth * C0, and the cook's footprint is phi = pixelSize /
	// SourcePixelSize of one pixel now (u_GroomViewport.z = 1 - phi; 0 nearer
	// than the cook and on strands). Without E a lock a centimetre across grew
	// as if all its strands shared one pixel, several times what a spread lock
	// gains (GroomLodCook.AWidenedCardCoversWhatItsMembersCoverFartherAway).
	float blend = clamp(u_GroomViewport.z, 0.0, 1.0);
	float growth = max(a_CoverageGrowth, 1.0);
	if (blend > 0.0 && growth > 1.0)
	{
		float phi = max(1.0 - blend, 1.0e-3);
		float cooked = 2.0 * halfWidthPixels;
		float summed = growth * cooked;
		float widen = oloGroomCardCoverageWiden(cooked, summed, phi);
		radiusWorld *= widen;
		halfWidthPixels *= widen;
	}
	// A THINNED STRAND CARRIES ITS STRIDE'S COVERAGE (#1558). On the strand
	// tier the pass hands the width cap in u_GroomViewport.w (0 elsewhere), and
	// a_CoverageGrowth is how many strands a kept one stands for; the build
	// widened it by that many, capped: their summed width. Thinner than a
	// pixel, that many strands each drawn at alpha its own width cover
	// 1 - (1 - a)^k of it, so the full stride over-covered (the adult dog's
	// strand tier 4.5% over every strand at stride 26) and the cap of 8
	// under-covered (7% under).
	float strandCap = u_GroomViewport.w;
	if (strandCap > 0.0 && growth > 1.0)
	{
		float widen = oloGroomStrandStrideWiden(2.0 * halfWidthPixels, growth, strandCap);
		radiusWorld *= widen;
		halfWidthPixels *= widen;
	}
	float rasterHalfWidth = oloGroomRasterHalfWidth(halfWidthPixels);

	vec2 offsetPixels = normal * (rasterHalfWidth * a_Side);
	// Back to clip space through the same mapping the screen position came
	// from, so the widening is exact rather than approximately a pixel.
	vec2 offsetNdc = offsetPixels / viewport * 2.0;

	gl_Position = clipCurr;
	gl_Position.xy += offsetNdc * clipCurr.w;

	// THE FIBRE'S FRONT SURFACE, NOT ITS AXIS (#1428). The ribbon stands for a
	// cylinder, and what the camera sees of a cylinder is its near side, one
	// radius closer than the axis. Only the DEPTH moves -- the screen position
	// and the velocity stay the axis's. A card's radius is its cluster's
	// covered half-width, centimetres: drawn at its axis, the body hid the
	// card's fringe wherever the skin curves towards the camera, and the long
	// coat's card tier lost 9% of its coverage over the animal to it. A
	// strand's radius is a fraction of a millimetre, which is still enough to
	// lift its root out of a depth tie with the skin it grows from (the strand
	// tier gained 2% there).
	//
	// The eye, recovered from the VIEW MATRIX rather than read from the camera
	// block's position lane. The view matrix is rigid, so its inverse
	// translation is exact — and, decisively, it is in whatever space u_View is
	// in. u_ViewProjection is uploaded RENDER-RELATIVE (issue #429), so this
	// eye is render-relative too, automatically and without this shader having
	// to know the origin or trust a second lane to have been shifted the same
	// way.
	vec3 eyeWorld = -(transpose(mat3(u_View)) * u_View[3].xyz);
	vec3 axisToEye = eyeWorld - worldCurr.xyz;
	float eyeDistance = length(axisToEye);
	if (eyeDistance > 2.0 * radiusWorld)
	{
		vec4 clipFront = u_ViewProjection * vec4(worldCurr.xyz + (axisToEye * (radiusWorld / eyeDistance)), 1.0);
		// Only while the front surface is still in front of the near plane: a
		// fibre whose axis is just inside it keeps the axis's depth rather
		// than being clipped away. u_ViewProjection is the rasterizer flavour,
		// so NDC depth starts at 0 on Vulkan and at -1 on OpenGL.
#ifdef OLO_VULKAN
		const float nearDepth = 0.0;
#else
		const float nearDepth = -1.0;
#endif
		float frontDepth = clipFront.w > 1e-6 ? clipFront.z / clipFront.w : nearDepth;
		if (frontDepth > nearDepth)
		{
			gl_Position.z = frontDepth * gl_Position.w;
		}
	}

	// x alone: y is the cooked ambient depth's code, which v_AmbientDepth
	// carries decoded.
	v_Coords = vec2(a_Coords.x, 0.0);
	v_AmbientDepth = oloGroomAmbientDepthUnpack(a_Coords.y);
	v_Alpha = oloGroomWidenedAlpha(halfWidthPixels);
	v_SegmentId = floatBitsToUint(a_SegmentId);

	// Velocity is per-vertex in CLIP space and interpolated, exactly as the
	// opaque geometry shaders do it. The widening offset is deliberately NOT
	// applied to these: a strand's motion is its centreline's motion, and
	// carrying a width-dependent offset into the velocity would make a
	// resolution change read as movement.
	//
	// a_PrevPosition, NOT a_Position (issue #1249). A groom bound to a body
	// deforms PER STRAND, so last frame's position of this point is not
	// recoverable from u_GroomPrevModel however the matrix is composed — the
	// body's pose moved, the groom's transform did not. An unbound groom writes
	// a_PrevPosition == a_Position, so this line reduces exactly to what it was
	// before the binding existed.
	v_ClipCurr = clipCurr;
	v_ClipPrev = u_PrevViewProjection * (u_GroomPrevModel * vec4(prevPosition, 1.0));

	// A curve has no surface normal. The ribbon's is the best available
	// answer for an SSAO consumer: perpendicular to the strand and facing the
	// eye. Written rather than left undefined, because attachment 2 is SSAO's
	// input and an unwritten MRT output is garbage, not zero.
	vec3 segmentView = mat3(u_View) * (mat3(u_GroomModel) * (other - position));
	// A zero-length segment (two coincident control points) is legal in a
	// cooked groom, so the degenerate case picks an axis instead of
	// normalising a zero vector into NaNs that would poison SSAO.
	vec3 viewTangent = length(segmentView) > 1e-8 ? normalize(segmentView) : vec3(1.0, 0.0, 0.0);
	vec3 toEye = vec3(0.0, 0.0, 1.0);
	vec3 bitangent = cross(viewTangent, toEye);
	v_ViewNormal = length(bitangent) > 1e-8 ? normalize(cross(bitangent, viewTangent)) : toEye;

	// The WORLD strand tangent — the fibre model's one geometric input, and a
	// different thing from v_ViewNormal above, which exists for SSAO and is a
	// fabrication (a curve has no normal). Same degenerate guard: two
	// coincident control points are legal in a cooked groom, and normalising a
	// zero vector would put a NaN into every lobe.
	vec3 segmentWorld = mat3(u_GroomModel) * (other - position);
	v_WorldTangent = length(segmentWorld) > 1e-8 ? normalize(segmentWorld) : vec3(1.0, 0.0, 0.0);

	v_WorldPos = worldCurr.xyz;
	v_WorldView = axisToEye;
	v_CoatTint = oloGroomUnpackTint(a_Tint);
	v_CoatRestPos = coatRestPos;
	v_CoatRestFrame = coatRestFrame;
	v_TubeRadius = radiusWorld;
	// THE WETNESS HERE (#1615), per vertex, from the point as drawn: object
	// space, so a bound coat's deformed point -- the leg the body lifted -- is
	// measured where it is now, as a height above the coat's origin in the
	// metres the scene measured the water line in (GroomWetnessAt is the twin).
	v_Wetness = u_GroomWetState.w > 0.5 ? oloGroomWetness(dot(position, u_GroomWetHeight.xyz), u_GroomWetState.x,
	                                                      u_GroomWetState.y, u_GroomWetState.z)
	                                    : 0.0;
}

#type fragment
#version 450 core

#include "include/GroomStrandCommon.glsl"
#include "include/GroomFibreCommon.glsl"
#include "include/GroomCoatShadowCommon.glsl"
#include "include/GroomAmbientDepth.glsl"
#include "include/GroomQuat.glsl"
#include "include/SurfaceCoverageMark.glsl"
#include "include/GroomSoftIntersection.glsl"
#include "include/GroomWetness.glsl"

#include "include/BindlessHeap.glsl"

#ifdef OLO_BINDLESS
#define u_GroomSceneDepth OLO_HEAP_TEX_2D(19)
#define u_GroomSceneEntity OLO_HEAP_TEX_2D_INT(12)
#define u_GroomWaterSurfaceDepth OLO_HEAP_TEX_2D(32)
#else
layout(binding = 19) uniform sampler2D u_GroomSceneDepth;
layout(binding = 12) uniform isampler2D u_GroomSceneEntity;
layout(binding = 32) uniform sampler2D u_GroomWaterSurfaceDepth;
#endif

// PBRCommon supplies LightData, MAX_LIGHTS and the light-type constants the
// block below is declared in terms of. It is included for the DECLARATIONS,
// not for its BRDF: a fibre is not a surface and none of the surface shading
// in there applies to a strand.
#include "include/PBRCommon.glsl"

// THE SCENE'S AMBIENT, CHOSEN AS THE BODY'S IS (#1618). The ladder's diffuse
// rung -- the probe volume (DDGI, or baked SH), then the sky's irradiance cube,
// then the flat fill -- is the average radiance the fibre's ambient response
// multiplies, so a coat in a shaded interior reads the bounce its body does
// rather than the open sky. Only the rung SELECTION is taken: the surface
// diffuse it would feed is a Lambertian term a fibre does not have, and the
// probes are sampled through include/GroomAmbient.glsl, which reads both of
// the fibre's directions in one pass for a fraction of the registers. The DDGI
// atlases are published once a frame with PublishTextureOffsetAndBind, which is
// why their slot-based declarations are legal on the bindless route.
#include "include/LightProbeSampling.glsl"
#define OLO_AMBIENT_LADDER_EXPLICIT_CONTROLS
#include "include/AmbientLadder.glsl"
#include "include/GroomAmbient.glsl"

// Multi-Light UBO (binding 5) — THE FULL BLOCK, matching PBR_MultiLight.glsl
// and Foliage_Instance.glsl. Declared in full rather than truncated to the
// header plus Light[0]: a truncated view reads the first light correctly and
// makes the other 255 unreachable, which is the shape of bug #1234 had to fix
// in the foliage shader.
//
// Nothing binds this buffer for us and nothing has to. A UniformBuffer claims
// its binding point at construction and Renderer3D::UploadMultiLightUBO
// refills it once a frame, on GL through glBindBufferBase and on Vulkan
// through the bind-state mirror VulkanBindingState keeps for exactly this
// reason. So the strand pass reads the same lights the lit scene did.
layout(std140, binding = 5) uniform MultiLightBuffer {
	int u_LightCount;
	int u_MaxLights;
	int u_ShadowCasterCount;
	int u_DirectionalLightCount;
	LightData u_Lights[MAX_LIGHTS];
};

// ── The scene's shadows, received (#1323, re-landed by #1523) ───────────────
//
// THE OTHER DIRECTION from #1248. The density volume below gives the coat its
// own internal occlusion — the groom's strands and nothing else — and a body
// casting onto its own coat is the shadow map's job. This block is that job:
// the same four shadow inputs, the same two directional techniques and the same
// helper functions the lit surface shaders use, so a coat in shade goes dark
// for exactly the reason the body beside it does.
//
// DECLARED IDENTICALLY TO PBR_MultiLight.glsl, down to the sampler kinds. The
// four units carry a specific sampler state and a specific typed null, and
// every site that stages a shadow-map offset has to agree about both or
// whichever pass ran last silently wins (issue #691). GroomRenderPass binds
// them through CommandDispatch::BindSceneShadowTextures for the same reason —
// one publisher, not a second copy.
#ifdef OLO_BINDLESS
#define u_ShadowMapCSM OLO_HEAP_TEX_2D_ARRAY_SHADOW(8)
#define u_ShadowAtlas OLO_HEAP_TEX_2D_ARRAY_SHADOW(13)
#define u_ShadowMapCSMRaw OLO_HEAP_TEX_2D_ARRAY(33)
#define u_ShadowAtlasRaw OLO_HEAP_TEX_2D_ARRAY(34)
#else
layout(binding = 8) uniform sampler2DArrayShadow u_ShadowMapCSM;  // TEX_SHADOW (CSM)
layout(binding = 13) uniform sampler2DArrayShadow u_ShadowAtlas;  // TEX_SHADOW_ATLAS
layout(binding = 33) uniform sampler2DArray u_ShadowMapCSMRaw;    // TEX_SHADOW_CSM_RAW
layout(binding = 34) uniform sampler2DArray u_ShadowAtlasRaw;     // TEX_SHADOW_ATLAS_RAW
#endif

layout(std140, binding = 6) uniform ShadowData {
	mat4 u_DirectionalLightSpaceMatrices[4];
	vec4 u_CascadePlaneDistances;
	vec4 u_ShadowParams;  // x = bias, y = normalBias, z = softness, w = maxShadowDistance
	mat4 u_AtlasEntryMatrices[48];
	vec4 u_AtlasEntryScaleOffset[48];
	int u_DirectionalShadowEnabled;
	int u_AtlasEntryCount;
	int u_ShadowMapResolution;
	int u_AtlasResolution;
	int u_CascadeDebugEnabled;
	int u_SoftShadowMode;
	float u_AtlasDepthBiasTexels;
	float u_ShadowNormalBiasTexels; // cascades' normal offset, in TEXELS of the cascade sampled (#2215)
};

// The Virtual Shadow Map's consumer half. The engine has TWO directional
// techniques and a caster family reaches a technique only if somebody wired it
// there — which is as true of the RECEIVING side as of the casting side, and
// nothing detects either gap. Including this is the receiving half of that
// wiring; ShadowRenderPass::RenderGroomVirtualShadowLevels is the casting half.
#include "include/VirtualShadowSampling.glsl"

// THE CLUSTER LIGHT LISTS (#1618), data only: the fibre walks a cluster's
// lights through its own model, not through the surface evaluators.
//
// AFTER VirtualShadowSampling.glsl, and that order is load-bearing: the
// engine's include processor inlines each file ONCE, textually, before the
// preprocessor runs, and ForwardPlusCommon.glsl includes VirtualShadowSampling
// inside #ifdef FPLUS_ATLAS_SHADOWS. Included first, the VSM file is spent in
// that dead block and the include above is skipped: the fragment stage fails
// to compile in the engine while glslc, a real preprocessor, passes it.
#define FPLUS_DATA_ONLY
#include "include/ForwardPlusCommon.glsl"

#ifdef OLO_BINDLESS
#define u_IrradianceMap OLO_HEAP_TEX_CUBE(10) // TEX_USER_0
#else
layout(binding = 10) uniform samplerCube u_IrradianceMap; // TEX_USER_0
#endif

// The camera block the vertex stage declares; GL links a program only if its
// stages agree on the block.
//
// No screen-space AO here (issue #1452): a strand is not in the forward
// depth-normal prepass, so the AO buffer holds the occlusion of the surface
// BEHIND it at every one of its pixels. The Deferred path's forward-lit groom
// takes none either.
#include "include/CameraCommon.glsl"

// The coat-shadow volume (#1248), TEX_GROOM_COAT_VOLUME. xyz = the voxel's mean
// fibre direction times its coherence, w = fibre areal density in 1/metre.
//
// ALWAYS DECLARED AND ALWAYS BOUND, even when no coat is shadowing: the pass
// binds a 1x1x1 zero volume otherwise, the way VolumetricFogPass binds a
// placeholder for its density volume. A dangling sampler is undefined
// behaviour, not a zero read, so the ROUTING (u_GroomCoatModes.x) decides
// whether the volume is sampled — never the binding.
#ifdef OLO_BINDLESS
#define u_GroomCoatVolume OLO_HEAP_TEX_3D(75) // TEX_GROOM_COAT_VOLUME
#else
layout(binding = 75) uniform sampler3D u_GroomCoatVolume; // TEX_GROOM_COAT_VOLUME
#endif

// The body the coat grows on (#1533), TEX_GROOM_COAT_BODY: the coat volume's
// grid and object space, RGBA8 -- A the body's occupancy, RGB the sky it
// leaves. Read only when u_GroomCoatModes.w says the volume holds a body, and
// bound like the coat volume, to a placeholder of no body and open sky,
// whenever it does not.
#ifdef OLO_BINDLESS
#define u_GroomCoatBody OLO_HEAP_TEX_3D(77) // TEX_GROOM_COAT_BODY
#else
layout(binding = 77) uniform sampler3D u_GroomCoatBody; // TEX_GROOM_COAT_BODY
#endif

layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
layout(location = 2) out vec2 o_ViewNormal;
layout(location = 3) out vec4 o_Velocity;
layout(location = 4) out vec4 o_SkinDiffuse;

layout(location = 0) in vec2 v_Coords;
layout(location = 1) in float v_Alpha;
layout(location = 2) flat in uint v_SegmentId;
layout(location = 3) in vec4 v_ClipCurr;
layout(location = 4) in vec4 v_ClipPrev;
layout(location = 5) in vec3 v_ViewNormal;
layout(location = 6) in vec3 v_WorldPos;
layout(location = 7) in vec3 v_WorldTangent;
layout(location = 8) in vec3 v_WorldView;
// Interpolated root-to-tip (#1533); the vertex stage declares it the same way.
layout(location = 9) in vec3 v_CoatTint;
layout(location = 10) in vec3 v_CoatRestPos;
layout(location = 11) flat in vec4 v_CoatRestFrame;
layout(location = 12) in float v_TubeRadius;
layout(location = 13) in float v_Wetness;
layout(location = 14) in float v_LockRadius;
layout(location = 15) in vec3 v_AmbientDepth;

// ONE block, on the shared PASS-LOCAL slot, declared IDENTICALLY in both
// stages.
//
// Two things are load-bearing here and both were learned the hard way:
//
//   * IDENTICAL MEMBER NAMES ACROSS STAGES. A uniform block of the same name
//     in two stages of one program must match field for field. Renaming the
//     fields one stage does not read to the underscore-prefixed "deliberately
//     unused" form fails the LINK with "struct fields mismatch between shaders
//     for uniform" — and compiling the stages separately with glslc cannot see
//     it, because it is a cross-stage interface rule that only linking checks.
//
//   * IT IS NOT UBO_MODEL. A UniformBuffer claims its binding point at
//     CONSTRUCTION and nothing rebinds it afterwards, so sharing binding 3 with
//     the engine's per-draw model UBO means whichever was constructed last owns
//     the slot: the strand pass read the scene's matrices, and every later pass
//     would have read the strand pass's. UBO_USER_0 is the slot whose contract
//     is that its occupant rebinds and refills it, which is exactly this.
layout(std140, binding = 7) uniform GroomStrandParams {
	mat4 u_GroomModel;
	mat4 u_GroomPrevModel;
	vec4 u_GroomColor;       // rgb = neutral albedo, a unused
	ivec4 u_GroomIDs;        // x = EntityID, y = bound body ID (-1 absent)
    vec4 u_GroomViewport;    // xy = width/height in pixels, z = card coverage growth blend, w = strand width cap
	vec4 u_GroomRampWidth;   // x = ramp floor, y = width scale, z = object scale, w = alpha cutoff
	ivec4 u_GroomModeFrame;  // x = composition mode, y = frame index, z = stochastic seed, w = depth prepass
	// Fibre scattering (#1247). The DERIVED GroomFibreParams, mirrored lane for
	// lane from UBOStructures::GroomStrandParamsUBO — see that struct for why
	// they are derived on the CPU rather than here.
	vec4 u_GroomFibreSigmaEta; // rgb = sigma_a, w = eta
	vec4 u_GroomFibreLobe;     // x = V[0], y = azimuthal scale, z = intensity, w = IBL intensity
	vec4 u_GroomFibreSinAlpha; // xyz = sin(2^k alpha)
	vec4 u_GroomFibreCosAlpha; // xyz = cos(2^k alpha)
	ivec4 u_GroomFibreModes;   // x = lit, y = h-quadrature order, z = debug mode, w = diagnostic substitutions
	// Coat self-shadowing (#1248). Mirrored lane for lane from
	// UBOStructures::GroomStrandParamsUBO. These go up INACTIVE
	// (u_GroomCoatModes.x == 0) and only a draw with a built, bound volume
	// turns them on, so every way the bake can fail leaves this shader on the
	// unshadowed branch by construction.
	mat4 u_GroomCoatWorldToObject; // RIGID world -> groom object space
	vec4 u_GroomCoatBoundsMin;     // xyz = volume min (object space), w = kappa
	vec4 u_GroomCoatInvExtent;     // xyz = 1/(max-min), w = march step in world metres
	// x = effective CoatShadowMode; y = receives the scene shadow (#1323);
	// z = the object box above is valid for the scene-shadow receiver offset
	// (set for a CASTER, volume or not); w = a bitfield (#1533, only a
	// GPU-deformed draw sets it): 1 the volume is the coat AT REST and is
	// marched from v_CoatRestPos along the direction v_CoatRestFrame turns back,
	// 2 it also holds the BODY (OLO_GROOM_COAT_HOLDS_BODY).
	ivec4 u_GroomCoatModes;
	// GPU strand deformation (#1427). Mirrored lane for lane from
	// UBOStructures::GroomStrandParamsUBO; include/GroomStrandDeform.glsl reads
	// them. Mode 0 (the default every unbound groom draws with) means the
	// stream is final and neither lane is read.
	ivec4 u_GroomDeformModes;      // x = mode, y = simulated, z = roots, w = guide slots
	ivec4 u_GroomDeformBases;      // x = root base, y = slot base, z = displacement base, w = displacements

	// Dual scattering (#1533): what the coat's other fibres pass on. The .w
	// density factors are ZERO unless this draw has a built, bound coat
	// volume, so a coat without one shades exactly as #1247/#1248 did.
	vec4 u_GroomFibreForwardScatter; // rgb = a_f, w = d_f
	vec4 u_GroomFibreBackScatter;    // rgb = A_b, w = d_b
	vec4 u_GroomFibreBackLobe;       // x = shift, y = width (radians of theta_h), zw unused

	// The per-strand pigment (#1558): mirrored lane for lane from
	// UBOStructures::GroomStrandParamsUBO. .w is 0 unless the coat's pigment
	// mode is BaseColorPerStrand, and then neither is read.
	vec4 u_GroomFibrePigment;         // rgb = the base colour each strand's tint multiplies, w = 1 per strand
	vec4 u_GroomFibrePigmentTable[8]; // sigma_a at 32 albedos, 2^-10 to 1 (GroomFibreParams::PigmentTable)
    vec4 u_GroomSoftIntersection; // world distance, protected root, water available, reserved
	// The scene's ambient ladder (#1618), DeferredLightingPass::AmbientLadderControls:
	// x = the IBL rung is available, y = the probe rung (DDGI / baked SH) is on, zw unused.
	vec4 u_GroomAmbient;
	// Wetness (#1615). u_GroomWetState: x = rain, y = the soaked line in metres
	// above the coat's origin, z = the band either side of it, w = 1 when any
	// of the coat is wet -- 0 leaves the strand exactly as it was.
	// u_GroomWetResponse: x = absorption, y = longitudinal and z = azimuthal
	// roughness scale at full wetness. u_GroomWetHeight.xyz: the world-up row
	// of the coat's transform, so an object-space point p stands dot(p, xyz)
	// metres above the coat's origin.
	vec4 u_GroomWetState;
	vec4 u_GroomWetResponse;
	vec4 u_GroomWetHeight;
	// The LOD cross-fade mask (#1612): x = the incoming tier's share t, y = the
	// role (0 none, 1 incoming, 2 outgoing). See oloGroomCrossFadeKeeps.
	vec4 u_GroomCrossFade;
};

vec2 octEncode(vec3 n)
{
	n /= (abs(n.x) + abs(n.y) + abs(n.z));
	if (n.z < 0.0)
		n.xy = (1.0 - abs(n.yx)) * sign(n.xy);
	return n.xy * 0.5 + 0.5;
}

// Whether this fragment's coat is wet here at all (#1615). A dry coat takes
// none of the wet branches, so its arithmetic is exactly what it was.
bool oloGroomIsWet()
{
	return u_GroomWetState.w > 0.5 && v_Wetness > 0.0;
}

// An ALBEDO -- a tint, the share of light the coat's other fibres forward or
// send back -- wet: raised to the power its absorption grew by, which is what
// sigma_a times that factor does to an albedo of exp(-c sigma_a) (#1615).
vec3 oloGroomWetAlbedo(vec3 albedo)
{
	if (!oloGroomIsWet())
	{
		return albedo;
	}
	return pow(max(albedo, vec3(0.0)), vec3(oloGroomFibreWet(v_Wetness, u_GroomWetResponse).AlbedoPower));
}

OloGroomFibre oloGroomFibreFromUniforms()
{
	OloGroomFibre fibre;
	fibre.SigmaA = u_GroomFibreSigmaEta.rgb;
	// PER STRAND (#1558): the strand's own colour -- the base times its coat
	// tint -- absorbs inside its fibre, so a black strand transmits nothing
	// however clear the coat's base fibre is.
	if (u_GroomFibrePigment.w > 0.5)
	{
		fibre.SigmaA = oloGroomFibrePigmentSigmaA(u_GroomFibrePigment.rgb * v_CoatTint, u_GroomFibrePigmentTable);
	}
	fibre.Eta = u_GroomFibreSigmaEta.w;
	fibre.V0 = u_GroomFibreLobe.x;
	fibre.S = u_GroomFibreLobe.y;
	fibre.Intensity = u_GroomFibreLobe.z;
	fibre.Sin2kAlpha = u_GroomFibreSinAlpha.xyz;
	fibre.Cos2kAlpha = u_GroomFibreCosAlpha.xyz;
	fibre.HSamples = u_GroomFibreModes.y;
	// WET (#1615): the water film lengthens the path light travels inside the
	// fibre (sigma_a up: darker, more saturated), fills the cuticle's scales
	// (longitudinal roughness down: glossier) and takes away the frosted spread
	// across azimuths (the azimuthal scale down: no soft sheen at grazing).
	// GroomWetFibre is the twin; GroomWetness.h has the why.
	if (oloGroomIsWet())
	{
		OloGroomWetScales wet = oloGroomFibreWet(v_Wetness, u_GroomWetResponse);
		fibre.SigmaA *= wet.SigmaA;
		fibre.V0 *= wet.V0;
		fibre.S *= wet.S;
	}
	return fibre;
}

// The stand-in for the fibre scattering under OLO_GROOM_SUBSTITUTE_CONSTANT_FIBRE:
// a grey of the right order, so the frame still exposes and nothing downstream
// is optimised away.
OloGroomFibreLobes oloGroomFibreConstantLobes()
{
	OloGroomFibreLobes lobes;
	lobes.R = vec3(0.05);
	lobes.TT = vec3(0.05);
	lobes.TRT = vec3(0.05);
	lobes.Residual = vec3(0.05);
	return lobes;
}

void oloGroomAccumulate(inout OloGroomFibreLobes total, OloGroomFibreLobes add, vec3 weight)
{
	total.R += add.R * weight;
	total.TT += add.TT * weight;
	total.TRT += add.TRT * weight;
	total.Residual += add.Residual * weight;
}

// How much of `light` reaches this strand THROUGH THE SCENE. Issue #1323,
// re-landed by #1523.
//
// WHERE THIS FRAGMENT IS IN ITS COAT. A volume baked from the drawn pose is
// marched from the fragment's own point. One baked AT REST (#1533,
// u_GroomCoatModes.w) is marched from where the point rests, along the
// direction turned back through its root's motion: the neighbourhood it was
// groomed in, seen from the side the light now comes from, wherever the body
// has carried it. The rotation keeps the direction's length, which the exit
// distance relies on (see oloGroomCoatLightExitDistance).
//
// FROM THE TUBE'S LIT SIDE, NOT ITS AXIS (#1533; the #1428 rule, for light).
// A ribbon stands for a tube and the light enters it through the side that
// faces the light, one radius from the axis. A strand's radius is a fraction of
// a millimetre, far under a voxel, so its march is unchanged. A CARD's is its
// lock's half-width: marched from the axis, every card fragment was shadowed by
// the densest part of its own lock -- the centreline -- and the long coat's card
// tier read 17-27% darker than the strands it stands for under a converged
// volume. The strands a viewer sees of a lock are its outer ones; the offset
// makes the card answer for them.
// u_GroomFibreModes.w: the cost matrix's DIAGNOSTIC substitutions (#1533),
// zero in every shipped frame. Bit 0 skips the coat march (no coat between a
// strand and anything); bit 1 replaces the fibre scattering with a constant
// lobe. Each removes one cost and keeps the rest, so a matrix can attribute the
// shading's time by difference (OLO_GROOM_NO_COAT_MARCH,
// OLO_GROOM_CONSTANT_FIBRE).
const int OLO_GROOM_SUBSTITUTE_NO_MARCH = 1;
const int OLO_GROOM_SUBSTITUTE_CONSTANT_FIBRE = 2;

// u_GroomCoatModes.w (#1533): the volume is the coat at rest, and it holds the
// body. Only a rest bake over a bound surface marks the body, so the second bit
// never comes without the first. The third (#1625): this draw is the card tier,
// whose ribbons stand for whole locks (see the lock share below).
const int OLO_GROOM_COAT_AT_REST = 1;
const int OLO_GROOM_COAT_HOLDS_BODY = 2;
const int OLO_GROOM_COAT_CARD_TIER = 4;

bool oloGroomCoatHoldsBody()
{
	return (u_GroomCoatModes.w & OLO_GROOM_COAT_HOLDS_BODY) != 0;
}

// The coat between this strand and `worldDir`, and with `countBody` the body
// too (out `bodyTau`, zero otherwise). The body is counted only where no shadow
// map has already answered for it at the strand; see the light loop.
//
// The march starts `startRadius` metres from the axis along `worldDir`: the
// drawn tube's radius, on its lit side (the card guide's rule 4a), for every
// light; the lock's own radius, and the axis, for the sky (see the lock share
// below).
float oloGroomCoatTauAndBodyFrom(vec3 worldDir, float startRadius, bool countBody, out float bodyTau)
{
	bodyTau = 0.0;
	if ((u_GroomFibreModes.w & OLO_GROOM_SUBSTITUTE_NO_MARCH) != 0)
	{
		return 0.0;
	}
	float start = max(startRadius, 0.0);
	if ((u_GroomCoatModes.w & OLO_GROOM_COAT_AT_REST) != 0)
	{
		// `start` is in world metres and the rest volume is in the coat's
		// object space: a scaled coat moves the start by the transform's own
		// length along `worldDir` (the quaternion keeps it).
		vec3 dirScaled = mat3(u_GroomCoatWorldToObject) * worldDir;
		vec3 dirObject = normalize(oloGroomQuatRotate(v_CoatRestFrame, dirScaled));
		vec2 depths = oloGroomCoatOpticalDepthAndBodyObject(
		    u_GroomCoatVolume, u_GroomCoatBody, u_GroomCoatBoundsMin.xyz, u_GroomCoatInvExtent.xyz,
		    v_CoatRestPos + dirObject * (start * length(dirScaled)), dirObject, u_GroomCoatInvExtent.w, u_GroomCoatModes.x,
		    countBody && oloGroomCoatHoldsBody());
		bodyTau = depths.y;
		return depths.x;
	}
	// A pose bake holds no body.
	return oloGroomCoatOpticalDepth(u_GroomCoatVolume, u_GroomCoatWorldToObject, u_GroomCoatBoundsMin.xyz,
	                                u_GroomCoatInvExtent.xyz, v_WorldPos + worldDir * start, worldDir,
	                                u_GroomCoatInvExtent.w, u_GroomCoatModes.x);
}

float oloGroomCoatTauAndBody(vec3 worldDir, bool countBody, out float bodyTau)
{
	return oloGroomCoatTauAndBodyFrom(worldDir, v_TubeRadius, countBody, bodyTau);
}

// THE SKY A LOCK'S STRANDS SEE, AS ITS VIEWER SEES THEM (#1625). A card draws
// a whole lock, and the eye sees each member strand through the members in
// front of it. The sky reaches a member along the eye-facing normal through
// those SAME members, so a member the eye sees well also sees the sky well,
// and the card's ambient is the visibility-weighted mean over the lock's
// depth, not the outer strand's. Taking each half of the lock as uniform, with
// qf the transmittance of its viewer-side half (surface to axis) and qb of its
// far half, the mean is (1 + qf^2) / 2 of what the viewer-side surface sees
// (exact for qf = qb). Behind the fibre the same argument gives qf qb of what
// the far-side surface sees, but measured that over-darkened the cards under
// dual scattering, so the far half keeps rule 4a's march and no share (see the
// ambient block).
//
// THE SURFACE IS OLO_GROOM_LOCK_SKY_DEPTH OF THE COOKED RADIUS FROM THE AXIS.
// The cooked radius is the members' covered width (the card guide's rule 1),
// not the lock's depth along the sky. Measured on a converged volume, card
// over strand sky shadow on both horses from four directions
// (GroomAnimalsAcceptanceEvidenceTest.TheCardTierShadowsTheSkyAsItsStrandsDo):
// 0.4 -> 0.84-0.96, 0.5 -> 0.92-1.01, 0.6 -> 0.95-1.05, 0.75 -> 0.96-1.10,
// 1 -> 0.97-1.17; the long coat alone 0.92-1.05 throughout (a size-gated
// share; gated on the tier as below, 0.6 reads 0.94-1.05). With no lock share
// and the march from the drawn tube's surface (rule 4a, which still holds for
// every light), the short coat's cards kept 1.33-1.88x their strands' sky.
//
// ONLY THE CARD TIER HAS A LOCK. A strand's radius is far below a voxel, so
// its q would be 1; it pays no second march. Gated on the tier, not on the
// lock's size against the march step: a size gate switched the share off and on
// across a coat (a seam) and at every coat-shadow LOD step. Inside the tier q
// is continuous, and 1 as the lock's depth goes to 0.
const float OLO_GROOM_LOCK_SKY_DEPTH = 0.6;

// The strand tier keeps rule 4a's origin, the drawn tube's surface, so its
// ambient is master's to the bit; only a card measures from inside its lock.
float oloGroomLockSkyDepth()
{
	if ((u_GroomCoatModes.w & OLO_GROOM_COAT_CARD_TIER) == 0)
	{
		return max(v_TubeRadius, 0.0);
	}
	return max(v_LockRadius, 0.0) * OLO_GROOM_LOCK_SKY_DEPTH;
}

// The transmittance of the half of the lock between its axis and its surface
// along `dir`. INTEGRATED OVER THAT SEGMENT ITSELF, at four midpoints: the
// difference of two whole-coat marches (from the axis and from the surface)
// carried both marches' step error, which was larger than a thin lock's own
// depth wherever their spans fell on different step counts.
const int OLO_GROOM_LOCK_HALF_SAMPLES = 4;

float oloGroomLockHalfTransmittance(vec3 dir)
{
	int mode = u_GroomCoatModes.x;
	float depth = oloGroomLockSkyDepth();
	if ((u_GroomCoatModes.w & OLO_GROOM_COAT_CARD_TIER) == 0 || mode == OLO_GROOM_COAT_MODE_NONE ||
	    (u_GroomFibreModes.w & OLO_GROOM_SUBSTITUTE_NO_MARCH) != 0 || !(depth > 0.0))
	{
		return 1.0;
	}
	// The coat's object space, at rest or posed, as the whole march takes it.
	vec3 dirScaled = mat3(u_GroomCoatWorldToObject) * dir;
	vec3 dirObject;
	vec3 originObject;
	if ((u_GroomCoatModes.w & OLO_GROOM_COAT_AT_REST) != 0)
	{
		dirObject = normalize(oloGroomQuatRotate(v_CoatRestFrame, dirScaled));
		originObject = v_CoatRestPos;
	}
	else
	{
		dirObject = normalize(dirScaled);
		originObject = (u_GroomCoatWorldToObject * vec4(v_WorldPos, 1.0)).xyz;
	}
	float dt = (depth * length(dirScaled)) / float(OLO_GROOM_LOCK_HALF_SAMPLES);
	float tau = 0.0;
	for (int i = 0; i < OLO_GROOM_LOCK_HALF_SAMPLES; ++i)
	{
		vec3 uvw = (originObject + (dirObject * (dt * (float(i) + 0.5))) - u_GroomCoatBoundsMin.xyz) *
		           u_GroomCoatInvExtent.xyz;
		if (any(lessThan(uvw, vec3(0.0))) || any(greaterThan(uvw, vec3(1.0))))
		{
			continue;
		}
		OloGroomCoatVolumeSample sampled = oloGroomCoatSampleVolume(u_GroomCoatVolume, uvw);
		if (sampled.Density > 0.0)
		{
			tau += sampled.Density * oloGroomCoatMeanSine(sampled.Direction, dirObject, mode) * dt;
		}
	}
	return oloGroomCoatTransmittance(tau, u_GroomCoatBoundsMin.w);
}

float oloGroomCoatExitDistance(vec3 worldDir)
{
	if ((u_GroomCoatModes.w & OLO_GROOM_COAT_AT_REST) != 0)
	{
		return oloGroomCoatLightExitDistanceObject(
		    u_GroomCoatBoundsMin.xyz, u_GroomCoatInvExtent.xyz, v_CoatRestPos,
		    oloGroomQuatRotate(v_CoatRestFrame, mat3(u_GroomCoatWorldToObject) * worldDir), u_GroomCoatModes.z);
	}
	return oloGroomCoatLightExitDistance(u_GroomCoatWorldToObject, u_GroomCoatBoundsMin.xyz, u_GroomCoatInvExtent.xyz,
	                                     v_WorldPos, worldDir, u_GroomCoatModes.z);
}

// WITHOUT AN OPAQUE COPY THE RECEIVER IS THE COAT'S LIGHT-EXIT POINT, NOT THE
// FRAGMENT (#1323), and that substitution is the double-count fix for a map
// that holds the fur (see the opaque copies below). Once grooms are shadow CASTERS
// their own strands are in the shadow map, so a strand sampling that map at its
// own position is occluded by its own coat TWICE: once by the density volume in
// oloGroomShadeFibre and once by the map. Moving the sample to where the light
// LEAVES the coat leaves the map answering only the part the volume did not —
// is the coat's lit surface itself in shadow.
//
// THE OFFSET IS GATED ON CASTING (u_GroomCoatModes.z), NOT ON THE VOLUME. The
// map's occlusion of the coat by its own strands exists the moment the coat is
// in the map, volume or not, and leaving it in turns a caster's coat black
// (44.98 -> 0.22 mean luma, measured on #1380): a shadow map is a BINARY test
// and a coat is not binary.
//
// A STRAND HAS NO SURFACE NORMAL. The engine's receiver bias is a world-metre
// offset along the shading normal, and a ribbon's v_ViewNormal is written for
// SSAO rather than for shading — it faces the camera, not the surface. So the
// bias direction passed below is L: an offset TOWARDS the light, which is the
// direction the exit offset already moves in and the only direction on a fibre
// that means anything for occlusion.
//
// THE CASCADES ARE THE FIRST DIRECTIONAL LIGHT'S. Scene.cpp builds them for UBO
// index 0 only, so a second directional light reads 1 here rather than the
// first one's map — the same rule every lit surface shader applies.
//
// THE OPAQUE COPIES ARE SAMPLED AT THE STRAND WHERE THEY EXIST (#1533;
// u_GroomCoatModes.y is a bitfield: 1 receives, 2 the cascades bound are the
// opaque copy, 4 the atlas bound is). The exit point sits OUTSIDE the groom's
// box, so the map answered only for what lies beyond it: the body the coat grows
// on never shadowed its own fur, and a chin over a chest, a leg against a belly
// or a coat lit from behind took the light through the animal. ShadowRenderPass
// now copies the cascades and the atlas after their opaque casters and before
// their grooms, into the arrays' upper layers, so the strand samples the light
// WHERE IT IS against maps with no fur in them: the body and every other opaque
// caster shadow it, and the coat's own extinction stays the density volume's
// alone (groom-into-the-shadow-techniques.md rule 8). The VSM keeps the exit
// point: its cached pages still hold the fur. It answers under the light's own
// bias in its own texels, as the cascades do (VirtualShadowResources.glsl).
//
// ANOTHER GROOM'S FUR (#1533) IS IN THE FULL MAP, so where one casts this frame
// (u_GroomCoatModes.y bit 8) the strand also samples the full map at its coat's
// light-exit point and keeps the darker answer. Past the exit point toward the
// light lies everything but this coat -- its own strands are all behind it,
// inside its box -- so the full map there holds another coat's shadow and no
// self-shadow. The opaque copies now live in the upper layers of the cascade
// and atlas arrays themselves (OLO_GROOM_OPAQUE_*_LAYER, ShadowMap's
// OPAQUE_CSM_LAYER_BASE / OPAQUE_ATLAS_LAYER), so both maps are bound at once.
// With one coat the bit is clear and the strand pays for one lookup, as before.
//
// `known` says whether the BODY's occlusion of this light is in the answer,
// which is not the same as a map having answered: a lookup at the exit point
// answers for what lies beyond the coat and knows nothing of the body inside
// it. So it is true only where the lookup ran at the strand itself -- an opaque
// copy, or a coat that does not cast and so has no exit offset. 1.0 with
// known == false is "nothing here can say", not "lit", and dual scattering
// needs the difference (see oloGroomShadeFibre).
// A STRAND SAMPLED AT ITSELF MOVES ONE MILLIMETRE TOWARD THE LIGHT, AND NO MORE
// (#1533). Against a map with none of its own fur in it -- an opaque copy, or the
// full map under a coat that does not cast -- a strand has nothing of its own to
// self-shadow on, and the body it grows from is NOT at the strand in the map: the
// shadow pass culls FRONT faces, so a closed body is stored by its FAR side. Fur on
// the lit side then stands in front of the stored depth by the body's whole
// thickness, and fur on the far side lies a few millimetres BEHIND it -- flat
// along the skin it grows from. The surfaces' receiver bias (a centimetre along
// the normal plus two texels of depth) carried that far-side fur back in front of
// the stored skin, so the key and every casting light lit the fur on the far side
// of the body as if it were not there (DogShowcaseEvidenceTest's light-by-region
// record: the cascades let 98% of a sky reach the face). One millimetre is below
// the height any fur stands off its skin and above the depth noise of a two-sided
// caster drawn unculled, whose NEAR face is stored: there the roots, deep in the
// coat, are what a smaller offset would speckle. No depth bias, and the same
// world-space offset against the cascades and the atlas. The exit-point fallback
// keeps the surfaces' bias, no offset.
const float OLO_GROOM_STRAND_RECEIVER_OFFSET = 0.001;
// The opaque copies' layers in the cascade and atlas arrays (#1533). C++ twin:
// ShadowMap::OPAQUE_CSM_LAYER_BASE and OPAQUE_ATLAS_LAYER, checked by
// ShadowMapOpaqueLayers.TheStrandShaderReadsTheLayersTheShadowMapWrites.
const int OLO_GROOM_OPAQUE_CSM_LAYER_BASE = 4;
const float OLO_GROOM_OPAQUE_ATLAS_LAYER = 1.0;

// THE EXIT POINT STOPS SHORT OF A LAMP (#1592). A lamp the VSM serves reads its
// layers at the coat's light-exit point too, and those layers now hold the coat.
// With the lamp INSIDE the coat's box the light leaves the box past the lamp, and
// a lookup there reads the face on the lamp's far side through the coat's own
// fur: 821 of 24 886 coat pixels darkened with the lamp 0.2 m off the crown
// (GroomSceneShadowVisualEvidenceTest, a lamp inside the coat's box). Stopped
// 0.11 m short of the lamp, past the layers' near plane (LocalNearPlane caps it
// at 0.1 m), only fur within that of the lamp itself can shadow the coat.
const float OLO_GROOM_LOCAL_EXIT_LAMP_GUARD = 0.11;

vec3 oloGroomLocalExitPoint(vec3 lightPosition, vec3 L, float exitDistance, vec3 shadowPos)
{
	if (!(exitDistance > 0.0))
	{
		return shadowPos; // the strand itself; nothing to stop short of
	}
	float toLamp = length(lightPosition - v_WorldPos);
	// Only an exit AT OR PAST the lamp moves. One that leaves the box before the
	// lamp is already beyond the coat; pulling it back by the guard would put the
	// lookup inside the coat again, under its own fur.
	if (exitDistance < toLamp)
	{
		return shadowPos;
	}
	return v_WorldPos + L * max(toLamp - OLO_GROOM_LOCAL_EXIT_LAMP_GUARD, 0.0);
}

float oloGroomSceneShadow(LightData light, int lightIndex, int lightType, vec3 L, out bool known)
{
	known = false;
	if (u_GroomCoatModes.y == 0)
	{
		return 1.0;
	}

	float exitDistance = oloGroomCoatExitDistance(L);
	vec3 shadowPos = v_WorldPos + L * exitDistance;
	// A receiver with no exit offset IS the strand, so a map sampled there sees
	// the body (a coat that does not cast; NaN also lands here, unshifted).
	bool atStrand = !(exitDistance > 0.0);
	bool opaqueCascades = (u_GroomCoatModes.y & 2) != 0;
	bool opaqueAtlas = (u_GroomCoatModes.y & 4) != 0;
	// Another groom casts this frame, so the full map past the exit point can
	// hold its fur (#1533).
	bool otherFur = (u_GroomCoatModes.y & 8) != 0;

	if (lightType == DIRECTIONAL_LIGHT)
	{
		if (u_DirectionalShadowEnabled == 0 || lightIndex != 0)
		{
			return 1.0;
		}
		// VSM owns the directional light when active (#702) — the CSM cascades
		// are not rendered at all in that case, so this is an either/or rather
		// than a blend. Read at runtime rather than through a shader variant,
		// as the lit shaders do.
		if (VSM_ENABLED != 0)
		{
			known = atStrand;
			return vsmShadowFactor(shadowPos, L);
		}
		// The opaque cascades are sampled at the strand itself: the body's
		// shadow, with the strand's own millimetre toward the light and no
		// depth bias (OLO_GROOM_STRAND_RECEIVER_OFFSET). The exit point keeps
		// the surfaces' bias, the fibre having no surface normal to run it on.
		vec3 receiver = opaqueCascades ? v_WorldPos : shadowPos;
		known = opaqueCascades || atStrand;
		vec4 receiverParams = known ? vec4(0.0, OLO_GROOM_STRAND_RECEIVER_OFFSET, u_ShadowParams.zw) : u_ShadowParams;
		vec4 viewSpacePos = u_View * vec4(receiver, 1.0);
		float shadow = calculateCascadedShadowFactorCSMLayer(
		    u_ShadowMapCSM, u_ShadowMapCSMRaw, receiver, L, viewSpacePos.z, u_DirectionalLightSpaceMatrices,
		    u_CascadePlaneDistances, receiverParams, u_ShadowNormalBiasTexels, u_ShadowMapResolution, u_SoftShadowMode,
		    opaqueCascades ? OLO_GROOM_OPAQUE_CSM_LAYER_BASE : 0);
		if (opaqueCascades && otherFur && !atStrand)
		{
			vec4 exitViewPos = u_View * vec4(shadowPos, 1.0);
			shadow = min(shadow, calculateCascadedShadowFactorCSMLayer(
			                         u_ShadowMapCSM, u_ShadowMapCSMRaw, shadowPos, L, exitViewPos.z,
			                         u_DirectionalLightSpaceMatrices, u_CascadePlaneDistances, u_ShadowParams,
			                         u_ShadowNormalBiasTexels,
			                         u_ShadowMapResolution, u_SoftShadowMode, 0));
		}
		return shadow;
	}

	if (lightType == SPOT_LIGHT)
	{
		int atlasEntry = int(light.direction.w);
		float localShadow;
		if (vsmLocalShadow(oloGroomLocalExitPoint(light.position.xyz, L, exitDistance, shadowPos), L, atlasEntry, false,
		                   localShadow))
		{
			known = atStrand;
			return localShadow;
		}
		if (atlasEntry >= 0 && atlasEntry < u_AtlasEntryCount)
		{
			bool atlasAtStrand = opaqueAtlas || atStrand;
			vec3 receiver = atlasAtStrand ? v_WorldPos + (L * OLO_GROOM_STRAND_RECEIVER_OFFSET) : shadowPos;
			vec3 offsetDirection = vec3(0.0);
			float atlasBias = atlasAtStrand ? 0.0 : u_AtlasDepthBiasTexels;
			known = atlasAtStrand;
			float shadow = calculateAtlasEntryShadowLayer(
			    receiver, offsetDirection, u_AtlasEntryMatrices[atlasEntry], u_AtlasEntryScaleOffset[atlasEntry],
			    u_ShadowAtlas, u_ShadowAtlasRaw, atlasBias, u_AtlasResolution, u_SoftShadowMode, u_ShadowParams.z,
			    opaqueAtlas ? OLO_GROOM_OPAQUE_ATLAS_LAYER : 0.0);
			if (opaqueAtlas && otherFur && !atStrand)
			{
				shadow = min(shadow, calculateAtlasEntryShadowLayer(
				                         shadowPos, offsetDirection, u_AtlasEntryMatrices[atlasEntry],
				                         u_AtlasEntryScaleOffset[atlasEntry], u_ShadowAtlas, u_ShadowAtlasRaw,
				                         u_AtlasDepthBiasTexels, u_AtlasResolution, u_SoftShadowMode,
				                         u_ShadowParams.z, 0.0));
			}
			return shadow;
		}
		return 1.0;
	}

	if (lightType == POINT_LIGHT || lightType == SPHERE_AREA_LIGHT)
	{
		// direction.w carries the BASE atlas entry of the 6 face tiles. A sphere
		// area light shadows from its centre, the same representative point the
		// lighting treats it as.
		int baseEntry = int(light.direction.w);
		float localShadow;
		if (vsmLocalShadow(oloGroomLocalExitPoint(light.position.xyz, L, exitDistance, shadowPos), L, baseEntry, true,
		                   localShadow))
		{
			known = atStrand;
			return localShadow;
		}
		if (baseEntry >= 0 && baseEntry + 5 < u_AtlasEntryCount)
		{
			bool atlasAtStrand = opaqueAtlas || atStrand;
			vec3 receiver = atlasAtStrand ? v_WorldPos + (L * OLO_GROOM_STRAND_RECEIVER_OFFSET) : shadowPos;
			vec3 offsetDirection = vec3(0.0);
			float atlasBias = atlasAtStrand ? 0.0 : u_AtlasDepthBiasTexels;
			known = atlasAtStrand;
			int entry = baseEntry + atlasCubeFace(receiver - light.position.xyz);
			float shadow = calculateAtlasEntryShadowLayer(receiver, offsetDirection, u_AtlasEntryMatrices[entry],
			                                              u_AtlasEntryScaleOffset[entry], u_ShadowAtlas,
			                                              u_ShadowAtlasRaw, atlasBias, u_AtlasResolution,
			                                              0, // PCF only on cube faces, matching the surface path
			                                              u_ShadowParams.z,
			                                              opaqueAtlas ? OLO_GROOM_OPAQUE_ATLAS_LAYER : 0.0);
			if (opaqueAtlas && otherFur && !atStrand)
			{
				int exitEntry = baseEntry + atlasCubeFace(shadowPos - light.position.xyz);
				shadow = min(shadow, calculateAtlasEntryShadowLayer(
				                         shadowPos, offsetDirection, u_AtlasEntryMatrices[exitEntry],
				                         u_AtlasEntryScaleOffset[exitEntry], u_ShadowAtlas, u_ShadowAtlasRaw,
				                         u_AtlasDepthBiasTexels, u_AtlasResolution, 0, u_ShadowParams.z, 0.0));
			}
			return shadow;
		}
		return 1.0;
	}

	return 1.0;
}

// The lit fibre response at this fragment.
//
// COAT SELF-SHADOWING (#1248) MULTIPLIES THE INCOMING RADIANCE, and nothing
// else. Each light's radiance is attenuated by exp(-tau * (1 - exp(-kappa))),
// where tau is the expected number of fibre crossings between this fragment and
// that light, marched through the coat-shadow volume. That is the MEAN of the
// per-ray transmittances over the footprint, not the transmittance of the mean
// crossing count — see oloGroomCoatTransmittance and issue #1360. The BCSDF
// below is untouched.
//
// THAT IS WHERE THE DOUBLE-COUNT BOUNDARY LIVES. #1247's per-fibre
// attenuations absorb light INSIDE the fibre being shaded, so tau itself stays
// geometric and colourless: fibre length density times diameter times the sine
// of the angle to the fibre, and nothing else. What dual scattering (below)
// adds is the pigment of the OTHER fibres the light crossed on its way here —
// once per crossing, never the shaded fibre's again.
//
// OCCLUSION BY THE REST OF THE SCENE is the shadow map's job, not this
// volume's, and it multiplies the same incoming radiance through
// oloGroomSceneShadow above (#1323) — sampled at the strand against the opaque
// copies (#1533), or at the coat's light-exit point where there is no copy, so
// the two terms never count the coat's own strands twice. The volume
// deliberately contains the groom's own strands and nothing else. With the coat
// term active the geometric root-to-tip ramp is bypassed — see main() —
// because that ramp was the crude stand-in for exactly this.
//
// DUAL SCATTERING (#1533) IS THE LIGHT THE COAT'S OTHER FIBRES PASS ON, and it
// runs only on a coat with a density volume, because the volume is what counts
// them: u_GroomFibreBackScatter.w is zero otherwise and every term below
// reduces to the #1247/#1248 picture. Zinke et al. 2008, with the constants
// GroomFibreComputeDualScattering derived from THIS fibre's attenuations:
//
//   * The volume's crossings no longer destroy what they intercept. Of the
//     light that reaches this strand through the coat, the part no fibre
//     intercepted (oloGroomCoatTransmittance) is shaded as before, and the part
//     other fibres FORWARDED (oloGroomCoatForwardTransmittance minus that) is
//     shaded as scattered light, weighted by the density factor d_f.
//   * The fibres around this one scatter light back to it: the local lobe A_b,
//     for the direct part and — pi times, as Zinke integrates it over the
//     azimuths the scattered light arrives from — for the forwarded part.
//
// A pale coat's colour lives in these terms: its fibres absorb little each, and
// the gold compounds with every crossing. Without them such a coat renders grey
// in its depths, and bright only where the environment's uniform transmission
// term — a lone fibre's answer — lit it from a direction the body blocks.
//
// THE FORWARDED PART IS NOT SCATTERED IN ANGLE. Zinke widens the single-scatter
// lobes by the spread the forwarded light picked up; this shades it with the
// unwidened ones, which keeps highlights a little crisper in the coat's depths
// than they should be. Stated rather than hidden, like the far-field choice.
struct OloGroomShading
{
	OloGroomFibreLobes Single; // this fibre's own four paths
	vec3 Multiple;             // what the coat's other fibres scattered back to it
};

// The lights' share of oloGroomShadeFibre's result, scaled as the result is, so
// the lighting tap (#1526) can split direct from environment light: the
// environment's share is the result minus this.
OloGroomShading g_GroomDirectShading;

// What every fragment shares across its lights, so the full-buffer walk and
// the cluster walk (#1618) shade a light through one function.
struct OloGroomLightContext
{
	vec3 T;
	vec3 V;
	bool DualScattering;
	vec3 ForwardScatter;
	float DensityForward;
	vec3 MultipleBackScatter;
	float DensityBack;
	float SinThetaView;
	vec3 PerpView;
	float PerpViewLength;
};

// ONE LIGHT'S share of the lit fibre response, added to `total` and `multiple`.
// `lightIndex` is the light's slot in the multi-light buffer -- only slot 0's
// directional light has the cascades and records the lighting tap's sun -- and
// -1 for a light read from a cluster list, which is never directional.
void oloGroomShadeLight(LightData light, int lightIndex, OloGroomFibre fibre, OloGroomLightContext ctx,
                        inout OloGroomFibreLobes total, inout vec3 multiple)
{
	vec3 T = ctx.T;
	vec3 V = ctx.V;
	bool dualScattering = ctx.DualScattering;
	vec3 forwardScatter = ctx.ForwardScatter;
	float densityForward = ctx.DensityForward;
	vec3 multipleBackScatter = ctx.MultipleBackScatter;
	float densityBack = ctx.DensityBack;
	float sinThetaView = ctx.SinThetaView;
	vec3 perpView = ctx.PerpView;
	float perpViewLength = ctx.PerpViewLength;

	int lightType = int(light.position.w);

	vec3 L;
	float attenuation = 1.0;
	if (lightType == DIRECTIONAL_LIGHT)
	{
		// The stored direction points the way the light TRAVELS, so the
		// direction towards the light is its negation — the same reading
		// every other lit shader in the engine takes.
		L = normalize(-light.direction.xyz);
	}
	else if (lightType == POINT_LIGHT || lightType == SPOT_LIGHT || lightType == SPHERE_AREA_LIGHT)
	{
		// SPHERE_AREA_LIGHT IS TREATED AS PUNCTUAL AT ITS CENTRE, and that
		// is a stated approximation rather than an oversight. Scene.cpp does
		// pack area lights into this buffer with the type tag 3 and their
		// radius in SpotParams.z, and PBRCommon's oloLightSample REFUSES
		// that type outright — it has no single L, because the surface
		// evaluator picks a representative point on the sphere that depends
		// on the shading normal. A fibre has no shading normal to pick one
		// with, so there is no representative point to compute: the honest
		// options are the centre or nothing.
		//
		// The centre is the radius -> 0 limit, so the coat stays lit and its
		// highlight is narrower than the body's beside it, by roughly the
		// angle the emitter subtends. Skipping instead would leave the coat
		// black under a light the body clearly responds to, which is the
		// worse of the two wrong answers. A real area-light fibre lobe is a
		// cone-times-sphere integral and belongs with #1248's transport
		// work, not here.
		vec3 toLight = light.position.xyz - v_WorldPos;
		float distance = length(toLight);
		if (distance < 1e-6)
		{
			return;
		}
		L = toLight / distance;
		attenuation = calculateAttenuation(light.position.xyz, v_WorldPos, light.attenuationParams);
		if (lightType == SPOT_LIGHT)
		{
			attenuation *= calculateSpotIntensity(L, light.direction.xyz, light.spotParams);
		}
	}
	else
	{
		// An unknown type tag. Skipping is the loud answer: shading it as
		// something it is not would be a coat lit by a light nobody can
		// find in the scene.
		return;
	}

	if (attenuation <= 0.0)
	{
		return;
	}

	// The scene's occlusion of this light (#1323): 1 unless this coat
	// receives scene shadows. FIRST, because a strand the scene shadows
	// completely -- the far side of the body, since #1533 -- receives none
	// of this light: the direct, forwarded and back-scattered terms below
	// all scale with the radiance, so its coat march is skipped. `<=`, not
	// `!(> 0)`, so a NaN still reaches the colour and shows.
	bool occlusionKnown = false;
	float sceneShadow = oloGroomSceneShadow(light, lightIndex, lightType, L, occlusionKnown);
	// The primary sun's scene visibility, for the lighting tap (#1526).
	if (lightIndex == 0 && lightType == DIRECTIONAL_LIGHT)
	{
		oloRecordLightingTapShadow(sceneShadow);
	}
	if (sceneShadow <= 0.0)
	{
		return;
	}
	// How much of this coat is between the fragment and this light. Zero
	// crossings (or an inactive mode) gives transmittance 1, so a coat with
	// no volume built renders exactly as it did before this existed.
	//
	// AND THE BODY, WHERE NO MAP SAID IT (#1533). A light whose map answered
	// at the strand has the body in that answer already; every other one --
	// a light that does not cast, the VSM at the coat's exit point, a map
	// with no opaque copy -- is stopped by the body the volume holds, which
	// multiplies the light arriving here as the scene's shadow does.
	bool countBody = !occlusionKnown && oloGroomCoatHoldsBody();
	float bodyTau = 0.0;
	float coatTau = oloGroomCoatTauAndBody(L, countBody, bodyTau);
	float coatShadow = oloGroomCoatTransmittance(coatTau, u_GroomCoatBoundsMin.w);
	float bodyShadow = oloGroomBodyTransmittance(bodyTau);
	// What the other fibres forwarded on top of it (dual scattering) —
	// ONLY where the body is accounted for: by a map sampled AT THE STRAND
	// (see the scene-shadow receive above), or by the body in the volume.
	// A map sampled at the coat's exit point answers for what lies beyond
	// the coat and not for the body inside it, and a volume of strands alone
	// would forward a light nothing shadows straight through the animal: a
	// rim light behind the head lit the front of the face through it, as a
	// frost of backlit strands. Unscattered, such a light is still stopped
	// by the coat's two root layers, which is the #1248 behaviour.
	vec3 forwarded = vec3(0.0);
	if (dualScattering && (occlusionKnown || countBody))
	{
		forwarded = max(oloGroomCoatForwardTransmittance(coatTau, u_GroomCoatBoundsMin.w, forwardScatter) -
		                    vec3(coatShadow),
		                vec3(0.0));
	}

	vec3 radiance = light.color.rgb * light.color.w * attenuation * sceneShadow * bodyShadow;

	// THE FIBRE'S PROJECTED WIDTH, not a surface N.L. A strand lit along
	// its own length intercepts almost no light per unit length, and this
	// is the factor that says so. It is outside the BCSDF because the
	// BCSDF is normalised over the sphere without it — see
	// GroomFibreScattering.h.
	float cosWeight = oloGroomFibreCosineWeight(T, L);
	if (cosWeight <= 0.0)
	{
		return;
	}

	vec3 arriving = radiance * (vec3(coatShadow) + (forwarded * densityForward));
	OloGroomFibreLobes lobes = oloGroomFibreConstantLobes();
	if ((u_GroomFibreModes.w & OLO_GROOM_SUBSTITUTE_CONSTANT_FIBRE) == 0)
	{
		lobes = oloGroomFibreEvaluateDirections(fibre, T, V, L);
	}
	oloGroomAccumulate(total, lobes, arriving * cosWeight);

	if (dualScattering)
	{
		float sinThetaLight = clamp(dot(T, L), -1.0, 1.0);
		vec3 perpLight = L - (T * sinThetaLight);
		float perpLightLength = length(perpLight);
		float cosPhi = 0.0;
		if (perpViewLength > 1.0e-6 && perpLightLength > 1.0e-6)
		{
			cosPhi = dot(perpView, perpLight) / (perpViewLength * perpLightLength);
		}
		// Projected: the lobe already carries cos(theta_i).
		vec3 back = oloGroomFibreBackScatterProjected(multipleBackScatter, u_GroomFibreBackLobe.x,
		                                              u_GroomFibreBackLobe.y, sinThetaView, sinThetaLight,
		                                              cosPhi);
		multiple += back * radiance *
		            ((vec3(coatShadow) * densityBack) + (forwarded * (densityForward * OLO_GROOM_FIBRE_PI * densityBack)));
	}
}

// A cluster list's light (ForwardPlusCommon.glsl) as the multi-light buffer
// would hold it. Every field is the one GPUSceneLightAdapter::ToMultiLightData
// writes for the same light, so a light shades identically whichever list the
// fibre read it from: the falloff (1, 0, quadratic, range), the cone cosines in
// spotParams.xy, and the shadow entry -- an atlas base or a VSM layer, patched
// into both records by the same allocation -- in direction.w.
LightData oloGroomClusterLight(uint packedIndex)
{
	uint typeTag = (packedIndex >> FPLUS_TYPE_TAG_SHIFT) & 0x3u;
	uint index = packedIndex & FPLUS_INDEX_MASK;
	LightData light;
	light.spotParams = vec4(0.0);
	if (typeTag == FPLUS_TYPE_TAG_POINT)
	{
		FPlusPointLight point = fplusPointLights[index];
		light.position = vec4(point.PositionAndRadius.xyz, float(POINT_LIGHT));
		light.direction = vec4(0.0, -1.0, 0.0, point.ShadowAndAttenuation.x);
		light.color = point.ColorAndIntensity;
		light.attenuationParams = vec4(1.0, 0.0, point.ShadowAndAttenuation.y, point.PositionAndRadius.w);
		light.spotParams.w = float(POINT_LIGHT);
	}
	else if (typeTag == FPLUS_TYPE_TAG_SPHERE_AREA)
	{
		FPlusSphereAreaLight sphere = fplusSphereAreaLights[index];
		light.position = vec4(sphere.PositionAndRadius.xyz, float(SPHERE_AREA_LIGHT));
		light.direction = vec4(0.0, -1.0, 0.0, sphere.RangeAndPadding.y);
		light.color = sphere.ColorAndIntensity;
		light.attenuationParams = vec4(1.0, 0.0, 0.0, sphere.RangeAndPadding.x);
		light.spotParams = vec4(0.0, 0.0, sphere.PositionAndRadius.w, float(SPHERE_AREA_LIGHT));
	}
	else
	{
		FPlusSpotLight spot = fplusSpotLights[index];
		light.position = vec4(spot.PositionAndRadius.xyz, float(SPOT_LIGHT));
		light.direction = vec4(spot.DirectionAndAngle.xyz, spot.SpotParams.z);
		light.color = spot.ColorAndIntensity;
		light.attenuationParams = vec4(1.0, 0.0, spot.SpotParams.y, spot.PositionAndRadius.w);
		light.spotParams = vec4(spot.SpotParams.x, spot.DirectionAndAngle.w, 0.0, float(SPOT_LIGHT));
	}
	return light;
}

OloGroomShading oloGroomShadeFibre()
{
	OloGroomFibre fibre = oloGroomFibreFromUniforms();

	vec3 T = normalize(v_WorldTangent);
	vec3 V = normalize(v_WorldView);

	OloGroomFibreLobes total;
	total.R = vec3(0.0);
	total.TT = vec3(0.0);
	total.TRT = vec3(0.0);
	total.Residual = vec3(0.0);
	vec3 multiple = vec3(0.0);

	bool dualScattering = u_GroomFibreBackScatter.w > 0.0;
	vec3 forwardScatter = u_GroomFibreForwardScatter.rgb;
	// PER STRAND (#1558): the neighbours a light crossed to reach this strand
	// are its own coat, with its pigment, and forward what their albedo lets
	// through -- the strand's colour over the base's, its tint. A black coat
	// forwards nothing; the base fibre's a_f would carry a pale coat's light
	// through it.
	if (u_GroomFibrePigment.w > 0.5)
	{
		forwardScatter *= v_CoatTint;
	}
	// Wet (#1615), the neighbours forward and send back less, as the fibre
	// itself absorbs more.
	forwardScatter = oloGroomWetAlbedo(forwardScatter);
	float densityForward = u_GroomFibreForwardScatter.w;
	vec3 multipleBackScatter = oloGroomWetAlbedo(u_GroomFibreBackScatter.rgb);
	float densityBack = u_GroomFibreBackScatter.w;
	float sinThetaView = clamp(dot(T, V), -1.0, 1.0);
	vec3 perpView = V - (T * sinThetaView);
	float perpViewLength = length(perpView);

	OloGroomLightContext ctx;
	ctx.T = T;
	ctx.V = V;
	ctx.DualScattering = dualScattering;
	ctx.ForwardScatter = forwardScatter;
	ctx.DensityForward = densityForward;
	ctx.MultipleBackScatter = multipleBackScatter;
	ctx.DensityBack = densityBack;
	ctx.SinThetaView = sinThetaView;
	ctx.PerpView = perpView;
	ctx.PerpViewLength = perpViewLength;

	// THE LIGHTS, AS THE BODY BESIDE THE COAT TAKES THEM (#1618). With the
	// clustered lists live (Forward+, enough lights to pass its threshold) the
	// multi-light buffer is walked for its directional lights only -- they lead
	// it -- and every point, spot and sphere light comes from this fragment's
	// cluster, exactly as PBR_MultiLight.glsl splits them. Everywhere else the
	// whole buffer, as before. A fur fragment then costs the lights near it, not
	// every light in the scene.
	bool clustered = fplus_Params.z != 0u;
	int lightCount = clustered ? min(u_DirectionalLightCount, MAX_LIGHTS) : min(u_LightCount, MAX_LIGHTS);
	for (int i = 0; i < MAX_LIGHTS; ++i)
	{
		if (i >= lightCount)
		{
			break;
		}
		oloGroomShadeLight(u_Lights[i], i, fibre, ctx, total, multiple);
	}
	if (clustered)
	{
		uvec2 cluster = fplusGetTileData(-(u_View * vec4(v_WorldPos, 1.0)).z);
		for (uint k = 0u; k < cluster.y; ++k)
		{
			oloGroomShadeLight(oloGroomClusterLight(fplusLightIndices[cluster.x + k]), -1, fibre, ctx, total,
			                   multiple);
		}
	}

	g_GroomDirectShading.Single.R = total.R * fibre.Intensity;
	g_GroomDirectShading.Single.TT = total.TT * fibre.Intensity;
	g_GroomDirectShading.Single.TRT = total.TRT * fibre.Intensity;
	g_GroomDirectShading.Single.Residual = total.Residual * fibre.Intensity;
	g_GroomDirectShading.Multiple = multiple * fibre.Intensity;

	// THE ENVIRONMENT, through the SAME material parameters and the same
	// attenuations the loop above used — criterion 4's consistency as an
	// identity rather than a promise. The irradiance cube stores E/pi, which is
	// already the average radiance the uniform-environment approximation wants;
	// see oloGroomFibreEnvironmentRadiance for why there is no 1/pi (#1450).
	//
	// Sampled along the fibre's EYE-FACING NORMAL, the direction in the plane
	// perpendicular to the strand that points at the viewer, from the rung the
	// body's ambient ladder picks (oloGroomAmbientPair, #1618).
	float sinThetaO = clamp(dot(T, V), -1.0, 1.0);
	vec3 perpV = V - (T * sinThetaO);
	if (length(perpV) > 1e-6)
	{
		vec3 envDir = normalize(perpV);
		// THE AVERAGE RADIANCE along the eye-facing normal and behind it
		// (#1618), from the rung the body's ambient ladder selects with the
		// controls the deferred pass, the terrain and the foliage read --
		// the probe volume where one covers the strand, else the sky's cube
		// at the sky's IBL intensity, else the flat fill.
		vec3 averageRadiance;
		vec3 behindRadiance;
		oloGroomAmbientPair(v_WorldPos, envDir, V, u_IrradianceMap, u_GroomAmbient.x > 0.5, u_GroomAmbient.y > 0.5,
		                    u_GroomFibreLobe.w, averageRadiance, behindRadiance);

		// The environment is occluded by the coat too, and along the SAME
		// direction it is sampled from — so this is the one extra march that is
		// consistent with the term it attenuates rather than an invented
		// ambient-occlusion factor. A strand buried in the coat sees the sky
		// through the coat; one on the surface sees it directly.
		//
		// THE BODY TAKES A SHARE OF THE LOBE, not of one ray (#1533). No map
		// answers for the sky, and a ray along the eye-facing normal hardly ever
		// crosses the body -- the fur a viewer sees is on its near side -- yet
		// at the silhouette the body fills half the lobe and behind the fibre
		// most of it. The body texel holds the sky it leaves, baked from every
		// direction, and that share scales each side's light. Each side reads it
		// where that side's march starts: the viewer side at the lock's surface
		// out along it (oloGroomLockSkyDepth; at the lock's axis the body hides
		// more of the sky than at the strands a viewer sees of it), the far
		// side at the drawn tube's surface.
		bool envBody = oloGroomCoatHoldsBody();
		float envBodyShadow = 1.0;
		float behindBodyShadow = 1.0;
		if (envBody)
		{
			vec3 envScaled = mat3(u_GroomCoatWorldToObject) * envDir;
			vec3 envObject = normalize(oloGroomQuatRotate(v_CoatRestFrame, envScaled));
			// World metres to the rest volume's object units, as in the march.
			// The far side reads where its own march starts, the drawn tube's
			// surface (see `behindTau` below).
			float envTube = oloGroomLockSkyDepth() * length(envScaled);
			float behindTube = max(v_TubeRadius, 0.0) * length(envScaled);
			vec3 frontUvw = (v_CoatRestPos + (envObject * envTube) - u_GroomCoatBoundsMin.xyz) * u_GroomCoatInvExtent.xyz;
			vec3 behindUvw = (v_CoatRestPos - (envObject * behindTube) - u_GroomCoatBoundsMin.xyz) * u_GroomCoatInvExtent.xyz;
			envBodyShadow = oloGroomBodySkyVisibility(texture(u_GroomCoatBody, frontUvw), envObject);
			behindBodyShadow = oloGroomBodySkyVisibility(texture(u_GroomCoatBody, behindUvw), -envObject);
		}
		// THE COOKED DEPTH WHERE THE MARCH CANNOT RESOLVE THE COAT (#1815).
		// The march samples the coat at the midpoint of each step, so it sees
		// the coat around this fragment only while half a step is shorter than
		// the coat is deep. Past that -- a short coat or a mane at the shipped
		// coat-shadow LOD, where a step is tens of centimetres -- what it
		// returns is where its midpoints fell, differently for a strand bake
		// and a card bake (the card tier kept up to 2.2x its strands' sky). The
		// gate hands those fragments the depth the cook measured on a
		// converged volume instead (include/GroomAmbientDepth.glsl), on BOTH
		// tiers: a card's cooked depth is its members' visibility-weighted
		// mean, which is the lock share below already taken, so the share
		// fades out with the march it corrects. A converged volume's step is
		// under every resolve length, the gate is 0 and this block is the march
		// alone. Fully gated, neither the viewer-side march nor the lock's
		// runs. Under dual scattering the far half below takes its own cooked
		// depth, the coat behind the fibre, under the same gate (#1898).
		//
		// NOT IN A VOLUME THAT HOLDS THE BODY (a rest bake over a bound
		// surface). There the body texel and the forwarded light behind the
		// fibre are read from the same coarse volume, and at the shipped
		// coat-shadow LOD they let through more sky than converged; the
		// march's own darkening cancelled that, and the cooked depth would not
		// (short coat strands 1.24x their converged sky, against 1.07 with the
		// march). Such a coat keeps the march until that term is fixed
		// (#1922; groom-card-coverage-details.md rule 11).
		float ambientGate = 0.0;
		if (u_GroomCoatModes.x != OLO_GROOM_COAT_MODE_NONE && (u_GroomFibreModes.w & OLO_GROOM_SUBSTITUTE_NO_MARCH) == 0 &&
		    !envBody)
		{
			ambientGate = oloGroomAmbientDepthGate(u_GroomCoatInvExtent.w, v_AmbientDepth.y);
		}
		float envBodyTau = 0.0;
		float envTau = 0.0;
		// A card's lock: what its members see of the sky, weighted by how
		// well the viewer sees them. 1 on the strand tier.
		float lockFront = 1.0;
		if (ambientGate < 1.0)
		{
			envTau = oloGroomCoatTauAndBodyFrom(envDir, oloGroomLockSkyDepth(), false, envBodyTau);
			lockFront = oloGroomLockHalfTransmittance(envDir);
		}
		float lockFrontShare = 0.5 * (1.0 + (lockFront * lockFront));
		if (ambientGate > 0.0)
		{
			envTau = oloGroomAmbientDepthBlend(envTau, v_AmbientDepth.x, u_GroomRampWidth.y, ambientGate);
			lockFrontShare = mix(lockFrontShare, 1.0, ambientGate);
		}
		float envShadow = oloGroomCoatTransmittance(envTau, u_GroomCoatBoundsMin.w);
		OloGroomFibreLobes ambient = oloGroomFibreConstantLobes();
		if ((u_GroomFibreModes.w & OLO_GROOM_SUBSTITUTE_CONSTANT_FIBRE) == 0)
		{
			ambient = oloGroomFibreAmbientResponse(fibre, sinThetaO);
		}
		if (!dualScattering)
		{
			// Single scattering has no far half: every path, TT included,
			// takes the one viewer-side march (the uniform approximation), so
			// the share that weights that march scales the whole term.
			oloGroomAccumulate(total, ambient, averageRadiance * (envShadow * lockFrontShare * envBodyShadow));
		}
		else
		{
			// IN A COAT THE SKY IS NOT ALL AROUND THE FIBRE. The uniform
			// approximation hands every path its albedo, TT included — and TT is
			// light from BEHIND the fibre, which on a coat is more coat and then
			// the body. So the paths split by where they look: R and TRT, and
			// half the isotropic residual, see the sky on the viewer's side
			// through the coat above; TT and the other half see it behind,
			// through the coat below.
			//
			// BEHIND, ONLY THE UNSCATTERED PART -- unless the volume holds the
			// body (#1533). A volume of strands alone lets a ray through the
			// coat's roots carry on through the body, find a second coat and
			// read the sky beyond it. Counting what pale fibres forward along
			// that ray would light the front of the dog with the sky behind it;
			// the colourless transmittance does not, because the two root layers
			// stop it. With the body in the volume that ray is stopped by the
			// body, and what the coat forwards along a ray the body does not
			// stop -- out through a fringe, past a leg -- is light that is there.
			vec3 envForwarded = max(oloGroomCoatForwardTransmittance(envTau, u_GroomCoatBoundsMin.w, forwardScatter) -
			                            vec3(envShadow),
			                        vec3(0.0));
			// `frontSky` is the coat's viewer-side sky; only the paths that look
			// out through this lock's near half (R, TRT, half the residual)
			// take its share.
			vec3 frontSky = averageRadiance * (vec3(envShadow) + (envForwarded * densityForward)) * envBodyShadow;
			vec3 front = frontSky * lockFrontShare;

			// THE FAR HALF TAKES NO LOCK SHARE, and marches from the drawn
			// tube's surface as rule 4a's lights do (#1625). The derived qf*qb
			// of the far surface's sky over-darkened the cards under dual
			// scattering (card over strand 0.903 long coat, 0.848 short coat on
			// a converged volume, where master's shader read 1.094 and 1.296);
			// this form reads 1.006 and 0.972
			// (groom-card-coverage-details.md rule 10).
			//
			// WHERE THE MARCH CANNOT RESOLVE THE COAT, THE COOKED FAR DEPTH
			// (#1898). The march behind the fibre has the viewer side's fault:
			// its first midpoint lands past the coat it starts in, differently
			// for a strand bake and a card bake. The cook measured the coat
			// behind the point over the same views, so the same gate hands it
			// over. ONE DEPTH STANDS FOR BOTH BAKE MODES: this march never
			// counts the body (`false` below), so in a volume that holds one it
			// still runs on through the animal to the coat on its other side,
			// and the cooked depth is that -- the coat alone through the whole
			// volume. Today only a volume with no body takes it: where one holds
			// the body the gate above stays shut (#1922).
			vec3 behindDir = -envDir;
			float behindBodyTau = 0.0;
			float behindTau = 0.0;
			if (ambientGate < 1.0)
			{
				behindTau = oloGroomCoatTauAndBody(behindDir, false, behindBodyTau);
			}
			if (ambientGate > 0.0)
			{
				behindTau = oloGroomAmbientDepthBlend(behindTau, v_AmbientDepth.z, u_GroomRampWidth.y, ambientGate);
			}
			float behindShadow = oloGroomCoatTransmittance(behindTau, u_GroomCoatBoundsMin.w);
			vec3 behindArriving = vec3(behindShadow);
			if (envBody)
			{
				behindArriving += max(oloGroomCoatForwardTransmittance(behindTau, u_GroomCoatBoundsMin.w, forwardScatter) -
				                          vec3(behindShadow),
				                      vec3(0.0)) *
				                  densityForward;
			}
			vec3 behind = behindRadiance * behindArriving * behindBodyShadow;

			total.R += ambient.R * front;
			total.TRT += ambient.TRT * front;
			total.TT += ambient.TT * behind;
			total.Residual += ambient.Residual * (0.5 * (front + behind));
			// The sky's back-scatter: the lobe integrates to A_b over a uniform
			// hemisphere, times cos(theta_o) as every ambient path here is.
			//
			// ONLY AS MUCH AS THERE IS COAT BEHIND TO RETURN IT (#1558). A_b is
			// the light a deep coat behind the strand sends back; where the march
			// behind leaves the coat into the sky (a fringe, an ear's edge, the
			// tail's plume) that light goes on, and TT already counts the sky it
			// meets. Without the share, a thin part counted the same light twice
			// and a coat of clear fibres read brighter than the sky lighting it.
			float cosThetaO = sqrt(max(0.0, 1.0 - (sinThetaO * sinThetaO)));
			//
			// The coat behind returns sky that reached it through the coat's
			// own surface, not through this lock's near half: `frontSky`, with
			// no lock share.
			multiple += multipleBackScatter * (densityBack * cosThetaO * (1.0 - behindShadow)) * frontSky;
		}
	}

	// Intensity multiplies AFTER the lobes are separated, so a debug capture of
	// one lobe is exposed the same way the full frame is.
	OloGroomShading shading;
	shading.Single.R = total.R * fibre.Intensity;
	shading.Single.TT = total.TT * fibre.Intensity;
	shading.Single.TRT = total.TRT * fibre.Intensity;
	shading.Single.Residual = total.Residual * fibre.Intensity;
	shading.Multiple = multiple * fibre.Intensity;
	return shading;
}

// The coat tint (#1251) and the debug selection, together, because the tint
// is PIGMENT: it colours every path that entered a fibre and not R, which is
// the cuticle's surface reflection and carries the light's colour — the white
// sheen on a golden coat. Tinting R as well (#1251's first form) coloured the
// sheen with the coat and left the coat looking matte.
//
// PER STRAND (#1558) the pigment is already inside the fibre
// (oloGroomFibreFromUniforms): the paths through it are not tinted again. The
// coat's back-scatter is still: it is the neighbours' albedo, which the tint
// scales as the forwarded light's (oloGroomShadeFibre).
vec3 oloGroomComposite(OloGroomShading shading, int debugMode, vec3 coatTint)
{
	// Wet (#1615): the pigment's colour darkens and saturates with the fibre.
	// Per strand it is already inside sigma_a, which the wet scale took.
	vec3 tint = oloGroomWetAlbedo(coatTint);
	vec3 pathTint = (u_GroomFibrePigment.w > 0.5) ? vec3(1.0) : tint;
	OloGroomFibreLobes tinted = shading.Single;
	tinted.TT *= pathTint;
	tinted.TRT *= pathTint;
	tinted.Residual *= pathTint;
	vec3 multiple = shading.Multiple * tint;
	if (debugMode == OLO_GROOM_FIBRE_DEBUG_MULTIPLE)
	{
		return multiple;
	}
	vec3 single = oloGroomFibreSelect(tinted, debugMode);
	return (debugMode == OLO_GROOM_FIBRE_DEBUG_FULL) ? (single + multiple) : single;
}

void main()
{
	float alpha = clamp(v_Alpha, 0.0, 1.0);
    if (u_GroomSoftIntersection.x > 0.0)
    {
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        float depth = texelFetch(u_GroomSceneDepth, pixel, 0).r;
        // Ignore only this coat's bound body. Other scene geometry remains
        // a contact, and water still supplies its own independent depth.
        if (u_GroomIDs.y != -1 && texelFetch(u_GroomSceneEntity, pixel, 0).r == u_GroomIDs.y)
            depth = 1.0;
        if (u_GroomSoftIntersection.z > 0.5)
            depth = min(depth, texelFetch(u_GroomWaterSurfaceDepth, pixel, 0).r);
        if (depth < 1.0)
        {
            float separation = oloGroomViewDistance(depth, u_ProjectionForReconstruction) -
                               oloGroomViewDistance(gl_FragCoord.z, u_ProjectionForReconstruction);
            alpha *= oloGroomIntersectionCoverage(separation, u_GroomSoftIntersection.x,
                                                  v_Coords.x, u_GroomSoftIntersection.y);
        }
    }

	// THE LOD CROSS-FADE (#1612), before any other coverage decision. A fading
	// coat is drawn as two requests, one per tier, and this keeps each pixel in
	// exactly one of them; the prepass and the shading pass make the same call,
	// so the depth they agree on is the surviving tier's. Per pixel at render
	// resolution, per frame, so TAA integrates the screen door into the blend.
	if (!oloGroomCrossFadeKeeps(uint(floor(gl_FragCoord.x)), uint(floor(gl_FragCoord.y)),
	                            uint(u_GroomModeFrame.y), u_GroomCrossFade))
	{
		discard;
	}

	if (u_GroomModeFrame.x == OLO_GROOM_MODE_STOCHASTIC_ALPHA)
	{
		// The fragment survives when the hash falls under its coverage, so the
		// expectation of the surviving set IS the coverage. gl_FragCoord is in
		// pixels with a half-pixel offset, so the floor gives an integer pixel
		// index.
		//
		// That index is NOT guaranteed to be the row the CPU coverage model calls
		// the same pixel: gl_FragCoord.y is bottom-up on OpenGL and top-down on
		// Vulkan, while GroomCoverage::ProjectGroom flips Y to match the PNG
		// convention. Deliberately not reconciled — what the estimator needs is a
		// value decorrelated per pixel, per frame and per segment, and the row
		// convention changes WHICH pixel draws which sample, not the distribution
		// or any statistic measured from it. What must agree exactly is the hash
		// FUNCTION, and GroomStrandGpuParityTest pins that against this very
		// include, texel for texel.
		uint px = uint(floor(gl_FragCoord.x));
		uint py = uint(floor(gl_FragCoord.y));
		float threshold = oloGroomStochasticHash(px, py, uint(u_GroomModeFrame.y), v_SegmentId,
		                                         uint(u_GroomModeFrame.z));
		if (threshold >= alpha)
		{
			discard;
		}
	}
	else
	{
		if (alpha < u_GroomRampWidth.w)
		{
			discard;
		}
	}

	// THE DEPTH PREPASS (#1533 E1). GroomRenderPass draws every coat twice with
	// this program: first with colour writes off and .w set, which decides
	// coverage above and writes depth, then with depth EQUAL and depth writes
	// off, which shades only the fragment that won. The coverage decision is a
	// pure function of the fragment (its pixel, frame, segment and alpha), so
	// the second draw keeps exactly the fragments the first did, and the same
	// program computes the same depth in both. A dense coat overlaps itself
	// tens of times per pixel; without this, every layer was shaded in full.
	if (u_GroomModeFrame.w != 0)
	{
		return;
	}

	// GEOMETRIC ramp only — see the file header. v_Coords.x is the root-to-tip
	// parameter, so a groom imported tip-first reads inverted here exactly as
	// it does in the debug preview.
	//
	// AND IT IS BYPASSED ONCE COAT SHADOWING IS ACTIVE (#1248). The ramp exists
	// because "a strand is darker near the root because it is deeper in the
	// coat" — which is precisely what the density volume now measures, per
	// fragment and per light, instead of assuming. Keeping both would darken
	// the roots twice, and the issue's scope note forbids exactly that kind of
	// double count. A coat with no volume keeps the ramp, so every capture
	// #1246 and #1247 committed still means what it meant.
	float ramp = mix(u_GroomRampWidth.x, 1.0, clamp(v_Coords.x, 0.0, 1.0));
	// BOTH conditions, not just the coat mode. The coat term is applied inside
	// oloGroomShadeFibre(), which only runs on a LIT groom — so bypassing the
	// ramp on an unlit one would remove the only depth cue it has and put
	// nothing in its place, leaving a flat coat that is darker nowhere.
	if (u_GroomFibreModes.x != 0 && u_GroomCoatModes.x != OLO_GROOM_COAT_MODE_NONE)
	{
		ramp = 1.0;
	}

	vec3 colour;
	if (u_GroomFibreModes.x != 0)
	{
		if (u_GroomFibreModes.z == OLO_GROOM_FIBRE_DEBUG_TANGENT)
		{
			// The tangent frame, remapped to [0, 1]. The one input every lobe
			// shares, so a coat that shades wrong everywhere is checked here
			// first — and it is a diagnostic, so it deliberately ignores the
			// ramp and the intensity.
			colour = (normalize(v_WorldTangent) * 0.5) + 0.5;
		}
		else
		{
			// The ramp still applies: it is a property of the CURVE (a strand
			// is darker near the root because it is deeper in the coat), not of
			// the lighting, and dropping it when the material arrives would
			// make the two paths differ by more than the lighting.
			OloGroomShading shading = oloGroomShadeFibre();
			colour = oloGroomComposite(shading, u_GroomFibreModes.z, v_CoatTint) * ramp;

			// THE LIGHTING TAP (#1526). A coat is composited after the deferred
			// lighting pass, so without its own split it carried its full colour
			// into every tap and the five taps counted it five times. R is the
			// cuticle's surface reflection, the specular term; what entered the
			// fibre (TT, TRT, the residual and the coat's multiple scattering)
			// is the diffuse one. Lights are direct, the environment indirect.
			// The composite is linear, so the four terms sum to `colour`.
			if (u_GroomFibreModes.z == OLO_GROOM_FIBRE_DEBUG_FULL)
			{
				OloGroomShading ambient;
				ambient.Single.R = shading.Single.R - g_GroomDirectShading.Single.R;
				ambient.Single.TT = shading.Single.TT - g_GroomDirectShading.Single.TT;
				ambient.Single.TRT = shading.Single.TRT - g_GroomDirectShading.Single.TRT;
				ambient.Single.Residual = shading.Single.Residual - g_GroomDirectShading.Single.Residual;
				ambient.Multiple = shading.Multiple - g_GroomDirectShading.Multiple;
				vec3 direct = oloGroomComposite(g_GroomDirectShading, OLO_GROOM_FIBRE_DEBUG_FULL, v_CoatTint) * ramp;
				vec3 indirect = oloGroomComposite(ambient, OLO_GROOM_FIBRE_DEBUG_FULL, v_CoatTint) * ramp;
				vec3 directSpecular = g_GroomDirectShading.Single.R * ramp;
				vec3 indirectSpecular = ambient.Single.R * ramp;
				oloRecordLightingTapTerms(direct - directSpecular, directSpecular, indirect - indirectSpecular,
				                          indirectSpecular, vec3(0.0));
			}
			else
			{
				oloRecordLightingTapTerms(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), colour);
			}
		}
	}
	else
	{
		colour = oloGroomWetAlbedo(u_GroomColor.rgb) * ramp;
	}

	// THE COAT TINT (#1251), applied LAST and to the shaded result — the root
	// tint at the follicle, the tip tint at the end, interpolated between (#1533).
	//
	// It multiplies the exit radiance rather than modulating the fibre's
	// sigma_a, and that is an APPROXIMATION, stated here rather than left to be
	// discovered: a real pigment variation would change the absorption inside
	// each fibre and therefore the hue of the TT lobe differently from the R
	// lobe. Doing it properly means a per-strand sigma_a, which means editing
	// include/GroomFibreCommon.glsl — #1247's model, which #1255 is validating
	// against independent references at the time of writing. The approximation
	// is what a per-strand albedo variation buys at zero risk to that work; the
	// exact version belongs with whoever next opens the BCSDF.
	//
	// The TANGENT diagnostic is deliberately left untinted: it is a picture of a
	// geometric input, and colouring it by the coat would make a tint look like
	// a broken tangent frame.
	//
	// A LIT groom is tinted inside oloGroomComposite, path by path; this is the
	// UNLIT one, whose neutral ramp has no paths to tell apart.
	if (u_GroomFibreModes.x == 0)
	{
		colour *= oloGroomWetAlbedo(v_CoatTint);
	}
	// An unlit coat and the tangent diagnostic are not lit, so the whole
	// colour is the tap's remainder, as emission is.
	if (u_GroomFibreModes.x == 0 || u_GroomFibreModes.z == OLO_GROOM_FIBRE_DEBUG_TANGENT)
	{
		oloRecordLightingTapTerms(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), colour);
	}

	o_Color = vec4(oloLightingTapOutput(colour, u_LightingTap), 1.0);
	o_EntityID = u_GroomIDs.x;
	o_ViewNormal = octEncode(normalize(v_ViewNormal));

	vec2 ndcCurr = v_ClipCurr.xy / max(v_ClipCurr.w, 1e-6);
	vec2 ndcPrev = v_ClipPrev.xy / max(v_ClipPrev.w, 1e-6);
	// .b is the strand's WIDENED alpha — the fraction of this pixel the
	// strand covers (#1256). A sub-pixel strand is widened to one pixel and
	// pays for it in alpha, so this is coverage by construction; see
	// Groom/GroomCoverage.h. Under StochasticAlpha it is also the value that
	// moves every frame, which the reactive term's dead band must ignore.
	// .a is the material profile, which a strand does not have: 0, or under
	// StochasticAlpha the mark that says this coverage is one draw of an
	// estimator, for TAA (include/SurfaceCoverageMark.glsl, #1552).
	float profile = (u_GroomModeFrame.x == OLO_GROOM_MODE_STOCHASTIC_ALPHA) ? OLO_STOCHASTIC_COVERAGE_MARK : 0.0;
	o_Velocity = vec4(oloVelocityFromNdc(ndcCurr, ndcPrev), alpha, profile);

	// "No skin diffusion here." Attachment 4 is undefined unless written, and
	// an unwritten one is blurred into scene colour by SkinDiffusion.glsl.
	o_SkinDiffuse = vec4(0.0);
}
