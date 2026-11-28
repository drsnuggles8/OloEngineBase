// =============================================================================
// GroomAmbientDepth.glsl — a coat's cooked ambient self-occlusion. Issue #1815.
//
// TWIN OF OloEngine/Groom/GroomAmbientDepth.{h,cpp}: the code's layout
// (GroomAmbientDepth::Pack), the gate (Gate) and the blend (BlendTau). Change
// one side and the other in the same commit; GroomAmbientDepthParityTest
// compiles this file and compares all three.
//
// WHAT THE LANE CARRIES. Each ribbon corner's a_Coords.y is its point's cooked
// code as a float: the low byte the ambient optical depth TAU (the fibre
// crossings between the point and the open sky, as a converged volume march
// reads them), the high byte the RESOLVE LENGTH (the march step past which the
// coat volume no longer resolves the coat around the point). A high byte of
// zero is "not cooked", and reads as a resolve length of zero, which closes the
// gate: the fragment keeps its march.
//
// UNPACK PER VERTEX, INTERPOLATE THE PAIR. The code is a bit pattern; only the
// decoded tau and length may cross the rasterizer.
// =============================================================================

#ifndef OLO_GROOM_AMBIENT_DEPTH_GLSL
#define OLO_GROOM_AMBIENT_DEPTH_GLSL

// GroomAmbientDepth::kMaxTau and 1 - exp(-kMaxTau), the tau code's full scale.
const float OLO_GROOM_AMBIENT_MAX_TAU = 5.5;
const float OLO_GROOM_AMBIENT_TAU_SCALE = 0.99591322856;
// GroomAmbientDepth::kMinResolveLength and kResolveCodesPerOctave.
const float OLO_GROOM_AMBIENT_MIN_LENGTH = 1.0e-4;
const float OLO_GROOM_AMBIENT_CODES_PER_OCTAVE = 16.0;

// (tau, resolve length) from the lane; (0, 0) where nothing is cooked.
vec2 oloGroomAmbientDepthUnpack(float lane)
{
	// Also catches NaN, which fails the comparison: not cooked.
	if (!(lane >= 256.0))
	{
		return vec2(0.0);
	}
	float code = floor(min(lane, 65535.0) + 0.5);
	float lengthCode = floor(code / 256.0);
	float tauCode = code - (lengthCode * 256.0);
	float tau = -log(1.0 - ((tauCode / 255.0) * OLO_GROOM_AMBIENT_TAU_SCALE));
	float resolveLength = OLO_GROOM_AMBIENT_MIN_LENGTH * exp2((lengthCode - 1.0) / OLO_GROOM_AMBIENT_CODES_PER_OCTAVE);
	return vec2(tau, resolveLength);
}

// How much of the cooked depth a fragment takes: 0 while the march step is no
// longer than the resolve length, 1 from twice it. A midpoint march puts its
// first sample half a step out, and the resolve length is twice a layer's
// thickness, so the ramp starts where that sample leaves the coat.
float oloGroomAmbientDepthGate(float marchStep, float resolveLength)
{
	if (!(marchStep > 0.0) || !(resolveLength > 0.0) || isinf(marchStep))
	{
		return 0.0;
	}
	return clamp((marchStep / resolveLength) - 1.0, 0.0, 1.0);
}

// The optical depth the ambient term attenuates by. The groom's width scale
// multiplies every fibre's cross-section, and so every crossing count.
float oloGroomAmbientDepthBlend(float marchedTau, float cookedTau, float widthScale, float gate)
{
	float cooked = max(cookedTau, 0.0) * max(widthScale, 0.0);
	return mix(marchedTau, cooked, clamp(gate, 0.0, 1.0));
}

#endif // OLO_GROOM_AMBIENT_DEPTH_GLSL
