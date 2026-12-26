// FoliageCullCommon.glsl — the buffers and the geometry the foliage cull kernels share
// (issues #1235, #2092).
//
// One cull per VIEW, over every layer of the foliage system: five dispatches whatever the
// number of species, kinds and levels.
//
//   1. FoliageChunkCull.comp    each chunk against the view: a flag
//   2. FoliageChunkList.comp    the visible chunks in table order, and the size of 3 and 5
//   3. FoliagePlantMark.comp    each plant of a visible chunk: which levels draw it, as bit masks
//   4. FoliageStreamScan.comp   where each chunk's plants go in the stream, and the draw commands
//   5. FoliagePlantScatter.comp the plant refs
//
// Every slot in the stream is a prefix sum over the input, never a race for an atomic, so
// the same view draws the same plants in the same order in every frame.
//
// C++ twin: OloEngine/src/OloEngine/Terrain/Foliage/FoliageGPUCuller.h (FoliageCullStateHeader,
// FoliageLayerView). FoliageGPUCullEvidenceTest runs the real dispatches and compares
// their survivors with a CPU reference.
//
// ── Why the bindings are 15 and 17..19 ───────────────────────────────────────
// The engine SSBO namespace is full (ShaderBindingLayout.h). These are the instance-cull
// family's numbers in the roles GPUFrustumCuller gives them: 15 compacted output, 17
// indirect args, and its two dispatch-local slots 18 and 19. The table keeps the number it has
// in the drawing shaders (GPUSceneFoliage.glsl): one block name, one binding. The cull is a
// standalone compute dispatch and every consumer of those numbers rebinds before its own use.

#ifndef OLO_FOLIAGE_CULL_COMMON_GLSL
#define OLO_FOLIAGE_CULL_COMMON_GLSL

// ── binding 19: the tree table, immutable between publications. ──────────────
layout(std430, binding = 19) readonly buffer OloTreeTable
{
    uvec4 t_Counts;  // layers, chunks, rows, moved poses
    uvec4 t_Offsets; // where each of the four starts in t_Words
    uvec4 t_Reserved[2]; // x of the first: plants
    uint t_Words[];
};
#include "FoliageTreeTable.glsl"

// ── binding 18: this view. The CPU seeds it up to s_StreamDemand for every cull. ─
layout(std430, binding = 18) buffer FoliageCullState
{
    // The view being culled FOR, in the terrain's local space, where the plants are.
    vec4 s_Planes[6];
    // The MAIN view's eye, terrain-local. NOT this view's camera: a shadow view must
    // draw the plants the beauty pass draws, and those are chosen by distance from the
    // viewer. w = the least the terrain transform stretches any direction, which turns a
    // local distance into a world distance that is never too long.
    vec4 s_Eye;
    // Rows of the terrain's 3 x 3, so a plant's distance is measured in the world, as the
    // vertex stages do. A cut at a level's edge is only safe if both measure alike.
    vec4 s_ToWorld[3];
    uint s_ChunkCount;
    uint s_LayerCount;
    uint s_ArgCount;
    uint s_StreamCapacity;
    // 1 for the MAIN view: GPUReadbackStats is one block a frame, and a count summed over
    // the shadow views answers no question. An overflow is reported from any view.
    uint s_EmitStats;
    // Sections of s_Tail.
    uint s_LayerViewOffset; // 16 words a layer, written by the CPU
    uint s_FlagOffset;      // 1 word a chunk
    uint s_ListOffset;      // 1 word a chunk
    uint s_MarkOffset;      // 9 words a visible chunk
    // Written by the kernels, zeroed by the CPU.
    uint s_VisibleChunks;
    uint s_VisiblePlants;
    uint s_StreamWanted;   // entries before the cut at s_StreamCapacity
    uvec4 s_PlantDispatch; // the size of passes 3 and 5
    // The largest s_StreamWanted that did not fit, over every cull into this buffer. The CPU
    // never writes it, so a later view in the same slot cannot erase an overflow before
    // FoliageCullDemandReadback has copied it out and the stream has grown.
    uint s_StreamDemand;
    uint s_Pad0;
    uint s_Pad1;
    uint s_Pad2;
    // A virtual-shadow-map clip level (#1580): terrain-local to its clip space, and
    // x = level + 1 (0 = none), yz = its page offset. FoliageChunkCullVsm.comp only.
    mat4 s_VsmLocalToClip;
    ivec4 s_VsmLevel;
    uint s_Tail[];
};

// Passes 3 and 5 run one work group per visible chunk, laid out in rows because a single
// dimension stops at 65,535 groups.
const uint kPlantDispatchWidth = 1024u;

uint oloVisibleChunkIndex()
{
    return gl_WorkGroupID.y * kPlantDispatchWidth + gl_WorkGroupID.x;
}

// One layer in this view. FoliageLayerView in FoliageGPUCuller.h.
struct FoliageLayerView
{
    float MaxDistance; // below 0: the layer is not drawn in this view
    float NearTo;      // the near mesh owns pixels up to here
    float MiddleFrom;  // the middle mesh between these two
    float MiddleTo;
    float PictureFrom; // the card or impostor from here on
    float ScreenReach; // u_InteractionParams.w: metres a plant one metre tall is drawn to, 0 = no limit
    vec4 Lod0;         // FoliageParams' u_LodTransition0 and 1, so both thin alike
    vec4 Lod1;
};

float oloLayerViewFloat(uint layer, uint lane)
{
    return uintBitsToFloat(s_Tail[s_LayerViewOffset + 16u * layer + lane]);
}

FoliageLayerView oloLayerView(uint layer)
{
    FoliageLayerView view;
    view.MaxDistance = oloLayerViewFloat(layer, 0u);
    view.NearTo = oloLayerViewFloat(layer, 1u);
    view.MiddleFrom = oloLayerViewFloat(layer, 2u);
    view.MiddleTo = oloLayerViewFloat(layer, 3u);
    view.PictureFrom = oloLayerViewFloat(layer, 4u);
    view.ScreenReach = oloLayerViewFloat(layer, 5u);
    view.Lod0 = vec4(oloLayerViewFloat(layer, 8u), oloLayerViewFloat(layer, 9u), oloLayerViewFloat(layer, 10u),
                     oloLayerViewFloat(layer, 11u));
    view.Lod1 = vec4(oloLayerViewFloat(layer, 12u), oloLayerViewFloat(layer, 13u), oloLayerViewFloat(layer, 14u),
                     oloLayerViewFloat(layer, 15u));
    return view;
}

// Conservative AABB-vs-frustum test, the positive-vertex form. Twin of
// Frustum::IsBoxVisible: a box is rejected only when its FARTHEST corner along
// a plane's normal is still behind that plane.
bool oloFoliageBoxVisible(vec3 lo, vec3 hi)
{
    for (int i = 0; i < 6; ++i)
    {
        vec3 n = s_Planes[i].xyz;
        vec3 positive = vec3(n.x >= 0.0 ? hi.x : lo.x,
                             n.y >= 0.0 ? hi.y : lo.y,
                             n.z >= 0.0 ? hi.z : lo.z);
        if (dot(n, positive) + s_Planes[i].w < 0.0)
            return false;
    }
    return true;
}

// World distance from the MAIN view to the nearest point of a local box, never too long. Zero
// inside.
float oloFoliageBoxDistance(vec3 lo, vec3 hi)
{
    return length(clamp(s_Eye.xyz, lo, hi) - s_Eye.xyz) * s_Eye.w;
}

// World distance from the MAIN view to a plant's root, as the vertex stages measure it.
float oloFoliageRootDistance(vec3 root)
{
    vec3 delta = root - s_Eye.xyz;
    return length(vec3(dot(s_ToWorld[0].xyz, delta), dot(s_ToWorld[1].xyz, delta), dot(s_ToWorld[2].xyz, delta)));
}

#endif // OLO_FOLIAGE_CULL_COMMON_GLSL
