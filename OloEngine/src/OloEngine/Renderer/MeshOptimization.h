#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/LOD.h"

#include <span>

namespace OloEngine
{
    class MeshSource;
    struct Vertex;

    // Mesh analysis results from meshoptimizer diagnostic functions.
    struct MeshAnalysis
    {
        // Vertex cache statistics
        f32 ACMR = 0.0f; // Average Cache Miss Ratio (lower = better; ideal < 0.7)
        f32 ATVR = 0.0f; // Average Transform-to-Vertex Ratio (lower = better; ideal ~1.0)
        // Overdraw estimate
        f32 Overdraw = 0.0f; // Overdraw ratio (1.0 = no overdraw; higher = worse)
        // Vertex fetch efficiency
        f32 OverfetchRatio = 0.0f; // Bytes fetched / bytes needed (1.0 = optimal)
        // Mesh totals
        u32 VertexCount = 0;
        u32 TriangleCount = 0;
    };

    // Degenerate-triangle census for a mesh (issue #629).
    //
    // A UV-DEGENERATE triangle has zero area in TEXTURE space but non-zero area in 3D:
    // its three corners share a texcoord (or are collinear in UV), so the interpolated UV
    // is constant along at least one axis and the screen-space UV derivative used to build
    // a tangent frame collapses. `normalize(vec3(0))` is NaN, and a NaN tangent poisons the
    // G-Buffer normal — Sponza's potted vines rendered a white lacework because of exactly
    // this. The shader guards it (getNormalFromMap in PBRCommon.glsl falls back to the
    // geometric normal), but the data is still junk, so it is worth SEEING at import.
    //
    // These triangles are NOT dropped: they carry real 3D area (in Sponza, two whole
    // submeshes are 100% UV-degenerate), so removing them would punch holes in the mesh.
    struct DegenerateTriangleStats
    {
        u32 TriangleCount = 0;     // Total triangles examined
        u32 ZeroAreaCount = 0;     // Zero 3D area — genuinely dead geometry, kept as authored
                                   // (the static import no longer runs FindDegenerates, #1440)
        u32 ZeroUvAreaCount = 0;   // Zero UV area BUT non-zero 3D area — real, untextured geometry
        f64 ZeroUvArea3DSum = 0.0; // Total 3D area those UV-degenerate triangles cover

        [[nodiscard]] bool HasDegenerates() const
        {
            return ZeroAreaCount > 0 || ZeroUvAreaCount > 0;
        }
    };

    // Meshlet data for GPU-driven mesh rendering (mesh shader pipeline).
    struct MeshletData
    {
        struct Meshlet
        {
            u32 VertexOffset = 0;
            u32 TriangleOffset = 0;
            u32 VertexCount = 0;
            u32 TriangleCount = 0;
        };

        struct MeshletBounds
        {
            f32 Center[3] = {};
            f32 Radius = 0.0f;
            f32 ConeApex[3] = {};
            f32 ConeAxis[3] = {};
            f32 ConeCutoff = 0.0f;
        };

        TArray<Meshlet> Meshlets;
        TArray<u32> MeshletVertices;  // Vertex indices for all meshlets
        TArray<u8> MeshletTriangles;  // Local triangle indices (3 bytes per tri)
        TArray<MeshletBounds> Bounds; // Per-meshlet bounding cone for GPU culling
    };

    // Encoded mesh buffer for compact asset pack storage.
    struct EncodedMeshBuffer
    {
        TArray<u8> Data;
        sizet OriginalSize = 0; // Original unencoded size in bytes
    };

    // Mesh optimization utilities powered by meshoptimizer.
    // These operate on CPU-side vertex/index data before GPU upload.
    namespace MeshOptimization
    {
        // ── Core optimization ──

        // Optimizes triangle order for GPU post-transform vertex cache,
        // reduces overdraw, and reorders vertices for sequential access.
        // Also generates shadow index buffer for depth-only passes.
        //
        // Returns false, and leaves the mesh untouched, when the index stream is not a
        // triangle list over the vertex array (including per submesh) — meshoptimizer
        // would assert on it. A caller that records "optimized" (SetPreOptimized, a
        // cache write) must not do so on false (issue #1440).
        bool OptimizeMesh(MeshSource& meshSource);

        // ── LOD generation ──

        // Generates a simplified mesh with the target triangle ratio [0,1].
        //
        // A source with several submeshes is simplified one submesh at a time and keeps
        // every submesh, with its material, in the result; the vertices where submeshes
        // meet are locked so their borders cannot crack, and `targetError` is one budget
        // relative to the WHOLE mesh's extent (issue #1927). Returns null, with an error,
        // for a submesh range that is not whole triangles inside the index buffer.
        Ref<MeshSource> GenerateLODMesh(const MeshSource& meshSource, f32 targetRatio, f32 targetError = 0.01f);

        // Attribute-aware simplification that preserves UV/normal quality.
        // Produces better LODs for textured meshes at the cost of more CPU time.
        // Handles several submeshes the same way GenerateLODMesh does.
        Ref<MeshSource> GenerateLODMeshWithAttributes(const MeshSource& meshSource, f32 targetRatio, f32 targetError = 0.01f);

        // Generates a complete LODGroup with multiple simplified levels, spacing the
        // authored MaxDistance thresholds evenly over `maxDistance`.
        //
        // Prefer GenerateAutoLODGroup below for new work (issue #711): this one
        // re-simplifies LOD 0 at a fixed ratio per level and produces no error
        // measure, so its levels can only be selected by hand-tuned distance.
        LODGroup GenerateLODGroup(const MeshSource& meshSource, AssetHandle baseMeshHandle, u32 lodCount = 4, f32 maxDistance = 200.0f);

        // Tuning for GenerateAutoLODGroup. The defaults produce the 8-12 levels a
        // typical mesh supports before the error measure stops it.
        struct AutoLODSettings
        {
            // Ceiling on the number of levels INCLUDING LOD 0. The chain normally
            // ends on the error / triangle-floor conditions well before this.
            u32 MaxLevels = 12;
            // Stop once a level would fall below this many triangles — below it the
            // silhouette is gone and further levels buy nothing.
            u32 MinTriangleCount = 32;
            // Stop when one simplification step's relative error exceeds this.
            // Relative to the model's largest bounding-box extent, like meshopt's.
            f32 MaxStepError = 0.5f;
            // How much a unit of normal distortion counts against a unit of
            // positional distortion. Normals drive shading, so they are weighted
            // slightly harder than geometry; see the notes in the .cpp for why the
            // weight is then scaled by the level's average vertex distance.
            f32 NormalImportance = 3.0f;
            // UVs get a small weight purely to stop the simplifier from erasing
            // mirrored/atlassed UV seams it sees no geometric value in.
            f32 TexCoordWeight = 1.0f;
            // Let a step remove whole disconnected parts, smallest first (meshoptimizer's
            // SimplifyPrune), with the removal counted in the step's error. A model built
            // from many closed pieces (a building's logs, stones and shutters, a lattice
            // tower's members) cannot halve by edge collapse alone: without this its chain
            // stops after a level or two. Used at every step where it costs less error than
            // edge collapse alone. Off by default so no existing chain moves; a
            // model opts in through its MeshImportSettings sidecar (#1930).
            bool PruneIslands = false;
        };

        // One generated level: the simplified geometry plus the measurement that
        // produced it. Index 0 of a chain is the unmodified source, error 0.
        struct AutoLODChainEntry
        {
            Ref<MeshSource> Source; // null for entry 0 — that IS the source mesh
            u32 TriangleCount = 0;
            // What selection reads, relative to the model extent: the largest of the step sum
            // below, what the level visibly lost against LOD 0 (LODVisibleError) and the
            // parent level's error.
            f32 Error = 0.0f;
            f32 StepErrorSum = 0.0f; // the simplification steps' own errors, added up
        };

    } // namespace MeshOptimization

    // Ref owns a separate allocation; the count/error are scalar measurements.
    template<>
    struct TIsTriviallyRelocatable<MeshOptimization::AutoLODChainEntry>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(MeshOptimization::AutoLODChainEntry::Source)>::Value &&
                                      TIsTriviallyRelocatable<decltype(MeshOptimization::AutoLODChainEntry::TriangleCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(MeshOptimization::AutoLODChainEntry::Error)>::Value &&
                                      TIsTriviallyRelocatable<decltype(MeshOptimization::AutoLODChainEntry::StepErrorSum)>::Value;
    };

    namespace MeshOptimization
    {
        // The CPU half of automatic LOD generation: simplifies, measures, and stops.
        // Touches no AssetManager and uploads nothing to the GPU, which is what makes
        // the error metric testable without a project or a graphics device.
        //
        // Returns an EMPTY chain for a source with no vertices or no indices — there is
        // no LOD 0 to describe. Otherwise entry 0 is the source mesh, and the entries
        // after it are ordered fine -> coarse with strictly increasing Error.
        //
        // A multi-submesh source (issue #1927) gives levels with the same submeshes in
        // the same order, each keeping its material. Each submesh halves on its own;
        // one that cannot step further keeps its last indices while the others go on.
        // A level's Error is its WORST submesh's, in whole-mesh extent units, because
        // all submeshes switch together. The vertices where submeshes meet are locked,
        // so no level opens a crack between them.
        TArray<AutoLODChainEntry> BuildAutoLODChain(const MeshSource& meshSource,
                                                    const AutoLODSettings& settings = {});

        // The largest bounding-box side over the vertices `meshSource`'s indices
        // reference — the unit AutoLODChainEntry::Error is expressed in. Returns 0 for
        // an empty or degenerate mesh.
        [[nodiscard]] f32 MeasureModelExtent(const MeshSource& meshSource);

        // Generates a LODGroup by repeatedly halving the PREVIOUS level's triangle
        // count and recording each level's accumulated error (issue #711).
        //
        // Unlike GenerateLODGroup this needs no authored distances: every level
        // carries a `LODLevel::Error` in model-extent units, which
        // LODGroup::SelectLODByPixelError turns into an estimated pixel error at
        // runtime. MaxDistance is still filled in, derived from the same errors, so
        // the group stays usable on the legacy distance path and readable in the
        // inspector.
        //
        // Returns a group holding only LOD 0 when the source cannot be simplified.
        // Multi-submesh, skinned and morph-target sources are simplified
        // (issues #1927 and #1227).
        LODGroup GenerateAutoLODGroup(const MeshSource& meshSource, AssetHandle baseMeshHandle,
                                      const AutoLODSettings& settings = {});

        // The levels of a model that is drawn as several one-submesh meshes, one per material (an
        // InstancedMeshComponent draws one material, #2354): one group per part, in order. The parts are
        // simplified together, as the submeshes of one mesh are (#1927), so the vertices where two
        // parts meet stay in every level and no gap opens between them. All parts stand in one frame.
        //
        // Level 0 has no mesh handle: it is the part itself. The other levels are memory-only Mesh assets
        // the caller owns (ModelImporter::AttachGeneratedLODGroup). A part that cannot be simplified gets
        // level 0 alone. Empty groups when a part is missing, empty or has several submeshes.
        TArray<LODGroup> GeneratePartLODGroups(std::span<const Ref<MeshSource>> parts, const AutoLODSettings& settings = {});

        // ── Shadow rendering ──

        // Generates a position-only shadow index buffer that merges vertices
        // sharing the same position. Stored in MeshSource for depth-only passes.
        void GenerateShadowIndices(MeshSource& meshSource);

        // ── Mesh analysis ──

        // Returns vertex cache, overdraw, and fetch statistics for a mesh.
        MeshAnalysis AnalyzeMesh(const MeshSource& meshSource);

        // Counts degenerate triangles (zero 3D area, and zero-UV-area-but-real-geometry).
        // Pure analysis — changes nothing. Called by OptimizeMesh at import so a bad asset
        // logs a warning instead of silently costing every covered fragment a NaN-guard.
        DegenerateTriangleStats AnalyzeDegenerateTriangles(const MeshSource& meshSource);

        // Same census over a raw vertex/index span — used by the cluster-DAG builder to
        // report how many UV-degenerate triangles SIMPLIFICATION creates on top of the ones
        // the source mesh already ships.
        DegenerateTriangleStats AnalyzeDegenerateTriangles(const Vertex* vertices, sizet vertexCount,
                                                           const u32* indices, sizet indexCount);

        // ── Meshlet generation ──

        // Builds meshlets suitable for mesh shader / GPU-driven rendering.
        // maxVertices: max vertices per meshlet (typically 64).
        // maxTriangles: max triangles per meshlet (typically 124, must be <= 512).
        MeshletData GenerateMeshlets(const MeshSource& meshSource, u32 maxVertices = 64, u32 maxTriangles = 124);

        // ── Spatial optimization ──

        // Reorders triangles for better spatial locality (improves
        // raytracing and occlusion culling query coherence).
        void SpatialSortTriangles(MeshSource& meshSource);

        // ── Buffer encoding for asset packs ──

        // Encodes vertex data into a compact binary form (~50-75% smaller).
        EncodedMeshBuffer EncodeVertexBuffer(const void* vertices, sizet vertexCount, sizet vertexSize);
        bool DecodeVertexBuffer(void* destination, sizet vertexCount, sizet vertexSize, const EncodedMeshBuffer& encoded);

        // Encodes index data into a compact binary form.
        EncodedMeshBuffer EncodeIndexBuffer(const u32* indices, sizet indexCount, sizet vertexCount);
        bool DecodeIndexBuffer(u32* destination, sizet indexCount, const EncodedMeshBuffer& encoded);

        // Puts a triangle list through the index codec round trip, so its corners
        // already have the rotation every .omesh or asset-pack load decodes. Keeps
        // triangle order and winding, so submesh index ranges stay valid; safe on a
        // multi-submesh buffer that must not be re-optimized. OptimizeMesh does this
        // itself; an importer that marks unoptimized data pre-optimized must call it,
        // or the asset pack refuses the mesh (#1223). Returns false, leaving the
        // buffer untouched, when the round trip fails. Empty and non-triangle
        // buffers are left as they are and count as canonical.
        bool CanonicalizeIndexRotation(TArray<u32>& indices, sizet vertexCount);
    } // namespace MeshOptimization
} // namespace OloEngine
