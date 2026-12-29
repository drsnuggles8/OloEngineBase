// FoliageImpostorSampling.glsl — the ONE atlas-sampling body of the octahedral
// impostor card (issue #433), shared by Foliage_Impostor.glsl (forward) and
// Foliage_Impostor_GBuffer.glsl (deferred, #1225). Included by the FRAGMENT
// stage after it has declared: the CameraMatrices and FoliageParams UBO blocks
// and the varyings v_CardWorld, v_CardSway, v_PivotWorld, v_AlphaCutoff, v_Rotation,
// v_Radius, v_MeshCoverage, v_LodSeedFade. Declares the two atlas samplers itself.
//
// SampleImpostorCard() also owns the DISCARD RULE, on purpose. The two paths
// used to disagree: forward discarded on `coverage < cutoff` and past
// ViewDistance, while the deferred copy collapsed the distance fade into
// `coverage * distFade < 0.3` — so the same layer drew a thinner canopy in
// Deferred and the tree line retreated ~7 m earlier (review finding on #1225).
// The forward rule is the visible one (foliage blends are OFF, so the alpha the
// forward card writes was never seen) and it is the rule both paths get.
//
// The atlas albedo already carries the layer tint (ImpostorBaker applies
// BaseColor at bake time) — never re-multiply by a per-instance tint here or
// the card reads far too dark.
//
// Sibling includes resolve inside include/.
#ifndef FOLIAGE_IMPOSTOR_SAMPLING_GLSL
#define FOLIAGE_IMPOSTOR_SAMPLING_GLSL

#include "BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_AlbedoAtlas OLO_HEAP_TEX_2D(0)  // rgb=albedo, a=coverage — TEX_DIFFUSE
// MOVED OFF TEX_USER_0 (10) BY ISSUE #1234. Since the foliage programs gained
// image-based ambient, TEX_USER_0/1/2 carry the engine's IBL trio — irradiance
// and prefilter are samplerCUBEs there — and a sampler2D on 10 in the same
// shader is a WITHIN-SHADER namespace collision, which is the one binding rule
// that actually has to hold (ShaderBindingLayout, namespace note A2): Vulkan's
// single-set model collapses the two. TEX_SPECULAR is unused by every foliage
// program, and CommandDispatch::DrawFoliageLayer binds the atlas there.
#define u_NormalDepthAtlas OLO_HEAP_TEX_2D(1)  // rgb=obj normal, a=depth — TEX_SPECULAR
#else
layout(binding = 0) uniform sampler2D u_AlbedoAtlas;      // rgb=albedo, a=coverage
layout(binding = 1) uniform sampler2D u_NormalDepthAtlas; // rgb=obj normal, a=depth — TEX_SPECULAR
#endif

// The height of a card, in pixels, below which it is drawn at the far level.
#define OLO_IMPOSTOR_FAR_PIXELS 56.0

#include "OctahedralImpostor.glsl"
#include "FoliageInstanceGeometry.glsl"

// Turn a vector about +Y as the near mesh is turned. The atlas is a picture of that
// mesh: turned the other way, a rock face looks into its own slope.
vec3 rotateY(vec3 v, float angle)
{
    return foliageInstanceRotation(angle) * v;
}

struct ImpostorSample
{
    vec3 Albedo;       // atlas albedo, tint already baked in
    float Coverage;    // 3-frame blended coverage (already passed the alpha test)
    vec3 LocalNormal;  // object-space, normalized; rotate by v_Rotation for world
    float NormalLength; // of the averaged normal: 1 = one side, less = many
    float Dist;        // pivot -> camera distance
    float DistFade;    // 1 at FadeStart, 0 at ViewDistance (> 0 here, or we discarded)
};

// Where this point of the card stands without wind. The pictures were baked of a plant at rest.
vec3 oloImpostorRestPoint()
{
    return v_CardWorld - v_CardSway;
}

// The light a crown keeps from its own lower half, and its neighbours from it. A far
// impostor is lit as one open surface and gets no shadow finer than a tree, so a stand
// without this is one flat colour. The sun goes first and the sky last, so what is
// left is blue; it shows on snow. Fades in where the real shadows blur out.
// x: 0 at height 0 on the stem to 1 near the top of the plant's sphere. y: how far the fade has come.
// `middle`: the height in metres at v_PivotWorld, which is the MIDDLE of the plant at rest and not its foot.
vec2 oloImpostorCrownHeight(float middle)
{
    vec3 eye = u_CameraPosition - oloImpostorRestPoint();
    float dist = length(eye);
    vec3 V = eye / max(dist, 1e-3);
    vec3 up = vec3(0.0, 1.0, 0.0) - V * V.y; // the stem's direction on the card
    float along = middle + dot(oloImpostorRestPoint() - v_PivotWorld, up) / max(dot(up, up), 0.04); // height on the stem
    return vec2(smoothstep(0.10, 0.80, along / max(2.0 * v_Radius, 1e-3)), smoothstep(100.0, 320.0, dist));
}

// Snow lights it up: white boughs throw what reaches them at each other. A loaded crown as
// dark as a green one, and tinted by a sky that is blue already, turns navy in the shade.
vec3 oloImpostorCrownShade(float snowLoad)
{
    // From the foot up: counted from the middle, nearly the whole crown was as dark as its foot, and
    // a sunlit tree blue-grey (#2345). The anchor is in the bake's units, as Params1.y, the radius, is.
    vec2 crown = oloImpostorCrownHeight(v_Radius * u_ImpostorAnchor.y / max(u_ImpostorParams1.y, 1e-4));
    vec3 foot = mix(vec3(0.34, 0.39, 0.46), vec3(0.80, 0.82, 0.82), clamp(1.4 * snowLoad, 0.0, 1.0));
    return mix(vec3(1.0), mix(foot, vec3(1.0), crown.x), crown.y);
}

// Where a far crown keeps its snow. Single boughs are smaller than a pixel there and
// average to one grey, so what still shows takes over: more on the open top, dark needles
// low down, lumps a few boughs wide, and no two trees alike. Counted from the middle up, so
// about half of `cover` is left: from above that is what the near trees show, and from the foot
// up it was too white (#2345).
float oloImpostorCrownSnow(float cover, float lump, float tree)
{
    vec2 crown = oloImpostorCrownHeight(0.0);
    float share = mix(0.45, 2.10, crown.x) * mix(0.55, 1.45, lump) * mix(0.70, 1.30, tree);
    return min(cover * mix(1.0, share, crown.y), 0.92);
}

// Samples the card for this fragment and applies the shared discard rule.
ImpostorSample SampleImpostorCard()
{
    float framesPerAxis = max(u_ImpostorParams0.x, 2.0);
    bool hemi = u_ImpostorParams0.y > 0.5;
    // WORLD-space card half-size — the virtual-plane offset vectors below are in
    // world units, so they must be divided by the world radius (object radius *
    // instance scale), NOT the object-space atlas radius.
    float radius = max(v_Radius, 1e-4);

    // Distance-driven detail ramp: near [< start] the card behaves like a cheap
    // stable single-frame billboard (no parallax, no cross-frame blend); across
    // [start, start+band] it cross-fades continuously to the full parallax
    // octahedral impostor — no pop, and both authoring knobs stay meaningful.
    float dist = distance(v_PivotWorld, u_CameraPosition);
    float lod = (u_ImpostorParams1.x > 0.5)
                    ? smoothstep(u_ImpostorParams0.z, u_ImpostorParams0.z + max(u_ImpostorParams0.w, 1e-3), dist)
                    : 1.0;
    float parallaxFade = 1.0 - smoothstep(140.0, 220.0, dist);
    float parallaxScale = u_ImpostorParams1.z * lod * parallaxFade;

    // View direction in mesh-local space (undo the instance Y rotation).
    vec3 viewWorld = normalize(u_CameraPosition - v_PivotWorld);
    vec3 viewLocal = rotateY(viewWorld, -v_Rotation);

    vec2 grid = OctaDirToGrid(viewLocal, framesPerAxis, hemi);
    vec2 maxFrame = vec2(framesPerAxis - 1.0);

    float invN = 1.0 / framesPerAxis;
    float atlasSize = float(textureSize(u_AlbedoAtlas, 0).x);
    float tileRes = max(atlasSize * invN, 1.0);
    float maxTileMip = float(max(textureQueryLevels(u_AlbedoAtlas) - 1, 0));

    vec3 pivotToCam = u_CameraPosition - v_PivotWorld;
    vec3 vertexToCam = u_CameraPosition - oloImpostorRestPoint();

    vec3 accAlbedo = vec3(0.0);
    vec3 accNormalEnc = vec3(0.0);
    float accCoverage = 0.0;
    float maxMipUsed = 0.0;

#ifdef OLO_FOLIAGE_SHADOW
    // Shadow depth pass only needs the silhouette cutout. Sampling the single
    // nearest octahedral frame at mip 0 skips the 3-frame blend, parallax fetch
    // and normal atlas lookup (1 fetch instead of 9), and prevents grazing-angle
    // shadow-map UV derivatives from selecting a coarse mip that drops thin
    // silhouettes below the alpha cutoff.
    vec2 shadowFrame = clamp(floor(grid + 0.5), vec2(0.0), maxFrame);
    vec3 dirLocal = OctaFrameToDir(shadowFrame, framesPerAxis, hemi);
    vec3 dirWorld = rotateY(dirLocal, v_Rotation);
    vec3 planeN = dirWorld;
    vec3 planeUp = (abs(planeN.y) > 0.999) ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
    vec3 planeX = normalize(cross(planeUp, planeN));
    vec3 planeY = normalize(cross(planeN, planeX));
    float denom = dot(planeN, vertexToCam);
    if (abs(denom) >= 1e-5)
    {
        float offLen = dot(planeN, pivotToCam) / denom;
        vec3 offVec = pivotToCam - vertexToCam * offLen;
        vec2 uvFrame = vec2(dot(planeX, offVec), dot(planeY, offVec)) / (2.0 * radius) + 0.5;
        if (uvFrame.x >= 0.0 && uvFrame.x <= 1.0 && uvFrame.y >= 0.0 && uvFrame.y <= 1.0)
        {
            float inset = min(0.5 / tileRes, 0.49);
            vec2 safeUV = clamp(uvFrame, vec2(inset), vec2(1.0 - inset));
            vec2 finalUV = (shadowFrame + safeUV) * invN;
            accCoverage = textureLod(u_AlbedoAtlas, finalUV, 0.0).a;
        }
    }
#else
    vec2 gridFloor = min(floor(grid), maxFrame);
    vec2 f = grid - gridFloor;

    // 3-tile barycentric blend (quadBlendWeights); the two off-frames ramp in
    // with lod so the near look collapses to the single dominant frame.
    float w0 = min(1.0 - f.x, 1.0 - f.y);
    float w1 = abs(f.x - f.y) * lod;
    float w2 = min(f.x, f.y) * lod;
    float wsum = max(w0 + w1 + w2, 1e-4);
    w0 /= wsum;
    w1 /= wsum;
    w2 /= wsum;
    vec2 diag = (f.x > f.y) ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
    vec2 frame0 = gridFloor;
    vec2 frame1 = clamp(gridFloor + diag, vec2(0.0), maxFrame);
    vec2 frame2 = clamp(gridFloor + vec2(1.0, 1.0), vec2(0.0), maxFrame);

    // Far level (#2093): on a card this small the three pictures differ by less than a pixel shows, so a
    // pixel takes one of them, as often as its weight says, and the temporal resolve
    // averages them. Drawn per 2x2 block, whose four pixels have to agree for the
    // derivatives below. Two texture reads instead of six.
    float pixelMetres = max(length(dFdx(v_CardWorld)), length(dFdy(v_CardWorld)));
    if (u_ImpostorParams1.x > 1.5 && 2.0 * radius < OLO_IMPOSTOR_FAR_PIXELS * pixelMetres)
    {
        float draw = foliageLodDither(floor(gl_FragCoord.xy * 0.5), fract(v_LodSeedFade.x + 0.25), true);
        vec3 one = draw < w0 ? vec3(1.0, 0.0, 0.0) : draw < w0 + w1 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
        w0 = one.x;
        w1 = one.y;
        w2 = one.z;
    }

    vec2 frames[3] = vec2[3](frame0, frame1, frame2);
    float weights[3] = float[3](w0, w1, w2);

    for (int i = 0; i < 3; ++i)
    {
        float weight = weights[i];
        if (weight <= 0.0)
            continue;

        // The direction this frame was captured from, back in world space.
        vec3 dirLocal = OctaFrameToDir(frames[i], framesPerAxis, hemi);
        vec3 dirWorld = rotateY(dirLocal, v_Rotation);

        // Virtual-plane reprojection: project the card ray onto this frame's
        // capture plane so each frame samples its own geometrically-correct UV
        // (otherwise the 3-frame blend ghosts). See issue #433 research.
        vec3 planeN = dirWorld;
        vec3 planeUp = (abs(planeN.y) > 0.999) ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
        vec3 planeX = normalize(cross(planeUp, planeN));
        vec3 planeY = normalize(cross(planeN, planeX));

        // Intersect the camera->card-vertex ray with this frame's capture plane
        // (through the pivot, normal planeN): X = camera - offLen*vertexToCam, and
        // the in-plane offset from the pivot is pivotToCam - offLen*vertexToCam.
        float denom = dot(planeN, vertexToCam);
        if (abs(denom) < 1e-5)
            continue;
        float offLen = dot(planeN, pivotToCam) / denom;
        vec3 offVec = pivotToCam - vertexToCam * offLen;
        vec2 uvFrame = vec2(dot(planeX, offVec), dot(planeY, offVec)) / (2.0 * radius) + 0.5;
        vec2 gradX = dFdx(uvFrame) * invN;
        vec2 gradY = dFdy(uvFrame) * invN;

        float footprint = max(length(gradX), length(gradY)) * atlasSize;
        float mipEst = clamp(log2(max(footprint, 1.0)), 0.0, maxTileMip);
        maxMipUsed = max(maxMipUsed, mipEst);
        // Trilinear filtering blends floor(mipEst) with ceil(mipEst), so clamp
        // by half a texel at the COARSER level to keep bilinear taps inside this
        // tile even on fractional mip levels.
        float mipCeil = min(ceil(mipEst), maxTileMip);
        float inset = min(0.5 * exp2(mipCeil) / tileRes, 0.49);

        // Single-step depth parallax along the in-plane view direction (active
        // only at near-mid range where shifts exceed a pixel). Un-premultiply
        // depth by cov0 so empty background texels evaluate to 0.5 (zero shift)
        // instead of pulling distant silhouettes across the card.
        if (parallaxScale > 0.005)
        {
            vec2 preUV = clamp(uvFrame, vec2(inset), vec2(1.0 - inset));
            vec2 tileUV = (frames[i] + preUV) * invN;
            float cov0 = textureGrad(u_AlbedoAtlas, tileUV, gradX, gradY).a;
            float rawDepth = textureGrad(u_NormalDepthAtlas, tileUV, gradX, gradY).a;
            float depth = (cov0 > 1e-3) ? clamp(rawDepth / cov0, 0.0, 1.0) : 0.5;
            vec2 viewTan = vec2(dot(planeX, viewWorld), dot(planeY, viewWorld));
            uvFrame += viewTan * (0.5 - depth) * parallaxScale;
        }

        if (uvFrame.x < 0.0 || uvFrame.x > 1.0 || uvFrame.y < 0.0 || uvFrame.y > 1.0)
            continue;

        vec2 safeUV = clamp(uvFrame, vec2(inset), vec2(1.0 - inset));
        vec2 finalUV = (frames[i] + safeUV) * invN;
        vec4 alb = textureGrad(u_AlbedoAtlas, finalUV, gradX, gradY);
        vec4 nd = textureGrad(u_NormalDepthAtlas, finalUV, gradX, gradY);

        accAlbedo += alb.rgb * weight;
        accCoverage += alb.a * weight;
        accNormalEnc += nd.rgb * weight;
    }
#endif

    // Un-premultiply accumulated albedo and encoded normal by total coverage.
    // Frames and edge texels that fell outside the silhouette carry zero weight
    // instead of blending black or (-1,-1,-1) normals into branch edges.
    float coverage = accCoverage;
    float invCov = 1.0 / max(coverage, 1e-4);
    vec3 albedo = accAlbedo * invCov;
    vec3 rawNormal = accNormalEnc * invCov * 2.0 - 1.0;
    float normalLen = length(rawNormal);
    vec3 localNormal = (normalLen > 1e-4) ? (rawNormal / normalLen) : vec3(0.0, 1.0, 0.0);

    // Authored-mesh hand-over (issue #1233). Part of the SHARED discard rule
    // for the same reason the rest of it is: the impostor is the far side of a
    // partition whose near side is the plant's real geometry, and a forward
    // copy and a deferred copy of that test would drift exactly as the coverage
    // test once did. `false` = this draw is the card side.
    if (!foliageHandoverKeep(u_LodTransition0, false, v_MeshCoverage, gl_FragCoord.xy, v_LodSeedFade.x))
        discard;

    // Mip-aware alpha coverage preservation: at coarse tile-safe mips, thin
    // conifer spires and branch tips drop slightly in box-filtered alpha, so
    // relax the cutoff proportionally while keeping mip 0 exact.
    float effectiveCutoff = v_AlphaCutoff * mix(1.0, 0.58, clamp(maxMipUsed * 0.25, 0.0, 1.0));
    if (coverage < effectiveCutoff)
        discard;

    // Distance fade (matches the flat-billboard path), times this plant's
    // per-instance thinning fade (issue #1237) and its layer fade — the same
    // product the flat card forms from v_Fade, carried here on v_LodSeedFade.y
    // because this stage never read the instance fade lane.
#ifdef OLO_FOLIAGE_SHADOW
    // A caster range shorter than the layer's own view distance still dissolves
    // the SHADOW at its end (issue #2204): the plant above it is drawn whole, so
    // its solid fade has nothing to say about where its shadow stops.
    float farFade = u_ViewDistance < u_PrevMeshViewPos.w
                        ? 1.0 - smoothstep(u_FadeStart, u_ViewDistance, dist)
                        : foliageFragmentFarFade(u_LodTransition0, dist, u_FadeStart, u_ViewDistance);
#else
    float farFade = foliageFragmentFarFade(u_LodTransition0, dist, u_FadeStart, u_ViewDistance);
#endif
    float distFade = farFade * v_LodSeedFade.y;
    if (distFade <= 0.0)
        discard;

    // In a pass with NO ALPHA to blend the fade has to become a keep-or-
    // discard, and every consumer of this function resolves it the same way
    // (issue #1237): forward colour (blending is OFF), its prepass, the
    // deferred G-Buffer and the shadow depth pass all dissolve instead of
    // popping along a hard ring.
#ifndef OLO_FOLIAGE_IMPOSTOR_ALPHA_BLENDED
    if (foliageStochasticCoverage(u_LodTransition0) &&
        !foliageDensityKeep(distFade, gl_FragCoord.xy, v_LodSeedFade.x))
        discard;
#endif

    ImpostorSample s;
    s.Albedo = albedo;
    s.Coverage = coverage;
    s.LocalNormal = localNormal;
    s.NormalLength = normalLen;
    s.Dist = dist;
    s.DistFade = distFade;
    return s;
}

#endif // FOLIAGE_IMPOSTOR_SAMPLING_GLSL
