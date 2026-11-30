// =============================================================================
// GroomAmbientDepth.glsl — a coat's cooked ambient self-occlusion. Issues
// #1815 and #1898.
//
// TWIN OF OloEngine/Groom/GroomAmbientDepth.{h,cpp}: the code's layout
// (GroomAmbientDepth::Pack), the gate (Gate) and the blend (BlendTau). Change
// one side and the other in the same commit; GroomAmbientDepthParityTest
// compiles this file and compares all three.
//
// WHAT THE LANE CARRIES. Each ribbon corner's a_Coords.y is its point's cooked
// code, bit for bit (GroomAmbientDepth::ToVertexLane):
//
//   bits  0..7   TAU, the ambient optical depth: the fibre crossings between
//                the point and the open sky, as a converged volume march reads
//                them
//   bits  8..15  FAR TAU, the coat behind the fibre as a coat volume with no
//                body in it is marched (#1898)
//   bits 16..22  FAR TAU TO THE BODY, the coat behind the fibre as far as the
//                skin: what a volume that holds the body is marched to
//   bits 23..30  64 + the RESOLVE LENGTH's code (1..127): the march step past
//                which the coat volume no longer resolves the coat around the
//                point
//
// The resolve length sits in the float's exponent so that every cooked code
// is a normal number: a vertex pipeline may flush a denormal and need not
// keep a NaN's bits. An exponent of 64 or less (the float 0.0 among them) is
// "not cooked": no depths, a resolve length of zero, and the gate stays shut,
// so the fragment keeps its march.
//
// UNPACK PER VERTEX, INTERPOLATE THE FOUR. The code is a bit pattern; only
// the decoded depths and length may cross the rasterizer.
// =============================================================================

#ifndef OLO_GROOM_AMBIENT_DEPTH_GLSL
#define OLO_GROOM_AMBIENT_DEPTH_GLSL

// GroomAmbientDepth::kMaxTau and 1 - exp(-kMaxTau), the tau code's full scale.
const float OLO_GROOM_AMBIENT_MAX_TAU = 5.5;
const float OLO_GROOM_AMBIENT_TAU_SCALE = 0.99591322856;
// GroomAmbientDepth::kMinResolveLength, kResolveCodesPerOctave, kResolveCodeMax
// and kLaneExponentBias.
const float OLO_GROOM_AMBIENT_MIN_LENGTH = 1.0e-3;
const float OLO_GROOM_AMBIENT_CODES_PER_OCTAVE = 12.0;
const uint OLO_GROOM_AMBIENT_LENGTH_CODE_MAX = 127u;
const uint OLO_GROOM_AMBIENT_EXPONENT_BIAS = 64u;

// One code's tau, of `steps` steps full scale: GroomAmbientDepth::DecodeTau.
float oloGroomAmbientDepthDecodeTau(uint tauCode, float steps)
{
	return -log(1.0 - ((float(tauCode) / steps) * OLO_GROOM_AMBIENT_TAU_SCALE));
}

// (tau, resolve length, far tau, far tau to the body) from the lane; zero
// where nothing is cooked.
vec4 oloGroomAmbientDepthUnpack(float lane)
{
	uint bits = floatBitsToUint(lane);
	uint exponent = (bits >> 23u) & 0xFFu;
	// A sign bit, an exponent of 64 or less (zero, a denormal) and one past the
	// last length code (infinity, a NaN) are none of them a cooked code.
	if ((bits >> 31u) != 0u || exponent <= OLO_GROOM_AMBIENT_EXPONENT_BIAS ||
	    exponent > (OLO_GROOM_AMBIENT_EXPONENT_BIAS + OLO_GROOM_AMBIENT_LENGTH_CODE_MAX))
	{
		return vec4(0.0);
	}
	float lengthCode = float(exponent - OLO_GROOM_AMBIENT_EXPONENT_BIAS);
	float resolveLength = OLO_GROOM_AMBIENT_MIN_LENGTH * exp2((lengthCode - 1.0) / OLO_GROOM_AMBIENT_CODES_PER_OCTAVE);
	return vec4(oloGroomAmbientDepthDecodeTau(bits & 0xFFu, 255.0), resolveLength,
	            oloGroomAmbientDepthDecodeTau((bits >> 8u) & 0xFFu, 255.0),
	            oloGroomAmbientDepthDecodeTau((bits >> 16u) & 0x7Fu, 127.0));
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
