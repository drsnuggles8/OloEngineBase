#ifndef OLO_SURFACE_FACING_GLSL
#define OLO_SURFACE_FACING_GLSL

// =============================================================================
// SurfaceFacing.glsl — which side of a surface a fragment shows, and the normal
// for that side (issue #2155). ONE definition for every PBR mesh path: forward,
// its depth-normal prepass, the G-Buffer writers and both virtual-geometry rasters.
//
// A two-sided material is drawn without culling, so its back faces reach the
// fragment stage with a vertex normal that points away from the camera. Lit with
// that normal, N.V is negative, Fresnel saturates and a red dielectric turns into
// a mirror of the sky. glTF asks for the flip: on a doubleSided material "the
// back-face MUST have its normals reversed before the lighting equation is
// evaluated".
//
// THE FINISHED NORMAL IS REVERSED, after normal mapping. The tangent frame belongs
// to the surface (applyNormalMapTBN), so the mapped normal describes the front of
// the sheet, and its negation is the same sheet seen from behind: a bump becomes a
// dent. Reversing the vertex normal BEFORE mapping would keep the map's xy tilt and
// show the dent as a second bump.
//
// Winding, not dot(N, V): an interpolated normal on a smooth silhouette may lean a
// little away from the camera on a FRONT face, and turning it round there would draw
// a rim along every curved edge. Foliage uses its own rule on purpose
// (include/FoliageSurface.glsl, oloFoliageFaceNormal).
//
// Needs kDegenerateEpsilon from include/PBRCommon.glsl.
// =============================================================================

// `frontFacing` is gl_FrontFacing, or the software raster's equivalent. A mirrored
// instance (negative determinant) reverses the winding of every triangle and leaves
// the normals pointing outwards, so facing reads the wrong way round there.
//
// A pass that draws these shaders with a CAPTURE projection must record
// RHI::CaptureFrontFaceForBackend's winding, or every face reads as a back face on
// Vulkan (docs/agent-rules/capture-paths-take-the-projection-seam.md).
bool oloIsBackFace(bool frontFacing, mat4 objectToWorld)
{
    bool mirrored = determinant(mat3(objectToWorld)) < 0.0;
    return frontFacing == mirrored;
}

// The shading normal of the side being shown. `vertexNormal` is the raw interpolated
// normal: when it is degenerate, sanitizeSurfaceNormal already answered with a normal
// that faces the viewer, and that one must not be reversed.
vec3 oloFacingNormal(vec3 shadingNormal, vec3 vertexNormal, bool backFace)
{
    return (backFace && dot(vertexNormal, vertexNormal) > kDegenerateEpsilon) ? -shadingNormal : shadingNormal;
}

#endif // OLO_SURFACE_FACING_GLSL
