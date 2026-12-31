#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneFoliage.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    // Canonical identity for foliage instances (issue #1230).
    //
    // Before this, a plant WAS its row index in a per-layer instance buffer:
    // GenerateInstances rebuilt every layer wholesale, so every regeneration
    // renumbered every plant. Nothing downstream could say "this plant" across
    // two frames, which is what visibility and residency work (#1240, #1233)
    // needs to hang state off.
    //
    // The registry gives each plant a stable id that is INDEPENDENT of the
    // table's row order. The GPU row stays a projection of the record;
    // the record is the truth.
    //
    // ── What identity is keyed on ─────────────────────────────────────────
    //
    // A plant's identity is its PLACEMENT SLOT, not its position. The
    // generator is deterministic: layer L, grid cell (ix, iz) and the handful
    // of parameters that map a cell to an XZ position decide entirely whether
    // a plant appears there and where. So the key is
    //
    //     (layer identity, placement signature, cell x, cell z)
    //
    // and the consequences are deliberate:
    //
    //   * A terrain sculpt that moves a plant's ground height keeps its id —
    //     same plant, new Y. The record's position and bounds update.
    //   * A sculpt that makes a cell too steep DROPS that plant: the cell no
    //     longer emits, so its id retires. That falls out of the reconcile
    //     rather than needing a slope-specific rule.
    //   * An edit that changes the cell -> XZ mapping (density, world size, or
    //     the layer's generator seed, which is its physical index) changes the
    //     placement signature, so every id in that layer retires and fresh ones
    //     are issued. Those really are different plants in different places;
    //     keeping the ids would be the silent lie this class exists to prevent.
    //   * An edit that only changes ATTRIBUTES — tint, scale range, wind, view
    //     distance, impostor settings — keeps every id.
    //
    // ── Ids are never reused ──────────────────────────────────────────────
    //
    // Ids come from a monotonic counter, so a retired id can never be handed to
    // a different plant. That also makes "is this id retired?" free: an id is
    // retired iff it was issued and is not live. No retired-set to grow without
    // bound.
    using FoliageInstanceId = u64;

    inline constexpr FoliageInstanceId kInvalidFoliageInstanceId = 0;

    // How the renderer represents a live instance. Explicit metadata, per the
    // issue's first criterion — a consumer must not have to re-derive it from
    // layer flags.
    enum class FoliageRepresentation : u8
    {
        // The flat billboard card the raster path has always drawn.
        MeshCard = 0,
        // Octahedral impostor atlas (#433): beyond ImpostorStartDistance the
        // card cross-fades into a view-dependent impostor.
        Impostor,
        // The layer's authored plant mesh, drawn as real geometry up close
        // (#1233). The card or impostor still covers the distance band, so this
        // names what the instance is up close, which is what its bounds and its
        // material assignment are derived from.
        AuthoredMesh,
        // Canonical, but the current raster path draws nothing for it — the
        // layer produced placements and has no card geometry.
        //
        // Today this only occurs if the billboard VAO could not be created,
        // because every enabled layer gets one: with the card path alone,
        // every placed plant IS drawable, so this count is legitimately 0 in a
        // healthy scene and m_UnsupportedVariants is the counter that actually
        // moves. It is here as the honest name for "canonical but undrawn",
        // which the representations #1240 / #1233 add can genuinely be.
        Unsupported,
        Count,
    };

    inline constexpr sizet FoliageRepresentationCount =
        static_cast<sizet>(FoliageRepresentation::Count);

    [[nodiscard]] constexpr const char* GetFoliageRepresentationName(FoliageRepresentation rep)
    {
        switch (rep)
        {
            case FoliageRepresentation::MeshCard:
                return "Mesh card";
            case FoliageRepresentation::AuthoredMesh:
                return "Authored mesh";
            case FoliageRepresentation::Impostor:
                return "Impostor";
            case FoliageRepresentation::Unsupported:
                return "Unsupported";
            case FoliageRepresentation::Count:
                break;
        }
        return "Unknown";
    }

    // The shape one instance of a layer occupies, in units of the instance's
    // own scale — what turns a placement into a CONSERVATIVE bound without the
    // registry having to know whether it is bounding a card or a pine (#1233).
    //
    // TWO horizontal terms, because a layer with an authored mesh draws BOTH
    // shapes: the mesh up close and the card beyond MeshViewDistance. They
    // scale differently — the card anisotropically (x/z by `scale`, y by
    // `height * scale`), the mesh uniformly by `height * scale`, matching the
    // vertex stage and the impostor — and `height` is per instance, so no
    // single term covers both. The bound takes the larger, which is the union
    // of the two shapes and therefore conservative for whichever is drawn.
    struct FoliageBoundsProfile
    {
        // Half-extent scaled by `scale`. The card's 0.5 (a unit-wide quad).
        f32 m_HalfExtentXZ = 0.5f;
        // Half-extent scaled by `height * scale`. Zero for a card-only layer;
        // for an authored mesh, the largest XZ radius of the source AABB's
        // corners, so ANY of the per-instance Y rotations stays inside it.
        f32 m_HalfExtentXZHeightScaled = 0.0f;
        // Vertical span, scaled by `height * scale`. Card: [0, 1] (it stands on
        // the ground point). With a mesh, widened to the source AABB's y range
        // — a mesh authored below its origin makes m_MinY negative, and the
        // bound has to follow it down.
        f32 m_MinY = 0.0f;
        f32 m_MaxY = 1.0f;
        f32 m_WindDisplacement = 0.0f;
        // The interaction bend's own padding (issue #1238), kept separate from
        // the wind term because the two are derived from different authored
        // values and a reader tracing a too-small bound needs to know which one
        // is short. They ADD: a gust and a foot can displace the same plant at
        // the same time, and the bound has to hold when they do.
        f32 m_InteractionDisplacement = 0.0f;

        // Bitwise, not defaulted: cpp-coding-quality §2a forbids `==` on a
        // float-containing type, and §2a's whole-struct form is this one-liner
        // rather than a member-by-member chain (the struct is trivially
        // copyable, which Math::BitwiseEqual static_asserts).
        [[nodiscard]] auto operator==(const FoliageBoundsProfile& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    // Density compensation grows geometry, not the world-space displacement
    // pads. Always derive this from the uninflated geometry: applying it to the
    // last published profile compounds the bound on every unchanged rebuild.
    [[nodiscard]] inline FoliageBoundsProfile WithFoliageDensityGrowth(FoliageBoundsProfile geometry, f32 maximumScale)
    {
        const f32 grow = std::isfinite(maximumScale) ? std::max(maximumScale, 1.0f) : 1.0f;
        geometry.m_HalfExtentXZ *= grow;
        geometry.m_HalfExtentXZHeightScaled *= grow;
        geometry.m_MinY *= grow;
        geometry.m_MaxY *= grow;
        return geometry;
    }

    // The AABB one placed instance occupies, in the same TERRAIN-LOCAL space as
    // the instance rows. Shared by the registry's per-instance records and
    // FoliageRenderer's per-layer AABB so the two cannot disagree.
    [[nodiscard]] inline BoundingBox FoliageInstanceBounds(const glm::vec3& position, f32 scale, f32 height,
                                                           const FoliageBoundsProfile& profile)
    {
        const f32 heightScale = height * scale;
        const f32 halfXZ = std::max(profile.m_HalfExtentXZ * scale,
                                    profile.m_HalfExtentXZHeightScaled * heightScale);
        const glm::vec3 lo = position + glm::vec3(-halfXZ, profile.m_MinY * heightScale, -halfXZ);
        const glm::vec3 hi = position + glm::vec3(halfXZ, profile.m_MaxY * heightScale, halfXZ);
        const f32 pad = profile.m_WindDisplacement + profile.m_InteractionDisplacement;
        return BoundingBox(lo - glm::vec3(pad), hi + glm::vec3(pad));
    }

    // The generator inputs an instance's identity is keyed on. See the class
    // comment for why each part is here.
    struct FoliagePlacementKey
    {
        // Registry-assigned, stable across regenerations for the same layer.
        u32 m_LayerKey = 0;
        // Hash of everything that maps a grid cell to an XZ position.
        u64 m_PlacementSignature = 0;
        u32 m_CellX = 0;
        u32 m_CellZ = 0;

        [[nodiscard]] auto operator==(const FoliagePlacementKey&) const -> bool = default;
    };

    // The order the generator emits a layer's cells in: row by row.
    [[nodiscard]] constexpr bool FoliagePlacementPrecedes(const FoliagePlacementKey& a, const FoliagePlacementKey& b)
    {
        if (a.m_LayerKey != b.m_LayerKey)
            return a.m_LayerKey < b.m_LayerKey;
        if (a.m_PlacementSignature != b.m_PlacementSignature)
            return a.m_PlacementSignature < b.m_PlacementSignature;
        if (a.m_CellZ != b.m_CellZ)
            return a.m_CellZ < b.m_CellZ;
        return a.m_CellX < b.m_CellX;
    }

    // The material an instance is associated with. Interned by the registry so
    // thousands of instances share one descriptor and carry a 4-byte key.
    //
    // Paths rather than AssetHandles because that is what FoliageLayer authors
    // today; when foliage layers move to handles this struct is the one place
    // that changes.
    struct FoliageMaterialDesc
    {
        FString m_MeshPath;
        FString m_AlbedoPath;
        glm::vec3 m_BaseColor{ 1.0f };
        f32 m_Roughness = 0.8f;
        f32 m_AlphaCutoff = 0.5f;

        // Floats compared bitwise per cpp-coding-quality §2a — never ==.
        [[nodiscard]] auto operator==(const FoliageMaterialDesc& other) const -> bool
        {
            return m_MeshPath == other.m_MeshPath && m_AlbedoPath == other.m_AlbedoPath && Math::BitwiseEqual(m_BaseColor, other.m_BaseColor) && Math::BitwiseEqual(m_Roughness, other.m_Roughness) && Math::BitwiseEqual(m_AlphaCutoff, other.m_AlphaCutoff);
        }
    };

    // Two FStrings own external buffers; remaining material fields are scalar/glm values.
    template<>
    struct TIsTriviallyRelocatable<FoliageMaterialDesc>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageMaterialDesc::m_MeshPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageMaterialDesc::m_AlbedoPath)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageMaterialDesc::m_BaseColor)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageMaterialDesc::m_Roughness)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageMaterialDesc::m_AlphaCutoff)>::Value;
    };

    using FoliageMaterialKey = u32;
    inline constexpr FoliageMaterialKey kInvalidFoliageMaterialKey = ~0u;

    // One canonical plant.
    struct FoliageInstanceRecord
    {
        FoliageInstanceId m_Id = kInvalidFoliageInstanceId;
        FoliagePlacementKey m_Key;

        // Physical layer slot at generation time. Convenience for submission;
        // NOT identity — m_Key.m_LayerKey is.
        u32 m_LayerIndex = 0;
        // Row in the layer's part of the tree table. A PROJECTION of the record, not
        // identity: it changes freely between regenerations and the id does
        // not. Nothing may key state on it.
        u32 m_BufferIndex = 0;
        u32 m_GroupIndex = 0;

        FoliageMaterialKey m_MaterialKey = kInvalidFoliageMaterialKey;

        // Transform, in TERRAIN-LOCAL space — the same space the instance VBO
        // rows are in (see FoliageRenderer::SetTerrainTransform). World space
        // is this through the owning terrain's transform.
        glm::vec3 m_Position{ 0.0f };
        f32 m_Scale = 1.0f;
        f32 m_Rotation = 0.0f; // Y-axis, radians
        f32 m_Height = 1.0f;

        GPUScenePlantPose m_PreviousPose;
        bool m_Survived = false;

        [[nodiscard]] GPUScenePlantPose Pose() const
        {
            return { glm::vec4(m_Position, m_Scale), { m_Rotation, m_Height } };
        }

        // Terrain-local AABB for this one plant.
        BoundingBox m_LocalBounds;

        FoliageRepresentation m_Representation = FoliageRepresentation::MeshCard;

        // Hash of everything above that is not identity — position, scale,
        // rotation, height, representation and the material descriptor. This
        // is what "changed" means for GetGeneration(): a surviving plant whose
        // hash moved is an UPDATE, and a reconcile with updates advances the
        // generation even when no id was added or retired.
        u64 m_StateHash = 0;
    };

    // A spatial bucket of instances within one layer.
    //
    // This slice only has to make the groups exist, be queryable and carry
    // correct bounds — #1240 / #1233 hang visibility and residency off them.
    // No culling decision is made here.
    //
    // Groups do not span layers: submission is per layer (one draw call per
    // layer's instance stream), so a group that spanned layers could never be
    // the unit a draw is culled or compacted against.
    struct FoliageSpatialGroup
    {
        u32 m_LayerIndex = 0;
        glm::ivec2 m_Cell{ 0 };
        BoundingBox m_LocalBounds;
        // m_LocalBounds through the terrain transform. Recomputed when the
        // transform changes; no instance is invalidated by a terrain move.
        BoundingBox m_WorldBounds;
        // Two inline: a forest's trees stand one or two to a group, and half a
        // million groups with two heap blocks each is most of a rebuild.
        TArray<FoliageInstanceId, TInlineAllocator<2>> m_Instances;
        // Parallel to m_Instances: each id's index into the registry's records,
        // rebuilt with them (#1533). A per-frame consumer walks these instead
        // of a hash lookup per plant -- 216k a frame for the showcase lawn.
        TArray<u32, TInlineAllocator<2>> m_RecordIndices;
        u32 m_RepresentedCount = 0;
        u32 m_UnsupportedCount = 0;
    };

    // The instance TArray owns external storage; coordinates, bounds and counters are values.
    template<>
    struct TIsTriviallyRelocatable<FoliageSpatialGroup>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_LayerIndex)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_Cell)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_LocalBounds)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_WorldBounds)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_Instances)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_RecordIndices)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_RepresentedCount)>::Value &&
                                      TIsTriviallyRelocatable<decltype(FoliageSpatialGroup::m_UnsupportedCount)>::Value;
    };

    // What one reconcile did. The counts are always maintained; the id lists
    // make the contract assertable (and are what a test reads).
    struct FoliageRegistryDelta
    {
        TArray<FoliageInstanceId> m_Added;
        TArray<FoliageInstanceId> m_Retired;
        // Survived = kept its id. Updated = survived AND its state hash moved
        // (a sculpt lifted it, a tint edit changed its material, ...).
        u32 m_Survived = 0;
        u32 m_Updated = 0;
    };

    // Per-generation census, surfaced through GPU Scene diagnostics so foliage
    // that the canonical records cannot yet represent is visible rather than
    // absent from the scene inventory (issue #1230, third criterion).
    struct FoliageCensus
    {
        u32 m_CanonicalInstances = 0;
        u32 m_MeshCardInstances = 0;
        u32 m_ImpostorInstances = 0;
        // Instances whose near field is the layer's authored mesh (#1233).
        u32 m_AuthoredMeshInstances = 0;
        // See FoliageRepresentation::Unsupported: 0 in a healthy scene today.
        u32 m_UnsupportedInstances = 0;
        // Layers whose AUTHORED representation could not be provided: UseImpostor
        // with an atlas that failed to bake, or UseAuthoredMesh with a MeshPath
        // that would not load (#1233). Both fall back to the flat card — loudly,
        // never silently. The instances still draw (as cards), so they are not
        // Unsupported; the VARIANT is.
        u32 m_UnsupportedVariants = 0;
        u32 m_SpatialGroups = 0;

        [[nodiscard]] auto operator==(const FoliageCensus&) const -> bool = default;
    };

    class FoliageInstanceRegistry
    {
      public:
        // Worker seed from an immutable published record set. World bounds and
        // the terrain transform are deliberately excluded: only the owner may
        // update those while preparation is running.
        void SeedRebuildIdentity(const FoliageInstanceRegistry& published, bool includeRecords = true);
        // Residency changes geometry/representation, never placement or rows.
        // Refresh only affected metadata without rebuilding identity indexes.
        void BeginMetadataUpdate();
        bool UpdateLayerMetadata(u32 layerIndex, const FoliageLayer& layer, FoliageRepresentation representation,
                                 bool variantUnavailable, const FoliageBoundsProfile& profile);
        // Group edge length in terrain-local units. 16 m buckets a 100 m
        // island into ~40 groups per layer — coarse enough that the per-group
        // bookkeeping is negligible, fine enough to be a useful visibility
        // unit later. A constant rather than an authored field so this slice
        // adds no serialized state to FoliageComponent; #1240 can promote it
        // when it has a measurement to tune against.
        static constexpr f32 kGroupSize = 16.0f;

        // ── Population, driven by FoliageRenderer::GenerateInstances ──────
        //
        // BeginGeneration / (BeginLayer AddInstance* EndLayer)* / EndGeneration.
        // A layer that is skipped (disabled, zero density, removed) simply gets
        // no BeginLayer, and EndGeneration retires its instances.

        // Takes the FULL layer list, including layers that will not emit:
        // a layer's stable key is (name, ordinal-among-same-name), and
        // counting the ordinal over only the emitting layers made disabling
        // one of two same-named layers shift the other onto a different key,
        // silently retiring and reissuing every id it owned.
        void BeginGeneration(const TArray<FoliageLayer>& layers);

        // spacing, worldSizeX and worldSizeZ are the cell -> XZ mapping;
        // placementSeed is the generator seed (today derived from the layer's
        // physical index). Together they are the placement signature.
        // layerIndex indexes the list handed to BeginGeneration.
        // `boundsProfile` is the shape one instance occupies (see
        // FoliageBoundsProfile) — the card's by default, the source mesh's on a
        // layer drawing authored geometry, so conservative bounds follow the
        // geometry actually drawn instead of a quad's (#1233).
        void BeginLayer(u32 layerIndex, const FoliageLayer& layer,
                        u32 placementSeed, f32 spacing, f32 worldSizeX, f32 worldSizeZ,
                        FoliageRepresentation representation, bool variantUnavailable,
                        const FoliageBoundsProfile& boundsProfile = {});

        // bufferIndex is the row this instance occupies in the layer's part of the tree table.
        void AddInstance(u32 cellX, u32 cellZ, const FoliageInstanceData& row, u32 bufferIndex);

        void EndLayer();

        // Reconciles against the previous generation, builds spatial groups and
        // publishes the census and delta.
        void EndGeneration();

        // ── A construction edit, in place ─────────────────────────────────
        //
        // BeginEdit / (RemovePlant | AddPlant)* / SetBufferRow* / EndEdit. For the plants a trail
        // removes or an undo gives back, a few hundred out of a million, where a
        // regeneration would copy and match every one (#2092). The survivors keep their record, id
        // and generation-independent state; a plant that comes back is a new
        // plant with a new id, exactly as after a regeneration.
        //
        // The order of the records is not kept: the last one takes a removed one's place.
        void BeginEdit();
        void RemovePlant(FoliageInstanceId id);
        // `sibling` is any live plant of the same layer: they share everything but their place.
        // `layer` and `profile` are what that layer was generated with.
        FoliageInstanceId AddPlant(FoliageInstanceId sibling, const FoliageLayer& layer, const FoliageBoundsProfile& profile,
                                   u32 cellX, u32 cellZ, const FoliageInstanceData& row);
        // Updates a surviving plant in place (e.g. after a local height edit moved its root or slope),
        // keeping its id and group membership.
        void UpdatePlant(FoliageInstanceId id, const FoliageLayer& layer, const FoliageBoundsProfile& profile,
                         const FoliageInstanceData& row);
        // Puts a plant, or nothing with an invalid id, at a row of its layer's part of the table.
        void SetBufferRow(u32 layerIndex, u32 row, FoliageInstanceId id);
        void EndEdit();
        // Any live plant of a layer, or invalid.
        [[nodiscard]] FoliageInstanceId FindAnyPlant(u32 layerIndex) const;

        // Every instance goes. Used when the owning component or renderer is
        // torn down, or a scene unloads. Ids are NOT reused afterwards.
        void Clear();

        // The owning terrain moved. Records are terrain-local, so nothing is
        // invalidated — only the cached world bounds change. A no-op when the
        // matrix is unchanged, because Scene calls this every frame.
        void SetTerrainTransform(const glm::mat4& transform);

        [[nodiscard]] const glm::mat4& GetTerrainTransform() const
        {
            return m_TerrainTransform;
        }

        // ── Queries ──────────────────────────────────────────────────────

        [[nodiscard]] const FoliageInstanceRecord* Find(FoliageInstanceId id) const;

        [[nodiscard]] bool IsLive(FoliageInstanceId id) const
        {
            return Find(id) != nullptr;
        }

        // Issued once and no longer live. Cheap because ids are monotonic, so
        // no retired-set has to be kept.
        [[nodiscard]] bool IsRetired(FoliageInstanceId id) const
        {
            return id != kInvalidFoliageInstanceId && id < m_NextId && !IsLive(id);
        }

        // True for an id this registry has never issued.
        [[nodiscard]] bool WasIssued(FoliageInstanceId id) const
        {
            return id != kInvalidFoliageInstanceId && id < m_NextId;
        }

        [[nodiscard]] FoliageInstanceId FindByPlacement(const FoliagePlacementKey& key) const;

        // The id occupying a row of a layer's part of the tree table, or invalid. The
        // reverse direction of m_BufferIndex — the only sanctioned way to get
        // from a buffer row back to identity.
        [[nodiscard]] FoliageInstanceId GetIdForBufferRow(u32 layerIndex, u32 row) const;

        [[nodiscard]] const TArray<FoliageInstanceRecord>& GetRecords() const
        {
            return m_Records;
        }

        // The per-frame residency census and the rebuild payload use the
        // same capacities. Group arrays change only when membership changes.
        [[nodiscard]] u64 GetCanonicalArrayBytes() const
        {
            return m_GroupMemberBytes + m_Records.GetAllocatedSize() + m_Groups.GetAllocatedSize();
        }

        [[nodiscard]] const TArray<FoliageSpatialGroup>& GetGroups() const
        {
            return m_Groups;
        }

        // Groups whose WORLD bounds intersect the query box. The hook #1240 /
        // #1233 will drive visibility and residency from.
        [[nodiscard]] TArray<u32> FindGroupsInWorldBounds(const BoundingBox& query) const;

        [[nodiscard]] const FoliageMaterialDesc* GetMaterial(FoliageMaterialKey key) const;

        [[nodiscard]] const TArray<FoliageMaterialDesc>& GetMaterials() const
        {
            return m_Materials;
        }

        [[nodiscard]] const FoliageCensus& GetCensus() const
        {
            return m_Census;
        }

        [[nodiscard]] const FoliageRegistryDelta& GetLastDelta() const
        {
            return m_LastDelta;
        }

        // Monotonic; bumped on every reconcile that changed anything — an id
        // added or retired, or a surviving record whose state hash moved
        // (position, transform, bounds, representation, material). A terrain
        // TRANSFORM change is not a reconcile and does not advance it: the
        // records are terrain-local and nothing about them changed. A
        // consumer caching world bounds keys on this AND on the transform.
        [[nodiscard]] u64 GetGeneration() const
        {
            return m_Generation;
        }

        // Advances whenever the record array is rebuilt, changed or not:
        // pointers and indices into GetRecords() stay valid while it holds.
        // A reconcile that changed nothing keeps the generation and still
        // re-adds every record (#1533).
        [[nodiscard]] u64 GetRecordsEpoch() const
        {
            return m_RecordsEpoch;
        }

        // Testing hook: forces EndEdit() onto the full-scan slow path so randomized
        // parity tests can compare fast-path and slow-path states directly.
        static void SetForceSlowEndEditForTesting(bool force) noexcept;
        [[nodiscard]] static bool IsForceSlowEndEditForTesting() noexcept;

      private:
        // A spatial group's identity. A STRUCT rather than bits packed into a
        // u64: the packed form overlapped its own fields (a 32-bit cell index
        // shifted by 21 runs into the layer's bits), so two different cells
        // could collapse into one group. Full-key equality cannot.
        struct GroupKey
        {
            u32 m_LayerIndex = 0;
            i32 m_CellX = 0;
            i32 m_CellZ = 0;

            [[nodiscard]] auto operator==(const GroupKey&) const -> bool = default;
        };

        struct GroupKeyHash
        {
            [[nodiscard]] sizet operator()(const GroupKey& k) const noexcept
            {
                u64 h = k.m_LayerIndex;
                h ^= static_cast<u64>(static_cast<u32>(k.m_CellX)) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
                h ^= static_cast<u64>(static_cast<u32>(k.m_CellZ)) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
                return static_cast<sizet>(h);
            }
        };

        // The previous generation's record for this placement, each at most once.
        [[nodiscard]] const FoliageInstanceRecord* TakePrevious(const FoliagePlacementKey& key);
        [[nodiscard]] u32 AcquireLayerKey(const std::string& name, u32 nameOrdinal);
        [[nodiscard]] FoliageMaterialKey InternMaterial(const FoliageLayer& layer);
        void RebuildGroups();
        void RecomputeWorldBounds();

        TArray<FoliageInstanceRecord> m_Records;
        // Indices into m_Records, sorted by id and by placement. Sorted arrays and
        // not hash maps: a rebuild fills both for every plant, the generator emits
        // cells in order, and a forest has hundreds of thousands of them.
        TArray<u32> m_ById;
        TArray<u32> m_ByPlacement;
        TArray<FoliageSpatialGroup> m_Groups;
        u64 m_GroupMemberBytes = 0;
        TArray<FoliageMaterialDesc> m_Materials;

        // Row -> id, per physical layer slot.
        TArray<TArray<FoliageInstanceId>> m_BufferRows;

        // Stable layer keys, keyed on (name, ordinal-among-same-name) so a
        // reordered-but-unrenamed layer keeps its key while its placement
        // signature changes. Persists across generations.
        std::unordered_map<std::string, TArray<u32>> m_LayerKeysByName;
        u32 m_NextLayerKey = 1;

        FoliageInstanceId m_NextId = 1; // 0 is kInvalidFoliageInstanceId
        u64 m_Generation = 0;
        u64 m_RecordsEpoch = 0;

        glm::mat4 m_TerrainTransform{ 1.0f };

        FoliageCensus m_Census;
        FoliageRegistryDelta m_LastDelta;

        // ── Transient generation state ───────────────────────────────────
        // The last generation, moved here with its placement index. What is not
        // taken by EndGeneration has retired.
        TArray<FoliageInstanceRecord> m_Previous;
        TArray<u32> m_PreviousByPlacement;
        TArray<bool> m_PreviousTaken; // by position in m_PreviousByPlacement
        i32 m_PreviousCursor = 0;     // the position after the one taken last

        // ── Transient edit state (BeginEdit to EndEdit) ──────────────────
        // Records keep their place until EndEdit: the removed ones are still there, named
        // here, and those that came back follow m_EditFirstAdded. So the two indices stay
        // sorted, and are brought up to date in one pass whatever the size of the edit.
        TArray<u32> m_EditRemoved; // record indices, sorted
        i32 m_EditFirstAdded = -1; // below 0: no edit is open
        // Cell -> group, built by the first AddPlant of an edit.
        std::unordered_map<GroupKey, u32, GroupKeyHash> m_EditGroups;
        void CountRepresentation(FoliageRepresentation representation, i32 by);
        [[nodiscard]] static GroupKey GroupOf(const FoliageInstanceRecord& record);
        // The record index of a live plant, or below 0.
        [[nodiscard]] i32 IndexOf(FoliageInstanceId id) const;
        [[nodiscard]] bool IsRemovedByEdit(u32 index) const;
        bool m_Generating = false;
        bool m_InLayer = false;
        // Per layer index, its ordinal among layers sharing its name.
        // Computed in BeginGeneration over the WHOLE list so an enabled layer's
        // key never depends on whether a sibling was skipped.
        TArray<u32> m_OrdinalByLayerIndex;
        u32 m_CurrentLayerIndex = 0;
        FoliagePlacementKey m_CurrentKeyPrototype;
        FoliageMaterialKey m_CurrentMaterialKey = kInvalidFoliageMaterialKey;
        u64 m_CurrentMaterialHash = 0;
        FoliageRepresentation m_CurrentRepresentation = FoliageRepresentation::MeshCard;
        FoliageBoundsProfile m_CurrentBoundsProfile{};
        u32 m_PendingUnsupportedVariants = 0;
        TArray<bool> m_UnsupportedVariantByLayer;
    };
} // namespace OloEngine
