#pragma once

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Crowd/CrowdIndividual.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"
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
        // Clip batches built (clip baked, LOD tiers and shadow proxies made) by
        // every crowd renderer since the process started. Diagnostic.
        [[nodiscard]] static u64 GetBatchBuildCount();
        // The posed vertices of near guests: a cache per body and clip that saves
        // skinning them in every pass. All live batches of the process share one
        // budget, a clip that finds no room is skinned from its bones, and what
        // was granted stays until the batch goes, so a returning clip bakes
        // nothing. The bytes are held once in main memory and once per view on
        // the card. An empty override restores OLO_CROWD_NEAR_POSE_BUDGET_MB or
        // the card's share.
        static void SetNearPoseBudget(std::optional<u64> bytes);
        [[nodiscard]] static u64 GetNearPoseBudget();
        [[nodiscard]] static u64 GetNearPoseBytes();
        // The cull kernels every crowd renderer shares. Renderer3D::Init
        // creates them (pso-pass-declarations rule 16, #1901) so the packaged
        // runtime's scene pipeline gate waits for them; a renderer used
        // without Renderer3D creates them on first use. Returns how many of
        // kKernelCount are valid.
        static constexpr u32 kKernelCount = 2;
        static u32 PreloadShaders();
        static void ReleaseSharedShaders();
        // A shared kernel that is not valid (its source was missing or did not
        // compile) is created again at most this many physical frames apart,
        // and at a renderer's next submission after ReleaseSharedShaders.
        static constexpr u64 kKernelRetryFrames = 60;
        // Tests: the source CrowdShadowCull.comp is created from, to stand in
        // for a source that is missing. Empty restores the shipped one.
        static void SetShadowCullSourceForTesting(std::string path);
        ~CrowdRenderer();
        CrowdRenderer();

      private:
        struct Batch;
        std::unordered_map<u64, u64> m_Owners; // Last physical frame per owner, for batch eviction.
        CrowdIndividual m_Individual;
        u64 m_LastPoseHistoryResetFrame = 0;
        std::map<std::pair<u64, i32>, std::unique_ptr<Batch>> m_Batches;
        bool SubmitGroup(u64 owner, i32 clipIndex, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                         const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                         std::span<const InstanceData> placements,
                         const CrowdDrawState& materials, bool castShadows);
    };
} // namespace OloEngine
