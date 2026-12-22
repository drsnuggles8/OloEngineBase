#include "OloEnginePCH.h"
#include "FoliageInstanceRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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
            m_Records = published.m_Records;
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
        m_Previous.clear();
        m_Previous.reserve(m_Records.Num());
        for (const auto& record : m_Records)
        {
            m_Previous.emplace(record.m_Key, PreviousRecord{ record.m_Id, record.m_StateHash, record.Pose() });
        }

        m_Records.Reset();
        ++m_RecordsEpoch;
        m_ById.clear();
        m_ByPlacement.clear();
        m_BufferRows.Reset();
        m_LastDelta.m_Added.Reset();
        m_LastDelta.m_Retired.Reset();
        m_LastDelta.m_Survived = 0;
        m_LastDelta.m_Updated = 0;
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
        if (const auto it = m_Previous.find(key); it != m_Previous.end())
        {
            record.m_Id = it->second.m_Id;
            record.m_Survived = true;
            record.m_PreviousPose = it->second.m_Pose;
            if (it->second.m_StateHash != record.m_StateHash)
            {
                ++m_LastDelta.m_Updated;
            }
            m_Previous.erase(it);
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
        m_LastDelta.m_Retired.Reserve(m_Previous.size());
        for (const auto& [key, previous] : m_Previous)
        {
            m_LastDelta.m_Retired.Add(previous.m_Id);
        }
        m_Previous.clear();

        // Deterministic order so a delta is comparable run to run; the hash
        // map's iteration order is not.
        std::ranges::sort(std::span(m_LastDelta.m_Retired.GetData(), static_cast<sizet>(m_LastDelta.m_Retired.Num())));
        std::ranges::sort(std::span(m_LastDelta.m_Added.GetData(), static_cast<sizet>(m_LastDelta.m_Added.Num())));

        m_ById.reserve(m_Records.Num());
        m_ByPlacement.reserve(m_Records.Num());
        for (u32 i = 0; i < static_cast<u32>(m_Records.Num()); ++i)
        {
            const auto& record = m_Records[i];
            [[maybe_unused]] const auto idInserted = m_ById.emplace(record.m_Id, i).second;
            OLO_CORE_ASSERT(idInserted, "FoliageInstanceRegistry: duplicate instance id");
            [[maybe_unused]] const auto keyInserted = m_ByPlacement.emplace(record.m_Key, i).second;
            OLO_CORE_ASSERT(keyInserted, "FoliageInstanceRegistry: duplicate placement key in one generation");
        }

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

    FoliageInstanceRegistry::GroupKey FoliageInstanceRegistry::GroupOf(const FoliageInstanceRecord& record)
    {
        return { .m_LayerIndex = record.m_LayerIndex,
                 .m_CellX = static_cast<i32>(std::floor(record.m_Position.x / kGroupSize)),
                 .m_CellZ = static_cast<i32>(std::floor(record.m_Position.z / kGroupSize)) };
    }

    void FoliageInstanceRegistry::CountRepresentation(FoliageRepresentation representation, i32 by)
    {
        u32* count = nullptr;
        switch (representation)
        {
            case FoliageRepresentation::MeshCard:
                count = &m_Census.m_MeshCardInstances;
                break;
            case FoliageRepresentation::Impostor:
                count = &m_Census.m_ImpostorInstances;
                break;
            case FoliageRepresentation::AuthoredMesh:
                count = &m_Census.m_AuthoredMeshInstances;
                break;
            case FoliageRepresentation::Unsupported:
                count = &m_Census.m_UnsupportedInstances;
                break;
            case FoliageRepresentation::Count:
                return;
        }
        *count = static_cast<u32>(static_cast<i64>(*count) + by);
        m_Census.m_CanonicalInstances = static_cast<u32>(static_cast<i64>(m_Census.m_CanonicalInstances) + by);
    }

    void FoliageInstanceRegistry::BeginEdit()
    {
        OLO_CORE_ASSERT(!m_Generating, "FoliageInstanceRegistry: an edit cannot overlap a generation");
        m_EditGroups.clear();
        m_LastDelta.m_Added.Reset();
        m_LastDelta.m_Retired.Reset();
        m_LastDelta.m_Updated = 0;
    }

    void FoliageInstanceRegistry::RemovePlant(FoliageInstanceId id)
    {
        const auto found = m_ById.find(id);
        if (found == m_ById.end())
            return;
        const u32 index = found->second;
        const FoliageInstanceRecord record = m_Records[static_cast<i32>(index)];
        m_ById.erase(found);
        m_ByPlacement.erase(record.m_Key);
        CountRepresentation(record.m_Representation, -1);
        m_LastDelta.m_Retired.Add(id);

        const auto placeOf = [](const FoliageSpatialGroup& group, FoliageInstanceId plant)
        {
            const FoliageInstanceId* first = group.m_Instances.GetData();
            return static_cast<i32>(std::lower_bound(first, first + group.m_Instances.Num(), plant) - first);
        };
        FoliageSpatialGroup& group = m_Groups[static_cast<i32>(record.m_GroupIndex)];
        const i32 member = placeOf(group, id);
        group.m_Instances.RemoveAt(member);
        group.m_RecordIndices.RemoveAt(member);
        --(record.m_Representation == FoliageRepresentation::Unsupported ? group.m_UnsupportedCount : group.m_RepresentedCount);

        // The last record takes the free place, and what names it by index follows.
        const auto last = static_cast<u32>(m_Records.Num()) - 1u;
        if (index != last)
        {
            const FoliageInstanceRecord moved = m_Records[static_cast<i32>(last)];
            m_Records[static_cast<i32>(index)] = moved;
            m_ById[moved.m_Id] = index;
            m_ByPlacement[moved.m_Key] = index;
            FoliageSpatialGroup& owner = m_Groups[static_cast<i32>(moved.m_GroupIndex)];
            owner.m_RecordIndices[placeOf(owner, moved.m_Id)] = index;
        }
        m_Records.RemoveAt(static_cast<i32>(last));

        if (!group.m_Instances.IsEmpty())
        {
            BoundingBox bounds = m_Records[static_cast<i32>(group.m_RecordIndices[0])].m_LocalBounds;
            for (const u32 left : group.m_RecordIndices)
                bounds = bounds.Union(m_Records[static_cast<i32>(left)].m_LocalBounds);
            group.m_LocalBounds = bounds;
            group.m_WorldBounds = bounds.Transform(m_TerrainTransform);
            return;
        }
        // An empty group goes the same way.
        const u32 emptied = record.m_GroupIndex;
        const auto lastGroup = static_cast<u32>(m_Groups.Num()) - 1u;
        m_EditGroups.erase(GroupOf(record));
        if (emptied != lastGroup)
        {
            m_Groups[static_cast<i32>(emptied)] = std::move(m_Groups[static_cast<i32>(lastGroup)]);
            const FoliageSpatialGroup& moved = m_Groups[static_cast<i32>(emptied)];
            for (const u32 plant : moved.m_RecordIndices)
                m_Records[static_cast<i32>(plant)].m_GroupIndex = emptied;
            if (!m_EditGroups.empty())
                m_EditGroups[GroupKey{ moved.m_LayerIndex, moved.m_Cell.x, moved.m_Cell.y }] = emptied;
        }
        m_Groups.RemoveAt(static_cast<i32>(lastGroup));
    }

    FoliageInstanceId FoliageInstanceRegistry::AddPlant(FoliageInstanceId sibling, const FoliageLayer& layer,
                                                        const FoliageBoundsProfile& profile, u32 cellX, u32 cellZ,
                                                        const FoliageInstanceData& row)
    {
        const FoliageInstanceRecord* like = Find(sibling);
        if (!like)
            return kInvalidFoliageInstanceId;
        FoliageInstanceRecord record = *like;
        record.m_Key.m_CellX = cellX;
        record.m_Key.m_CellZ = cellZ;
        if (const auto taken = m_ByPlacement.find(record.m_Key); taken != m_ByPlacement.end())
            return m_Records[static_cast<i32>(taken->second)].m_Id;
        record.m_Id = m_NextId++;
        record.m_BufferIndex = 0;
        record.m_Position = glm::vec3(row.PositionScale);
        record.m_Scale = row.PositionScale.w;
        record.m_Rotation = row.RotationHeight.x;
        record.m_Height = row.RotationHeight.y;
        record.m_PreviousPose = record.Pose();
        record.m_Survived = false;
        record.m_LocalBounds = FoliageInstanceBounds(record.m_Position, record.m_Scale, record.m_Height, profile);
        record.m_StateHash = StateHash(record, LayerStateHash(layer, profile));

        if (m_EditGroups.empty())
            for (u32 i = 0; i < static_cast<u32>(m_Groups.Num()); ++i)
                m_EditGroups.emplace(GroupKey{ m_Groups[static_cast<i32>(i)].m_LayerIndex, m_Groups[static_cast<i32>(i)].m_Cell.x, m_Groups[static_cast<i32>(i)].m_Cell.y }, i);
        const GroupKey key = GroupOf(record);
        const auto [at, isNew] = m_EditGroups.try_emplace(key, static_cast<u32>(m_Groups.Num()));
        if (isNew)
        {
            FoliageSpatialGroup group;
            group.m_LayerIndex = key.m_LayerIndex;
            group.m_Cell = { key.m_CellX, key.m_CellZ };
            group.m_LocalBounds = record.m_LocalBounds;
            m_Groups.Add(std::move(group));
        }
        record.m_GroupIndex = at->second;
        FoliageSpatialGroup& group = m_Groups[static_cast<i32>(at->second)];
        const auto index = static_cast<u32>(m_Records.Num());
        // The newest id is the largest, so the group stays sorted.
        group.m_Instances.Add(record.m_Id);
        group.m_RecordIndices.Add(index);
        ++(record.m_Representation == FoliageRepresentation::Unsupported ? group.m_UnsupportedCount : group.m_RepresentedCount);
        group.m_LocalBounds = group.m_LocalBounds.Union(record.m_LocalBounds);
        group.m_WorldBounds = group.m_LocalBounds.Transform(m_TerrainTransform);

        m_ById.emplace(record.m_Id, index);
        m_ByPlacement.emplace(record.m_Key, index);
        CountRepresentation(record.m_Representation, 1);
        m_LastDelta.m_Added.Add(record.m_Id);
        m_Records.Add(record);
        return record.m_Id;
    }

    void FoliageInstanceRegistry::SetBufferRow(u32 layerIndex, u32 row, FoliageInstanceId id)
    {
        if (layerIndex >= static_cast<u32>(m_BufferRows.Num()))
            return;
        auto& rows = m_BufferRows[static_cast<i32>(layerIndex)];
        while (id != kInvalidFoliageInstanceId && rows.Num() <= static_cast<i32>(row))
            rows.Add(kInvalidFoliageInstanceId);
        if (row < static_cast<u32>(rows.Num()))
            rows[static_cast<i32>(row)] = id;
        if (const auto found = m_ById.find(id); found != m_ById.end())
            m_Records[static_cast<i32>(found->second)].m_BufferIndex = row;
    }

    void FoliageInstanceRegistry::EndEdit()
    {
        m_EditGroups.clear();
        m_GroupMemberBytes = 0;
        for (const auto& group : m_Groups)
            m_GroupMemberBytes += group.m_Instances.GetAllocatedSize() + group.m_RecordIndices.GetAllocatedSize();
        m_Census.m_SpatialGroups = static_cast<u32>(m_Groups.Num());
        std::ranges::sort(std::span(m_LastDelta.m_Retired.GetData(), static_cast<sizet>(m_LastDelta.m_Retired.Num())));
        m_LastDelta.m_Survived = static_cast<u32>(m_Records.Num() - m_LastDelta.m_Added.Num());
        if (!m_LastDelta.m_Added.IsEmpty() || !m_LastDelta.m_Retired.IsEmpty())
        {
            ++m_Generation;
            ++m_RecordsEpoch;
        }
    }

    FoliageInstanceId FoliageInstanceRegistry::FindAnyPlant(u32 layerIndex) const
    {
        if (layerIndex >= static_cast<u32>(m_BufferRows.Num()))
            return kInvalidFoliageInstanceId;
        for (const FoliageInstanceId id : m_BufferRows[static_cast<i32>(layerIndex)])
            if (id != kInvalidFoliageInstanceId)
                return id;
        return kInvalidFoliageInstanceId;
    }

    void FoliageInstanceRegistry::RebuildGroups()
    {
        OLO_PROFILE_FUNCTION();

        m_Groups.Reset();
        m_GroupMemberBytes = 0;

        std::unordered_map<GroupKey, u32, GroupKeyHash> groupLookup;
        groupLookup.reserve(m_Records.Num() / 8 + 1);

        for (auto& record : m_Records)
        {
            const GroupKey key = GroupOf(record);

            auto it = groupLookup.find(key);
            if (it == groupLookup.end())
            {
                FoliageSpatialGroup group;
                group.m_LayerIndex = record.m_LayerIndex;
                group.m_Cell = glm::ivec2(key.m_CellX, key.m_CellZ);
                group.m_LocalBounds = record.m_LocalBounds;
                m_Groups.Add(std::move(group));
                it = groupLookup.emplace(key, static_cast<u32>(m_Groups.Num() - 1)).first;
            }
            else
            {
                m_Groups[it->second].m_LocalBounds = m_Groups[it->second].m_LocalBounds.Union(record.m_LocalBounds);
            }

            auto& group = m_Groups[it->second];
            group.m_Instances.Add(record.m_Id);
            if (record.m_Representation == FoliageRepresentation::Unsupported)
            {
                ++group.m_UnsupportedCount;
            }
            else
            {
                ++group.m_RepresentedCount;
            }
            record.m_GroupIndex = it->second;
        }

        // Ascending canonical ID, once per rebuild. Record order follows slot
        // reuse, so consumers that key off identity — the ray-tracing producer
        // groups plants into BLASes by it — would otherwise re-sort a copy
        // every frame to get a stable grouping.
        for (auto& group : m_Groups)
        {
            std::sort(group.m_Instances.GetData(), group.m_Instances.GetData() + group.m_Instances.Num());
            group.m_RecordIndices.Reset();
            group.m_RecordIndices.Reserve(group.m_Instances.Num());
            for (const FoliageInstanceId id : group.m_Instances)
                group.m_RecordIndices.Add(m_ById.at(id));
            m_GroupMemberBytes += group.m_Instances.GetAllocatedSize() + group.m_RecordIndices.GetAllocatedSize();
        }

        RecomputeWorldBounds();
    }

    void FoliageInstanceRegistry::RecomputeWorldBounds()
    {
        for (auto& group : m_Groups)
        {
            group.m_WorldBounds = group.m_LocalBounds.Transform(m_TerrainTransform);
        }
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
        m_ById.clear();
        m_ByPlacement.clear();
        m_Groups.Reset();
        m_GroupMemberBytes = 0;
        m_BufferRows.Reset();
        m_Previous.clear();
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
        const auto it = m_ById.find(id);
        return it == m_ById.end() ? nullptr : &m_Records[it->second];
    }

    FoliageInstanceId FoliageInstanceRegistry::FindByPlacement(const FoliagePlacementKey& key) const
    {
        const auto it = m_ByPlacement.find(key);
        return it == m_ByPlacement.end() ? kInvalidFoliageInstanceId : m_Records[it->second].m_Id;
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
