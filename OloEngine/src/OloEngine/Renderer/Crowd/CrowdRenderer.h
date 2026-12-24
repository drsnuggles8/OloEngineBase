#pragma once

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Renderer/Crowd/CrowdBody.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Crowd/CrowdIndividual.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"
#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"
#include "OloEngine/Renderer/Crowd/CrowdStoreBuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneTypes.h"

#include <memory>
#include <optional>
#include <map>
#include <string>
#include <unordered_map>

namespace OloEngine
{
    class MaterialOverrideCache;
    struct CrowdDrawState
    {
        const Material* Override;
        const MaterialOverrideCache* Patches;
        const Material& Default;
        GPUSceneMaterialOverrideLane Lane;
        bool CastShadows;
        std::optional<u64> MorphStateHash; // present for a mutable, CPU-morphed surface
        f32 SkinExpressionDetail = 0.0f;
    };

    // How crowd members are drawn. PoseStore is the way (#1928): one batch per
    // body, and poses in one store that all bodies share. The other two stay
    // only until the night measurement of docs/analysis/crowd-clip-store-1748.md
    // has said what the near tier's posed vertices are worth, then they go.
    enum class CrowdDrawPath : u8
    {
        PoseStore,
        // One batch per body and clip, each with its own palette and posed
        // vertices for every tier: what shipped before.
        ClipBatches,
        // The same, with near members skinned from the bones.
        ClipBatchesNearBones,
    };

    // Scene-owned caches. Animation time and transform history advance once per
    // physical frame. Culling buffers and the hysteresis decision belong to a view.
    class CrowdRenderer
    {
      public:
        bool Submit(u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                    const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                    std::span<const InstanceData> placements, sizet inlineCount,
                    const CrowdDrawState& materials, bool castShadows);
        void Remove(u64 owner);
        void FinishView();
        [[nodiscard]] CrowdVisibilityCounts ReadVisibilityCounts() const;
        // Clips made ready to draw for a body (poses baked, bounds and tables or
        // whole batches made) by every crowd renderer since the process started.
        // Diagnostic.
        [[nodiscard]] static u64 GetBatchBuildCount();

        // The path every crowd renderer draws with, from the next submission on.
        // Starts as the environment variable OLO_CROWD_PATH says: "store" (also
        // unset), "clips" or "clips-near-bones".
        static void SetDrawPath(CrowdDrawPath path);
        [[nodiscard]] static CrowdDrawPath GetDrawPath();

        struct StoreStats
        {
            CrowdStoreBuffer::Stats Buffer;
            u32 Clips = 0;         // distinct clips in the store
            u32 TablesMissing = 0; // tier tables this frame's bodies had no room for
        };
        [[nodiscard]] StoreStats GetStoreStats() const;
        void SetVertexTableLimitForTesting(u32 records)
        {
            m_Store.SetTableLimitForTesting(records);
        }
        // The posed vertices of near guests: a cache per body and clip that saves
        // skinning them in every pass. All live batches of the process share one
        // budget, a clip that finds no room is skinned from its bones, and what
        // was granted stays until the batch goes, so a returning clip bakes
        // nothing. The bytes are held once in main memory and once per view on
        // the card. An empty override restores OLO_CROWD_NEAR_POSE_BUDGET_MB or
        // the card's share. Only the paths of clip batches have any.
        static void SetNearPoseBudget(std::optional<u64> bytes);
        [[nodiscard]] static u64 GetNearPoseBudget();
        [[nodiscard]] static u64 GetNearPoseBytes();
        // The cull kernels every crowd renderer shares. Renderer3D::Init
        // creates them (pso-pass-declarations rule 16, #1901) so the packaged
        // runtime's scene pipeline gate waits for them; a renderer used
        // without Renderer3D creates them on first use. Returns how many of
        // kKernelCount are valid.
        static constexpr u32 kKernelCount = 4;
        static u32 PreloadShaders();
        static void ReleaseSharedShaders();
        // A shared kernel that is not valid (its source was missing or did not
        // compile) is created again at most this many physical frames apart,
        // and at a renderer's next submission after ReleaseSharedShaders.
        static constexpr u64 kKernelRetryFrames = 60;
        // Tests: the source both shadow culls are created from, to stand in for
        // a source that is missing. Empty restores the shipped ones.
        static void SetShadowCullSourceForTesting(std::string path);
        ~CrowdRenderer();
        CrowdRenderer();

      private:
        struct Batch;
        std::unordered_map<u64, u64> m_Owners; // Last physical frame per owner, for batch eviction.
        CrowdIndividual m_Individual;
        u64 m_LastPoseHistoryResetFrame = 0;
        std::map<std::pair<u64, i32>, std::unique_ptr<Batch>> m_Batches;

        // CrowdDrawPath::PoseStore: the poses belong to the world and are shared
        // by the bodies, the lists in front of them by the frame's views.
        CrowdPoseStore m_Poses;
        CrowdStoreBuffer m_Store;
        std::unordered_map<u64, std::unique_ptr<CrowdBody>> m_Bodies;
        CrowdDrawPath m_Path = CrowdDrawPath::PoseStore; // what the caches were made for
        TArray<u32> m_ClipOfIndex;                       // scratch, per submission
        TArray<CrowdBodyClip> m_ClipScratch;
        u32 m_TablesMissing = 0;
        u64 m_TablesMissingFrame = 0;
        bool m_WarnedFullTables = false;

        void DropBody(u64 owner);
        void SubmitBody(u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                        const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                        std::span<const InstanceData> placements, const CrowdDrawState& materials, bool castShadows);
        // Conventional skinned draws for members no batch can hold, by clip.
        void SubmitClipsIndividually(u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                                     const AnimationStateComponent& animation, std::span<const InstanceData> members,
                                     const CrowdDrawState& materials, bool shadows, u8 shadowCascadeMask);
        bool SubmitGroup(u64 owner, i32 clipIndex, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                         const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                         std::span<const InstanceData> placements,
                         const CrowdDrawState& materials, bool castShadows);
    };
} // namespace OloEngine
