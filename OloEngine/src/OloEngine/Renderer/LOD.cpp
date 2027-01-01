#include "OloEnginePCH.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Task/NamedThreads.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        // Floor on the camera-to-bounds distance. A camera inside the bounds
        // legitimately reports "as large as the screen"; the floor only keeps
        // the division finite.
        constexpr f32 kMinLODDistance = 1e-3f;

        [[nodiscard]] f32 SanitizeBias(f32 bias)
        {
            return (std::isfinite(bias) && bias > 0.0f) ? bias : 1.0f;
        }

        // The coarsest measured level whose error stays under `threshold` for a mesh of `size`, both in
        // the same unit: pixels for the screen, texels for a shadow.
        [[nodiscard]] i32 CoarsestLevelWithin(const TArray<LODLevel>& levels, f32 size, f32 threshold)
        {
            // Levels are ordered fine → coarse and Error is monotonically increasing, so
            // the first level that exceeds the budget ends the scan; everything past it
            // is coarser still.
            i32 selected = 0;
            for (i32 i = 1; i < static_cast<i32>(levels.Num()); ++i)
            {
                f32 const error = levels[i].Error;

                // A level at or below zero error past index 0 is UNMEASURED, not free.
                // It is what the inspector's "Add LOD Level" button produces, and what a
                // partially-authored group carries. Treating it as free would make it
                // satisfy any budget and win at every distance — the coarsest blank
                // level would be selected point-blank. There is nothing to judge it on,
                // so the scan stops here and keeps the last measured level.
                if (!std::isfinite(error) || error <= 0.0f)
                {
                    break;
                }
                if (size * error >= threshold)
                {
                    break;
                }
                selected = i;
            }

            return selected;
        }
    } // namespace

    i32 LODGroup::SelectLOD(f32 distance) const
    {
        OLO_PROFILE_FUNCTION();
        if (Levels.IsEmpty())
        {
            return -1;
        }

        f32 const safeBias = SanitizeBias(Bias);
        f32 const effectiveDistance = distance / safeBias;

        for (i32 i = 0; i < static_cast<i32>(Levels.Num()); ++i)
        {
            if (effectiveDistance <= Levels[i].MaxDistance)
            {
                return i;
            }
        }

        // Beyond all thresholds — return lowest detail level (last)
        return static_cast<i32>(Levels.Num()) - 1;
    }

    bool LODGroup::HasErrorData() const
    {
        return std::ranges::any_of(Levels,
                                   [](const LODLevel& level)
                                   { return std::isfinite(level.Error) && level.Error > 0.0f; });
    }

    i32 LODGroup::SelectLODByPixelError(f32 projectedPixelSize, f32 pixelErrorThreshold) const
    {
        OLO_PROFILE_FUNCTION();
        if (Levels.IsEmpty())
        {
            return -1;
        }

        if (!std::isfinite(projectedPixelSize) || projectedPixelSize < 0.0f)
        {
            projectedPixelSize = 0.0f;
        }
        f32 const safeThreshold = (std::isfinite(pixelErrorThreshold) && pixelErrorThreshold > 0.0f)
                                      ? pixelErrorThreshold
                                      : 1.0f;

        // Bias keeps the same meaning it has in the distance path: > 1 holds
        // detail longer. There it shrinks the distance; here it inflates the
        // apparent size, which is the same statement about the same object.
        f32 const effectivePixelSize = projectedPixelSize * SanitizeBias(Bias);

        return CoarsestLevelWithin(Levels, effectivePixelSize, safeThreshold);
    }

    f32 EstimateProjectedPixelSize(const BoundingBox& localBounds,
                                   const glm::mat4& modelMatrix,
                                   const LODViewParams& view)
    {
        // Per-axis world extent WITHOUT re-fitting an axis-aligned box around a
        // rotated one: the model matrix's basis-vector lengths are the per-axis
        // scale. A refit AABB grows and shrinks as the OBJECT rotates, which
        // would make the estimate depend on object orientation for no visual
        // reason; the rough extent below does not.
        glm::vec3 const localSize = localBounds.GetSize();
        f32 const extentX = glm::length(glm::vec3(modelMatrix[0])) * localSize.x;
        f32 const extentY = glm::length(glm::vec3(modelMatrix[1])) * localSize.y;
        f32 const extentZ = glm::length(glm::vec3(modelMatrix[2])) * localSize.z;
        f32 const extent = std::max({ extentX, extentY, extentZ });

        if (!std::isfinite(extent) || extent <= 0.0f)
        {
            return 0.0f;
        }

        glm::vec3 const center = glm::vec3(modelMatrix * glm::vec4(localBounds.GetCenter(), 1.0f));
        if (!Math::IsFinite(center) || !Math::IsFinite(view.ViewPosition))
        {
            return 0.0f;
        }

        // Distance to the near side of the bounds rather than to the centre, so a
        // large mesh the camera is standing inside does not report a small size.
        f32 const distance = std::max(glm::length(center - view.ViewPosition) - 0.5f * extent, kMinLODDistance);

        // Small-angle screen projection. An object subtending `extent / distance`
        // radians covers that fraction of the vertical view cone, and the cone
        // spans 2 * tan(fovY/2) at unit distance. Camera POSITION, FOV and
        // resolution are the only inputs — no view matrix, hence no orientation
        // dependence.
        f32 const tanHalfFovY = (std::isfinite(view.TanHalfFovY) && view.TanHalfFovY > 0.0f) ? view.TanHalfFovY : 1.0f;
        auto const screenHeight = static_cast<f32>(std::max(view.ScreenHeight, 1u));

        f32 const pixelSize = (extent / distance) / (2.0f * tanHalfFovY) * screenHeight;
        return std::isfinite(pixelSize) ? pixelSize : 0.0f;
    }

    namespace
    {
        // Selection runs per draw, on worker threads too; the refusal is rare, so
        // a lock on that branch alone costs nothing on the common path.
        void WarnRefusedProxyLevelOnce(AssetHandle levelHandle, i32 levelSubmeshes, i32 baseSubmeshes)
        {
            static std::mutex s_Mutex;
            static std::unordered_set<u64> s_Warned;
            std::scoped_lock lock(s_Mutex);
            if (s_Warned.insert(static_cast<u64>(levelHandle)).second)
            {
                OLO_CORE_WARN("SelectLODMesh: LOD level mesh {} has {} submeshes against the base mesh's {}; a proxy "
                              "level must have one submesh or exactly as many as the base. The level is refused and "
                              "the base mesh draws instead (#1933).",
                              static_cast<u64>(levelHandle), levelSubmeshes, baseSubmeshes);
            }
        }

        // Whether this draw may fetch the level mesh now. GetAsset loads a level that is
        // not resident: a file read and MeshSource::Build, which creates GPU buffers and
        // belongs to the game thread (asset-loads-belong-to-the-game-thread.md).
        // SubmitMeshesParallel runs SelectLODMesh on render workers AND on the game thread,
        // and since #1933 it selects before culling, so every off-screen entity reaches
        // this lookup. Two rules follow:
        //
        // - Inside a parallel batch nothing loads, not even on the game thread: a load
        //   part-way through the batch would let one submesh of an entity select the
        //   level and another the base. Residency is decided once per level per batch.
        // - A level that is not resident gets its load queued on the game thread, run at
        //   the top of the next frame. A load that fails is retried at most every
        //   kLevelLoadRetryInterval, not every frame (the editor caches no failure).
        //
        // A serial draw on the game thread loads inline, as before. With no game thread
        // attached (the test binary, a command-line cook) everything is inline.
        constexpr auto kLevelLoadRetryInterval = std::chrono::seconds(2);

        struct LevelResidency
        {
            std::mutex Mutex;
            bool InBatch = false;
            std::unordered_map<u64, bool> BatchDecision;
            // Pending (time_point::max) or failed (retry time) loads.
            std::unordered_map<u64, std::chrono::steady_clock::time_point> RetryAfter;
            std::unordered_set<u64> WarnedFailed;
        };

        [[nodiscard]] LevelResidency& Residency()
        {
            static LevelResidency s_Residency;
            return s_Residency;
        }

        [[nodiscard]] bool IsLevelResident(AssetHandle levelHandle)
        {
            return AssetManager::IsMemoryAsset(levelHandle) || AssetManager::IsAssetLoaded(levelHandle);
        }

        // Caller holds residency.Mutex.
        void QueueLevelLoad(LevelResidency& residency, AssetHandle levelHandle)
        {
            auto const key = static_cast<u64>(levelHandle);
            auto const now = std::chrono::steady_clock::now();
            if (auto it = residency.RetryAfter.find(key); it != residency.RetryAfter.end() && now < it->second)
            {
                return; // already queued, or failed recently
            }
            residency.RetryAfter[key] = std::chrono::steady_clock::time_point::max();
            // Always QUEUED, never inline: PostToGameThread would run the load right
            // here when the caller is the game thread inside a batch.
            Tasks::FNamedThreadManager::Get().EnqueueTask(
                Tasks::ENamedThread::GameThread,
                Tasks::FNamedThreadTask(
                    [levelHandle]
                    {
                        (void)AssetManager::GetAsset<Mesh>(levelHandle);
                        bool const loaded = IsLevelResident(levelHandle);
                        LevelResidency& r = Residency();
                        std::scoped_lock lock(r.Mutex);
                        auto const handleKey = static_cast<u64>(levelHandle);
                        if (loaded)
                        {
                            r.RetryAfter.erase(handleKey);
                            r.WarnedFailed.erase(handleKey);
                            return;
                        }
                        r.RetryAfter[handleKey] = std::chrono::steady_clock::now() + kLevelLoadRetryInterval;
                        if (r.WarnedFailed.insert(handleKey).second)
                        {
                            OLO_CORE_WARN("SelectLODMesh: LOD level mesh {} did not load on the game thread; draws in "
                                          "parallel batches keep the base mesh at that level. Retrying every {} s.",
                                          handleKey, kLevelLoadRetryInterval.count());
                        }
                    },
                    Tasks::EExtendedTaskPriority::GameThreadNormalPri, "SelectLODMesh level load"));
        }

        [[nodiscard]] bool LevelIsReadyForThisDraw(AssetHandle levelHandle)
        {
            auto& threads = Tasks::FNamedThreadManager::Get();
            if (!threads.IsThreadAttached(Tasks::ENamedThread::GameThread))
            {
                return true;
            }
            LevelResidency& residency = Residency();
            std::scoped_lock lock(residency.Mutex);
            bool const onGameThread = threads.GetCurrentThreadIfKnown() == Tasks::ENamedThread::GameThread;
            if (onGameThread && !residency.InBatch)
            {
                return true; // a serial draw on the game thread loads inline
            }
            auto const key = static_cast<u64>(levelHandle);
            if (residency.InBatch)
            {
                if (auto it = residency.BatchDecision.find(key); it != residency.BatchDecision.end())
                {
                    return it->second;
                }
            }
            bool const resident = IsLevelResident(levelHandle);
            if (residency.InBatch)
            {
                residency.BatchDecision.emplace(key, resident);
            }
            if (!resident)
            {
                QueueLevelLoad(residency, levelHandle);
            }
            return resident;
        }
    } // namespace

    void BeginLODLevelResidencyBatch()
    {
        LevelResidency& residency = Residency();
        std::scoped_lock lock(residency.Mutex);
        residency.InBatch = true;
        residency.BatchDecision.clear();
    }

    void EndLODLevelResidencyBatch()
    {
        LevelResidency& residency = Residency();
        std::scoped_lock lock(residency.Mutex);
        residency.InBatch = false;
        residency.BatchDecision.clear();
    }

    LODSelectionResult SelectLODMesh(
        const Ref<Mesh>& mesh,
        const glm::mat4& modelMatrix,
        const LODViewParams& view,
        const LODGroup* lodGroup,
        Ref<Mesh>& outMesh)
    {
        OLO_PROFILE_FUNCTION();
        return ResolveLODMesh(mesh, lodGroup, SelectLODIndex(mesh, modelMatrix, view, lodGroup), outMesh);
    }

    i32 SelectLODIndex(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const LODViewParams& view, const LODGroup* lodGroup)
    {
        if (!mesh || !lodGroup || lodGroup->Levels.IsEmpty())
        {
            return -1;
        }

        // `mesh` is ONE submesh, and a mesh with several is drawn one submesh at a time
        // (issue #1927). They must all land on the same level, or a building switches
        // its walls and its windows at different distances and the borders between
        // them crack. So a multi-submesh selection is measured on the WHOLE mesh's
        // bounds, the unit its generated errors are stored in
        // (MeshOptimization::BuildAutoLODChain), never on this submesh's own.
        Ref<MeshSource> const baseSource = mesh->GetMeshSource();
        bool const multiSubmesh = baseSource && baseSource->GetSubmeshes().Num() > 1;

        if (lodGroup->HasErrorData())
        {
            BoundingBox const selectionBounds = multiSubmesh ? baseSource->GetBoundingBox() : mesh->GetBoundingBox();
            f32 const pixelSize = EstimateProjectedPixelSize(selectionBounds, modelMatrix, view);
            return lodGroup->SelectLODByPixelError(pixelSize, view.PixelErrorThreshold);
        }

        // Hand-authored group with no measured error — keep the legacy
        // camera-distance thresholds so existing scenes select as before.
        BoundingSphere sphere = mesh->GetTransformedBoundingSphere(modelMatrix);
        if (multiSubmesh)
        {
            const BoundingBox& whole = baseSource->GetBoundingBox();
            glm::vec3 const center = (whole.Min + whole.Max) * 0.5f;
            sphere = BoundingSphere(center, glm::length(whole.Max - center)).Transform(modelMatrix);
        }
        return lodGroup->SelectLOD(glm::length(view.ViewPosition - sphere.Center));
    }

    LODSelectionResult ResolveLODMesh(const Ref<Mesh>& mesh, const LODGroup* lodGroup, i32 lodIndex, Ref<Mesh>& outMesh)
    {
        outMesh = mesh;
        LODSelectionResult result;
        if (!mesh || !lodGroup || lodIndex < 0 || lodIndex >= lodGroup->Levels.Num())
        {
            return result;
        }
        Ref<MeshSource> const baseSource = mesh->GetMeshSource();
        bool const multiSubmesh = baseSource && baseSource->GetSubmeshes().Num() > 1;

        result.SelectedLODIndex = lodIndex;
        if (AssetHandle lodMeshHandle = lodGroup->Levels[lodIndex].MeshHandle; lodMeshHandle != 0)
        {
            if (!LevelIsReadyForThisDraw(lodMeshHandle))
            {
                return LODSelectionResult{};
            }
            auto lodMesh = AssetManager::GetAsset<Mesh>(lodMeshHandle);
            Ref<MeshSource> const levelSource = lodMesh ? lodMesh->GetMeshSource() : Ref<MeshSource>();
            if (multiSubmesh && levelSource &&
                levelSource->GetSubmeshes().Num() == baseSource->GetSubmeshes().Num())
            {
                // A level of a multi-submesh mesh carries every submesh (the
                // generator keeps them, one per material); the group names it by
                // submesh 0. This draw is submesh N, so it takes the level's
                // submesh N, which has this submesh's material. Generated levels
                // carry that view prebuilt; only an authored level allocates here.
                if (levelSource != baseSource)
                {
                    result.Switched = true;
                    u32 const submeshIndex = mesh->GetSubmeshIndex();
                    if (lodMesh->GetSubmeshIndex() == submeshIndex)
                    {
                        outMesh = lodMesh;
                    }
                    else if (Ref<Mesh> view = lodMesh->GetSubmeshView(submeshIndex))
                    {
                        outMesh = view;
                    }
                    else
                    {
                        outMesh = Ref<Mesh>::Create(levelSource, submeshIndex);
                    }
                }
            }
            else if (multiSubmesh && lodMesh && levelSource && levelSource->GetSubmeshes().Num() != 1)
            {
                // A proxy with several submeshes, but not one per base submesh,
                // has no mapping onto this entity's draws: one draw per base
                // submesh cannot carry two proxy submeshes, nor skip one. Refuse
                // the level, loudly, once per level mesh, and draw the base.
                WarnRefusedProxyLevelOnce(lodMeshHandle, levelSource->GetSubmeshes().Num(),
                                          baseSource->GetSubmeshes().Num());
                return LODSelectionResult{};
            }
            else if (multiSubmesh && lodMesh)
            {
                // A one-submesh level (an authored proxy for a multi-material
                // building) stands for the WHOLE entity (#1933). Submesh 0's
                // draw draws it once; the other submeshes' draws draw nothing,
                // or the proxy would be drawn once per submesh on top of itself.
                result.Switched = true;
                if (mesh->GetSubmeshIndex() == 0)
                {
                    outMesh = lodMesh;
                }
                else
                {
                    outMesh = nullptr;
                    result.CoveredByProxy = true;
                }
            }
            else if (lodMesh)
            {
                if (lodMesh != mesh)
                {
                    result.Switched = true;
                }
                outMesh = lodMesh;
            }
        }

        return result;
    }

    ShadowCasterLevels::Entry::Entry() = default;
    ShadowCasterLevels::Entry::~Entry() = default;
    ShadowCasterLevels::Entry::Entry(const Entry&) = default;
    ShadowCasterLevels::Entry::Entry(Entry&&) noexcept = default;
    ShadowCasterLevels::Entry& ShadowCasterLevels::Entry::operator=(const Entry&) = default;
    ShadowCasterLevels::Entry& ShadowCasterLevels::Entry::operator=(Entry&&) noexcept = default;

    i32 SelectShadowCasterLevel(const LODGroup& group, f32 worldExtent, f32 texelWorldSize)
    {
        if (!group.HasErrorData() || !std::isfinite(texelWorldSize) || texelWorldSize <= 0.0f ||
            !std::isfinite(worldExtent) || worldExtent <= 0.0f)
        {
            return 0;
        }
        // The same scan as for the screen, with the caster's size in texels for its size in pixels. A bias
        // over 1 holds detail here too; one under 1 gives it up on screen only, not the half texel.
        f32 const sizeInTexels = worldExtent / texelWorldSize * std::max(SanitizeBias(group.Bias), 1.0f);
        return std::isfinite(sizeInTexels) ? CoarsestLevelWithin(group.Levels, sizeInTexels, kShadowCasterErrorTexels) : 0;
    }

    ShadowCasterLevels SelectShadowCasterLevels(const Ref<MeshSource>& meshSource, const glm::mat4& modelMatrix,
                                                const LODGroup* lodGroup, std::span<const f32> texelWorldSizes,
                                                u32 cachedCascadeMask)
    {
        OLO_PROFILE_FUNCTION();
        ShadowCasterLevels result;
        if (!meshSource || meshSource->GetSubmeshes().IsEmpty() || !lodGroup || !lodGroup->HasErrorData() ||
            Levers::ShadowCasterFullDetail() || !Project::HasAssetManager())
        {
            return result;
        }

        // The stretch of the whole matrix, not each axis with its own side: an error can point along
        // a direction that is stretched although the mesh is short along it, and under a scaled
        // parent that direction need not be an axis of the mesh.
        glm::vec3 const size = meshSource->GetBoundingBox().GetSize();
        f32 const worldExtent = std::max({ size.x, size.y, size.z }) * MaxStretch(modelMatrix);

        i32 const submeshCount = meshSource->GetSubmeshes().Num();
        std::array<i32, ShadowCasterLevels::kMaxCascades + 1> levelOfEntry{};
        std::array<bool, ShadowCasterLevels::kMaxCascades + 1> cachedEntry{};
        auto const cascades = static_cast<u32>(std::min<sizet>(texelWorldSizes.size(), ShadowCasterLevels::kMaxCascades));
        for (u32 cascade = 0; cascade < cascades; ++cascade)
        {
            i32 const level = SelectShadowCasterLevel(*lodGroup, worldExtent, texelWorldSizes[cascade]);
            if (level == 0)
            {
                continue; // entry 0 keeps this cascade
            }
            auto const bit = static_cast<u8>(1u << cascade);
            bool const cached = (cachedCascadeMask & bit) != 0u;
            u32 entry = 1;
            while (entry < result.Count && (levelOfEntry[entry] != level || cachedEntry[entry] != cached))
            {
                ++entry;
            }
            if (entry == result.Count)
            {
                AssetHandle const handle = lodGroup->Levels[level].MeshHandle;
                if (handle == 0 || !AssetManager::IsMemoryAsset(handle))
                {
                    continue;
                }
                Ref<Mesh> const mesh = AssetManager::GetAsset<Mesh>(handle);
                Ref<MeshSource> const levelSource = mesh ? mesh->GetMeshSource() : Ref<MeshSource>();
                if (!levelSource || levelSource == meshSource || levelSource->GetSubmeshes().Num() != submeshCount)
                {
                    continue;
                }
                result.Entries[entry].Level = mesh;
                result.Entries[entry].CascadeMask = 0;
                levelOfEntry[entry] = level;
                cachedEntry[entry] = cached;
                ++result.Count;
            }
            result.Entries[entry].CascadeMask |= bit;
            result.Entries[0].CascadeMask &= static_cast<u8>(~bit);
        }
        return result;
    }

} // namespace OloEngine
