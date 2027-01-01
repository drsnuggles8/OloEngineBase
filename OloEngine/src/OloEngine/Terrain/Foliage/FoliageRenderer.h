#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Impostor/ImpostorBaker.h"
#include "OloEngine/Terrain/Foliage/FoliageAlphaCoverage.h"
#include "OloEngine/Terrain/Foliage/FoliageGPUCuller.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"
#include "OloEngine/Terrain/Foliage/FoliageLodTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageGeneration.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/RayTracing/VegetationPolicy.h"
#include "OloEngine/Asset/AssetSystem/RepresentationStreaming.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"

#include <glm/glm.hpp>
#include <array>
#include <chrono>
#include <optional>
#include <span>
#include <functional>
#include <string>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    class VertexArray;
    class VertexBuffer;
    class IndexBuffer;
    class Shader;
    class TerrainData;
    class TerrainStreamer;
    class TerrainMaterial;
    class SnowSurfaceMap;
    class Frustum;

    // Lightweight POD struct exposing per-layer data needed for command submission.
    // Avoids leaking internal LayerRenderData internals (Ref<VertexArray> etc.).
    // Uses u32 for GL resource IDs to avoid pulling in RenderCommand.h.
    struct FoliageLayerDrawInfo
    {
        // Physical layer slot this draw came from. Carried so identity
        // survives command submission (issue #1230): a consumer holding a
        // draw can reach the layer's canonical records and spatial groups via
        // FoliageRenderer::GetInstanceRegistry(). Not the index of this entry
        // in the returned vector — inactive layers are skipped, and since
        // #1233 ONE layer can contribute SEVERAL entries (one per authored-mesh
        // submesh plus the card), so this is not a one-to-one index either.
        u32 LayerIndex = 0;
        RHI::ResourceHandle PlantParent{};
        RHI::ResourceHandle PlantTable{};
        RHI::ResourceHandle VertexArrayID{};
        // Index range within VertexArrayID's index buffer. The card is the
        // whole buffer; an authored mesh's submeshes are consecutive ranges of
        // one shared buffer, each with its own material (issue #1233).
        u32 BaseIndex = 0;
        u32 IndexCount = 0;
        // The instance count the CPU knows about: every instance the generator
        // placed for this layer. With GPU culling active this is NOT what the
        // draw draws -- the indirect command's instanceCount is, and it lives on
        // the GPU. Kept because it is the "generated" figure the profiler and
        // the census report, and because it is exactly what the draw falls back
        // to when culling is unavailable.
        u32 InstanceCount = 0;
        // First plant ref of a direct draw: a ground-cover layer draws only the squares in view.
        u32 FirstInstance = 0;
        // GPU cull result (issue #1235). When valid, VertexArrayID above is the
        // vertex array over the COMPACTED instance stream and the dispatcher
        // issues DrawBoundElementsIndirect from this buffer at this offset
        // instead of an instanced draw of InstanceCount. Null = the uncompacted
        // path, which is the correct frame either way.
        RHI::ResourceHandle IndirectBufferID{};
        u32 IndirectOffsetBytes = 0;
        RHI::ResourceHandle AlbedoTextureID{};
        // This entry draws the layer's authored plant mesh rather than the flat
        // card. The vertex stage needs it: a card is scaled anisotropically
        // (x/z by scale, y by height * scale) and a mesh UNIFORMLY by
        // height * scale, matching the impostor so the silhouette does not jump
        // at the hand-over.
        bool IsAuthoredMesh = false;
        // Which level (issue #2093): FoliageLod::kPictureLevel for the card or impostor,
        // kNearLevel or kMiddleLevel for the meshes. FoliageUBO::MeshParams.x.
        f32 Level = 0.0f;
        // The near-to-middle hand-over band, on every draw of the layer. Zero end =
        // the layer has no middle level.
        f32 MiddleHandoverStartDistance = 0.0f;
        f32 MiddleHandoverEndDistance = 0.0f;
        // The mesh-to-card hand-over band, IDENTICAL on both of a layer's
        // entries — that is what lets the two draws partition the pixels
        // exactly (see the FoliageMeshLod.glsl include) instead of each running
        // its own fade and leaving a stretch where a pine and its card are both
        // opaque. Zero end means the layer has no authored mesh and the card
        // covers everything, which is the pre-#1233 behaviour exactly.
        f32 MeshHandoverStartDistance = 0.0f;
        f32 MeshHandoverEndDistance = 0.0f;
        // The far card's normal lane (#1533, FoliageLod::CardNormalLane): 0 for a
        // legacy card; otherwise the card is the layer mesh's bake, which the
        // vertex stage faces to the eye with the normal this lane carries.
        f32 CardNormalLane = 0.0f;
        // How far away a plant one metre tall is still drawn (#2093, FoliageLod::ScreenReach), 0 = no limit.
        f32 ScreenReach = 0.0f;
        f32 ViewDistance = 100.0f;
        f32 FadeStartDistance = 80.0f;
        f32 WindStrength = 0.3f;
        f32 WindSpeed = 1.0f;
        glm::vec4 WindWeights{ 0.0f };
        // This layer's answer to the scene's interaction field (issue #1238).
        // The influences themselves are global and read from
        // FoliageInteractionField at UBO-fill time — only the per-species
        // response rides the draw.
        f32 InteractionResponse = 1.0f;
        glm::vec3 BaseColor{ 1.0f };
        f32 AlphaCutoff = 0.5f;
        BoundingBox Bounds; // Precomputed AABB encompassing all instances in this layer

        // Octahedral impostor LOD (issue #433). UseImpostor + valid atlas IDs
        // route this layer through the impostor card shader instead of the flat
        // billboard; zero/false leaves the existing billboard path untouched.
        // ── The layer's LEAF MATERIAL (issue #1234) ──────────────────────
        // Carried on EVERY draw a layer emits — the authored mesh, the flat
        // card and the impostor card — so a plant cannot change what it is
        // made of as it crosses a LOD hand-over. A null map handle means the
        // layer authored none (or the file would not open), and the shader
        // then uses the authored constant rather than sampling a typed null.
        //
        // LeafTransmissionStrength == 0 is the off switch and the default:
        // everything downstream then behaves exactly as it did before #1234.
        RHI::ResourceHandle LeafNormalTextureID{};
        RHI::ResourceHandle LeafRoughnessTextureID{};
        RHI::ResourceHandle LeafThicknessTextureID{};
        f32 LeafRoughness = 0.8f;
        f32 LeafNormalStrength = 1.0f;
        f32 LeafThickness = 0.0f;
        f32 LeafTransmissionStrength = 0.0f;
        glm::vec3 LeafTransmissionColor{ 0.42f, 0.62f, 0.18f };
        f32 LeafTransmissionDistortion = 0.35f;
        f32 LeafTransmissionPower = 4.0f;
        f32 LeafTransmissionWrap = 0.5f;
        f32 LeafTransmissionAmbient = 0.35f;
        bool SnowBySlope = false; // FoliageLayer::FollowsForest off

        bool UseImpostor = false;
        RHI::ResourceHandle ImpostorAlbedoAtlasID{};
        RHI::ResourceHandle ImpostorNormalDepthAtlasID{};
        u32 ImpostorFramesPerAxis = 8;
        bool ImpostorHemi = true;
        f32 ImpostorStartDistance = 40.0f;
        f32 ImpostorTransitionBand = 15.0f;
        f32 ImpostorRadius = 1.0f;
        // Half the width of the plant as a share of ImpostorRadius (#2093); 0 = not known, draw the whole card.
        f32 ImpostorHalfWidth = 0.0f;
        // Small on the screen, one of the atlas's pictures a pixel instead of three blended (#2093).
        bool ImpostorFarLevel = true;
        glm::vec3 ImpostorCenter{ 0.0f, 0.5f, 0.0f };

        // LOD transitions + coverage-preserving density (issue #1237), already
        // packed into the two lanes FoliageUBO::LodTransition0/1 carries and
        // IDENTICAL on every draw a layer emits — the same reason the leaf
        // material above is. A plant that thinned on the card rung and not on
        // the mesh rung would change size as it crossed the hand-over, which is
        // exactly the pop the feature removes.
        glm::vec4 LodTransition0{ 0.0f, 30.0f, 80.0f, 0.25f };
        glm::vec4 LodTransition1{ 0.15f, 2.0f, 0.0f, 0.0f };
    };

    // Manages foliage instance generation, culling, and instanced rendering.
    // Generates instances on the CPU from terrain data + foliage layer config,
    // uploads to a per-layer instance VBO, and draws with DrawIndexedInstanced.
    // Points spread evenly over the surface of a mesh part, by their UVs (#1399). Shared between the
    // copies of the part that wait for a measurement.
    class FFoliageSurfaceSamples final : public RefCounted
    {
      public:
        TArray<glm::vec2> UVs;
    };

    struct FoliageLayerDrawPart
    {
        u32 BaseIndex = 0;
        u32 IndexCount = 0;
        // The submesh's own albedo. Null falls through to the layer's
        // AlbedoTexture, which is what a mesh with no imported texture gets.
        Ref<Texture2D> Albedo;
        FString AlbedoSourcePath; // immutable streaming decode has no texture file constructor
        bool IsBark = false;
        FoliageAlphaCoverage::Histogram SampledAlphaCoverage;
        // What the canopy's colour weighs the albedo by (#2093). Null on a middle mesh.
        Ref<FFoliageSurfaceSamples> Surface;

        [[nodiscard]] std::span<const glm::vec2> GetSurface() const
        {
            return Surface ? std::span<const glm::vec2>(Surface->UVs.GetData(), static_cast<sizet>(Surface->UVs.Num())) : std::span<const glm::vec2>{};
        }
    };

    // An external texture Ref and scalar index range; no self-address escapes.
    template<>
    struct TIsTriviallyRelocatable<FoliageLayerDrawPart>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::BaseIndex)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::IndexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::Albedo)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::AlbedoSourcePath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::IsBark)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::SampledAlphaCoverage)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDrawPart::Surface)>::Value;
    };

    struct FoliageLayerRenderData
    {
        Ref<VertexArray> VAO;
        Ref<VertexBuffer> QuadVBO; // Geometry (unit quad)
        // The refs of ALL this layer's plants, which VAO and MeshVAO stream. Built only when a
        // draw is not culled (EnsureUncompactedStreams); a culled view streams its own.
        Ref<VertexBuffer> AllRefs;
        Ref<IndexBuffer> IBO;

        // Authored plant mesh (issue #1233), drawn up close. A SEPARATE
        // vertex array over a PRIVATE copy of the source geometry rather
        // than the MeshSource's own: the instance stream has to be bound
        // into the vertex array, and doing that to a shared mesh asset
        // would leak this layer's instancing into every other user of it.
        Ref<VertexArray> MeshVAO;
        Ref<VertexBuffer> MeshVBO;
        Ref<IndexBuffer> MeshIBO;
        TArray<FoliageLayerDrawPart> MeshParts;
        TArray<u32> MeshRayTracingIndices;
        // The middle level (issue #2093), behind the near mesh in the SAME vertex
        // and index buffers, so one vertex array and one residency decision cover
        // both. Its parts are listed apart because everything but the draw list
        // (ray tracing, the impostor bake, the canopy colour, the coverage
        // diagnostic) is about the near mesh. MeshVertexCount and MeshIndexCount
        // count the near mesh; these two what follows it.
        TArray<FoliageLayerDrawPart> MiddleParts;
        u32 MiddleVertexCount = 0;
        u32 MiddleIndexCount = 0;
        FString MiddleGeometryPath; // What MiddleParts were built from
        // The near-to-middle band, sanitised. End 0 = no middle level drawn.
        f32 MiddleMeshDistance = 0.0f;
        f32 MiddleMeshFadeStartDistance = 0.0f;
        // The authored layer this one is, or is a kind of (issue #2092). Layers of
        // one family were authored with the same texture settings, so they share the
        // texture files they have in common.
        i32 Family = -1;
        // Keeps the imported materials' textures alive for as long as the
        // parts reference them.
        Ref<Model> MeshModel;
        FString MeshGeometryPath;   // What MeshVBO/MeshIBO were built from
        bool MeshRequested = false; // UseAuthoredMesh && !MeshPath.empty()
        u32 MeshVertexCount = 0;
        u32 MeshIndexCount = 0;
        // The farthest a vertex of the near mesh is from the upright axis through the middle of its bounds:
        // how wide its picture can be from any side (#2093).
        f32 MeshCrownRadius = 0.0f;
        BoundingBox MeshBounds{}; // Exact optional geometry bounds used for resident impostor rebakes
        // The pinned card/mesh shape before density compensation. Preserved
        // through optional-detail eviction, then composed afresh per generation.
        FoliageBoundsProfile GeometryBoundsProfile{};
        FoliageBoundsProfile BoundsProfile{};
        f32 MeshViewDistance = 0.0f;
        f32 MeshFadeStartDistance = 0.0f;
        // The elevation of the mesh's mean front-facing normal (#1533), the far
        // card's normal: the card is lit as the near plant is on average. Measured
        // when the mesh loads; 0 for a layer with no mesh.
        f32 CardNormalTilt = 0.0f;
        // Derived appearance belongs to the pinned card, not the optional
        // mesh buffers. Evicting the mesh must not rotate/stretch its bake.
        bool CardUsesMeshBake = false;

        u32 InstanceCount = 0;
        u32 IndexCount = 0;

        // The vertex arrays over each view slot's plant refs (issue #1235). Per slot because a
        // vertex array names the buffer it streams, and per layer because it names the geometry.
        struct ViewArrays
        {
            Ref<VertexArray> Card;
            Ref<VertexArray> Mesh;
        };
        std::array<ViewArrays, FoliageGPUCuller::kViewSlotCount> CulledArrays;
        f32 ViewDistance = 100.0f;
        f32 FadeStartDistance = 80.0f;
        f32 WindStrength = 0.3f;
        f32 WindSpeed = 1.0f;
        glm::vec4 WindWeights{ 0.0f };
        f32 InteractionResponse = 1.0f;
        /// The ray-traced refresh schedule's velocity bound, with hysteresis
        /// (VegetationPolicy::ScheduleVelocityBound, #1870). Advanced by the
        /// casting plan; the plan and the cache both read it.
        mutable f32 RayTracingScheduleBound = 0.0f;
        glm::vec3 BaseColor{ 1.0f };
        f32 AlphaCutoff = 0.5f;
        bool CastShadows = true; // FoliageLayer::CastShadows (#1533); RenderShadows skips a layer without it
        Ref<Texture2D> AlbedoTexture;
        FString LoadedAlbedoPath; // What AlbedoTexture was opened from

        // The leaf material (issue #1234). The maps are cached BY PATH —
        // `Loaded*Path` records what each Ref was opened from, so editing
        // the path in the inspector re-opens it and NOT editing it does not
        // re-open anything. The albedo above follows the same rule.
        Ref<Texture2D> LeafNormalTexture;
        Ref<Texture2D> LeafRoughnessTexture;
        Ref<Texture2D> LeafThicknessTexture;
        FString LoadedNormalPath;
        FString LoadedRoughnessPath;
        FString LoadedThicknessPath;
        f32 LeafRoughness = 0.8f;
        f32 LeafNormalStrength = 1.0f;
        f32 LeafThickness = 0.0f;
        f32 LeafTransmissionStrength = 0.0f;
        glm::vec3 LeafTransmissionColor{ 0.42f, 0.62f, 0.18f };
        f32 LeafTransmissionDistortion = 0.35f;
        f32 LeafTransmissionPower = 4.0f;
        f32 LeafTransmissionWrap = 0.5f;
        f32 LeafTransmissionAmbient = 0.35f;
        bool SnowBySlope = false;

        BoundingBox Bounds; // Precomputed AABB encompassing all instances
        // The farthest any point of one plant's padded bound gets from its root,
        // terrain-local (#1580): what an interaction influence's invalidation box
        // is grown by, so a bent plant rooted inside it stays inside.
        f32 PlantReach = 0.0f;

        // Octahedral impostor (issue #433). Baked lazily from the layer mesh;
        // the *Baked* fields cache the config the atlas was baked for so a
        // regenerate only re-bakes when the mesh / grid / layout changes.
        ImpostorAtlas Impostor;
        bool UseImpostor = false;
        f32 ImpostorStartDistance = 40.0f;
        f32 ImpostorTransitionBand = 15.0f;
        FString ImpostorBakedMeshPath;
        FString ImpostorBakedAlbedoPath;
        glm::vec3 ImpostorBakedBaseColor{ 0.0f };
        f32 ImpostorBakedAlphaCutoff = 0.0f;
        u32 ImpostorBakedFrames = 0;
        u32 ImpostorBakedResolution = 0;
        bool ImpostorBakedHemi = true;

        // LOD transitions + coverage-preserving density (issue #1237).
        // SANITISED at build time (FoliageLod::Sanitise), so every consumer
        // — the three UBO-fill sites, the cull state header and the RT
        // vegetation cache — reads numbers a smoothstep can be handed. The
        // identity default is what a layer that did not author the feature
        // keeps.
        FoliageLod::Params Lod{};
        f32 MinScreenHeight = 0.0f; // pixels (#2093)

        // ── Alpha coverage diagnostic (issue #1399) ──────────────────────
        // How much of each texture this layer draws survives its cutoff —
        // see FoliageAlphaCoverage.h. The surfaces are cached here, and the
        // entries hold histograms, so a cutoff change re-judges without
        // decoding or sampling anything:
        //   MeshPartSurfaceUVs      one surface sample set per MeshParts entry
        //   ImpostorPartTextures    the texture each impostor part was baked
        //                           with, by PATH (empty: white) — the same
        //                           parts and textures the near mesh draws
        //   ImpostorPartSurfaceUVs  one sample set per ImpostorPartTextures entry
        // AlphaCoverageDirty says an input moved and the entries must be
        // re-measured; each entry's own Warned latch is what keeps the log
        // line to once per implausible configuration.
        TArray<TArray<glm::vec2>> MeshPartSurfaceUVs;
        // Paths, not Ref<Texture2D>: an impostor-only layer's part textures
        // belong to a model that is dropped after the bake, and holding their
        // Refs for a diagnostic would keep every one of them resident on the GPU.
        TArray<FString> ImpostorPartTextures;
        TArray<TArray<glm::vec2>> ImpostorPartSurfaceUVs;
        TArray<FoliageAlphaCoverage::Histogram> ImpostorPartCoverage;
        TArray<FoliageAlphaCoverage::Entry> AlphaCoverage;
        bool AlphaCoverageDirty = true;
        bool AlphaCoverageMeshDrawn = false;
        bool AlphaCoverageImpostorDrawn = false;
        // Streamed resident texture revision tracking so ForestCanopy stays on
        // the exact decoded revision promoted (or pinned in an impostor atlas)
        // without bypassing RepresentationStreaming.
        glm::vec4 ResidentCanopyMean{ 1.0f };
        glm::vec4 ImpostorCanopyMean{ 1.0f };
        FString ImpostorAttemptedMeshPath;
        u64 ResidentTextureRevision = 0;
        u64 CanopySyncedRevision = 0;
        bool HasResidentCanopyMean = false;
        bool HasImpostorCanopyMean = false;
        // A bake whose texture readback failed records no mean. It keeps the
        // textures it drew here (its parts, and the card for untextured parts) so
        // the mean is measured again from those, never from the files on disk.
        // Pending while ImpostorCanopyMeanRetriesLeft > 0.
        TArray<FoliageLayerDrawPart> PendingImpostorMeanParts;
        Ref<Texture2D> PendingImpostorMeanCard;
        u32 ImpostorCanopyMeanRetriesLeft = 0;
        // The published canopy mean for this layer is its card albedo because the
        // authored mesh failed to load or the impostor bake failed. Canopy sources
        // are chosen before staging runs the bake, so publication compares this
        // against what the layer draws and requests a resync when they differ.
        bool CanopyUsesCardFallback = false;
        // The published canopy tints this layer with its drawn atlas's baked tint
        // (a re-bake after a tint edit is deferred), not the layer's BaseColor.
        bool CanopyUsesBakedTint = false;
    };

    // Two intrusive handles.
    template<>
    struct TIsTriviallyRelocatable<FoliageLayerRenderData::ViewArrays>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ViewArrays::Card)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ViewArrays::Mesh)>::Value;
    };

    // std::array has only inline element storage; this concrete array follows its audited slot type.
    template<>
    struct TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CulledArrays)>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<typename decltype(FoliageLayerRenderData::CulledArrays)::value_type>::Value;
    };

    // Owns TArrays, FStrings and intrusive Refs; the impostor holds external GPU objects. Bounds and remaining state are values.
    template<>
    struct TIsTriviallyRelocatable<FoliageLayerRenderData>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::VAO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::QuadVBO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AllRefs)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::IBO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshVAO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshVBO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshIBO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshParts)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshRayTracingIndices)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MiddleParts)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MiddleVertexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MiddleIndexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MiddleGeometryPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MiddleMeshDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MiddleMeshFadeStartDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::Family)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshModel)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshGeometryPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshRequested)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshVertexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshIndexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshBounds)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::GeometryBoundsProfile)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::BoundsProfile)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshViewDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshFadeStartDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CardNormalTilt)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CardUsesMeshBake)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::InstanceCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::IndexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CulledArrays)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ViewDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::FadeStartDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::WindStrength)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::WindSpeed)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::WindWeights)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::InteractionResponse)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::RayTracingScheduleBound)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::BaseColor)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AlphaCutoff)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AlbedoTexture)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LoadedAlbedoPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafNormalTexture)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafRoughnessTexture)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafThicknessTexture)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LoadedNormalPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LoadedRoughnessPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LoadedThicknessPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafRoughness)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafNormalStrength)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafThickness)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafTransmissionStrength)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafTransmissionColor)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafTransmissionDistortion)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafTransmissionPower)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafTransmissionWrap)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::SnowBySlope)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::LeafTransmissionAmbient)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::Bounds)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::PlantReach)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::Impostor)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::UseImpostor)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorStartDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorTransitionBand)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedMeshPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedAlbedoPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedBaseColor)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedAlphaCutoff)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedFrames)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedResolution)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorBakedHemi)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::Lod)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::MeshPartSurfaceUVs)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorPartTextures)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorPartSurfaceUVs)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorPartCoverage)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AlphaCoverage)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AlphaCoverageDirty)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AlphaCoverageMeshDrawn)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::AlphaCoverageImpostorDrawn)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ResidentCanopyMean)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorCanopyMean)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorAttemptedMeshPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ResidentTextureRevision)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CanopySyncedRevision)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::HasResidentCanopyMean)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::HasImpostorCanopyMean)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::PendingImpostorMeanParts)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::PendingImpostorMeanCard)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::ImpostorCanopyMeanRetriesLeft)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CanopyUsesCardFallback)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerRenderData::CanopyUsesBakedTint)>::Value;
    };

    struct FoliageLayerDraw
    {
        Ref<VertexArray> VAO;
        u32 BaseIndex = 0;
        u32 IndexCount = 0;
        Ref<Texture2D> Albedo;
        bool IsAuthoredMesh = false;
        // FoliageLod::kPictureLevel, kNearLevel or kMiddleLevel, and the band the two
        // meshes hand over in (issue #2093). Zero end = no middle level.
        f32 Level = 0.0f;
        f32 MiddleStart = 0.0f;
        f32 MiddleEnd = 0.0f;
        // The layer's mesh-to-card hand-over band, the SAME values on every
        // draw of the layer. Each draw derives the mesh's coverage fraction
        // from it and keeps the pixels the other one does not, so the two
        // partition the screen rather than overlap. Zero end = no mesh.
        f32 HandoverStart = 0.0f;
        f32 HandoverEnd = 0.0f;
        // The far card's normal lane (#1533): FoliageLod::CardNormalLane of the
        // mesh's tilt when the card is that mesh's bake, 0 for a legacy card.
        f32 CardNormalLane = 0.0f;
        // The layer's own distance fade-out, unchanged by #1233.
        f32 FadeStart = 80.0f;
        f32 ViewDistance = 100.0f;
        // The layer's #1237 parameters, already packed into the two lanes
        // FoliageUBO::LodTransition0/1 carries. Packed ONCE, on the draw,
        // so the beauty path, the shadow path and Render() cannot pack the
        // flag bitfield three ways.
        glm::vec4 LodTransition0{ 0.0f, 30.0f, 80.0f, 0.25f };
        glm::vec4 LodTransition1{ 0.15f, 2.0f, 0.0f, 0.0f };
    };

    // External vertex-array/texture Refs with scalar and glm draw parameters.
    template<>
    struct TIsTriviallyRelocatable<FoliageLayerDraw>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageLayerDraw::VAO)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::BaseIndex)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::IndexCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::Albedo)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::IsAuthoredMesh)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::Level)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::MiddleStart)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::MiddleEnd)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::HandoverStart)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::HandoverEnd)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::CardNormalLane)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::FadeStart)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::ViewDistance)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::LodTransition0)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageLayerDraw::LodTransition1)>::Value;
    };

    struct FFoliageStreamingStats
    {
        u64 PinnedGpuBytes = 0;
        u64 OptionalGpuBytes = 0;
        u64 PendingCpuBytes = 0;
        u64 CanonicalCpuBytes = 0;
        u64 PreparedCpuBytes = 0;
        u64 UploadedBytes = 0;
        u32 ResidentLayers = 0;
        u32 PendingLayers = 0;
        u32 FallbackLayers = 0;
        u64 Evictions = 0;
        u64 Reloads = 0;
    };

    // GPU bytes a FoliageRenderer holds, by what they are for (issue #1391).
    // Logical sizes. The pinned categories ARE FFoliageStreamingStats::
    // PinnedGpuBytes, split: RefreshStreamingStats takes it from PinnedBytes(),
    // so the two cannot drift. The optional categories are the near-field
    // mesh's logical sizes, which is what OptionalGpuBytes charges too EXCEPT
    // for a streamed layer the representation budget admitted, which it charges
    // the physical bytes it was admitted at; with streaming on the two may
    // differ by the allocator's padding.
    struct FFoliageMemoryBreakdown
    {
        // Pinned: the drawable floor every layer keeps.
        u64 InstanceBufferBytes = 0; // the tree table's 16 bytes a plant, and the refs of uncompacted draws
        u64 CullLayerBytes = 0;      // the tree table's chunks and layers
        u64 CardGeometryBytes = 0;   // the unit quad and its indices
        u64 CardTextureBytes = 0;    // albedo and the three leaf maps
        u64 ImpostorAtlasBytes = 0;  // albedo + normal-depth, at the baked resolution
        // One entry per cull view slot (FoliageGPUCuller::ViewSlot): the
        // plant refs, the cull's state and the draw commands.
        std::array<u64, FoliageGPUCuller::kViewSlotCount> CullStreamBytes{};
        u64 CullScratchBytes = 0; // the states' share of CullStreamBytes
        // Optional: the authored near-field plant, while it is resident.
        u64 MeshGeometryBytes = 0;    // the layer's private vertex/index copy
        u64 MeshPartTextureBytes = 0; // the textures its submeshes draw with

        [[nodiscard]] u64 CullStreamTotalBytes() const
        {
            u64 total = 0;
            for (const u64 bytes : CullStreamBytes)
                total += bytes;
            return total;
        }
        [[nodiscard]] u64 PinnedBytes() const
        {
            return InstanceBufferBytes + CullLayerBytes + CardGeometryBytes + CardTextureBytes + ImpostorAtlasBytes +
                   CullStreamTotalBytes();
        }
    };

    // CPU wall time at rebuild boundaries. GPU execution is measured by the
    // existing pass timers; these counters never issue a GPU wait or readback.
    struct FFoliageRebuildTimings
    {
        f64 TotalMs = 0;
        f64 TerrainSnapshotMs = 0;
        f64 GeometryMaterialMs = 0;
        f64 PlacementMs = 0;
        f64 RegistryMs = 0;
        f64 InstanceUploadMs = 0;
        f64 ImpostorMs = 0;
        f64 AlphaCoverageMs = 0;
        f64 BoundsMs = 0;
        f64 CullPreparationMs = 0;
    };

    class FoliageRenderer : public RefCounted
    {
      public:
        FoliageRenderer();
        // Releases every live layer's impostor VRAM budget claim (issue
        // #718) — ImpostorAtlas has no destructor of its own (its BudgetNode
        // is a plain accounting handle, not a GPU resource, so giving it RAII
        // would mean hand-rolling move semantics just to avoid a double-free
        // on every copy); this is the one place that must not skip freeing
        // it, or a scene-reload cycle permanently starves the shared budget.
        ~FoliageRenderer();

        // The destructor above owns every layer's budget claim, so copying
        // would duplicate BudgetNode and double-free (or silently steal) it —
        // make that impossible rather than relying on nobody ever copying a
        // FoliageRenderer by value (it's already managed via Ref<T>, so
        // nothing legitimate needs these).
        FoliageRenderer(const FoliageRenderer&) = delete;
        FoliageRenderer& operator=(const FoliageRenderer&) = delete;
        FoliageRenderer(FoliageRenderer&&) = delete;
        FoliageRenderer& operator=(FoliageRenderer&&) = delete;

        // Every call that takes the component's layers takes the AUTHORED list. Inside, each
        // tree kind is a layer of its own behind the authored ones, so a layer index below
        // the authored count means the same layer everywhere (FoliageKinds.h).
        //
        // Regenerate all instances for the given layers from terrain data.
        // Call when terrain changes (erosion, sculpting) or layer settings change.
        void GenerateInstances(
            const TArray<FoliageLayer>& layers,
            const TerrainData& terrainData,
            const TerrainMaterial* material,
            f32 worldSizeX, f32 worldSizeZ, f32 heightScale);

        // Brings the published forest up to date after a construction edit, in this frame: a trail
        // cut or taken back, or a terrain clearing (#2092). Only the chunks and the canopy texels it touches
        // are written. False, with nothing changed, when that is not all that differs from what is
        // published or the edit is not a small one; RequestRebuild does it then.
        [[nodiscard]] bool TryEditClearings(const TArray<FoliageLayer>& layers, const TerrainData& terrainData,
                                            const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale);
        // Records a local heightmap edit rectangle (half-open sample bounds) so the next
        // TryEditClearings can update only the touched chunks and canopy region instead of
        // rebuilding the entire forest. When revisionBefore/revisionAfter are provided, only
        // matching height-revision transitions are adopted locally (any unseen sculpt falls back).
        void QueueHeightEdit(glm::uvec4 bounds, u64 revisionBefore = 0u, u64 revisionAfter = 0u);
        // Records the splatmap revision pair (before, after) produced by RefreshSplatmapRegion
        // for a queued height edit, so an unrelated splatmap paint forces a full rebuild.
        void RecordHeightEditSplatmapChange(u64 revisionBefore, u64 revisionAfter);
        // How many edits TryEditClearings has made since creation.
        [[nodiscard]] u64 GetClearingEditCount() const
        {
            return m_ClearingEdits;
        }
        // Whether a local foliage edit changed visible plants or canopy and must therefore
        // invalidate world temporal histories (TAA, FSR2, ray-traced shadows).
        [[nodiscard]] static constexpr bool ShouldInvalidateTemporalHistoriesForLocalEdit(bool chunksChanged,
                                                                                          bool canopyRepainted) noexcept
        {
            return chunksChanged || canopyRepainted;
        }

        // Warm authored edits retain the complete published generation until
        // CPU preparation and staged uploads finish. Cold/source-height changes
        // use the synchronous path to keep roots coherent with the terrain.
        bool RequestRebuild(const TArray<FoliageLayer>& layers, const TerrainData& terrainData,
                            const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                            const TerrainStreamer* streamer = nullptr, bool synchronous = false);
        // Per-scene, derived exclusion. Empty weights restore the painted mask.
        void SetExclusion(u32 channel, TArray<u8> weights);
        void AdvanceRebuild();
        [[nodiscard]] bool HasTerrainSourceChanges(const TerrainData& terrainData, const TerrainMaterial* material,
                                                   f32 worldSizeX, f32 worldSizeZ, f32 heightScale) const;
        void RefreshStreamingRepresentations(const TArray<FoliageLayer>& layers);
        [[nodiscard]] bool IsRebuilding() const
        {
            return m_Rebuild.has_value();
        }
        // One-shot negative control for publication tests.
        void RefuseNextCanopyUploadForTesting(bool throwException = false)
        {
            m_RefuseCanopyUpload = true;
            m_ThrowCanopyUpload = throwException;
        }
        void RefuseForestLayerForTesting(i32 layer)
        {
            m_RefuseForestLayer = layer;
        }
        [[nodiscard]] const ForestCanopy& GetCanopy() const
        {
            return m_Canopy;
        }
        [[nodiscard]] bool NeedsCanopyResync() const noexcept
        {
            return m_CanopyNeedsResync;
        }
        // Lightweight canopy-only resync after streaming promotion/eviction:
        // updates ForestCanopy to the resident revision without triggering a
        // full placement/instance rebuild or blocking streaming residency.
        // Returns true if the visible canopy surface changed.
        bool SyncCanopyIfNeeded(const TArray<FoliageLayer>& layers, const TerrainData& terrainData,
                                const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                const TerrainStreamer* streamer = nullptr);
        [[nodiscard]] u64 GetPublishedRebuildSerial() const
        {
            return m_PublishedRebuildSerial;
        }
        [[nodiscard]] f64 GetRebuildLatencyMs() const
        {
            return m_RebuildLatencyMs;
        }
        [[nodiscard]] u64 GetRebuildStagingCpuBytes() const;

        // The whole system stopped drawing — the component was disabled, or its
        // last layer was removed. Retires every canonical instance rather than
        // leaving records that claim plants exist (issue #1230); ids are not
        // reused afterwards. Idempotent, so Scene can call it unconditionally.
        void ClearInstances();

        [[nodiscard]] const FFoliageRebuildTimings& GetRebuildTimings() const
        {
            return m_RebuildTimings;
        }

        // Render all visible foliage layers (frustum culled per-chunk groups)
        void Render(
            const Frustum& frustum,
            const glm::vec3& cameraPos,
            const Ref<Shader>& shader);

        // Render shadow depth pass for all layers.
        //
        // `shadowViewIndex` is this cascade's / atlas entry's item index in the
        // region. It selects the cull slot DispatchShadowViewCulling filled for
        // it; a slot that was never culled (index past kMaxShadowViews, or no
        // cull at all) draws every generated instance, which is a correct frame
        // and a slower one.
        //
        // READS ONLY, and that is load-bearing: this runs inside
        // ShadowRenderPass's RecordParallel region, where a buffer written by
        // two items is a hard Vulkan error. Every write happens earlier, in
        // DispatchShadowViewCulling.
        //
        // `cardCutover` (#1580, FoliageShadowInvalidation::FirstCardLevel): a
        // layer whose first card level the view's clip level reaches skips its
        // authored-mesh parts and draws each plant's card, the hand-over band
        // zeroed so the card owns every plant, near ones included. The cull for
        // the view must have been dispatched with the same ViewInputs::CardCutover.
        void RenderShadows(const Ref<Shader>& depthShader, f32 time, u32 shadowViewIndex,
                           const Ref<Shader>& impostorDepthOverride = {},
                           const std::function<void()>& afterProgramBind = {},
                           const FoliageShadowInvalidation::CardCutover& cardCutover = {}) const;

        [[nodiscard]] BoundingBox GetShadowBounds() const;

        // The first VSM clip level layer `layerIndex` casts through cards under
        // `cutover`'s settings (#1580): past the level a receiver at the layer's
        // mesh reach selects; 0 for a layer with no mesh.
        [[nodiscard]] u32 GetLayerFirstCardLevel(u32 layerIndex, const FoliageShadowInvalidation::CardCutover& cutover) const;
        // The farthest from the main eye, in world metres, that the layer still
        // draws its authored mesh (FoliageLod::MeshRegionReach of its hand-over
        // band); 0 for a layer with no mesh.
        [[nodiscard]] f32 GetLayerShadowMeshReach(u32 layerIndex) const;
        // Computes every layer's first card level under `cutover`'s settings for
        // this frame -- the cull and the draw then read it per view instead of
        // re-deriving it -- and returns them folded into one key: a change of
        // any is a silhouette change the VSM must invalidate for. Call once per
        // frame before the VSM views (ShadowRenderPass's invalidation step).
        [[nodiscard]] u64 UpdateVsmCardCutover(const FoliageShadowInvalidation::CardCutover& cutover);

        // Shadow views asked to cull past the last cull slot since creation:
        // each drew every generated plant, uncompacted. ShadowRenderPass
        // records a region in batches of kMaxShadowViews so this stays 0
        // (#1590); Levers::FaultShadowFoliageCullCap is what moves it.
        [[nodiscard]] u64 GetShadowViewsPastCullSlots() const
        {
            return m_ShadowViewsPastCullSlots;
        }

        // ── Virtual shadow map page caching (#1580) ──────────────────────
        //
        // What changes the foliage's shadow silhouette WITHOUT any motion:
        // the canonical records, the terrain transform, and every layer
        // parameter the shadow draw or its cull reads. ShadowRenderPass hands
        // it to ShadowFamilyCache, which invalidates every clip level when it
        // moves; motion is CollectVsmInvalidations' business.
        [[nodiscard]] u64 GetShadowRevision() const;

        // This frame's motion-driven invalidations for the directional clip
        // levels, from DECLARED displacement bounds -- see
        // FoliageShadowInvalidation.h for the policy and its error bound.
        struct VsmInvalidationInputs
        {
            // World size of one texel of each clip level, finest first.
            std::span<const f32> TexelWorldSizes;
            // VirtualShadowMapSettings, for the level a distance selects.
            f32 Clip0HalfExtent = 2.0f;
            f32 ClipSelectionBias = 1.0f;
            // The rotation's frame counter and whether the main eye moved since
            // the last frame.
            u64 Frame = 0;
            bool EyeMoved = false;
        };
        struct VsmInvalidation
        {
            BoundingBox WorldBounds;
            u32 ClipLevelMask = 0; // bit L = level L; never 0 here
        };
        void CollectVsmInvalidations(const VsmInvalidationInputs& inputs, TArray<VsmInvalidation>& out) const;

        // The farthest, in world metres, any shadow-casting plant's vertices
        // can move from rest this frame by DECLARED bounds (#2091): the wind,
        // plus the interaction push while an influence is live. A cached
        // directional cascade whose texel is at least this keeps the foliage in
        // its static layer.
        [[nodiscard]] f32 GetShadowMaximumDisplacement() const;
        // How many times a shadow view's cull slot overflowed: each new or
        // raised demand the readback reported (RaisePendingGrow), and each
        // other reallocation of a used slot, which may discard a demand not
        // yet read back. The frames
        // before the grow it waits for drew that view's plants short (#1581),
        // so a cached cascade's static foliage redraws when this moves, once
        // per overflow: the redraw's cull applies the grow (#2091).
        [[nodiscard]] u64 GetShadowSlotOverflows() const
        {
            return m_ShadowSlotOverflows;
        }

        // MakeCullInputs for one directional clip level, with what the group
        // pass needs to reject groups over no dirty page (#1580).
        [[nodiscard]] FoliageGPUCuller::ViewInputs MakeVsmClipCullInputs(const glm::mat4& worldViewProjection,
                                                                         const glm::vec3& mainViewWorldPosition,
                                                                         u32 clipLevel, const glm::ivec2& pageOffset,
                                                                         RHI::ResourceHandle dirtyPagePyramid) const;

        // Cull ONE shadow view into its own slot. Call once per active view,
        // BEFORE the region's parallel recording starts; `shadowViewIndex` is
        // the item index. Returns false when the index is past kMaxShadowViews
        // or nothing could be culled -- that view then draws uncompacted.
        bool DispatchShadowViewCulling(u32 shadowViewIndex, const FoliageGPUCuller::ViewInputs& cullInputs);

        // Retire every shadow slot's result. Call at the top of a shadow region,
        // before its per-view culls: a slot left Active from the PREVIOUS region
        // (or the previous frame) would have a later cascade draw the plants some
        // other light could see.
        void ResetShadowViewCulling();

        // Copy every slot's demand out for the non-stalling overflow
        // readback (#1581). ShadowRenderPass calls it once its culls for the
        // frame are done, so the fence covers them; the main-view cull calls it
        // too when no shadow pass did, for the frame before. Never from inside
        // a parallel recording item.
        void CaptureCullDemand();

        // The plant refs a view slot holds room for (#1581), over every layer; 0 when it has no
        // stream yet.
        [[nodiscard]] u32 GetCullStreamCapacity(u32 slot) const;

        // How many times a slot has grown because its view overflowed it
        // (#1581). Every grow is also one log line.
        [[nodiscard]] u32 GetCullStreamGrowCount() const
        {
            return m_CullStreamGrows;
        }

        // Plants the layer's sizing cells cover (#1911): equal to the layer's plants once a
        // build has been published.
        [[nodiscard]] u32 GetCullSizingPlantCount(u32 layerIndex) const;

        // How many times a slot grew BEFORE a cull because its view moved past
        // what the slot was estimated for (#1911). No frame drew short for
        // these, so they are not overflows.
        [[nodiscard]] u32 GetCullStreamPreemptiveGrowCount() const
        {
            return m_CullStreamPreemptiveGrows;
        }

        // Wall time the re-estimates have taken this session (#1911),
        // in microseconds: the CPU cost of sizing ahead of the cull. The
        // benchmark capture records it per frame.
        [[nodiscard]] u64 GetCullSizingEstimateMicroseconds() const
        {
            return m_CullSizingEstimateMicroseconds;
        }

        // Off = a slot is estimated only when it is created,
        // as before #1911, so a view change overflows and grows the
        // #1581 way. For tests that must drive a real overflow and the grow
        // after it; production never turns it off.
        void SetDebugPreemptiveCullSizing(bool enabled)
        {
            m_DebugPreemptiveCullSizing = enabled;
        }

        // ── GPU patch + instance culling (issue #1235) ────────────────────

        // Dispatch the MAIN view's cull. Called at submission, before
        // GetActiveLayerDrawInfo, so the compacted buffers and indirect commands
        // exist by the time the foliage pass replays its bucket.
        //
        // `maxDistanceScale` is not a parameter: each layer's own ViewDistance
        // is the cutoff, because that is the distance its shaders fade it out
        // at, and a second authored number would be a second thing to keep in
        // step.
        //
        // `pixelScale` is Renderer3D::GetCullPixelScale of the view, for the layers that stop at a height
        // in pixels (#2093); the shadow views that follow use the same one.
        void DispatchMainViewCulling(const glm::mat4& worldViewProjection, const glm::vec3& viewWorldPosition, f32 pixelScale = 0.0f);

        // Terrain-local cull inputs for a view given its WORLD view-projection
        // and the MAIN view's world position. Exposed because ShadowRenderPass
        // has to build the light's, and the terrain transform that makes the
        // conversion possible lives here.
        [[nodiscard]] FoliageGPUCuller::ViewInputs MakeCullInputs(const glm::mat4& worldViewProjection,
                                                                  const glm::vec3& mainViewWorldPosition) const;

        // The A/B lever for the dense-scene timing the issue's third criterion
        // asks for, and the switch a capability failure flips. Process-wide
        // rather than per renderer: the comparison it exists for is "this frame
        // with culling vs this frame without", and a per-object flag would make
        // that depend on which terrain entity you happened to select.
        static void SetGPUCullingEnabled(bool enabled);
        [[nodiscard]] static bool IsGPUCullingEnabled();

        // Forwards to FoliageGPUCuller::SetDebugOutputCapacity -- see there for
        // why the overflow path is exercised by genuinely truncating rather than
        // by faking the flag.
        void SetDebugCullCapacity(u32 entries);

        // True when the last main-view dispatch produced compacted draws. Deliberately not
        // latched: a frame that fell back must report that it fell back.
        [[nodiscard]] bool WasMainViewCulled() const
        {
            return m_MainViewCulled;
        }
        // Physical layer slots this renderer holds, including ones with no
        // instances. Indexes ReadbackCull, and is the space the draw info's
        // LayerIndex lives in.
        [[nodiscard]] u32 GetLayerCount() const
        {
            return static_cast<u32>(m_Layers.Num());
        }

        // Read a view slot's cull back to the CPU. STALLS -- see
        // FoliageGPUCuller::Readback. False when that slot has no live cull.
        [[nodiscard]] bool IsCullViewActive(u32 slot) const;
        [[nodiscard]] bool ReadbackCull(FoliageGPUCuller::ViewSlot slot, FoliageGPUCuller::Readback& out) const;

        // The owning terrain entity's world transform. GenerateInstances emits
        // instance positions in TERRAIN-LOCAL space (x/z in [0, WorldSize], y
        // the raw sampled height in [0, HeightScale] — no base offset), exactly
        // like the terrain mesh itself, so something has to place them.
        //
        // The MAIN draw gets that transform from its command packet
        // (Scene passes it to Renderer3D::DrawFoliageLayer, and
        // CommandDispatch::DrawFoliageLayer uploads it as the shaders' single
        // `u_Model` entry). RenderShadows has no command packet — ShadowRenderPass
        // drives it straight off this object — so it needs the transform stored
        // here, and it was uploading plain identity instead, casting every
        // island's foliage shadow from a heap of plants at the world origin
        // (issue #953). Render() below uploads it too, for when it regains a
        // caller; it currently has none.
        //
        // Kept as a MATRIX rather than baked into the instance positions so a
        // terrain that moves takes its foliage with it, with no rebuild.
        void SetTerrainTransform(const glm::mat4& transform)
        {
            m_TerrainTransform = transform;
            // The canonical records are terrain-local, so a terrain that moves
            // invalidates no identity (issue #1230) -- only the groups' cached
            // world bounds change, and the registry no-ops when the matrix is
            // unchanged, which is the common case since this runs every frame.
            m_Canonical->Registry.SetTerrainTransform(transform);
        }

        void StageGPUScene(u64 owner);

        // Canonical per-instance identity, spatial groups and the
        // represented-vs-unsupported census (issue #1230). The tree table is
        // a PROJECTION of these records; nothing may key state on a row of it.
        [[nodiscard]] const FoliageInstanceRegistry& GetInstanceRegistry() const
        {
            return m_Canonical->Registry;
        }

        // What each texture a layer draws passes at its AlphaCutoff (issue
        // #1399): the card, one entry per authored-mesh part, and the
        // impostor bake — whichever of those the layer actually draws. Holds
        // histograms rather than a fraction, so the inspector re-evaluates any
        // cutoff without a rebuild. Empty for an out-of-range slot or a layer
        // that has not been generated.
        [[nodiscard]] std::span<const FoliageAlphaCoverage::Entry> GetAlphaCoverage(u32 layerIndex) const;

        // The layer's baked octahedral impostor, or null when it has none —
        // for inspecting what the far field is actually made of.
        [[nodiscard]] const ImpostorAtlas* GetImpostorAtlas(u32 layerIndex) const
        {
            if (layerIndex >= static_cast<u32>(m_Layers.Num()) || !m_Layers[static_cast<i32>(layerIndex)].Impostor.IsValid())
                return nullptr;
            return &m_Layers[static_cast<i32>(layerIndex)].Impostor;
        }

        [[nodiscard]] u32 GetTotalInstanceCount() const;
        [[nodiscard]] u32 GetVisibleInstanceCount() const
        {
            return m_VisibleInstances;
        }

        // Returns draw info for all active layers (InstanceCount > 0 && VAO valid).
        // Used by Scene to create DrawFoliageLayerCommand packets per layer.
        // With a view-projection, a ground-cover layer comes back as one draw per run of
        // its squares in that view; without one it is whole. Other layers cull on the GPU.
        [[nodiscard]] TArray<FoliageLayerDrawInfo> GetActiveLayerDrawInfo(const glm::mat4* viewProjection = nullptr) const;
        void QueueRayTracing(u64 owner, const glm::vec3& cameraPosition) const;

        // Configure before GenerateInstances. Update once before any consumer
        // extracts this frame. A true return requests one identity-preserving
        // reconcile and temporal-history invalidation from the owning scene.
        void SetStreamingEnabled(bool enabled);
        // Layers with a CoverRadius: grows the ground they newly reach, drops what
        // they left and sinks every plant by the snow on it. Once per frame, from the
        // primary view, with `cameraPosition` in world space. `snow` may be null.
        void UpdateGroundCover(const TArray<FoliageLayer>& layers, const TerrainData& terrainData, const TerrainMaterial* material,
                               f32 worldSizeX, f32 worldSizeZ, f32 heightScale, const SnowSurfaceMap* snow,
                               const glm::vec3& cameraPosition);
        [[nodiscard]] bool UpdateStreamingResidency(const TArray<FoliageLayer>& layers, const glm::vec3& cameraPosition);
        // The record's own draw in [0, 1), the one the shaders thin it and hand it over by.
        [[nodiscard]] f32 GetPlantSeed(const FoliageInstanceRecord& record) const;
        // The plants of every layer as the GPU has them, or null before the first build.
        [[nodiscard]] const FFoliageTreeTable* GetTreeTable() const
        {
            return m_Table.GetSource().Raw();
        }
        [[nodiscard]] const FFoliageStreamingStats& GetStreamingStats() const
        {
            return m_StreamingStats;
        }
        // What the layers hold right now, by category. Computed on demand from
        // the layers rather than read from the stats, which refresh once a
        // frame before that frame's culls run.
        [[nodiscard]] FFoliageMemoryBreakdown GetMemoryBreakdown() const;
        void SetStreamingLoadGate(std::optional<Tasks::FTaskEvent> gate)
        {
            m_StreamingLoads.SetStartGate(std::move(gate));
        }

        void SetTime(f32 time, f32 prevTime)
        {
            m_WindHistory.Advance(time, prevTime);
            m_Time = m_WindHistory.Time;
            m_PrevTime = m_WindHistory.PreviousTime;
        }

        // The size of one casting plant, wind and push included, in world
        // metres: the radius the shadow cull tests around its root.
        [[nodiscard]] f32 GetShadowPlantReach() const;

        [[nodiscard]] f32 GetTime() const
        {
            return m_Time;
        }

        [[nodiscard]] f32 GetPreviousTime() const
        {
            return m_PrevTime;
        }

        // The program this renderer's impostor layers cast shadows with, or
        // null while it has none. Renderer3D::AddFoliageShadowCaster notes it
        // for the shadow pass's pipelines (#1669).
        // The compute kernels the shadow views' culls bind (#2091).
        [[nodiscard]] std::array<const ComputeShader*, 5> GetShadowCullPrograms() const
        {
            return m_Culler.GetViewCullPrograms();
        }
        [[nodiscard]] const Ref<Shader>& GetImpostorDepthShader() const
        {
            return m_ImpostorDepthShader;
        }

      private:
        // One drawable index range of a layer's geometry, with the material it
        // is drawn with (issue #1233). The card is a single part; an authored
        // mesh contributes one part per submesh so a plant whose trunk and
        // leaves use different textures renders as authored.
        using LayerDrawPart = FoliageLayerDrawPart;

        // Internal per-layer GPU data
        using LayerRenderData = FoliageLayerRenderData;

        // ONE draw this layer contributes: an index range of one of its vertex
        // arrays, the material it is drawn with, and the distance band it owns.
        //
        // THE list, walked by all three consumers — the beauty/G-Buffer
        // submission path (GetActiveLayerDrawInfo), the shadow pass
        // (RenderShadows) and the direct Render() path. That is what makes
        // issue #1233's fourth criterion structural rather than reviewable: a
        // pass cannot draw a quad where another drew a pine, because none of
        // them decides what to draw.
        using LayerDraw = FoliageLayerDraw;
        void EnumerateLayerDraws(const LayerRenderData& data, TArray<LayerDraw>& out) const;
        [[nodiscard]] f32 LayerShadowMeshReach(const LayerRenderData& layer) const;
        [[nodiscard]] u32 LayerFirstCardLevel(const LayerRenderData& layer, const FoliageShadowInvalidation::CardCutover& cutover) const;
        [[nodiscard]] bool LayerCastsCards(const LayerRenderData& layer, const FoliageShadowInvalidation::CardCutover& cutover) const;
        // The density LOD the layer's draws AND its cull read this frame: the
        // authored one, or none under OLO_FOLIAGE_NO_DENSITY_LOD (#1391). One
        // accessor, so the cull can never drop a plant the draw still thins
        // to alpha zero by a different rule.
        [[nodiscard]] static FoliageLod::Params ActiveLod(const LayerRenderData& data);
        // FoliageLod::ScreenReach of a layer in the current main view.
        [[nodiscard]] f32 ActiveScreenReach(const LayerRenderData& data) const;
        // u_MeshParams.w of the layer's far card (#1533): FoliageLod::CardNormalLane
        // when the card is the mesh's bake, 0 for the legacy tuft. See the
        // definition for when a card counts as a bake.
        [[nodiscard]] static f32 MeshLayerCardLane(const LayerRenderData& data);

        // Run one view's cull. Returns true when the slot holds compacted draws.
        bool CullForView(u32 slotIndex, const FoliageGPUCuller::ViewInputs& inputs);
        // How every layer is drawn in a view, and its draws in EnumerateLayerDraws' order.
        // `firstPart` says where a layer's draws start in the command buffer.
        void DescribeView(u32 slotIndex, const FoliageGPUCuller::ViewInputs& inputs, TArray<FoliageGPUCuller::LayerView>& layers,
                          TArray<FoliageGPUCuller::Part>& parts, TArray<u32>& firstPart) const;
        // Give every layer the refs of all its plants, for a view that draws without a cull. Not
        // from a parallel recording item: it allocates.
        void EnsureUncompactedStreams();
        // Put the tree table on the GPU if it is not there, and the layers' current bounds
        // into it. False when there is nothing to draw or the upload failed.
        bool EnsureTreeTable();
        // How far from the main eye each layer is drawn, in world metres; below 0 for one without
        // plants. `generated` stands in for the layers' own plant counts while they are staged.
        static void LayerReaches(const TArray<LayerRenderData>& layers, const TArray<FFoliageGeneratedLayer>& generated,
                                 TArray<f32>& out);
        // Puts the plants this view can draw on the GPU (#2092). False when a transfer failed.
        bool RequireTreeTiles(const FoliageGPUCuller::ViewInputs& inputs);
        // Retire every demand capture the GPU has finished and mark each slot
        // that overflowed to grow at its next cull (#1581).
        void PollCullDemand();
        // (Re)create the layer's vertex arrays over `slot`'s plant refs.
        void RebuildCulledVertexArrays(LayerRenderData& data, u32 slot) const;

        void BuildQuadGeometry(LayerRenderData& data) const;
        // Builds (or rebuilds) the layer's private copy of the authored mesh.
        // Returns false and logs loudly when the mesh will not load — the layer
        // then draws its card everywhere, which is the pre-#1233 look, and the
        // registry counts the variant as unavailable. Never a silent fallback.
        bool BuildMeshGeometry(LayerRenderData& data, const FoliageLayer& layer) const;
        // Give a layer's mesh parts the texture objects another part, or another layer of
        // its family, already loaded from the same file (#2092): eight meshes of one
        // species draw from one atlas, not eight copies of it.
        void ShareLoadedPartAlbedos(LayerRenderData& data, f32 alphaCutoff) const;
        // The leaf map a layer of the same family already loaded from `path`, or null.
        [[nodiscard]] Ref<Texture2D> FindLoadedLeafMap(const LayerRenderData& data, const FString& path) const;
        // (Re)creates the vertex arrays over whatever geometry and instance
        // buffers the layer currently holds. Split out because the instance VBO
        // has to be bound into EVERY vertex array the layer draws from, and a
        // capacity grow replaces it.
        void RebuildVertexArrays(LayerRenderData& data) const;
        // Only VAO and MeshVAO, the two over AllRefs. The views' culled arrays, which submitted
        // draws may name, stay.
        void RebuildUncompactedVertexArrays(LayerRenderData& data) const;
        FFoliageRebuildTimings m_RebuildTimings;
        FFoliageGenerationLayerSpec PrepareLayerRenderData(LayerRenderData& data, const FoliageLayer& layer);
        using FRebuildLoads = TCancellableLoadSet<u64, Ref<FFoliageGenerationPayload>, Ref<FFoliageGenerationInput>>;
        using FRebuildLoadRecord = FRebuildLoads::FRecord;
        struct FRebuildState
        {
            Ref<FoliageRenderer> Staged;
            Ref<FFoliageGenerationInput> Input;
            Ref<FFoliageGenerationPayload> Ready;
            TArray<u32> BorrowedAtlasNodes;
            // The private copy each published albedo got for a cutoff edit, by the
            // published texture: parts that shared one keep sharing.
            std::unordered_map<const Texture2D*, Ref<Texture2D>> PrivateAlbedos;
            u64 Serial = 0;
            i32 ResourceLayer = 0;
            bool Launched = false;
            bool Synchronous = false;
            bool ClearingChanged = false;
            std::chrono::steady_clock::time_point Started;
        };
        std::optional<FRebuildState> m_Rebuild;
        FRebuildLoads m_RebuildLoads;
        TArray<Ref<FFoliageGenerationInput>> m_CancelledIdentityReaders;
        u64 m_NextRebuildSerial = 1;
        u64 m_PublishedRebuildSerial = 0;
        f64 m_RebuildLatencyMs = 0;
        TArray<f32> m_PublishedHeights;
        TArray<FoliageLayer> m_PublishedLayers;
        // One ground-cover layer's plants, by square of the layer's own cells.
        struct FCoverLayer
        {
            // The refs of one square, and the box around them in terrain space.
            struct FSquare
            {
                u32 First = 0;
                u32 Count = 0;
                BoundingBox Bounds;
            };
            TArray<FSquare> Squares; // in the order of their refs
            std::map<std::pair<i32, i32>, TArray<FoliagePlacement::Placement>> Tiles;
            u64 SnowRevision = ~0ull;
            FoliageBoundsProfile Profile; // what the squares' boxes were made with
            glm::mat4 Transform{ 1.0f };  // what the snow was read through
            u32 Shown = 0;                // plants uploaded; the layer holds fewer once a rebuild replaced it
            // The plants of this layer alone, replaced as a whole. Its draws are direct, with the
            // refs in FoliageLayerRenderData::AllRefs square by square.
            FFoliageResidentTable Table;
        };
        std::map<i32, FCoverLayer> m_Cover; // by layer index; every other layer is in m_Table
        u64 m_CoverRevision = 0;            // counts what m_Cover uploaded
        [[nodiscard]] const FFoliageResidentTable& TableOf(i32 layer) const;
        TArray<FoliageLayer> m_CoverLayers; // what m_Cover was grown from
        u32 m_PublishedResolution = 0;
        glm::vec3 m_PublishedTerrainSize{ 0.0f };
        // What was built when the published forest was placed, and what chose its kinds; the
        // next construction edit is compared with them. The painted planes are not kept.
        FoliagePlacement::MaskSnapshot m_PublishedMasks;
        FoliageKinds::ForestEdge m_PublishedEdge;
        void KeepPublishedMasks(FoliagePlacement::MaskSnapshot& masks);
        u64 m_ClearingEdits = 0;
        void CancelRebuild();
        void FenceIdentityReaders();
        void ShutdownRebuilds();
        void PublishRebuild();
        // Forgets every view the slots were sized for (#1911), so the next
        // cull of each view re-estimates against the plants that exist now.
        void ResetCullSizing();
        // Another publication's table, or none: every slot's draws and sizing are of plants that
        // are gone.
        void RetireCulledViews();
        static void RetireRebuildRecords(TArray<FRebuildLoadRecord> records);

        // Bakes (or re-bakes) the layer's octahedral impostor atlas if UseImpostor
        // and the mesh/grid/layout differs from what was last baked. No-op otherwise.
        // callerAssignsCanopyMean: UploadStreamingMesh sets ImpostorCanopyMean from the
        // pixels it decoded; every other bake measures the parts it drew.
        void UpdateImpostorAtlas(LayerRenderData& data, const FoliageLayer& layer, bool callerAssignsCanopyMean = false);
        // Canopy mean of resident mesh parts at alphaCutoff: non-bark parts first, then
        // bark. std::nullopt when the card albedo supplies the colour (an untextured
        // part, or no textured part); zero alpha when every texel is cut away.
        // A failed texture readback also returns std::nullopt and sets
        // *outReadbackFailed, so a caller that records the mean can tell the two apart.
        [[nodiscard]] static std::optional<glm::vec4> ResidentMeshPartsCanopyMean(const TArray<FoliageLayerDrawPart>& parts,
                                                                                  f32 alphaCutoff,
                                                                                  bool* outReadbackFailed = nullptr);
        // The mean of an atlas baked from these parts and this card: std::nullopt
        // while a texture readback fails.
        [[nodiscard]] static std::optional<glm::vec4> MeasureAtlasCanopyMean(const TArray<FoliageLayerDrawPart>& parts,
                                                                             const Texture2D* card, f32 alphaCutoff);
        // Measures each atlas mean a failed readback left pending, from the textures
        // its bake retained, and requests a resync for each it records. Returns false
        // while one still fails. Only consumeRetry attempts (SyncCanopyIfNeeded's and
        // RequestRebuild's, each behind its 60-frame backoff) count: a mean that fails all of them is dropped with an
        // error and the atlas keeps no mean.
        bool MeasurePendingImpostorCanopyMeans(bool consumeRetry);
        // Counts a canopy refused for a failed readback; true once the refusals are
        // used up, when the caller publishes anyway.
        [[nodiscard]] bool AcceptCanopyReadbackFailure();
        static void ResetImpostorCanopyMean(LayerRenderData& data);
        // Measures a pending atlas mean one last time before its retained textures
        // go (eviction, ClearInstances), recording it or dropping it with an error.
        void SettleImpostorCanopyMean(LayerRenderData& data);

        // Re-measures the layer's alpha coverage when an input moved, then
        // judges every entry at the layer's CURRENT cutoff and warns once per
        // implausible one (issue #1399). A diagnostic: it reads the layer and
        // writes only the coverage fields.
        void UpdateAlphaCoverage(LayerRenderData& data, const FoliageLayer& layer, bool meshDrawn,
                                 bool impostorDrawn);

        // A reflection-only group of plants, one representation (#1533).
        // Plain data; its plants are a run of ReflectionSplit::Records.
        // MeshRepresentation 2 (cards) means the group has no mesh tier.
        struct ReflectionCandidate
        {
            u32 LayerIndex = 0u;
            u32 MeshRepresentation = 2u;
            RayTracing::VegetationPolicy::ReflectionGroupCost Cost;
            f32 Distance = 0.0f;
            u64 FirstId = 0u;
            u32 FirstRecord = 0u;
            u32 RecordCount = 0u;
        };
        // The reflection-only layers' plants split into groups (#1533): a
        // pass over every plant, 216k for the showcase lawn. Kept while the
        // camera stays within kReflectionSplitTolerance of where it was taken
        // and the records, the terrain and the layers are the ones it was
        // taken from. Reflections need no exact distances; shadow casters,
        // which must match the raster, are split every frame.
        struct ReflectionSplit
        {
            TArray<ReflectionCandidate> Candidates;
            TArray<const FoliageInstanceRecord*> Records;
            glm::mat4 Terrain{ 1.0f };
            glm::vec3 Camera{ 0.0f };
            u64 RecordsEpoch = 0u;
            u64 LayersKey = 0u;
            bool Valid = false;
        };
        static constexpr f32 kReflectionSplitTolerance = 0.25f;
        mutable ReflectionSplit m_ReflectionSplit;
        // The casting groups traced at their requested tier last frame
        // (#1354), by layer and first plant: their upgrade needs no margin
        // (VegetationPolicy::UpgradeMarginDivisor), so a group at the edge of
        // the plan keeps its tier instead of flipping every frame.
        mutable std::unordered_set<u64> m_CastingRequested;
        // The wind clock at the last casting plan (#1354). The plan's refresh
        // rates come from the step since then, measured here rather than read
        // from m_PrevTime: the cache ages its snapshots once per plan, and a
        // previous time the scene re-seeds reads as a clock that stands still.
        mutable f32 m_PlanAnimationTime = -1.0f;
        // The last step the clock actually took, kept while it stands still.
        mutable f32 m_PlanAnimationStep = 0.0f;
        // The schedule step (VegetationPolicy::ScheduleFrameStep, #1870).
        mutable f32 m_PlanScheduleStep = 0.0f;

        TArray<LayerRenderData> m_Layers;
        Ref<FFoliageCanonicalState> m_Canonical = Ref<FFoliageCanonicalState>::Create();
        FoliageGPUCuller m_Culler;
        // The plants on the GPU, one table for every layer (#2092).
        FFoliageResidentTable m_Table;
        TArray<f32> m_LayerReaches; // scratch
        struct CullViewSlot
        {
            FoliageGPUCuller::ViewResources Resources;
            // Where each layer's draws start in Resources.DrawArgs.
            TArray<u32> FirstPart;
            // The cull this frame produced something drawable. Cleared
            // before every dispatch, so a slot that fell back reports it
            // rather than replaying the last successful frame's set --
            // the latched-flag bug TerrainGPUQuadtree::HasDispatched
            // documents.
            bool Active = false;
            // What the last read-back demand asked for beyond the
            // capacity (#1581), applied by the next cull into it. 0 = no grow.
            u32 Grow = 0;
            // The views this slot's capacity was last estimated for (#1911),
            // one per view sharing the slot: a shadow slot serves every
            // virtual-shadow-map clip level and local light, indexed by the
            // ViewInputs::SizingViewId ShadowRenderPass gives each, or by the
            // cull's position in the frame when a caller gives none. Each cull
            // re-estimates only when ITS view moved.
            TArray<FoliageGPUCuller::SizingView> SizedFor;
        };
        std::array<CullViewSlot, FoliageGPUCuller::kViewSlotCount> m_CullSlots;
        // The overflow readback (#1581), one entry a slot.
        FoliageCullDemandReadback m_CullDemand;
        TArray<u32> m_CullDemandRetired;
        // A cull ran since the last capture, so there is demand to copy out.
        bool m_CullDemandUncaptured = false;
        u32 m_CullStreamGrows = 0;
        // Slots grown ahead of a cull because their view's estimate no longer
        // fitted (#1911); these drew nothing short, unlike m_CullStreamGrows.
        u32 m_CullStreamPreemptiveGrows = 0;
        // Wall time spent re-estimating survivors (#1911), cumulative.
        u64 m_CullSizingEstimateMicroseconds = 0;
        bool m_DebugPreemptiveCullSizing = true;
        // Which cull into each slot this is, within the physical frame (#1911):
        // the index into CullViewSlot::SizedFor when the caller gave no
        // SizingViewId (FoliageGPUCuller::kMaxSizingViewsPerSlot caps both).
        std::array<u32, FoliageGPUCuller::kViewSlotCount> m_SlotCullOrdinal{};
        std::array<u64, FoliageGPUCuller::kViewSlotCount> m_SlotCullOrdinalFrame{};
        bool m_MainViewCulled = false;
        // Warn-once latches: a capability failure must
        // say so, but a renderer that says it every frame at 60 Hz is the same
        // as saying nothing (35k lines in one session -- see the GLStateGuard
        // note in docs/agent-rules).
        mutable bool m_WarnedCullUnavailable = false;
        bool m_WarnedShadowViewOverflow = false;
        u64 m_ShadowViewsPastCullSlots = 0;
        // Per layer, UpdateVsmCardCutover's result for this frame.
        TArray<u32> m_LayerFirstCardLevels;
        bool m_WarnedCullBracketSkipped = false;
        Ref<StorageBuffer> m_PlantParent;
        u64 m_LastStagedPublication = 0;
        u64 m_FirstPublicationFrame = ~0ull;
        u64 m_LastStagedFrame = ~0ull;
        u64 m_PoseResetGeneration = ~0ull;
        void PreparePlantParent();
        glm::mat4 m_TerrainTransform{ 1.0f };
        // The retry gate must compare exactly the inputs that dirty placement.
        // TerrainData is keyed by its process-unique runtime ID; Material is a non-owning identity token.
        struct TerrainSource
        {
            u64 TerrainId = 0;
            const TerrainMaterial* Material = nullptr;
            glm::vec3 Dimensions{};
            u64 HeightRevision = 0;
            u64 ClearingRevision = 0;
            u64 SplatmapRevision = 0;
            u64 ExclusionRevision = 0;
            std::optional<ForestMask> Forest;

            TerrainSource() = default;
            TerrainSource(const TerrainData& terrain, const TerrainMaterial* material, glm::vec3 dimensions, u64 exclusionRevision);
            bool operator==(const TerrainSource& other) const;
        };
        TerrainSource m_RequestedSource;
        TerrainSource m_RetrySource;
        TerrainSource m_CoverSource;
        u32 m_ExclusionChannel = 0;
        TArray<u8> m_ExclusionWeights;
        u64 m_ExclusionRevision = 0;
        std::optional<glm::uvec4> m_PendingHeightEdit;
        std::optional<std::pair<u64, u64>> m_HeightEditRevisionChange;
        bool m_HeightEditRevisionBroken = false;
        std::optional<std::pair<u64, u64>> m_HeightEditSplatmapChange;
        TArray<FoliageLayer> m_RetryLayers;
        // The list this renderer works on: `authored` itself, or with one more layer per
        // tree kind behind it (FoliageKinds::Expand, #2092). Rebuilt only when `authored`
        // changed, so the reference holds until a call with another list.
        [[nodiscard]] const TArray<FoliageLayer>& WithKinds(const TArray<FoliageLayer>& authored);
        TArray<FoliageLayer> m_AuthoredLayers;
        TArray<FoliageLayer> m_ExpandedLayers;
        void GeneratePreparedInstances(const TArray<FoliageLayer>& layers, const TerrainData& terrainData,
                                       const TerrainMaterial* material, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                       const FoliagePlacement::MaskSnapshot& masks,
                                       std::chrono::steady_clock::time_point requestStarted, f64 terrainSnapshotMs);
        ForestCanopy m_Canopy;
        bool m_RefuseCanopyUpload = false;
        bool m_ThrowCanopyUpload = false;
        i32 m_RefuseForestLayer = -1;
        u32 m_CanopyRetryFrames = 0;
        // Frames SyncCanopyIfNeeded waits after a failed resync before it
        // regenerates placements and re-bakes the canopy again; the resync
        // stays pending.
        u32 m_CanopyResyncRetryFrames = 0;
        // Consecutive rebuilds and resyncs refused because a canopy texture readback
        // failed. After kCanopyReadbackRefusals the next one publishes white for the
        // unreadable texture (with an error) rather than holding the forest forever.
        // Reset by a full measurement or a published canopy, not by a fallback whose
        // upload then failed: its retry publishes instead of refusing again.
        u32 m_CanopyReadbackRefusals = 0;
        f32 m_CasterDistance = 0.0f;
        void RecordTerrainSources(const TerrainData& terrainData, const TerrainMaterial* material,
                                  f32 worldSizeX, f32 worldSizeZ, f32 heightScale);
        // The interaction boxes CollectVsmInvalidations submitted last frame:
        // invalidated once more after an influence moves or retires, so its
        // last bend does not stay baked into a page (#1580).
        mutable TArray<BoundingBox> m_PreviousInfluenceBoxes;
        // Set when a shadow view's cull slot grows; the next
        // CollectVsmInvalidations redraws every clip level once, so pages drawn
        // while the slot overflowed are not kept by the cache (#1580, #1581).
        mutable bool m_VsmRefreshAfterShadowGrow = false;
        u64 m_ShadowSlotOverflows = 0;
        u32 m_VisibleInstances = 0;
        Ref<Shader> m_ImpostorDepthShader;
        FoliageWindHistory m_WindHistory;
        f32 m_Time = 0.0f;
        f32 m_PixelScale = 0.0f; // of the main view being drawn, DispatchMainViewCulling
        f32 m_PrevTime = 0.0f;

        struct FStreamingLayer
        {
            u64 Key = 0;
            FString Path;
            FString MiddlePath;
            FRepresentationDescriptor Descriptor;
            Ref<FRepresentationPayload> Ready;
            u64 StagingTicket = 0;
            bool WasResident = false;
            bool UploadFailed = false;
        };
        // What a canopy publication records per layer: the resident texture
        // revision it reflects and whether its mean is the card fallback.
        struct CanopyLayerSync
        {
            u64 Revision = 0;
            bool CardFallback = false;
            // A readback for this layer failed and its source is a fallback colour,
            // which the published canopy must not keep as a measured mean.
            bool ReadbackFailed = false;
            // The layer draws an atlas whose own mean is still pending: the caller
            // waits for that measurement instead of spending the shared refusal
            // limit. A failed card or mesh readback does not set it.
            bool AwaitsAtlasMean = false;
            // The source tints with the drawn atlas's baked tint (LayerRenderData::CanopyUsesBakedTint).
            bool BakedTint = false;
        };
        // Returns false when a resident texture readback failed: a failed readback is
        // not a colour, so the caller publishes nothing and retries after its backoff.
        // stagingFollows: a staged rebuild (RequestRebuild) follows, which re-bakes or
        // frees a stale streamed atlas; a canopy resync re-bakes nothing, so a stale
        // atlas it finds stays drawn and the canopy follows it.
        [[nodiscard]] bool BuildCanopyLayerTextureSources(const TArray<FoliageLayer>& layers,
                                                          TArray<CanopyLayerTextureSource>& outSources,
                                                          TArray<CanopyLayerSync>& outSyncs,
                                                          bool stagingFollows) const;
        // After a fallback published past the readback refusal limit: drops the
        // cached mean of every layer whose readback failed, so the next rebuild
        // reads that layer's resident textures again instead of retaining white.
        static void ForgetFailedReadbackMeans(ForestCanopy& canopy, const TArray<CanopyLayerSync>& layerSyncs);
        // A non-streaming mesh or impostor layer that draws its card because the
        // mesh failed to load or the impostor bake failed for its current MeshPath.
        [[nodiscard]] static bool DrawsCardFallback(const LayerRenderData& live, const FoliageLayer& layer);
        // Requests a canopy resync when a layer's published canopy mean no longer
        // matches the representation it draws (a bake or mesh load that failed or
        // recovered after its canopy source was chosen).
        void RequestCanopyResyncForDrawnRepresentations(const TArray<FoliageLayer>& layers);
        void EvictStreamingMesh(LayerRenderData& data, bool notifyCanopy = true);
        void DropStreamingLayer(FStreamingLayer& state);
        [[nodiscard]] bool UploadStreamingMesh(LayerRenderData& data, FStreamingLayer& state, const FoliageLayer& layer);
        [[nodiscard]] bool UpdateStreamingAlphaCutoffs(LayerRenderData& data, FStreamingLayer& state, const FoliageLayer& layer);
        void RefreshStreamingStats();
        bool m_StreamingEnabled = false;
        bool m_StreamingModeChanged = false;
        bool m_CanopyNeedsResync = false;
        u64 m_StreamingPinnedKey = 0;
        FRepresentationLoadQueue m_StreamingLoads;
        std::map<u32, FStreamingLayer> m_StreamingLayers;
        FFoliageStreamingStats m_StreamingStats;
        // Unregister before destroying any state captured by the reporter.
        RendererMemoryReporterHandle m_StreamingMemoryReporter;
    };
} // namespace OloEngine
