#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdRenderer.h"

#include "OloEngine/Animation/AnimationSystem.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/Commands/CommandPacket.h"
#include "OloEngine/Renderer/Crowd/CrowdGeometry.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/SubmeshMaterialResolve.h"
#include "OloEngine/Renderer/RayTracing/RayTracingTypes.h"
#include "OloEngine/Math/Math.h"

#include <array>
#include <atomic>
#include <cmath>
#include <limits>

namespace OloEngine
{
    namespace
    {
        std::atomic<u64> s_BatchBuilds{ 0 };

        // Near pose bytes of every live batch (CrowdRenderer::GetNearPoseBudget).
        // Batches are made and dropped where the scene submits its crowds, one at a time.
        std::atomic<u64> s_NearPoseBytes{ 0 };
        std::atomic<bool> s_NearPoseBudgetReported{ false };
        std::optional<u64> s_NearPoseBudgetOverride; // tests only
        // While no memory budget is known: on OpenGL, or with admission switched off.
        constexpr u64 kNearPoseBudgetUnknownDevice = 1024ull * 1024ull * 1024ull;
        constexpr u64 kNearPoseBudgetShare = 8;

        // The kernels every crowd renderer binds (see PreloadShaders).
        struct SharedCullKernels
        {
            Ref<ComputeShader> Cull;           // CrowdCull: the camera's members and tiers
            Ref<ComputeShader> ShadowCull;     // CrowdShadowCaster: the members per shadow view
            Ref<ComputeShader> BodyCull;       // CrowdBodyCull: the same for a whole body
            Ref<ComputeShader> BodyShadowCull; // CrowdShadowCaster with the pose store
        };
        SharedCullKernels s_CullKernels;
        // The physical frame from which an invalid shared kernel may be created
        // again (CrowdRenderer::kKernelRetryFrames); 0 is at once.
        u64 s_NextKernelRetryFrame = 0;
        constexpr const char* kShadowCullSource = "assets/shaders/compute/CrowdShadowCull.comp";
        constexpr const char* kBodyShadowCullSource = "assets/shaders/compute/CrowdBodyShadowCull.comp";
        std::string s_ShadowCullSourceOverride; // tests only

        [[nodiscard]] CrowdDrawPath DrawPathFromEnvironment()
        {
            const auto value = Levers::CrowdPath();
            if (!value || *value == "store")
                return CrowdDrawPath::PoseStore;
            if (*value == "clips")
                return CrowdDrawPath::ClipBatches;
            if (*value == "clips-near-bones")
                return CrowdDrawPath::ClipBatchesNearBones;
            OLO_CORE_ERROR("OLO_CROWD_PATH='{}' is not a crowd path (store, clips, clips-near-bones); drawing with the pose store", *value);
            return CrowdDrawPath::PoseStore;
        }
        [[nodiscard]] CrowdDrawPath& DrawPath()
        {
            static CrowdDrawPath s_Path = DrawPathFromEnvironment();
            return s_Path;
        }

        [[nodiscard]] bool IsLive(const Ref<ComputeShader>& kernel)
        {
            return kernel && kernel->IsValid();
        }

        // A kernel that failed is asked for again, at a bounded rate: its
        // source may come back (a fixed shader, a finished copy), and a
        // compile per frame of a broken one would stall every frame.
        void RetryInvalidKernels()
        {
            if (IsLive(s_CullKernels.Cull) && IsLive(s_CullKernels.ShadowCull) && IsLive(s_CullKernels.BodyCull) && IsLive(s_CullKernels.BodyShadowCull))
                return;
            const u64 frame = Renderer3D::GetPhysicalFrameSerial();
            if (frame < s_NextKernelRetryFrame)
                return;
            if (CrowdRenderer::PreloadShaders() < CrowdRenderer::kKernelCount)
                s_NextKernelRetryFrame = frame + CrowdRenderer::kKernelRetryFrames;
        }

        constexpr u32 kShadowPhases = CrowdCoarseIntervals;

        // The clip a member names, or -1 for the owner's own.
        [[nodiscard]] i32 PlayedClipIndex(const AnimationStateComponent& animation, const InstanceData& member)
        {
            const i32 clip = member.GetCrowdClipIndex();
            return clip >= 0 && static_cast<sizet>(clip) < animation.m_AvailableClips.size() && animation.m_AvailableClips[clip] ? clip : -1;
        }

        // The owner's state as a member with that clip plays it: its own clip at
        // the owner's normalised phase, never in a cross-fade.
        [[nodiscard]] AnimationStateComponent StateForClip(const AnimationStateComponent& animation, i32 index)
        {
            AnimationStateComponent state = animation;
            if (index >= 0)
            {
                const f32 phase = state.m_CurrentClip && state.m_CurrentClip->Duration > 0.0f ? state.m_CurrentTime / state.m_CurrentClip->Duration : 0.0f;
                state.m_CurrentClipIndex = index;
                state.m_CurrentClip = state.m_AvailableClips[index];
                state.m_CurrentTime = phase * state.m_CurrentClip->Duration;
                state.m_Blending = false;
                state.m_NextClip = nullptr;
            }
            return state;
        }

        // A draw the crowd's culls can compact: opaque, and with the shared
        // program. Blended and transmissive members need their own order.
        [[nodiscard]] bool IsSortable(const Material& material)
        {
            return !material.GetFlag(MaterialFlag::Blend) && material.GetAlphaMode() != AlphaMode::Blend &&
                   material.GetTransmissionFactor() <= 0.0f && !material.GetShader();
        }

        // The settings' cascades. Clamped, not masked: the generated C# setter
        // stores any value, and YAML, save-games, Lua and the MCP field range all
        // clamp to 0..15, so 16 means every cascade there; masking would read it
        // as 0, no shadow.
        [[nodiscard]] u8 ShadowCascadeMask(const CrowdAnimationComponent& settings)
        {
            return static_cast<u8>(std::min(settings.m_ShadowCascadeMask, 0xFu));
        }

        [[nodiscard]] BoundingBox FiniteOrNoBounds(const BoundingBox& bounds)
        {
            return Math::IsFinite(bounds.Min) && Math::IsFinite(bounds.Max) ? bounds : NoBounds;
        }

        struct PartMaterial
        {
            const Material& MaterialToDraw;
            GPUSceneMaterialKey Key;
            u32 VisibilityMask;
        };

        PartMaterial ExtractCrowdMaterial(u64 owner, const Ref<MeshSource>& source, u32 part, const CrowdDrawState& materials)
        {
            const auto* imported = source->GetImportedMaterialPtrForSubmesh(part);
            const auto* patch = ResolveMaterialPatch(materials.Patches, imported);
            const auto& material = ResolveSubmeshMaterial(materials.Override, patch, imported, materials.Default);
            const auto key = Renderer3D::ResolveGPUSceneMaterialKey(materials.Override, patch, owner, source, imported,
                                                                    source->GetSubmeshes()[part].m_MaterialIndex, materials.Lane);
            Renderer3D::ExtractGPUSceneMaterial(key, material);
            const u32 mask = materials.CastShadows && !material.GetFlag(MaterialFlag::DisableShadowCasting)
                                 ? GPUSceneInstanceInput{}.m_VisibilityMask
                                 : RayTracing::kVisibilityMaskNoShadowCast;
            return { material, key, mask };
        }

        // Clips in a cross-fade and rigs outside the atlas budget can still
        // use the ordinary independently posed draw. A failed allocation
        // must never make a whole population disappear.
        void SubmitIndividual(CrowdIndividual& individual, u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                              const AnimationStateComponent& animation, std::span<const InstanceData> members,
                              const CrowdDrawState& materials, bool shadows, u8 shadowCascadeMask)
        {
            for (u32 part = 0; part < static_cast<u32>(source->GetSubmeshes().Num()); ++part)
            {
                const auto [material, key, visibilityMask] = ExtractCrowdMaterial(owner, source, part, materials);
                const auto mesh = Ref<Mesh>::Create(source, part);
                std::optional<Material> expressive;
                if (materials.SkinExpressionDetail > 0.0f && material.GetMaterialKind() == MaterialKind::Skin)
                {
                    expressive = material;
                    expressive->SetSkinExpressionDetail(materials.SkinExpressionDetail);
                }
                for (sizet row = 0; row < members.size(); ++row)
                {
                    const auto& member = members[row];
                    individual.SubmitPart(owner, pickingID, mesh, rig, animation, member, expressive ? *expressive : material, shadows, key, visibilityMask,
                                          materials.MorphStateHash.value_or(0), shadowCascadeMask);
                }
            }
        }
    } // namespace

    struct CrowdRenderer::Batch
    {
        Ref<AnimationClip> Clip;
        Ref<Skeleton> Rig;
        CrowdClip Baked;
        std::array<CrowdSurface, 3> Tiers;
        TArray<CrowdVertexFrames> VertexFrames; // three consecutive tier tables per submesh
        std::array<Ref<MeshSource>, CrowdProxyCount> Proxies;
        struct View
        {
            i32 CountSource = -1;
            TArray<Ref<CrowdCull>> Cullers;
            CrowdRayTiers Rays;
            // The guests' shadows in this view (#2085), culled per shadow view on the GPU.
            Ref<CrowdShadowCaster> Shadow;
            u64 LastFrame = std::numeric_limits<u64>::max();
        };
        std::unordered_map<u64, View> Views;
        u32 MemberCount = 0;
        glm::vec4 LocalSphere{};
        glm::vec4 CullSphere{};
        u64 Serial = std::numeric_limits<u64>::max();
        f32 Clock = 0.0f, PreviousClock = 0.0f;
        bool Discontinuous = true;
        u64 NearPoseBytes = 0;

        Batch() = default;
        Batch(const Batch&) = delete;
        Batch& operator=(const Batch&) = delete;
        ~Batch()
        {
            s_NearPoseBytes.fetch_sub(NearPoseBytes, std::memory_order_relaxed);
        }

        // The coarse geometry depends on the mesh alone, so a batch of the same
        // mesh with another clip hands its own over; empty where there is none.
        struct CoarseGeometry
        {
            Ref<MeshSource> Mid, Far;
        };
        // `posesNear` false leaves out the near tier's posed vertices, which is
        // the measurement's question (CrowdDrawPath::ClipBatchesNearBones).
        bool Init(const Ref<MeshSource>& source, const Ref<Skeleton>& rig, const Ref<AnimationClip>& clip, const CoarseGeometry& sameBody, bool posesNear)
        {
            Clip = clip;
            Rig = rig;
            if (!BakeCrowdClip(*rig, clip, Baked) || !Tiers[0].Set(source) ||
                !Tiers[1].Set(sameBody.Mid ? sameBody.Mid : MakeCrowdMidGeometry(source)) ||
                !Tiers[2].Set(sameBody.Far ? sameBody.Far : MakeCrowdFarGeometry(source)))
                return false;
            const i32 parts = Tiers[0].Meshes.Num();
            const auto coarse = SampleCoarseCrowdClip(Baked);
            // Cache small meshes in vertex space so depth, colour and velocity
            // can interpolate the same exact samples without reskinning every
            // placement. Larger assets retain the shared-bone path.
            u32 remaining = (32u * 1024u * 1024u) / sizeof(InstanceData);
            if (parts > std::numeric_limits<i32>::max() / 3)
                return false;
            VertexFrames.SetNum(parts * 3);
            for (u32 tier : { 1u, 2u, 0u })
            {
                if (tier == 0u && !posesNear)
                    continue;
                const u32 room = tier == 0u ? NearPoseRoom() : remaining;
                const bool budgetBinds = room < remaining;
                remaining = std::min(remaining, room);
                for (i32 part = 0; part < parts; ++part)
                {
                    auto& frames = VertexFrames[part * 3 + static_cast<i32>(tier)];
                    frames = BakeCrowdVertexFrames(*Tiers[tier].Source, static_cast<u32>(part), tier == 0 ? Baked : coarse, remaining);
                    remaining -= static_cast<u32>(frames.Records.Num());
                    if (tier != 0u)
                        continue;
                    const u64 bytes = static_cast<u64>(frames.Records.Num()) * sizeof(InstanceData);
                    NearPoseBytes += bytes;
                    s_NearPoseBytes.fetch_add(bytes, std::memory_order_relaxed);
                    if (budgetBinds && frames.Records.IsEmpty())
                        ReportFullNearPoseBudget();
                }
            }
            for (u32 level = 0; level < 2; ++level)
            {
                if (Tiers[level + 1].Meshes.Num() != parts)
                    return false;
                for (u32 phase = 0; phase <= kShadowPhases; ++phase)
                {
                    auto& proxy = Proxies[level * (kShadowPhases + 1) + phase];
                    proxy = BakeCrowdProxy(Tiers[level + 1].Source, coarse, phase);
                    if (!proxy || proxy->GetSubmeshes().IsEmpty())
                        return false;
                }
            }
            CrowdPoseBounds bounds;
            if (!MeasureCrowdPoseBounds(*source, Baked.BoneCount, bounds))
                return false;
            LocalSphere = bounds.RestSphere();
            CullSphere = bounds.PosedSphere(Baked.FrameCount, [this](u32 frame, u32 bone)
                                            { return Baked.Bone(frame, bone); });
            return true;
        }

        // The records a new batch may still take from the shared budget.
        static u32 NearPoseRoom()
        {
            const u64 budget = CrowdRenderer::GetNearPoseBudget();
            const u64 used = CrowdRenderer::GetNearPoseBytes();
            const u64 room = budget > used ? (budget - used) / sizeof(InstanceData) : 0;
            return static_cast<u32>(std::min<u64>(room, std::numeric_limits<u32>::max()));
        }

        // Once, and again after the budget was set: a part went without.
        static void ReportFullNearPoseBudget()
        {
            if (!s_NearPoseBudgetReported.exchange(true, std::memory_order_relaxed))
                OLO_CORE_INFO("[Crowd] the near guests' posed vertices fill their budget ({} of {} MiB): clips without room skin near guests from the bones",
                              CrowdRenderer::GetNearPoseBytes() >> 20u, CrowdRenderer::GetNearPoseBudget() >> 20u);
        }

        void UpdateRayProxies(View& view, const CrowdAnimationComponent& settings, bool loop, std::span<const InstanceData> members) const
        {
            const bool reset = Discontinuous || view.LastFrame + 1 != Serial;
            view.LastFrame = Serial;
            view.Rays.Update({ .Members = members, .ClipOfIndex = {}, .Sphere = LocalSphere, .Clock = Clock, .Loop = loop, .Reset = reset }, settings);
        }

        void Prepare(const AnimationStateComponent& animation, u32 memberCount)
        {
            const u64 serial = Renderer3D::GetPhysicalFrameSerial();
            if (Serial == serial)
                return;
            Discontinuous = Serial == std::numeric_limits<u64>::max() || serial != Serial + 1 || !Rig->HasBoneHistory();
            PreviousClock = Clock;
            Clock = animation.m_CurrentTime / Baked.Duration;
            if (!std::isfinite(Clock))
            {
                Clock = 0.0f;
                Discontinuous = true;
            }
            if (Discontinuous)
                PreviousClock = Clock;
            Serial = serial;
            MemberCount = memberCount;
            std::erase_if(Views, [](const auto& view)
                          { return !Renderer3D::IsViewAlive(RenderViewId{ view.first }); });
        }
    };

    CrowdRenderer::CrowdRenderer() = default;
    CrowdRenderer::~CrowdRenderer() = default;

    void CrowdRenderer::Remove(u64 owner)
    {
        m_Individual.Remove(owner);
        m_Owners.erase(owner);
        std::erase_if(m_Batches, [owner](const auto& entry)
                      { return entry.first.first == owner; });
        DropBody(owner);
    }

    void CrowdRenderer::DropBody(u64 owner)
    {
        if (const auto it = m_Bodies.find(owner); it != m_Bodies.end())
        {
            it->second->Release(m_Poses, m_Store);
            m_Bodies.erase(it);
        }
    }

    void CrowdRenderer::SetDrawPath(CrowdDrawPath path)
    {
        DrawPath() = path;
    }

    CrowdDrawPath CrowdRenderer::GetDrawPath()
    {
        return DrawPath();
    }

    CrowdRenderer::StoreStats CrowdRenderer::GetStoreStats() const
    {
        return { m_Store.GetStats(), m_Poses.Num(), m_TablesMissing };
    }

    u32 CrowdRenderer::PreloadShaders()
    {
        const auto ensure = [](Ref<ComputeShader>& kernel, const char* path) -> u32
        {
            if (!kernel || !kernel->IsValid())
                kernel = ComputeShader::Create(path);
            return kernel && kernel->IsValid() ? 1u : 0u;
        };
        const bool shipped = s_ShadowCullSourceOverride.empty();
        const u32 valid = ensure(s_CullKernels.Cull, "assets/shaders/compute/CrowdCull.comp") +
                          ensure(s_CullKernels.ShadowCull, shipped ? kShadowCullSource : s_ShadowCullSourceOverride.c_str()) +
                          ensure(s_CullKernels.BodyCull, "assets/shaders/compute/CrowdBodyCull.comp") +
                          ensure(s_CullKernels.BodyShadowCull, shipped ? kBodyShadowCullSource : s_ShadowCullSourceOverride.c_str());
        // All live: a later failure retries at once, not after an old backoff.
        if (valid == kKernelCount)
            s_NextKernelRetryFrame = 0;
        return valid;
    }

    void CrowdRenderer::ReleaseSharedShaders()
    {
        s_CullKernels = {};
        s_NextKernelRetryFrame = 0;
    }

    void CrowdRenderer::SetShadowCullSourceForTesting(std::string path)
    {
        s_ShadowCullSourceOverride = std::move(path);
    }

    u64 CrowdRenderer::GetBatchBuildCount()
    {
        return s_BatchBuilds.load(std::memory_order_relaxed);
    }

    void CrowdRenderer::SetNearPoseBudget(std::optional<u64> bytes)
    {
        s_NearPoseBudgetOverride = bytes;
        s_NearPoseBudgetReported.store(false, std::memory_order_relaxed);
    }

    u64 CrowdRenderer::GetNearPoseBudget()
    {
        if (s_NearPoseBudgetOverride)
            return *s_NearPoseBudgetOverride;
        if (const auto megabytes = Levers::CrowdNearPoseBudgetMb())
            return static_cast<u64>(*megabytes) * 1024ull * 1024ull;
        const auto& device = Renderer3D::GetMemoryAdmission().BudgetBytes;
        return device ? *device / kNearPoseBudgetShare : kNearPoseBudgetUnknownDevice;
    }

    u64 CrowdRenderer::GetNearPoseBytes()
    {
        return s_NearPoseBytes.load(std::memory_order_relaxed);
    }

    void CrowdRenderer::FinishView()
    {
        const auto serial = Renderer3D::GetPhysicalFrameSerial();
        m_Individual.FinishFrame(serial);
        std::erase_if(m_Owners, [serial](const auto& owner)
                      { return owner.second != serial; });
        // A clip batch lives as long as its owner, not only while its clip has
        // members: per-member clips (InstanceData::GetCrowdClipIndex) empty and
        // refill a clip's group all the time, and rebuilding a batch bakes the
        // clip, both coarse tiers and their shadow proxies again and compiles a
        // culling program per part. A batch skipped for a frame restarts its
        // history (Discontinuous) when it is used again.
        std::erase_if(m_Batches, [this](const auto& entry)
                      { return !entry.second || !m_Owners.contains(entry.first.first); });
        // A kept batch still drops the culling buffers of a view that stopped
        // drawing it (a closed viewport, a finished capture).
        constexpr u64 kViewRetainFrames = 600;
        const auto idle = [serial](const auto& view)
        { return view.second.LastFrame != std::numeric_limits<u64>::max() && view.second.LastFrame + kViewRetainFrames < serial; };
        for (auto& [key, batch] : m_Batches)
            std::erase_if(batch->Views, idle);

        // The same rules for the bodies of the pose store. Their clips go back to
        // the store, and the store goes with the last body.
        for (auto it = m_Bodies.begin(); it != m_Bodies.end();)
        {
            if (it->second && m_Owners.contains(it->first))
            {
                std::erase_if(it->second->Views(), idle);
                it->second->DropIdleRayProxies(serial, kViewRetainFrames);
                ++it;
                continue;
            }
            if (it->second)
                it->second->Release(m_Poses, m_Store);
            it = m_Bodies.erase(it);
        }
        if (m_Bodies.empty())
            m_Store.Clear();
    }

    CrowdVisibilityCounts CrowdRenderer::ReadVisibilityCounts() const
    {
        CrowdVisibilityCounts result;
        for (const auto& [owner, batch] : m_Batches)
        {
            const auto view = batch->Views.find(Renderer3D::GetActiveView().Value);
            if (view == batch->Views.end() || view->second.LastFrame != Renderer3D::GetPhysicalFrameSerial())
                continue;
            result.Members += batch->MemberCount;
            if (view->second.CountSource >= 0)
                for (u32 tier = 0; tier < result.Visible.size(); ++tier)
                {
                    u32 count = 0;
                    RenderCommand::ReadBufferSubData(view->second.Cullers[view->second.CountSource]->Indirect(tier), sizeof(u32), sizeof(count), &count);
                    result.Visible[tier] += count;
                }
        }
        for (const auto& [owner, body] : m_Bodies)
        {
            const auto view = body->Views().find(Renderer3D::GetActiveView().Value);
            if (view == body->Views().end() || view->second.LastFrame != Renderer3D::GetPhysicalFrameSerial())
                continue;
            result.Members += body->MemberCount;
            if (!view->second.Drew)
                continue;
            for (u32 tier = 0; tier < result.Visible.size(); ++tier)
            {
                // Every part's command carries the same count.
                u32 count = 0;
                RenderCommand::ReadBufferSubData(view->second.Cull->Indirect(), CrowdBodyCull::ArgsOffsetBytes(0u, tier) + sizeof(u32), sizeof(count), &count);
                result.Visible[tier] += count;
            }
        }
        return result;
    }

    bool CrowdRenderer::Submit(u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                               const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                               std::span<const InstanceData> placements, sizet inlineCount,
                               const CrowdDrawState& materials, bool castShadows)
    {
        const auto submission = ScopedHeadlessProfiler::Zone("Crowd::Submit");
        if (!source || !rig)
            return false;
        if (placements.empty())
            return true;
        const u64 resetFrame = Renderer3D::GetLastPoseHistoryResetFrame();
        if (m_LastPoseHistoryResetFrame != resetFrame)
        {
            m_LastPoseHistoryResetFrame = resetFrame;
            // The world already shifted the GPU Scene rows on a rebase,
            // or forgot them on a reset. Retain the owner stamps so a
            // rebase does not look like the arrival of a new population.
            m_Individual = CrowdIndividual{};
            // A reset invalidates previous poses and per-view LOD history. The
            // baked palettes, meshes and allocated culling buffers are still valid.
            for (auto& entry : m_Batches)
                if (entry.second)
                    entry.second->Serial = std::numeric_limits<u64>::max();
            for (auto& entry : m_Bodies)
                if (entry.second)
                    entry.second->EndHistory();
        }
        if (const CrowdDrawPath path = GetDrawPath(); m_Path != path)
        {
            // Nothing one path cached serves another.
            m_Batches.clear();
            for (auto& entry : m_Bodies)
                entry.second->Release(m_Poses, m_Store);
            m_Bodies.clear();
            m_Path = path;
        }
        const auto [it, fresh] = m_Owners.insert_or_assign(owner, Renderer3D::GetPhysicalFrameSerial());
        // A foreign scene in a later view cannot mutate this world's GPU
        // Scene. Draw its placements stationary without retaining history.
        GPUSceneCrowdRange transient;
        const auto committed = Renderer3D::CommitCrowdRaster(owner, placements, inlineCount, pickingID, fresh);
        placements = committed.empty() ? transient.Commit(it->second, placements, inlineCount,
                                                          InstancedMeshComponent::AssetStableIDNamespace, pickingID)
                                       : committed;
        RendererProfiler::GetInstance().RecordCrowdMembers(static_cast<u32>(placements.size()));
        // Morph evaluation rewrites the active mesh's rest vertices, which
        // neither path's tiers can follow: SubmitGroup draws those one by one.
        const bool morphs = source->HasMorphTargets() || source->IsMorphWritten() || materials.MorphStateHash.has_value();
        if (m_Path == CrowdDrawPath::PoseStore && !morphs)
        {
            SubmitBody(owner, pickingID, source, rig, animation, settings, placements, materials, castShadows);
            return true;
        }
        if (std::ranges::none_of(placements, [](const InstanceData& m)
                                 { return m.GetCrowdClipIndex() >= 0; }))
            return SubmitGroup(owner, -1, pickingID, source, rig, animation, settings, placements, materials, castShadows);

        // Members keep the same canonical (owner, StableID) when changing clips.
        // An override samples its chosen clip at the owner's normalised playback
        // phase; its independent offset remains in Custom. Batches with distinct
        // native playback rates use separate clock owners.
        std::map<i32, TArray<InstanceData>> groups;
        for (sizet i = 0; i < placements.size(); ++i)
            groups[PlayedClipIndex(animation, placements[i])].Add(placements[i]);
        for (auto& [index, group] : groups)
        {
            const AnimationStateComponent state = StateForClip(animation, index);
            const auto count = static_cast<sizet>(group.Num());
            SubmitGroup(owner, index, pickingID, source, rig, state, settings, { group.GetData(), count }, materials, castShadows);
        }
        return true;
    }

    bool CrowdRenderer::SubmitGroup(u64 owner, i32 clipIndex, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                                    const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                                    std::span<const InstanceData> placements,
                                    const CrowdDrawState& materials, bool castShadows)
    {
        const u8 shadowCascadeMask = ShadowCascadeMask(settings);
        const bool effectiveCastShadows = castShadows && shadowCascadeMask != 0u;
        // Morph evaluation rewrites the active mesh's rest vertex stream. The
        // immutable tier meshes, caster proxies and clip bounds cannot follow it.
        if (source->HasMorphTargets() || source->IsMorphWritten() || materials.MorphStateHash.has_value() || !animation.m_CurrentClip || animation.m_Blending || animation.m_RootMotion)
        {
            SubmitIndividual(m_Individual, owner, pickingID, source, rig, animation, placements, materials, effectiveCastShadows, shadowCascadeMask);
            return true;
        }
        auto& cache = m_Batches[{ owner, clipIndex }];
        if (!cache || cache->Tiers[0].Source != source || cache->Rig != rig || cache->Clip != animation.m_CurrentClip)
        {
            Batch::CoarseGeometry sameBody;
            for (const auto& [key, other] : m_Batches)
                if (key.first == owner && other && other->Tiers[0].Source == source)
                    sameBody = { other->Tiers[1].Source, other->Tiers[2].Source };
            // The replaced batch goes first: its near poses would count against
            // its successor's, and for good if the successor cannot be made.
            cache.reset();
            auto candidate = std::make_unique<Batch>();
            if (!candidate->Init(source, rig, animation.m_CurrentClip, sameBody, m_Path != CrowdDrawPath::ClipBatchesNearBones))
            {
                SubmitIndividual(m_Individual, owner, pickingID, source, rig, animation, placements, materials, effectiveCastShadows, shadowCascadeMask);
                return true;
            }
            s_BatchBuilds.fetch_add(1, std::memory_order_relaxed);
            cache = std::move(candidate);
        }
        Batch& batch = *cache;
        batch.Prepare(animation, static_cast<u32>(placements.size()));
        auto& view = batch.Views[Renderer3D::GetActiveView().Value];
        auto& cullers = view.Cullers;
        const auto parts = static_cast<u32>(source->GetSubmeshes().Num());
        cullers.SetNum(parts, EAllowShrinking::No);
        batch.UpdateRayProxies(view, settings, animation.m_Loop, placements);
        view.CountSource = -1;
        u32 packets = 0;
        TArray<CrowdShadowCaster::Part> shadowParts;
        // One culling program for the whole renderer: a culler per part, clip
        // and view each compiled its own (270 at once for three skier bodies).
        // A kernel created again reaches every culler and caster below.
        RetryInvalidKernels();
        for (u32 part = 0; part < parts; ++part)
        {
            const auto [material, key, visibilityMask] = ExtractCrowdMaterial(owner, source, part, materials);
            std::array<CrowdDrawRange, 3> ranges;
            for (u32 tier = 0; tier < ranges.size(); ++tier)
            {
                const auto& mesh = batch.Tiers[tier].Meshes[part];
                ranges[tier] = { mesh->GetIndexCount(), mesh->GetBaseIndex() };
            }
            if (!cullers[part])
                cullers[part] = Ref<CrowdCull>::Create(s_CullKernels.Cull);
            else if (s_CullKernels.Cull)
                cullers[part]->SetShader(s_CullKernels.Cull);
            auto& cull = *cullers[part];
            const auto members = placements;
            const bool sortable = IsSortable(material);
            const std::array<Ref<Mesh>, 3> meshes{ batch.Tiers[0].Meshes[part], batch.Tiers[1].Meshes[part], batch.Tiers[2].Meshes[part] };
            const bool batched = sortable && cull.Dispatch(members, batch.Baked, batch.Clock, batch.PreviousClock, animation.m_Loop, batch.Discontinuous, settings, batch.LocalSphere, batch.CullSphere, ranges, std::span(batch.VertexFrames.GetData() + part * 3, 3u)) &&
                                 Renderer3D::SubmitCrowdTiers(meshes, material, static_cast<u32>(members.size()), cull.Draws());
            if (batched && view.CountSource < 0)
                view.CountSource = static_cast<i32>(part);
            if (!batched)
            {
                for (const auto& member : members)
                    m_Individual.SubmitPart(owner, pickingID, meshes[0], rig, animation, member, material, effectiveCastShadows, key, visibilityMask,
                                            0, shadowCascadeMask);
                continue;
            }
            packets += 3u;

            const auto extraction = ScopedHeadlessProfiler::Zone("Crowd::ExtractAndRegisterCasters");
            // The guests' shadows come from this part's camera cull, culled per
            // shadow view on the GPU (#2085): mid geometry for near and mid
            // guests, far geometry for far ones, as the cohort proxies cast.
            if (effectiveCastShadows && material.GetAlphaMode() == AlphaMode::Opaque && !material.GetFlag(MaterialFlag::DisableShadowCasting))
                shadowParts.Add({ cullers[part], { batch.Tiers[1].Meshes[part], batch.Tiers[2].Meshes[part] }, material.GetFlag(MaterialFlag::TwoSided) });

            Renderer3D::ExtractGPUSceneCrowdPart(owner, part, key, visibilityMask, members,
                                                 view.Rays.ProxyIndices(), batch.Proxies);
        }
        if (!shadowParts.IsEmpty())
        {
            // The guests' one shadow caster: before #2085, a CPU caster per guest and
            // part, registered inside ExtractAndRegisterCasters.
            const auto registration = ScopedHeadlessProfiler::Zone("Crowd::RegisterShadowCaster");
            // Casters outside the camera frustum still cast: the shadow cull
            // tests every member against each light view. The bound is the
            // union of the members' posed envelopes.
            const auto& source = *shadowParts[0].Cull;
            BoundingBox bounds{ glm::vec3(std::numeric_limits<f32>::max()), glm::vec3(std::numeric_limits<f32>::lowest()) };
            for (const auto& member : placements)
                bounds = bounds.Union(CrowdShadowMemberBounds(member.Transform, batch.CullSphere));
            if (!view.Shadow)
                view.Shadow = Ref<CrowdShadowCaster>::Create(s_CullKernels.ShadowCull);
            else if (s_CullKernels.ShadowCull)
                view.Shadow->SetShader(s_CullKernels.ShadowCull);
            CrowdShadowCaster::Members members;
            members.Records = source.Members();
            members.Tiers = source.Tiers();
            members.Count = static_cast<u32>(placements.size());
            members.FrameCount = batch.Baked.FrameCount;
            members.BoneCount = batch.Baked.BoneCount;
            members.Clock = batch.Clock;
            members.Loop = animation.m_Loop;
            members.Sphere = batch.CullSphere;
            view.Shadow->Set(members, std::move(shadowParts));
            const u64 shadowKey = (owner * 0x9E3779B97F4A7C15ull) ^ static_cast<u64>(static_cast<u32>(clipIndex));
            Renderer3D::AddCrowdShadowCaster(view.Shadow, FiniteOrNoBounds(bounds), shadowKey, shadowCascadeMask);
        }
        RendererProfiler::GetInstance().RecordAnimatedSubmission(packets, 0.0);
        return true;
    }

    void CrowdRenderer::SubmitBody(u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                                   const AnimationStateComponent& animation, const CrowdAnimationComponent& settings,
                                   std::span<const InstanceData> placements, const CrowdDrawState& materials, bool castShadows)
    {
        const u8 shadowCascadeMask = ShadowCascadeMask(settings);
        const bool shadows = castShadows && shadowCascadeMask != 0u;
        const u64 frame = Renderer3D::GetPhysicalFrameSerial();
        m_Store.BeginFrame(frame);
        if (m_TablesMissingFrame != frame)
        {
            m_TablesMissingFrame = frame;
            m_TablesMissing = 0;
        }

        auto& slot = m_Bodies[owner];
        if (slot && !slot->IsFor(source, rig))
        {
            slot->Release(m_Poses, m_Store);
            slot.reset();
        }
        if (!slot)
        {
            slot = std::make_unique<CrowdBody>();
            if (!slot->Init(source, rig))
            {
                // Kept out of the map: an owner whose mesh cannot be posed is
                // asked again next frame, like a clip batch was.
                m_Bodies.erase(owner);
                SubmitClipsIndividually(owner, pickingID, source, rig, animation, placements, materials, shadows, shadowCascadeMask);
                return;
            }
        }
        CrowdBody& body = *slot;
        body.BeginFrame(animation);

        // Which clip each member index plays, resolved once per index. The walk
        // is the only per-member CPU work of a frame without shadows and rays.
        constexpr u32 kUnseen = std::numeric_limits<u32>::max();
        constexpr u32 kIndividual = kUnseen - 1u;
        m_ClipOfIndex.Init(kUnseen, static_cast<i32>(animation.m_AvailableClips.size()) + 1);
        const auto clipSlot = [this](const InstanceData& member)
        { return static_cast<i32>(member.CrowdPose.w < static_cast<u32>(m_ClipOfIndex.Num()) ? member.CrowdPose.w : 0u); };
        const auto resolve = [&](i32 index) -> u32
        {
            const bool own = index == 0 || !animation.m_AvailableClips[static_cast<sizet>(index - 1)];
            const auto& clip = own ? animation.m_CurrentClip : animation.m_AvailableClips[static_cast<sizet>(index - 1)];
            // Clips in a cross-fade and root motion have no single stored pose.
            if (!clip || animation.m_RootMotion || (own && animation.m_Blending))
                return kIndividual;
            bool fresh = false;
            const i32 use = body.UseClip(clip, m_Poses, m_Store, fresh);
            s_BatchBuilds.fetch_add(fresh ? 1u : 0u, std::memory_order_relaxed);
            return use >= 0 ? static_cast<u32>(use) : kIndividual;
        };
        sizet individuals = 0;
        for (const InstanceData& member : placements)
        {
            u32& clip = m_ClipOfIndex[clipSlot(member)];
            if (clip == kUnseen)
                clip = resolve(clipSlot(member));
            individuals += clip == kIndividual ? 1u : 0u;
        }
        TArray<InstanceData> batched;
        std::span<const InstanceData> members = placements;
        if (individuals != 0u)
        {
            TArray<InstanceData> apart;
            apart.Reserve(static_cast<i32>(individuals));
            batched.Reserve(static_cast<i32>(placements.size() - individuals));
            for (const InstanceData& member : placements)
                (m_ClipOfIndex[clipSlot(member)] == kIndividual ? apart : batched).Add(member);
            SubmitClipsIndividually(owner, pickingID, source, rig, animation, { apart.GetData(), static_cast<sizet>(apart.Num()) }, materials, shadows, shadowCascadeMask);
            members = { batched.GetData(), static_cast<sizet>(batched.Num()) };
        }
        body.MemberCount = static_cast<u32>(members.size());
        if (members.empty())
            return;
        for (u32& clip : m_ClipOfIndex)
            if (clip >= kIndividual)
                clip = 0u; // no member of the batch names it
        const std::span<const u32> clipOfIndex{ m_ClipOfIndex.GetData(), static_cast<sizet>(m_ClipOfIndex.Num()) };

        const auto need = body.PrepareClips(m_Poses, m_Store, m_ClipScratch);
        m_TablesMissing += need.Missing;
        if (need.Full && !m_WarnedFullTables)
        {
            m_WarnedFullTables = true;
            OLO_CORE_WARN("CrowdRenderer: the posed vertex tables are all in use and have no room to grow (at most {} MiB, and {} MiB for the whole store while it grows), "
                          "so further clips skin their mid and far members from the bones",
                          CrowdStoreBuffer::kTableLimitBytes >> 20u, CrowdStoreBuffer::kResidentLimitBytes >> 20u);
        }

        auto& view = body.ViewFor(Renderer3D::GetActiveView().Value);
        const bool resetRays = body.IsDiscontinuous() || view.LastFrame + 1u != frame;
        view.LastFrame = frame;
        view.Rays.Update({ .Members = members, .ClipOfIndex = clipOfIndex, .Sphere = body.RestSphere(), .Clock = body.Clock(), .Loop = animation.m_Loop, .Reset = resetRays }, settings);
        const auto rayProxies = body.RayProxies();
        RetryInvalidKernels();
        if (!view.Cull)
            view.Cull = Ref<CrowdBodyCull>::Create(s_CullKernels.BodyCull);
        else if (s_CullKernels.BodyCull)
            view.Cull->SetShader(s_CullKernels.BodyCull);

        // The parts the cull compacts for, then one dispatch for all of them.
        struct Part
        {
            const Material* Surface = nullptr;
            GPUSceneMaterialKey Key;
            u32 VisibilityMask = 0;
            i32 Command = -1; // its place among the culled parts, or drawn one by one
        };
        const u32 partCount = static_cast<u32>(source->GetSubmeshes().Num());
        TArray<Part> parts;
        parts.Reserve(static_cast<i32>(partCount));
        TArray<std::array<CrowdDrawRange, 3>> ranges;
        for (u32 part = 0; part < partCount; ++part)
        {
            const auto [material, key, visibilityMask] = ExtractCrowdMaterial(owner, source, part, materials);
            const bool sortable = IsSortable(material);
            parts.Add({ &material, key, visibilityMask, sortable ? ranges.Num() : -1 });
            if (!sortable)
                continue;
            auto& range = ranges.Emplace_GetRef();
            for (u32 tier = 0; tier < range.size(); ++tier)
            {
                const auto& mesh = body.Tier(tier).Meshes[static_cast<i32>(part)];
                range[tier] = { mesh->GetIndexCount(), mesh->GetBaseIndex() };
            }
        }
        const CrowdBodyCull::Input input{
            .Members = members,
            .Clips = { m_ClipScratch.GetData(), static_cast<sizet>(m_ClipScratch.Num()) },
            .ClipOfIndex = clipOfIndex,
            .BoneCount = body.BoneCount(),
            .Now = body.Clock(),
            .Previous = body.PreviousClock(),
            .Loop = animation.m_Loop,
            .ResetHistory = body.IsDiscontinuous(),
            .VisualSphere = body.RestSphere(),
            .Parts = { ranges.GetData(), static_cast<sizet>(ranges.Num()) },
        };
        const bool culled = !ranges.IsEmpty() && view.Cull->Dispatch(input, settings, m_Store);
        view.Drew = false;

        u32 packets = 0;
        TArray<CrowdShadowCaster::Part> shadowParts;
        std::unordered_map<i32, AnimationStateComponent> states; // for parts drawn one by one
        for (u32 index = 0; index < partCount; ++index)
        {
            const Part& part = parts[static_cast<i32>(index)];
            const std::array<Ref<Mesh>, 3> meshes{ body.Tier(0).Meshes[static_cast<i32>(index)], body.Tier(1).Meshes[static_cast<i32>(index)], body.Tier(2).Meshes[static_cast<i32>(index)] };
            if (!culled || part.Command < 0 ||
                !Renderer3D::SubmitCrowdTiers(meshes, *part.Surface, static_cast<u32>(members.size()), view.Cull->Draws(static_cast<u32>(part.Command))))
            {
                for (const InstanceData& member : members)
                {
                    const i32 clip = PlayedClipIndex(animation, member);
                    auto state = states.find(clip);
                    if (state == states.end())
                        state = states.emplace(clip, StateForClip(animation, clip)).first;
                    m_Individual.SubmitPart(owner, pickingID, meshes[0], rig, state->second, member, *part.Surface, shadows, part.Key, part.VisibilityMask,
                                            0, shadowCascadeMask);
                }
                continue;
            }
            view.Drew = true;
            packets += 3u;

            const auto extraction = ScopedHeadlessProfiler::Zone("Crowd::ExtractAndRegisterCasters");
            // As for a clip batch: mid geometry for near and mid guests, far
            // geometry for far ones, culled per shadow view on the GPU (#2085).
            if (shadows && part.Surface->GetAlphaMode() == AlphaMode::Opaque && !part.Surface->GetFlag(MaterialFlag::DisableShadowCasting))
                shadowParts.Add({ nullptr, { meshes[1], meshes[2] }, part.Surface->GetFlag(MaterialFlag::TwoSided) });
            Renderer3D::ExtractGPUSceneCrowdPart(owner, index, part.Key, part.VisibilityMask, members, view.Rays.ProxyIndices(), rayProxies);
        }
        if (!shadowParts.IsEmpty())
        {
            const auto registration = ScopedHeadlessProfiler::Zone("Crowd::RegisterShadowCaster");
            // Casters outside the camera frustum still cast. The bound is the
            // union of the members' posed envelopes, each in its own clip.
            BoundingBox bounds{ glm::vec3(std::numeric_limits<f32>::max()), glm::vec3(std::numeric_limits<f32>::lowest()) };
            for (const InstanceData& member : members)
                bounds = bounds.Union(CrowdShadowMemberBounds(member.Transform, m_ClipScratch[static_cast<i32>(m_ClipOfIndex[clipSlot(member)])].Sphere));
            if (!view.Shadow)
                view.Shadow = Ref<CrowdShadowCaster>::Create(s_CullKernels.BodyShadowCull);
            else if (s_CullKernels.BodyShadowCull)
                view.Shadow->SetShader(s_CullKernels.BodyShadowCull);
            CrowdShadowCaster::Members casters;
            casters.Records = view.Cull->Members();
            casters.Tiers = view.Cull->History();
            casters.Count = static_cast<u32>(members.size());
            casters.BoneCount = body.BoneCount();
            casters.Clock = body.Clock();
            casters.Loop = animation.m_Loop;
            casters.Store = view.Cull->Store();
            casters.Clips = view.Cull->ClipTable();
            casters.ClipLookup = view.Cull->ClipLookup();
            view.Shadow->Set(casters, std::move(shadowParts));
            Renderer3D::AddCrowdShadowCaster(view.Shadow, FiniteOrNoBounds(bounds), owner * 0x9E3779B97F4A7C15ull, shadowCascadeMask);
        }
        RendererProfiler::GetInstance().RecordAnimatedSubmission(packets, 0.0);
    }

    void CrowdRenderer::SubmitClipsIndividually(u64 owner, i32 pickingID, const Ref<MeshSource>& source, const Ref<Skeleton>& rig,
                                                const AnimationStateComponent& animation, std::span<const InstanceData> members,
                                                const CrowdDrawState& materials, bool shadows, u8 shadowCascadeMask)
    {
        std::map<i32, TArray<InstanceData>> groups;
        for (const InstanceData& member : members)
            groups[PlayedClipIndex(animation, member)].Add(member);
        for (const auto& [index, group] : groups)
            SubmitIndividual(m_Individual, owner, pickingID, source, rig, StateForClip(animation, index), { group.GetData(), static_cast<sizet>(group.Num()) },
                             materials, shadows, shadowCascadeMask);
    }
} // namespace OloEngine
