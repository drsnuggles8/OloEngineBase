// =============================================================================
// GroomAmbientDepthParityProbe.glsl
//
// Dumps include/GroomAmbientDepth.glsl's unpack, gate and blend -- the exact
// functions GroomStrand.glsl calls -- over a grid of every code, so the C++
// twins in OloEngine/Groom/GroomAmbientDepth.{h,cpp} can be compared against
// the REAL COMPILED SHADER, texel for texel (#1815).
//
// WHY THIS EXISTS. The cook writes a u16 a point and the strand pass reads it
// back as a float lane; the two sides share nothing but a layout written down
// twice. A code decoded differently on the GPU is a coat whose sky is wrong at
// range by a factor nothing else measures, and a gate mirrored wrong moves the
// converged cells the cooked term must never touch.
//
// A pure function dump: it asserts nothing. The C++ side reproduces the grid
// and diffs.
//
// Parameterisation, 256 x 256 integer texels:
//   x = the tau code, y = the resolve-length code; the lane is y * 256 + x,
//       which is every code a cooked point can carry and, on row 0, every "not
//       cooked" one.
//   R, G = oloGroomAmbientDepthUnpack(lane)
//   B    = oloGroomAmbientDepthGate(step, G), step = 1e-4 * 2^(x / 16): the
//          sweep of march steps crosses each row's resolve length inside the
//          grid, so the ramp and both of its knees are evaluated
//   A    = oloGroomAmbientDepthBlend(x / 64, R, 0.5 + (y % 4) * 0.5, B)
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

void main()
{
	float px = floor(gl_FragCoord.x);
	float py = floor(gl_FragCoord.y);

	vec2 unpacked = oloGroomAmbientDepthUnpack((py * 256.0) + px);
	float marchStep = 1.0e-4 * exp2(px / 16.0);
	float gate = oloGroomAmbientDepthGate(marchStep, unpacked.y);
	float widthScale = 0.5 + (mod(py, 4.0) * 0.5);
	o_Result = vec4(unpacked, gate, oloGroomAmbientDepthBlend(px / 64.0, unpacked.x, widthScale, gate));
}
