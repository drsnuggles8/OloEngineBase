#include "OloEnginePCH.h"
#include "FoliageInstanceRegistry.h"

#include "OloEngine/Task/ParallelFor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <functional>
#include <string>
#include <string_view>
#include <span>

namespace OloEngine
{
    namespace
    {
        // Mixes a 64-bit value into a running hash. Used to build the placement
        // signature from the cell -> XZ mapping inputs.
        constexpr void HashCombine(u64& h, u64 value)
        {
            h ^= value + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        }

        // Floats enter the signature by BIT PATTERN, never by value compare —
        // two spacings that differ in the last ulp are two different placement
        // grids and must produce two different signatures.
        [[nodiscard]] u64 FloatBits(f32 value)
        {
            u32 bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return static_cast<u64>(bits);
        }

        [[nodiscard]] u64 HashString(std::string_view text)
        {
            return static_cast<u64>(std::hash<std::string_view>{}(text));
        }

        // Everything about a plant that is not its identity, by bit pattern
        // (never float ==). Fed into FoliageInstanceRecord::m_StateHash.
        [[nodiscard]] u64 StateHash(const FoliageInstanceRecord& record, u64 materialHash)
        {
            u64 h = 0x84222325CBF29CE4ull;
            HashCombine(h, FloatBits(record.m_Position.x));
            HashCombine(h, FloatBits(record.m_Position.y));
            HashCombine(h, FloatBits(record.m_Position.z));
            HashCombine(h, FloatBits(record.m_Scale));
            HashCombine(h, FloatBits(record.m_Rotation));
            HashCombine(h, FloatBits(record.m_Height));
            HashCombine(h, static_cast<u64>(record.m_Representation));
            HashCombine(h, materialHash);
            return h;
        }

        [[nodiscard]] u64 LayerStateHash(const FoliageLayer& layer, const FoliageBoundsProfile& boundsProfile)
        {
            u64 h = 0xA5A5F00DC0FFEE11ull;
            HashCombine(h, HashString(layer.MeshPath.ToView()));
            HashCombine(h, HashString(layer.AlbedoPath.ToView()));
            HashCombine(h, FloatBits(layer.BaseColor.r));
            HashCombine(h, FloatBits(layer.BaseColor.g));
            HashCombine(h, FloatBits(layer.BaseColor.b));
            HashCombine(h, FloatBits(layer.Roughness));
            HashCombine(h, FloatBits(layer.AlphaCutoff));
            HashCombine(h, FloatBits(layer.WindStrength));
            HashCombine(h, FloatBits(layer.WindSpeed));
            HashCombine(h, FloatBits(layer.WindStiffness));
            HashCombine(h, FloatBits(layer.WindBranchWeight));
            HashCombine(h, FloatBits(layer.WindLeafWeight));
            HashCombine(h, layer.WindDebugDisplacement ? 1ull : 0ull);
            // The bounds profile too, because AddInstance derives m_LocalBounds
            // from it: without this a placement that survives a regeneration
            // with a DIFFERENT profile changes its bounds while its state hash
            // does not, so the reconcile counts no update and GetGeneration()
            // does not advance — the one thing the generation counter promises.
            //
            // The narrow case it covers is a mesh edited in place: MeshPath is
            // already hashed above, and a mesh that appears or fails to load
            // flips m_Representation (also hashed), so only "same path, changed
            // geometry" reaches here. That is exactly the reimport path.
            HashCombine(h, FloatBits(boundsProfile.m_HalfExtentXZ));
            HashCombine(h, FloatBits(boundsProfile.m_HalfExtentXZHeightScaled));
            HashCombine(h, FloatBits(boundsProfile.m_MinY));
            HashCombine(h, FloatBits(boundsProfile.m_MaxY));
            HashCombine(h, FloatBits(boundsProfile.m_WindDisplacement));
            HashCombine(h, FloatBits(boundsProfile.m_InteractionDisplacement));
            return h;
        }

    } // namespace

    void FoliageInstanceRegistry::SeedRebuildIdentity(const FoliageInstanceRegistry& published, bool includeRecords)
    {
        OLO_CORE_ASSERT(!m_Generating, "Cannot seed an active foliage generation");
        if (includeRecords)
        {
            m_Records = published.m_Records;
            m_ByPlacement = published.m_ByPlacement;
            // Not m_ById: BeginGeneration, which must follow, rebuilds it.
        }
        m_LayerKeysByName = published.m_LayerKeysByName;
        m_NextLayerKey = published.m_NextLayerKey;
        m_NextId = published.m_NextId;
        m_Generation = published.m_Generation + (includeRecords ? 0u : 1u);
        m_RecordsEpoch = published.m_RecordsEpoch + (includeRecords ? 0u : 1u);
    }

    void FoliageInstanceRegistry::BeginGeneration(const TArray<FoliageLayer>& layers)
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_ASSERT(!m_Generating, "FoliageInstanceRegistry: BeginGeneration without EndGeneration");

        m_Generating = true;
        m_InLayer = false;
        m_PendingUnsupportedVariants = 0;
        m_UnsupportedVariantByLayer.Init(false, layers.Num());

        // Ordinals over the WHOLE list, so a skipped layer cannot shift a
        // sibling with the same name onto a different stable key.
        m_OrdinalByLayerIndex.Init(0, layers.Num());
        {
            std::unordered_map<std::string, u32> seen;
            for (sizet i = 0; i < layers.Num(); ++i)
            {
                m_OrdinalByLayerIndex[i] = seen[layers[i].Name.ToStdString()]++;
            }
        }

        // The intern table is rebuilt per generation. Left to accumulate it
        // grew one dead descriptor per keystroke while a mesh or albedo path
        // was being typed in the inspector, and every generation scanned the
        // whole thing linearly.
        m_Materials.Reset();

        // Everything live becomes a candidate for survival. Whatever is still
        // here at EndGeneration was not re-emitted, and retires.
        m_Previous = std::move(m_Records);
        m_PreviousByPlacement = std::move(m_ByPlacement);
        m_PreviousTaken.Init(false, m_PreviousByPlacement.Num());
        m_PreviousCursor = 0;

        m_Records.Reset();
        m_Records.Reserve(m_Previous.Num());
        ++m_RecordsEpoch;
        m_ById.Reset();
        m_ByPlacement.Reset();
        m_BufferRows.Reset();
        m_LastDelta.m_Added.Reset();
        m_LastDelta.m_Retired.Reset();
        m_LastDelta.m_Survived = 0;
        m_LastDelta.m_Updated = 0;
    }

    const FoliageInstanceRecord* FoliageInstanceRegistry::TakePrevious(const FoliagePlacementKey& key)
    {
        const auto precedes = [this](u32 index, const FoliagePlacementKey& wanted)
        { return FoliagePlacementPrecedes(m_Previous[static_cast<i32>(index)].m_Key, wanted); };
        // Both generations run in cell order, so the match is at the cursor or a
        // few retired cells after it. Anything else is a search.
        constexpr i32 kStepsBeforeSearch = 8;
        const i32 count = m_PreviousByPlacement.Num();
        i32 at = m_PreviousCursor;
        bool found = false;
        if (at == 0 || precedes(m_PreviousByPlacement[at - 1], key))
        {
            for (i32 step = 0; !found && step < kStepsBeforeSearch; ++step)
            {
                found = at >= count || !precedes(m_PreviousByPlacement[at], key);
                if (!found)
                    ++at;
            }
        }
        if (!found)
        {
            const u32* const first = m_PreviousByPlacement.GetData();
            at = static_cast<i32>(std::lower_bound(first, first + count, key, precedes) - first);
        }
        m_PreviousCursor = at;
        if (at >= count || m_PreviousTaken[at])
            return nullptr;
        const auto& record = m_Previous[static_cast<i32>(m_PreviousByPlacement[at])];
        if (!(record.m_Key == key))
            return nullptr;
        m_PreviousTaken[at] = true;
        m_PreviousCursor = at + 1;
        return &record;
    }

    u32 FoliageInstanceRegistry::AcquireLayerKey(const std::string& name, u32 nameOrdinal)
    {
        auto& keys = m_LayerKeysByName[name];
        while (keys.Num() <= nameOrdinal)
        {
            keys.Add(m_NextLayerKey++);
        }
        return keys[nameOrdinal];
    }

    FoliageMaterialKey FoliageInstanceRegistry::InternMaterial(const FoliageLayer& layer)
    {
        FoliageMaterialDesc desc;
        desc.m_MeshPath = layer.MeshPath;
        desc.m_AlbedoPath = layer.AlbedoPath;
        desc.m_BaseColor = layer.BaseColor;
        desc.m_Roughness = layer.Roughness;
        desc.m_AlphaCutoff = layer.AlphaCutoff;

        for (sizet i = 0; i < m_Materials.Num(); ++i)
        {
            if (m_Materials[i] == desc)
            {
                return static_cast<FoliageMaterialKey>(i);
            }
        }

        m_Materials.Add(std::move(desc));
        return static_cast<FoliageMaterialKey>(m_Materials.Num() - 1);
    }

    void FoliageInstanceRegistry::BeginLayer(u32 layerIndex, const FoliageLayer& layer,
                                             u32 placementSeed, f32 spacing, f32 worldSizeX, f32 worldSizeZ,
                                             FoliageRepresentation representation, bool variantUnavailable,
                                             const FoliageBoundsProfile& boundsProfile)
    {
        OLO_CORE_ASSERT(m_Generating, "FoliageInstanceRegistry: BeginLayer outside a generation");
        OLO_CORE_ASSERT(!m_InLayer, "FoliageInstanceRegistry: BeginLayer without EndLayer");

        m_InLayer = true;
        m_CurrentLayerIndex = layerIndex;
        m_CurrentRepresentation = representation;
        m_CurrentBoundsProfile = boundsProfile;
        m_CurrentMaterialKey = InternMaterial(layer);
        m_CurrentMaterialHash = LayerStateHash(layer, boundsProfile);

        const u32 ordinal = layerIndex < m_OrdinalByLayerIndex.Num() ? m_OrdinalByLayerIndex[layerIndex] : 0;

        // The placement signature covers exactly the inputs that map a grid
        // cell to a position: the generator seed, the grid spacing and the
        // terrain extent. Slope gates and splatmap masking are NOT here — they
        // only decide WHETHER a cell emits, and a cell that stops emitting
        // retires through the reconcile on its own.
        //
        // The #1254 habitat rules and clump field follow that same rule and are
        // deliberately ABSENT: they gate emission and modulate scale, neither
        // of which moves a plant, so tightening a moisture band retires the
        // plants that fall outside it and leaves every survivor its id — which
        // is the incremental behaviour acceptance criterion 3 asks for.
        u64 signature = 0xCBF29CE484222325ull;
        HashCombine(signature, static_cast<u64>(placementSeed));
        HashCombine(signature, FloatBits(spacing));
        HashCombine(signature, FloatBits(worldSizeX));
        HashCombine(signature, FloatBits(worldSizeZ));

        m_CurrentKeyPrototype = FoliagePlacementKey{
            .m_LayerKey = AcquireLayerKey(layer.Name.ToStdString(), ordinal),
            .m_PlacementSignature = signature,
            .m_CellX = 0,
            .m_CellZ = 0,
        };

        m_UnsupportedVariantByLayer[layerIndex] = variantUnavailable;
        if (variantUnavailable)
        {
            ++m_PendingUnsupportedVariants;
        }

        if (m_BufferRows.Num() <= layerIndex)
        {
            m_BufferRows.SetNum(static_cast<sizet>(layerIndex) + 1, EAllowShrinking::No);
        }
    }

    void FoliageInstanceRegistry::AddInstance(u32 cellX, u32 cellZ, const FoliageInstanceData& row, u32 bufferIndex)
    {
        OLO_CORE_ASSERT(m_InLayer, "FoliageInstanceRegistry: AddInstance outside a layer");

        FoliagePlacementKey key = m_CurrentKeyPrototype;
        key.m_CellX = cellX;
        key.m_CellZ = cellZ;

        FoliageInstanceRecord record;
        record.m_Key = key;
        record.m_LayerIndex = m_CurrentLayerIndex;
        record.m_BufferIndex = bufferIndex;
        record.m_MaterialKey = m_CurrentMaterialKey;
        record.m_Representation = m_CurrentRepresentation;
        record.m_Position = glm::vec3(row.PositionScale.x, row.PositionScale.y, row.PositionScale.z);
        record.m_Scale = row.PositionScale.w;
        record.m_Rotation = row.RotationHeight.x;
        record.m_Height = row.RotationHeight.y;
        record.m_LocalBounds = FoliageInstanceBounds(record.m_Position, record.m_Scale, record.m_Height,
                                                     m_CurrentBoundsProfile);
        record.m_StateHash = StateHash(record, m_CurrentMaterialHash);

        // Survival: this placement existed last generation, so it keeps its id
        // and only its attributes (position, scale, bounds, representation,
        // material) may move — and if they did, that is an UPDATE the
        // generation counter has to reflect. Otherwise it is a new plant and
        // gets a fresh id.
        if (const auto* previous = TakePrevious(key))
        {
            record.m_Id = previous->m_Id;
            record.m_Survived = true;
            record.m_PreviousPose = previous->Pose();
            if (previous->m_StateHash != record.m_StateHash)
            {
                ++m_LastDelta.m_Updated;
            }
            ++m_LastDelta.m_Survived;
        }
        else
        {
            record.m_Id = m_NextId++;
            record.m_PreviousPose = record.Pose();
            m_LastDelta.m_Added.Add(record.m_Id);
        }

        auto& rows = m_BufferRows[m_CurrentLayerIndex];
        if (rows.Num() <= bufferIndex)
        {
            while (rows.Num() <= static_cast<i32>(bufferIndex))
                rows.Add(kInvalidFoliageInstanceId);
        }
        rows[bufferIndex] = record.m_Id;

        m_Records.Add(record);
    }

    void FoliageInstanceRegistry::EndLayer()
    {
        OLO_CORE_ASSERT(m_InLayer, "FoliageInstanceRegistry: EndLayer without BeginLayer");
        m_InLayer = false;
    }

    void FoliageInstanceRegistry::EndGeneration()
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_ASSERT(m_Generating, "FoliageInstanceRegistry: EndGeneration without BeginGeneration");
        OLO_CORE_ASSERT(!m_InLayer, "FoliageInstanceRegistry: EndGeneration inside a layer");

        // Whatever was not re-emitted is gone. Ids are monotonic, so these can
        // never be handed out again — retirement is permanent by construction.
        for (i32 i = 0; i < m_PreviousByPlacement.Num(); ++i)
        {
            if (!m_PreviousTaken[i])
                m_LastDelta.m_Retired.Add(m_Previous[static_cast<i32>(m_PreviousByPlacement[i])].m_Id);
        }
        m_Previous.Empty();
        m_PreviousByPlacement.Empty();
        m_PreviousTaken.Empty();
        m_PreviousCursor = 0;

        // By id, so a delta is comparable run to run.
        std::ranges::sort(std::span(m_LastDelta.m_Retired.GetData(), static_cast<sizet>(m_LastDelta.m_Retired.Num())));
        std::ranges::sort(std::span(m_LastDelta.m_Added.GetData(), static_cast<sizet>(m_LastDelta.m_Added.Num())));

        const auto index = [this](TArray<u32>& order, const auto& precedes)
        {
            order.SetNumUninitialized(m_Records.Num());
            for (i32 i = 0; i < order.Num(); ++i)
                order[i] = static_cast<u32>(i);
            const std::span<u32> all(order.GetData(), static_cast<sizet>(order.Num()));
            if (!std::ranges::is_sorted(all, precedes))
                std::ranges::sort(all, precedes);
            // Neither ids nor placements repeat within one generation.
            return std::ranges::adjacent_find(all, [&precedes](u32 a, u32 b)
                                              { return !precedes(a, b); }) == all.end();
        };
        [[maybe_unused]] const bool idsDiffer = index(m_ById, [this](u32 a, u32 b)
                                                      { return m_Records[static_cast<i32>(a)].m_Id < m_Records[static_cast<i32>(b)].m_Id; });
        OLO_CORE_ASSERT(idsDiffer, "FoliageInstanceRegistry: duplicate instance id");
        [[maybe_unused]] const bool placementsDiffer = index(m_ByPlacement, [this](u32 a, u32 b)
                                                             { return FoliagePlacementPrecedes(m_Records[static_cast<i32>(a)].m_Key, m_Records[static_cast<i32>(b)].m_Key); });
        OLO_CORE_ASSERT(placementsDiffer, "FoliageInstanceRegistry: duplicate placement key in one generation");

        RebuildGroups();

        m_Census = FoliageCensus{};
        m_Census.m_CanonicalInstances = static_cast<u32>(m_Records.Num());
        for (const auto& record : m_Records)
        {
            switch (record.m_Representation)
            {
                case FoliageRepresentation::MeshCard:
                    ++m_Census.m_MeshCardInstances;
                    break;
                case FoliageRepresentation::Impostor:
                    ++m_Census.m_ImpostorInstances;
                    break;
                case FoliageRepresentation::AuthoredMesh:
                    ++m_Census.m_AuthoredMeshInstances;
                    break;
                case FoliageRepresentation::Unsupported:
                    ++m_Census.m_UnsupportedInstances;
                    break;
                case FoliageRepresentation::Count:
                    break;
            }
        }
        m_Census.m_UnsupportedVariants = m_PendingUnsupportedVariants;
        m_Census.m_SpatialGroups = static_cast<u32>(m_Groups.Num());

        if (!m_LastDelta.m_Added.IsEmpty() || !m_LastDelta.m_Retired.IsEmpty() || m_LastDelta.m_Updated > 0)
        {
            ++m_Generation;
        }

        m_Generating = false;
    }

    void FoliageInstanceRegistry::BeginMetadataUpdate()
    {
        OLO_CORE_ASSERT(!m_Generating, "Metadata update cannot overlap generation");
        m_LastDelta.m_Added.Empty();
        m_LastDelta.m_Retired.Empty();
        m_LastDelta.m_Updated = 0;
        m_LastDelta.m_Survived = static_cast<u32>(m_Records.Num());
    }

    bool FoliageInstanceRegistry::UpdateLayerMetadata(u32 layerIndex, const FoliageLayer& layer,
                                                      FoliageRepresentation representation, bool variantUnavailable,
                                                      const FoliageBoundsProfile& profile)
    {
        OLO_CORE_ASSERT(!m_Generating, "Metadata update cannot overlap generation");
        const auto material = InternMaterial(layer);
        const u64 materialHash = LayerStateHash(layer, profile);
        const bool sameVariant = layerIndex < static_cast<u32>(m_UnsupportedVariantByLayer.Num()) &&
                                 m_UnsupportedVariantByLayer[layerIndex] == variantUnavailable;
        // Every record of a layer has the same representation/profile/material
        // inputs. Test one row before scanning a large, unaffected sibling.
        const auto* firstRecord = Find(GetIdForBufferRow(layerIndex, 0));
        if (sameVariant)
        {
            if (!firstRecord)
                return false;
            auto desired = *firstRecord;
            desired.m_Representation = representation;
            if (StateHash(desired, materialHash) == firstRecord->m_StateHash)
                return false;
        }
        const auto countFor = [this](FoliageRepresentation value) -> u32&
        {
            switch (value)
            {
                case FoliageRepresentation::MeshCard:
                    return m_Census.m_MeshCardInstances;
                case FoliageRepresentation::Impostor:
                    return m_Census.m_ImpostorInstances;
                case FoliageRepresentation::AuthoredMesh:
                    return m_Census.m_AuthoredMeshInstances;
                default:
                    return m_Census.m_UnsupportedInstances;
            }
        };
        bool changed = false;
        for (auto& record : m_Records)
        {
            if (record.m_LayerIndex != layerIndex)
                continue;
            const u64 previousHash = record.m_StateHash;
            --countFor(record.m_Representation);
            record.m_Representation = representation;
            ++countFor(representation);
            record.m_MaterialKey = material;
            record.m_LocalBounds = FoliageInstanceBounds(record.m_Position, record.m_Scale, record.m_Height, profile);
            record.m_StateHash = StateHash(record, materialHash);
            if (record.m_StateHash != previousHash)
            {
                ++m_LastDelta.m_Updated;
                changed = true;
            }
        }
        for (auto& group : m_Groups)
        {
            if (group.m_LayerIndex != layerIndex)
                continue;
            group.m_RepresentedCount = 0;
            group.m_UnsupportedCount = 0;
            bool first = true;
            for (const u32 index : group.m_RecordIndices)
            {
                const auto& record = m_Records[index];
                group.m_LocalBounds = first ? record.m_LocalBounds : group.m_LocalBounds.Union(record.m_LocalBounds);
                first = false;
                if (record.m_Representation == FoliageRepresentation::Unsupported)
                    ++group.m_UnsupportedCount;
                else
                    ++group.m_RepresentedCount;
            }
            group.m_WorldBounds = group.m_LocalBounds.Transform(m_TerrainTransform);
        }
        if (layerIndex < static_cast<u32>(m_UnsupportedVariantByLayer.Num()) &&
            m_UnsupportedVariantByLayer[layerIndex] != variantUnavailable)
        {
            if (variantUnavailable)
                ++m_Census.m_UnsupportedVariants;
            else
                --m_Census.m_UnsupportedVariants;
            m_UnsupportedVariantByLayer[layerIndex] = variantUnavailable;
            changed = true;
        }
        if (changed)
        {
            ++m_Generation;
            ++m_RecordsEpoch;
        }
        return changed;
    }

    void FoliageInstanceRegistry::RebuildGroups()
    {
        OLO_PROFILE_FUNCTION();

        m_Groups.Reset();
        m_GroupMemberBytes = 0;

        // A forest has close to a million plants in many small groups. First which
        // group each plant is in, then the groups' members in one array, then the
        // groups fill their lists side by side. A row of cells stays in one group
        // for several plants, so most of them need no lookup.
        const auto cellOf = [](const glm::vec3& position)
        {
            // A plant without a place gets the last cell that an i32 holds: far from
            // every real one, so it spoils no other group's bounds.
            const glm::vec2 cell = glm::floor(glm::vec2(position.x, position.z) / kGroupSize);
            constexpr f32 kNowhere = -2147483648.0f;
            return std::abs(cell.x) < -kNowhere && std::abs(cell.y) < -kNowhere ? cell : glm::vec2(kNowhere);
        };
        glm::vec2 lo(std::numeric_limits<f32>::max());
        glm::vec2 hi(std::numeric_limits<f32>::lowest());
        u32 layerCount = 0;
        for (const auto& record : m_Records)
        {
            const glm::vec2 cell = cellOf(record.m_Position);
            lo = glm::min(lo, cell);
            hi = glm::max(hi, cell);
            layerCount = std::max(layerCount, record.m_LayerIndex + 1u);
        }
        // Cell -> group + 1, for every layer: a plain grid, because the plants of
        // one terrain are close together. Plants scattered over more cells than
        // this (65 km at one layer) go through the hash map.
        constexpr f64 kMaxGridCells = 1 << 24;
        const glm::dvec2 extent = m_Records.IsEmpty() ? glm::dvec2(0.0) : glm::dvec2(hi) - glm::dvec2(lo) + 1.0;
        const bool useGrid = extent.x * extent.y * layerCount <= kMaxGridCells;
        const u32 columns = useGrid ? static_cast<u32>(extent.x) : 0u;
        const u32 rows = useGrid ? static_cast<u32>(extent.y) : 0u;
        TArray<u32> grid(static_cast<i32>(columns * rows * layerCount), 0u);
        std::unordered_map<GroupKey, u32, GroupKeyHash> scattered;

        TArray<i32> sizes;
        GroupKey current;
        u32 currentGroup = 0;
        for (auto& record : m_Records)
        {
            const glm::vec2 cell = cellOf(record.m_Position);
            const GroupKey key{ .m_LayerIndex = record.m_LayerIndex, .m_CellX = static_cast<i32>(cell.x), .m_CellZ = static_cast<i32>(cell.y) };
            if (sizes.IsEmpty() || !(key == current))
            {
                current = key;
                u32& group = useGrid ? grid[static_cast<i32>((key.m_LayerIndex * rows + static_cast<u32>(cell.y - lo.y)) * columns + static_cast<u32>(cell.x - lo.x))]
                                     : scattered[key];
                if (group == 0u)
                {
                    FoliageSpatialGroup added;
                    added.m_LayerIndex = key.m_LayerIndex;
                    added.m_Cell = glm::ivec2(key.m_CellX, key.m_CellZ);
                    added.m_LocalBounds = record.m_LocalBounds;
                    m_Groups.Add(std::move(added));
                    sizes.Add(0);
                    group = static_cast<u32>(m_Groups.Num());
                }
                currentGroup = group - 1u;
            }
            record.m_GroupIndex = currentGroup;
            ++sizes[static_cast<i32>(currentGroup)];
        }
        TArray<i32> ends; // each group's start, moved to its end by the loop below
        ends.Reserve(sizes.Num());
        i32 end = 0;
        for (const i32 size : sizes)
        {
            ends.Add(end);
            end += size;
        }
        TArray<u32> members; // record indices, group by group
        members.SetNumUninitialized(m_Records.Num());
        for (i32 i = 0; i < m_Records.Num(); ++i)
            members[ends[static_cast<i32>(m_Records[i].m_GroupIndex)]++] = static_cast<u32>(i);

        ParallelFor("FoliageGroups", m_Groups.Num(), 256, [&](i32 index)
                    {
            auto& group = m_Groups[index];
            const std::span<u32> own(members.GetData() + (ends[index] - sizes[index]), static_cast<sizet>(sizes[index]));
            // Ascending canonical ID, once per rebuild. Record order follows slot
            // reuse, so consumers that key off identity — the ray-tracing producer
            // groups plants into BLASes by it — would otherwise re-sort a copy
            // every frame to get a stable grouping. Most groups are in order already.
            const auto byId = [this](u32 a, u32 b)
            { return m_Records[static_cast<i32>(a)].m_Id < m_Records[static_cast<i32>(b)].m_Id; };
            if (!std::ranges::is_sorted(own, byId))
                std::ranges::sort(own, byId);
            group.m_Instances.Reserve(sizes[index]);
            group.m_RecordIndices.Reserve(sizes[index]);
            for (const u32 member : own)
            {
                const auto& record = m_Records[static_cast<i32>(member)];
                group.m_LocalBounds = group.m_LocalBounds.Union(record.m_LocalBounds);
                group.m_Instances.Add(record.m_Id);
                group.m_RecordIndices.Add(member);
                if (record.m_Representation == FoliageRepresentation::Unsupported)
                {
                    ++group.m_UnsupportedCount;
                }
                else
                {
                    ++group.m_RepresentedCount;
                }
            } });
        for (const auto& group : m_Groups)
            m_GroupMemberBytes += group.m_Instances.GetAllocatedSize() + group.m_RecordIndices.GetAllocatedSize();

        RecomputeWorldBounds();
    }

    void FoliageInstanceRegistry::RecomputeWorldBounds()
    {
        ParallelFor("FoliageGroupBounds", m_Groups.Num(), 1024, [this](i32 index)
                    {
            auto& group = m_Groups[index];
            group.m_WorldBounds = group.m_LocalBounds.Transform(m_TerrainTransform); });
    }

    void FoliageInstanceRegistry::Clear()
    {
        // Idempotent: Scene calls this every frame that a foliage system is
        // switched off, and a no-op clear must not look like a reconcile. The
        // census is part of what must already be empty — returning before
        // resetting it left a switched-off system still reporting unsupported
        // variants it no longer has.
        if (m_Records.IsEmpty() && m_Groups.IsEmpty() && !m_Generating && m_Census == FoliageCensus{})
        {
            return;
        }

        m_Records.Reset();
        ++m_RecordsEpoch;
        m_ById.Reset();
        m_ByPlacement.Reset();
        m_Groups.Reset();
        m_GroupMemberBytes = 0;
        m_BufferRows.Reset();
        m_Previous.Reset();
        m_PreviousByPlacement.Reset();
        m_PreviousTaken.Reset();
        m_PreviousCursor = 0;
        m_Generating = false;
        m_InLayer = false;

        m_LastDelta.m_Added.Reset();
        m_LastDelta.m_Retired.Reset();
        m_LastDelta.m_Survived = 0;
        m_LastDelta.m_Updated = 0;
        m_Census = FoliageCensus{};
        m_Materials.Reset();
        m_OrdinalByLayerIndex.Reset();
        m_UnsupportedVariantByLayer.Reset();

        // m_NextId and m_NextLayerKey deliberately NOT reset: an id this
        // registry once issued must never name a different plant, even after a
        // full teardown and rebuild.
        ++m_Generation;
    }

    void FoliageInstanceRegistry::SetTerrainTransform(const glm::mat4& transform)
    {
        // Scene calls this every frame. Records are terrain-local, so a moved
        // terrain invalidates nothing — only the cached world bounds change,
        // and only when the matrix actually differs.
        if (Math::BitwiseEqual(m_TerrainTransform, transform))
        {
            return;
        }

        m_TerrainTransform = transform;
        RecomputeWorldBounds();
    }

    const FoliageInstanceRecord* FoliageInstanceRegistry::Find(FoliageInstanceId id) const
    {
        const u32* const end = m_ById.GetData() + m_ById.Num();
        const u32* const it = std::lower_bound(static_cast<const u32*>(m_ById.GetData()), end, id, [this](u32 index, FoliageInstanceId wanted)
                                               { return m_Records[static_cast<i32>(index)].m_Id < wanted; });
        return it != end && m_Records[static_cast<i32>(*it)].m_Id == id ? &m_Records[static_cast<i32>(*it)] : nullptr;
    }

    FoliageInstanceId FoliageInstanceRegistry::FindByPlacement(const FoliagePlacementKey& key) const
    {
        const u32* const end = m_ByPlacement.GetData() + m_ByPlacement.Num();
        const u32* const it = std::lower_bound(static_cast<const u32*>(m_ByPlacement.GetData()), end, key, [this](u32 index, const FoliagePlacementKey& wanted)
                                               { return FoliagePlacementPrecedes(m_Records[static_cast<i32>(index)].m_Key, wanted); });
        return it != end && m_Records[static_cast<i32>(*it)].m_Key == key ? m_Records[static_cast<i32>(*it)].m_Id : kInvalidFoliageInstanceId;
    }

    FoliageInstanceId FoliageInstanceRegistry::GetIdForBufferRow(u32 layerIndex, u32 row) const
    {
        if (layerIndex >= m_BufferRows.Num())
        {
            return kInvalidFoliageInstanceId;
        }
        const auto& rows = m_BufferRows[layerIndex];
        return row < rows.Num() ? rows[row] : kInvalidFoliageInstanceId;
    }

    const FoliageMaterialDesc* FoliageInstanceRegistry::GetMaterial(FoliageMaterialKey key) const
    {
        return key < m_Materials.Num() ? &m_Materials[key] : nullptr;
    }

    TArray<u32> FoliageInstanceRegistry::FindGroupsInWorldBounds(const BoundingBox& query) const
    {
        TArray<u32> result;
        for (u32 i = 0; i < static_cast<u32>(m_Groups.Num()); ++i)
        {
            const auto& bounds = m_Groups[i].m_WorldBounds;
            const bool disjoint = bounds.Max.x < query.Min.x || bounds.Min.x > query.Max.x || bounds.Max.y < query.Min.y || bounds.Min.y > query.Max.y || bounds.Max.z < query.Min.z || bounds.Min.z > query.Max.z;
            if (!disjoint)
            {
                result.Add(i);
            }
        }
        return result;
    }
} // namespace OloEngine
