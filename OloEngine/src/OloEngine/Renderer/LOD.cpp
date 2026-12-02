#include "OloEnginePCH.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Task/GameThreadCall.h"
#include "OloEngine/Task/NamedThreads.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>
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

        // Levels are ordered fine → coarse and Error is monotonically increasing, so
        // the first level that exceeds the budget ends the scan; everything past it
        // is coarser still.
        i32 selected = 0;
        for (i32 i = 1; i < static_cast<i32>(Levels.Num()); ++i)
        {
            f32 const error = Levels[i].Error;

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
            if (effectivePixelSize * error >= safeThreshold)
            {
                break;
            }
            selected = i;
        }

        return selected;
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

        // Whether this thread may fetch the level mesh now. GetAsset loads a level that
        // is not resident: a file read and MeshSource::Build, which creates GPU buffers
        // and belongs to the game thread (asset-loads-belong-to-the-game-thread.md).
        // DrawMeshParallel runs SelectLODMesh on render workers, and since #1933 it
        // selects before culling, so every off-screen entity reaches this lookup. A
        // worker therefore never loads: it posts the load to the game thread, once per
        // level until that load has run, and the base mesh draws this frame.
        [[nodiscard]] bool LevelIsReadyOnThisThread(AssetHandle levelHandle)
        {
            auto& threads = Tasks::FNamedThreadManager::Get();
            if (threads.GetCurrentThreadIfKnown() == Tasks::ENamedThread::GameThread ||
                !threads.IsThreadAttached(Tasks::ENamedThread::GameThread))
            {
                return true;
            }
            if (AssetManager::IsMemoryAsset(levelHandle) || AssetManager::IsAssetLoaded(levelHandle))
            {
                return true;
            }

            static std::mutex s_Mutex;
            static std::unordered_set<u64> s_Requested;
            {
                std::scoped_lock lock(s_Mutex);
                if (!s_Requested.insert(static_cast<u64>(levelHandle)).second)
                {
                    return false;
                }
            }
            Tasks::PostToGameThread(
                [levelHandle]
                {
                    (void)AssetManager::GetAsset<Mesh>(levelHandle);
                    if (!AssetManager::IsMemoryAsset(levelHandle) && !AssetManager::IsAssetLoaded(levelHandle))
                    {
                        static std::mutex s_WarnMutex;
                        static std::unordered_set<u64> s_Warned;
                        std::scoped_lock warnLock(s_WarnMutex);
                        if (s_Warned.insert(static_cast<u64>(levelHandle)).second)
                        {
                            OLO_CORE_WARN("SelectLODMesh: LOD level mesh {} did not load on the game thread; draws "
                                          "submitted from render workers keep the base mesh at that level.",
                                          static_cast<u64>(levelHandle));
                        }
                    }
                    std::scoped_lock lock(s_Mutex);
                    s_Requested.erase(static_cast<u64>(levelHandle));
                },
                "SelectLODMesh level load");
            return false;
        }
    } // namespace

    LODSelectionResult SelectLODMesh(
        const Ref<Mesh>& mesh,
        const glm::mat4& modelMatrix,
        const LODViewParams& view,
        const LODGroup* lodGroup,
        Ref<Mesh>& outMesh)
    {
        OLO_PROFILE_FUNCTION();
        outMesh = mesh;
        LODSelectionResult result;

        if (!mesh || !lodGroup || lodGroup->Levels.IsEmpty())
        {
            return result;
        }

        // `mesh` is ONE submesh, and a mesh with several is drawn one submesh at a time
        // (issue #1927). They must all land on the same level, or a building switches
        // its walls and its windows at different distances and the borders between
        // them crack. So a multi-submesh selection is measured on the WHOLE mesh's
        // bounds, the unit its generated errors are stored in
        // (MeshOptimization::BuildAutoLODChain), never on this submesh's own.
        Ref<MeshSource> const baseSource = mesh->GetMeshSource();
        bool const multiSubmesh = baseSource && baseSource->GetSubmeshes().Num() > 1;

        i32 lodIndex = -1;
        if (lodGroup->HasErrorData())
        {
            BoundingBox const selectionBounds = multiSubmesh ? baseSource->GetBoundingBox() : mesh->GetBoundingBox();
            f32 const pixelSize = EstimateProjectedPixelSize(selectionBounds, modelMatrix, view);
            lodIndex = lodGroup->SelectLODByPixelError(pixelSize, view.PixelErrorThreshold);
        }
        else
        {
            // Hand-authored group with no measured error — keep the legacy
            // camera-distance thresholds so existing scenes select as before.
            BoundingSphere sphere = mesh->GetTransformedBoundingSphere(modelMatrix);
            if (multiSubmesh)
            {
                const BoundingBox& whole = baseSource->GetBoundingBox();
                glm::vec3 const center = (whole.Min + whole.Max) * 0.5f;
                sphere = BoundingSphere(center, glm::length(whole.Max - center)).Transform(modelMatrix);
            }
            lodIndex = lodGroup->SelectLOD(glm::length(view.ViewPosition - sphere.Center));
        }

        if (lodIndex < 0)
        {
            return result;
        }

        result.SelectedLODIndex = lodIndex;
        if (AssetHandle lodMeshHandle = lodGroup->Levels[lodIndex].MeshHandle; lodMeshHandle != 0)
        {
            if (!LevelIsReadyOnThisThread(lodMeshHandle))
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

} // namespace OloEngine
