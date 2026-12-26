// Whose pixel a decal is about to paint (u_DecalReceiver), shared by Decal.glsl and Decal_OIT.glsl.
//
// A decal's box reaches up through everything that stands on its ground. u_DecalReceiver.x is the
// one entity a ground mark covers, u_DecalReceiver.y the plants it leaves out, -1 for neither. A
// terrain data overlay has only the second: it tints a roof but no tree. Plants belong to the
// terrain's entity and write an ID of their own, -2 - the terrain's (PlantEntityID.h).
//
// A crown cannot be judged by the direction of its faces. The direction comes from the depth of
// the pixel's 2x2 quad, and in a crown the quad's four depths lie on four leaves, so the answer is
// noise that changes with every step of the camera, the wind and the temporal jitter (#2282). The same quad
// spoils a ground pixel beside a crown: its direction and its mip level are taken across the gap.
// oloDecalBesidePlants finds those, and the shader trusts neither there.
//
// Needs u_DecalReceiver and u_DecalSceneEntity. Only texelFetch: legal after a discard.
#ifndef OLO_DECAL_RECEIVER_ENTITY_GLSL
#define OLO_DECAL_RECEIVER_ENTITY_GLSL

bool oloDecalPaintsEntity(int entity)
{
    if (u_DecalReceiver.y != -1 && entity == u_DecalReceiver.y)
        return false;
    return u_DecalReceiver.x == -1 || entity == u_DecalReceiver.x;
}

// A pixel of the terrain that shares its derivative quad with one of the terrain's plants.
bool oloDecalBesidePlants(int entity, ivec2 pixel)
{
    if (u_DecalReceiver.y == -1 || entity != -2 - u_DecalReceiver.y)
        return false;
    // Quads start at even pixels; the last column or row of an odd frame has no partner.
    ivec2 last = textureSize(u_DecalSceneEntity, 0) - 1;
    ivec2 other = min(pixel ^ 1, last);
    return texelFetch(u_DecalSceneEntity, ivec2(other.x, pixel.y), 0).r == u_DecalReceiver.y ||
           texelFetch(u_DecalSceneEntity, ivec2(pixel.x, other.y), 0).r == u_DecalReceiver.y ||
           texelFetch(u_DecalSceneEntity, other, 0).r == u_DecalReceiver.y;
}

#endif
