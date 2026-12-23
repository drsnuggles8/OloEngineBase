#ifndef OLO_SKELETAL_DEFORMATION_GLSL
#define OLO_SKELETAL_DEFORMATION_GLSL

// =============================================================================
// SkeletalDeformation.glsl — the single skeletal deformation producer (#1226).
//
// Every consumer of a skinned surface — colour (forward and G-Buffer), the
// depth prepass, the cascaded shadow pass, the two VSM depth passes and the
// velocity/motion-vector output that rides the colour passes — obtains its
// deformed vertex from OloDeformSkinnedVertex() here, and from nowhere else.
//
// Why this file exists: before #1226 the same linear-blend skinning was written
// out seven times, once per shader, and the copies had drifted apart. The
// shadow group (ShadowDepthSkinned, VSM_DepthSkinned, VSM_DepthLocalSkinned)
// indexed the bone palette with no bounds check and had no zero-weight guard,
// so an unweighted vertex accumulated a zero matrix and collapsed onto the
// model origin — visible as a shadow that detaches from its caster — while the
// exact same vertex rendered at its rest position in colour and depth. One
// producer makes that class of drift unrepresentable.
//
// Object space in, object space out. The caller applies its own model matrix
// and view-projection, because those legitimately differ per pass (the VSM
// passes carry a per-draw-instance transform and a clip-level projection).
// Keeping the deformation itself in object space is what makes the outputs
// comparable across consumers.
//
// Defines the caller may set BEFORE including this file:
//
//   OLO_DEFORM_WANT_PREV   Declare the previous-frame bone palette (binding 31)
//                          and fill OloDeformedSurface::PrevPosition from it.
//                          Only the two colour passes emit velocity, and an
//                          unbound-but-declared descriptor is a Vulkan
//                          validation error, so the prev palette stays opt-in.
//
//   OLO_DEFORM_EXTERNAL_PALETTE
//                          This consumer supplies the palette itself: the UBOs
//                          below are NOT declared, and the consumer must define
//                          OLO_DEFORM_BONE(i), OLO_DEFORM_BONE_COUNT and — with
//                          OLO_DEFORM_WANT_PREV — OLO_DEFORM_PREV_BONE(i).
//
//                          Added for virtualized geometry (#1150), and the
//                          reason it is a palette HOOK rather than a second
//                          producer is that the math is identical and only the
//                          storage differs: a classic skinned draw is one mesh
//                          with one skeleton, so its palette is a per-draw UBO,
//                          while ONE virtual-geometry draw covers many
//                          instances with a palette each, which a per-draw
//                          uniform block cannot express. Writing the skinning
//                          out again to reach a different buffer is exactly the
//                          drift this file exists to prevent — the palette
//                          source is the only thing that legitimately differs,
//                          so it is the only thing the hook moves.
//
//                          A consumer that does NOT define it expands to the
//                          same text as before, so the colour/depth passes stay
//                          bit-identical and their `invariant gl_Position`
//                          depth-prepass contract is untouched.
//
// The bone-ID bounds test and the zero-weight identity fallback below are the
// behaviour the colour and depth passes already had; they are reproduced here
// unchanged, including the explicit component-wise weight sum, so that the
// deformed position of those passes stays bit-identical across this change and
// their `invariant gl_Position` depth-prepass contract is preserved.
// =============================================================================

#define OLO_MAX_BONES 100

// A vertex whose weights sum below this is treated as unskinned rather than as
// "collapse to the origin". Mesh importers leave rigid attachment vertices with
// all-zero weights, and a zero accumulation matrix maps every one of them onto
// the model pivot.
#define OLO_MIN_TOTAL_BONE_WEIGHT 0.001

#ifndef OLO_DEFORM_EXTERNAL_PALETTE
layout(std140, binding = 4) uniform OloBoneMatrices
{
	mat4 u_BoneTransforms[OLO_MAX_BONES];
};

#ifdef OLO_DEFORM_WANT_PREV
// Previous-frame bone palette. CommandDispatch::UploadBoneMatrices always
// populates this UBO: when the draw carries no previous pose it aliases the
// current palette here, so a read returns either the real previous pose or the
// current one (zero bone motion) and never undefined memory.
layout(std140, binding = 31) uniform OloPrevBoneMatrices
{
	mat4 u_PrevBoneTransforms[OLO_MAX_BONES];
};
#endif

#ifdef INSTANCE_BLOCK_VERTEX_GLSL
#define OLO_CROWD_VERTEX_FRAMES
// The tags of a crowd pose address (InstanceData.CrowdPose x and y). Posed
// vertices instead of bones, and the layout of the pose store all bodies share
// (#1928, CrowdStoreLayout in CrowdPoseStore.h) instead of one clip's atlas.
const uint OLO_CROWD_VERTEX_ADDRESS = 0x80000000u;
const uint OLO_CROWD_STORE_ADDRESS = 0x40000000u;
const uint OLO_CROWD_ADDRESS_TAGS = 0xc0000000u;

// Where this draw's crowd pose comes from. An instanced draw reads its own
// instance record; the crowd shadow casters (CrowdShadowDepth.glsl, #2085)
// define it first, to the pose their shadow cull wrote for the member, and
// keep the clip's palette at binding 15 as every other crowd draw does.
#ifndef OLO_CROWD_INSTANCE_POSE
#define OLO_CROWD_INSTANCE_POSE instances[gl_InstanceIndex].CrowdPose
#endif

// The vertex this invocation deforms, for a stage without gl_VertexIndex
// (tests/ShaderUnit_CrowdPoseStore.comp).
#ifndef OLO_CROWD_VERTEX_INDEX
#define OLO_CROWD_VERTEX_INDEX uint(gl_VertexIndex)
#endif

// A posed vertex of the store: three words, spread over one component of the
// record's three matrices, so that sixteen vertices share a record and a fetch
// takes no branch. Two hold the position as 19-bit steps from a corner. One
// holds the normal as three 10-bit steps from -511 to 511, not normalised:
// skinning shortens a normal between two bones, and two samples must keep their
// lengths to be interpolated as the bones are. Its last bit is the word's sign,
// because bits 29 and 30 keep the word a normal float. The twin of
// UnpackCrowdVertex.
vec3 OloCrowdStoreVertexAt(uint frame, uint index, bool normal)
{
    uint record = frame + 1u + index / 16u;
    uint column = (index % 16u) / 4u;
    uint component = index % 4u;
    if (normal)
    {
        uint word = floatBitsToUint(instances[record].PrevTransform[column][component]);
        ivec3 steps = ivec3(uvec3(word & 0x3ffu, (word >> 10u) & 0x3ffu, ((word >> 20u) & 0x1ffu) | ((word >> 22u) & 0x200u))) - 511;
        return vec3(steps) * instances[frame].LightmapScaleOffset.w;
    }
    uint low = floatBitsToUint(instances[record].Transform[column][component]);
    uint high = floatBitsToUint(instances[record].Normal[column][component]);
    vec3 steps = vec3(float(low & 0x7ffffu), float(((low >> 19u) & 0x3ffu) | ((high & 0x1ffu) << 10u)), float((high >> 9u) & 0x7ffffu));
    return instances[frame].Color.xyz + steps * instances[frame].LightmapScaleOffset.xyz;
}

// The parts of a body share the table, so it is indexed by the draw's own
// vertex. The header of a frame names the distance to the next one.
vec4 OloCrowdStoreVertex(uint frame, uint weight, bool normal)
{
    uint index = OLO_CROWD_VERTEX_INDEX;
    vec3 a = OloCrowdStoreVertexAt(frame, index, normal);
    if (weight != 0u)
    {
        vec3 b = OloCrowdStoreVertexAt(frame + instances[frame].CrowdPose.x, index, normal);
        a += (b - a) * (float(weight) / 65535.0);
    }
    return vec4(a, normal ? 0.0 : 1.0);
}

// Vertex-space samples of a clip's own atlas are packed four per record. The header locates this
// submesh's first vertex and next frame. Both raster passes use this lookup
// for positions, including the non-unit homogeneous w of an unnormalized skin.
vec4 OloCrowdVertexSample(uint address, uint weight, bool normal)
{
    uint frame = (address & ~OLO_CROWD_ADDRESS_TAGS) - 1u;
    if ((address & OLO_CROWD_STORE_ADDRESS) != 0u)
        return OloCrowdStoreVertex(frame, weight, normal);
    uvec2 layoutInfo = instances[frame].CrowdPose.xy;
    uint index = OLO_CROWD_VERTEX_INDEX - layoutInfo.x;
    uint record = frame + 1u + index / 4u;
    uint lane = index % 4u;
    vec4 a = normal ? instances[record].Normal[lane] : instances[record].Transform[lane];
    if (weight == 0u) return a;
    record += layoutInfo.y;
    vec4 b = normal ? instances[record].Normal[lane] : instances[record].Transform[lane];
    return a + (b - a) * (float(weight) / 65535.0);
}

// The crowd cull writes frame addresses into each surviving instance and
// leaves the clip's shared samples in the tail of that same SSBO. Each
// frame contains ceil(boneCount / 3) consecutive records.
mat4 OloCrowdMatrix(uint record, uint lane)
{
    if (lane == 0u) return instances[record].Transform;
    if (lane == 1u) return instances[record].Normal;
    return instances[record].PrevTransform;
}

// A bone of the store: the upper three rows of its matrix, row r in column
// bone % 4 of the record's r-th matrix. The twin of UnpackCrowdBone.
mat4 OloCrowdStoreBone(uint record, uint weight, uint boneCount, uint bone)
{
    record += bone / 4u;
    uint column = bone % 4u;
    vec4 x = instances[record].Transform[column];
    vec4 y = instances[record].Normal[column];
    vec4 z = instances[record].PrevTransform[column];
    if (weight != 0u)
    {
        record += (boneCount + 3u) / 4u;
        float t = float(weight) / 65535.0;
        x += (instances[record].Transform[column] - x) * t;
        y += (instances[record].Normal[column] - y) * t;
        z += (instances[record].PrevTransform[column] - z) * t;
    }
    return transpose(mat4(x, y, z, vec4(0.0, 0.0, 0.0, 1.0)));
}

mat4 OloCrowdBone(uint addressPlusOne, uint weight, uint boneCount, uint bone)
{
    if ((addressPlusOne & OLO_CROWD_STORE_ADDRESS) != 0u)
        return OloCrowdStoreBone((addressPlusOne & ~OLO_CROWD_ADDRESS_TAGS) - 1u, weight, boneCount, bone);
    uint record = addressPlusOne - 1u + bone / 3u;
    uint lane = bone % 3u;
    mat4 current = OloCrowdMatrix(record, lane);
    if (weight == 0u)
        return current;
    mat4 next = OloCrowdMatrix(record + (boneCount + 2u) / 3u, lane);
    return current + (next - current) * (float(weight) / 65535.0);
}

mat4 OloDrawBone(int bone)
{
    uvec4 pose = OLO_CROWD_INSTANCE_POSE;
    if (pose.x == 0u) return u_BoneTransforms[bone];
    return OloCrowdBone(pose.x, pose.z & 0xffffu, pose.w, uint(bone));
}
#define OLO_DEFORM_BONE(i) OloDrawBone(i)
#define OLO_DEFORM_BONE_COUNT (OLO_CROWD_INSTANCE_POSE.x == 0u ? uint(OLO_MAX_BONES) : OLO_CROWD_INSTANCE_POSE.w)

#ifdef OLO_DEFORM_WANT_PREV
mat4 OloDrawPrevBone(int bone)
{
    uvec4 pose = OLO_CROWD_INSTANCE_POSE;
    if (pose.x == 0u) return u_PrevBoneTransforms[bone];
    if (pose.y == 0u) return OloCrowdBone(pose.x, pose.z & 0xffffu, pose.w, uint(bone));
    return OloCrowdBone(pose.y, pose.z >> 16u, pose.w, uint(bone));
}
#define OLO_DEFORM_PREV_BONE(i) OloDrawPrevBone(i)
#endif
#else
// Consumers without the instance stream (such as the VSM depth passes)
// read only the palettes bound for this draw.
#define OLO_DEFORM_BONE(i) u_BoneTransforms[i]
#define OLO_DEFORM_BONE_COUNT OLO_MAX_BONES
#ifdef OLO_DEFORM_WANT_PREV
#define OLO_DEFORM_PREV_BONE(i) u_PrevBoneTransforms[i]
#endif
#endif // INSTANCE_BLOCK_VERTEX_GLSL
#endif // !OLO_DEFORM_EXTERNAL_PALETTE

#if !defined(OLO_DEFORM_BONE) || !defined(OLO_DEFORM_BONE_COUNT)
#error "OLO_DEFORM_EXTERNAL_PALETTE requires OLO_DEFORM_BONE(i) and OLO_DEFORM_BONE_COUNT"
#endif
#if defined(OLO_DEFORM_WANT_PREV) && !defined(OLO_DEFORM_PREV_BONE)
#error "OLO_DEFORM_WANT_PREV with an external palette requires OLO_DEFORM_PREV_BONE(i)"
#endif

// The deformed surface, in object space, as every consumer sees it.
struct OloDeformedSurface
{
	// Current-pose position, HOMOGENEOUS. The skin matrix's bottom row is the
	// weighted sum of the palette's bottom rows, so w is the total influence
	// weight rather than exactly 1 for a mesh whose weights do not sum to one.
	// That has always been true of every consumer here and it is deliberately
	// preserved: each pass multiplies this vec4 straight into its own model
	// matrix exactly as it did before, which is what keeps the colour pass and
	// the depth prepass bit-identical under `invariant gl_Position`.
	vec4 Position;
	// Current-pose normal. NOT normalized — the linear-blend matrix is not
	// orthonormal, and callers differ on where they renormalize (the G-Buffer
	// path defers it to a derivative-guarded sanitize in the fragment stage).
	vec3 Normal;
	// Previous-pose position, homogeneous on the same terms as Position. Equals
	// Position unless OLO_DEFORM_WANT_PREV is defined, so a consumer that does
	// not emit velocity still reads a well-defined value.
	vec4 PrevPosition;
};

// Sum of the four influence weights. Written out component-wise rather than as
// a dot product on purpose: the colour and depth passes must keep producing
// bit-identical positions for the GL_LEQUAL depth-prepass contract, and a dot
// product is free to contract into fused multiply-adds that the explicit sum is
// not.
float OloTotalBoneWeight(vec4 boneWeights)
{
	return boneWeights.x + boneWeights.y + boneWeights.z + boneWeights.w;
}

// True when this vertex carries usable skinning influence.
bool OloVertexIsSkinned(vec4 boneWeights)
{
	return OloTotalBoneWeight(boneWeights) > OLO_MIN_TOTAL_BONE_WEIGHT;
}

// Linear-blend skinning matrix for the current pose. Out-of-range bone IDs
// contribute nothing: a palette overrun is an out-of-bounds uniform read, which
// is undefined behaviour on both backends and a device-fault risk on Vulkan
// without robust buffer access.
mat4 OloSkinMatrix(ivec4 boneIDs, vec4 boneWeights)
{
	if (!OloVertexIsSkinned(boneWeights))
		return mat4(1.0);

	mat4 skinMatrix = mat4(0.0);
	for (int i = 0; i < 4; ++i)
	{
		int boneID = boneIDs[i];
		if (boneID >= 0 && boneID < int(OLO_DEFORM_BONE_COUNT))
			skinMatrix += OLO_DEFORM_BONE(boneID) * boneWeights[i];
	}
	return skinMatrix;
}

#ifdef OLO_DEFORM_WANT_PREV
// Previous-pose counterpart of OloSkinMatrix. The guards must match it exactly:
// if the two disagree about which influences count, a vertex picks up a motion
// vector purely from the disagreement and smears under TAA and motion blur.
mat4 OloSkinMatrixPrev(ivec4 boneIDs, vec4 boneWeights)
{
	if (!OloVertexIsSkinned(boneWeights))
		return mat4(1.0);

	mat4 skinMatrix = mat4(0.0);
	for (int i = 0; i < 4; ++i)
	{
		int boneID = boneIDs[i];
		if (boneID >= 0 && boneID < int(OLO_DEFORM_BONE_COUNT))
			skinMatrix += OLO_DEFORM_PREV_BONE(boneID) * boneWeights[i];
	}
	return skinMatrix;
}
#endif

// Position-only entry point for the depth-only consumers (the depth prepass and
// the three shadow passes). Shares OloSkinMatrix with the full producer, so a
// depth-only pass cannot drift from the colour pass it is depth-tested against.
// It exists because the Vulkan vertex-pull route of those shaders reads only
// the position and bone streams — asking them for a normal they never fetch
// would mean inventing one.
vec4 OloDeformSkinnedPosition(vec3 restPosition, ivec4 boneIDs, vec4 boneWeights)
{
#ifdef OLO_CROWD_VERTEX_FRAMES
    uvec4 pose = OLO_CROWD_INSTANCE_POSE;
    if ((pose.x & OLO_CROWD_VERTEX_ADDRESS) != 0u)
        return OloCrowdVertexSample(pose.x, pose.z & 0xffffu, false);
#endif
	return OloSkinMatrix(boneIDs, boneWeights) * vec4(restPosition, 1.0);
}

// THE producer. Call this, use what you need, ignore the rest — the unread
// members dead-code away, including the entire previous-pose palette read.
OloDeformedSurface OloDeformSkinnedVertex(vec3 restPosition, vec3 restNormal, ivec4 boneIDs, vec4 boneWeights)
{
#ifdef OLO_CROWD_VERTEX_FRAMES
    uvec4 pose = OLO_CROWD_INSTANCE_POSE;
    if ((pose.x & OLO_CROWD_VERTEX_ADDRESS) != 0u)
    {
        OloDeformedSurface sampled;
        sampled.Position = OloCrowdVertexSample(pose.x, pose.z & 0xffffu, false);
        sampled.Normal = OloCrowdVertexSample(pose.x, pose.z & 0xffffu, true).xyz;
        sampled.PrevPosition = sampled.Position;
#ifdef OLO_DEFORM_WANT_PREV
        if ((pose.y & OLO_CROWD_VERTEX_ADDRESS) != 0u)
            sampled.PrevPosition = OloCrowdVertexSample(pose.y, pose.z >> 16u, false);
        else if (pose.y != 0u)
            sampled.PrevPosition = OloSkinMatrixPrev(boneIDs, boneWeights) * vec4(restPosition, 1.0);
#endif
        return sampled;
    }
#endif
	mat4 skinMatrix = OloSkinMatrix(boneIDs, boneWeights);

	OloDeformedSurface surface;
	surface.Position = skinMatrix * vec4(restPosition, 1.0);
	surface.Normal = mat3(skinMatrix) * restNormal;
#ifdef OLO_DEFORM_WANT_PREV
#ifdef OLO_CROWD_VERTEX_FRAMES
	// A guest that starts a clip without a table still has its last pose in the
	// table of the clip before. The two addresses can name different layouts,
	// in either order.
	if ((pose.y & OLO_CROWD_VERTEX_ADDRESS) != 0u)
	{
		surface.PrevPosition = OloCrowdVertexSample(pose.y, pose.z >> 16u, false);
		return surface;
	}
#endif
	mat4 prevSkinMatrix = OloSkinMatrixPrev(boneIDs, boneWeights);
	surface.PrevPosition = prevSkinMatrix * vec4(restPosition, 1.0);
#else
	surface.PrevPosition = surface.Position;
#endif
	return surface;
}

#endif // OLO_SKELETAL_DEFORMATION_GLSL
