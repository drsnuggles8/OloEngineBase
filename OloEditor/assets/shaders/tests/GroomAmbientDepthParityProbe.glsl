// =============================================================================
// GroomAmbientDepthParityProbe.glsl
//
// Dumps include/GroomAmbientDepth.glsl's unpack, gate and blend -- the exact
// functions GroomStrand.glsl calls -- over a grid of every code, so the C++
// twins in OloEngine/Groom/GroomAmbientDepth.{h,cpp} can be compared against
// the REAL COMPILED SHADER, texel for texel (#1815).
//
// WHY THIS EXISTS. The cook writes a four-byte code a point and the strand
// pass reads it back from a float lane's bits; the two sides share nothing
// but a layout written down twice. A code decoded differently on the GPU is a coat whose sky is wrong at
// range by a factor nothing else measures, and a gate mirrored wrong moves the
// converged cells the cooked term must never touch.
//
// A pure function dump: it asserts nothing. The C++ side reproduces the grid
// and diffs.
//
// Parameterisation, 256 x 128 integer texels:
//   x = the tau code, y = the resolve-length code (0..127; row 0 is an
//       exponent of 64, "not cooked", under every other byte). The far-tau
//       code is (5x + 3y) mod 256 and the far-tau-to-the-body code
//       (7x + 11y) mod 128: each takes every one of its values on every row.
//       The lane is those four fields as GroomAmbientDepth::Pack lays them
//       out, bit-cast to a float.
//   Attachment 0:
//   R, G = oloGroomAmbientDepthUnpack(lane).xy
//   B    = oloGroomAmbientDepthGate(step, G), step = 1e-3 * 2^(x / 24): the
//          sweep of march steps crosses each row's resolve length inside the
//          grid, so the ramp and both of its knees are evaluated
//   A    = oloGroomAmbientDepthBlend(x / 64, R, 0.5 + (y % 4) * 0.5, B)
//   Attachment 1:
//   R, G = oloGroomAmbientDepthUnpack(lane).zw, the two far taus
//   B    = oloGroomAmbientDepthBlend(x / 64, R, 0.5 + (y % 4) * 0.5, gate):
//          the far half's blend, as GroomStrand.glsl calls it
//   A    = the same of G
// =============================================================================

#type vertex
#version 450 core

#ifdef OLO_VULKAN
layout(std430, binding = 57) readonly buffer OloVertexPull
{
	float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
#endif

void main()
{
#ifdef OLO_PULLED_VERTEX
	vec3 a_Position = vec3(b_Vertices.v[gl_VertexIndex * 3 + 0],
	                       b_Vertices.v[gl_VertexIndex * 3 + 1],
	                       b_Vertices.v[gl_VertexIndex * 3 + 2]);
#endif
	gl_Position = vec4(a_Position.xy, 0.0, 1.0);
}

#type fragment
#version 450 core

// Include paths resolve against assets/shaders/, NOT against this file.
#include "include/GroomAmbientDepth.glsl"

layout(location = 0) out vec4 o_Result;
layout(location = 1) out vec4 o_Far;

void main()
{
	float px = floor(gl_FragCoord.x);
	float py = floor(gl_FragCoord.y);
	uint x = uint(px);
	uint y = uint(py);
	uint farCode = ((x * 5u) + (y * 3u)) % 256u;
	uint farToBodyCode = ((x * 7u) + (y * 11u)) % 128u;
	uint code = x | (farCode << 8u) | (farToBodyCode << 16u) | ((64u + y) << 23u);

	vec4 unpacked = oloGroomAmbientDepthUnpack(uintBitsToFloat(code));
	float marchStep = 1.0e-3 * exp2(px / 24.0);
	float gate = oloGroomAmbientDepthGate(marchStep, unpacked.y);
	float widthScale = 0.5 + (mod(py, 4.0) * 0.5);
	o_Result = vec4(unpacked.xy, gate, oloGroomAmbientDepthBlend(px / 64.0, unpacked.x, widthScale, gate));
	o_Far = vec4(unpacked.zw, oloGroomAmbientDepthBlend(px / 64.0, unpacked.z, widthScale, gate),
	             oloGroomAmbientDepthBlend(px / 64.0, unpacked.w, widthScale, gate));
}
