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
            Ref<ComputeShader> Cull;       // CrowdCull: the camera's members and tiers
            Ref<ComputeShader> ShadowCull; // CrowdShadowCaster: the members per shadow view
        };
        SharedCullKernels s_CullKernels;
        // The physical frame from which an invalid shared kernel may be created
        // again (CrowdRenderer::kKernelRetryFrames); 0 is at once.
        u64 s_NextKernelRetryFrame = 0;
        constexpr const char* kShadowCullSource = "assets/shaders/compute/CrowdShadowCull.comp";
        std::string s_ShadowCullSourceOverride; // tests only

        [[nodiscard]] bool IsLive(const Ref<ComputeShader>& kernel)
        {
            return kernel && kernel->IsValid();
        }

        // A kernel that failed is asked for again, at a bounded rate: its
        // source may come back (a fixed shader, a finished copy), and a
        // compile per frame of a broken one would stall every frame.
        void RetryInvalidKernels()
        {
            if (IsLive(s_CullKernels.Cull) && IsLive(s_CullKernels.ShadowCull))
                return;
            const u64 frame = Renderer3D::GetPhysicalFrameSerial();
            if (frame < s_NextKernelRetryFrame)
                return;
            if (CrowdRenderer::PreloadShaders() < CrowdRenderer::kKernelCount)
                s_NextKernelRetryFrame = frame + CrowdRenderer::kKernelRetryFrames;
        }

        constexpr u32 kShadowPhases = CrowdCoarseIntervals;
        struct Surface
        {
            Ref<MeshSource> Source;
            TArray<Ref<Mesh>> Meshes;

            bool Set(Ref<MeshSource> source)
            {
                if (!source || source->GetSubmeshes().IsEmpty())
                    return false;
                Source = std::move(source);
                for (i32 i = 0; i < Source->GetSubmeshes().Num(); ++i)
                    Meshes.Add(Ref<Mesh>::Create(Source, static_cast<u32>(i)));
                return true;
            }
        };

        f32 ClipPhase(f32 cycles, bool loop)
        {
            if (!std::isfinite(cycles))
                return 0.0f;
            return loop ? cycles - std::floor(cycles) : std::clamp(cycles, 0.0f, 1.0f);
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
        std::array<Surface, 3> Tiers;
        TArray<CrowdVertexFrames> VertexFrames; // three consecutive tier tables per submesh
        std::array<Ref<MeshSource>, CrowdProxyCount> Proxies;
        struct Caster
        {
            u64 ID = 0;
            CrowdLod Tier = CrowdLod::Unseen;
        };
        struct View
        {
            i32 CountSource = -1;
            TArray<Ref<CrowdCull>> Cullers;
            TArray<Caster> Casters;
            TArray<u32> ProxyIndices;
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
        bool Init(const Ref<MeshSource>& source, const Ref<Skeleton>& rig, const Ref<AnimationClip>& clip, const CoarseGeometry& sameBody)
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
            return CalculateClipBounds(*source);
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

        bool CalculateClipBounds(const MeshSource& source)
        {
            // Compute the visual diameter from actual vertices. MeshSource's
            // general-purpose skinned bound includes a large culling margin.
            const auto& verts = source.GetVertices();
            if (verts.IsEmpty())
                return false;
            glm::vec3 lo = verts[0].Position, hi = lo;
            for (const auto& vertex : verts)
            {
                lo = glm::min(lo, vertex.Position);
                hi = glm::max(hi, vertex.Position);
            }
            LocalSphere = glm::vec4(0.5f * (lo + hi), 0.5f * glm::length(hi - lo));
            // Weighted skinning lies inside the union's convex hull. Bound
            // each bone's influencing vertices once, then transform its box
            // at every sampled pose. Linear interpolation stays inside this
            // bound even when a limb swings outside the rest mesh.
            TArray<BoundingBox> boxes;
            boxes.Init(BoundingBox(glm::vec3(std::numeric_limits<f32>::max()), glm::vec3(std::numeric_limits<f32>::lowest())), Baked.BoneCount);
            const auto& influences = source.GetBoneInfluences();
            if (influences.Num() != verts.Num())
                return false;
            for (i32 i = 0; i < verts.Num(); ++i)
                for (u32 lane = 0; lane < 4; ++lane)
                {
                    const u32 bone = influences[i].m_BoneIDs[lane];
                    if (bone < static_cast<u32>(boxes.Num()) && influences[i].m_Weights[lane] > 0.0f)
                    {
                        boxes[bone].Min = glm::min(boxes[bone].Min, verts[i].Position);
                        boxes[bone].Max = glm::max(boxes[bone].Max, verts[i].Position);
                    }
                }
            for (u32 bone = 0; bone < Baked.BoneCount; ++bone)
            {
                const auto& box = boxes[bone];
                if (box.Min.x > box.Max.x)
                    continue;
                for (u32 frame = 0; frame < Baked.FrameCount; ++frame)
                    for (u32 corner = 0; corner < 8; ++corner)
                    {
                        const glm::vec3 v{ corner & 1u ? box.Max.x : box.Min.x,
                                           corner & 2u ? box.Max.y : box.Min.y,
                                           corner & 4u ? box.Max.z : box.Min.z };
                        const glm::vec3 posed = Baked.Bone(frame, bone) * glm::vec4(v, 1.0f);
                        lo = glm::min(lo, posed);
                        hi = glm::max(hi, posed);
                    }
            }
            CullSphere = glm::vec4(0.5f * (lo + hi), 0.5f * glm::length(hi - lo));
            return true;
        }

        // Which rigid proxy stands in for each member when a ray hits it: a tier,
        // with hysteresis, and a pose. Nothing else reads it since the shadow
        // maps cull on the GPU (#2085), so a frame nobody traces skips the walk
        // (#2167). The tiers go with it: they are "last frame's", and a later
        // consumer starts from the thresholds like a new view.
        void UpdateRayProxies(View& view, const CrowdAnimationComponent& settings, bool loop, std::span<const InstanceData> members) const
        {
            const auto& lodView = Renderer3D::GetLODViewParams();
            const auto& projection = Renderer3D::GetCullProjectionMatrix();
            const bool ortho = std::abs(projection[3][3] - 1.0f) < 1.0e-5f;
            const f32 pixelScale = lodView.ScreenHeight * std::abs(projection[1][1]);
            const bool reset = Discontinuous || view.LastFrame + 1 != Serial;
            view.LastFrame = Serial;
            if (!Renderer3D::WantsRayTracingRecords())
            {
                view.Casters.Reset();
                view.ProxyIndices.Reset();
                return;
            }
            std::unordered_map<u64, CrowdLod> previousTiers;
            const bool orderChanged = !reset && (view.Casters.Num() != static_cast<i32>(members.size()) ||
                                                 !std::equal(view.Casters.begin(), view.Casters.end(), members.begin(),
                                                             [](const Caster& caster, const InstanceData& member)
                                                             { return caster.ID == member.StableID; }));
            if (orderChanged)
                for (const auto& caster : view.Casters)
                    previousTiers.emplace(caster.ID, caster.Tier);
            view.ProxyIndices.SetNum(static_cast<i32>(members.size()), EAllowShrinking::No);
            view.Casters.SetNum(static_cast<i32>(members.size()), EAllowShrinking::No);
            for (i32 i = 0; i < static_cast<i32>(members.size()); ++i)
            {
                const auto& member = members[i];
                auto& caster = view.Casters[i];
                auto lastTier = !reset && caster.ID == member.StableID ? caster.Tier : CrowdLod::Unseen;
                if (orderChanged)
                {
                    const auto prior = previousTiers.find(member.StableID);
                    lastTier = prior == previousTiers.end() ? CrowdLod::Unseen : prior->second;
                }
                const glm::vec3 center = member.Transform * glm::vec4(glm::vec3(LocalSphere), 1.0f);
                const f32 scale = std::max({ glm::length(glm::vec3(member.Transform[0])), glm::length(glm::vec3(member.Transform[1])), glm::length(glm::vec3(member.Transform[2])) });
                const f32 distance = ortho ? 1.0f : std::max(glm::length(center - lodView.ViewPosition), 0.001f);
                const f32 pixels = LocalSphere.w * scale * pixelScale / distance;
                const f32 offset = std::isfinite(member.Custom) ? member.Custom : 0.0f;
                const f32 phase = ClipPhase(Clock + offset, loop);
                caster.ID = member.StableID;
                caster.Tier = SelectCrowdLod(pixels, lastTier, settings.m_NearPixels, settings.m_FarPixels, settings.m_Hysteresis);
                const u32 cohort = std::min(static_cast<u32>(phase * kShadowPhases), kShadowPhases);
                view.ProxyIndices[i] = (caster.Tier == CrowdLod::Far ? kShadowPhases + 1u : 0u) + cohort;
            }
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
    }

    u32 CrowdRenderer::PreloadShaders()
    {
        const auto ensure = [](Ref<ComputeShader>& kernel, const char* path) -> u32
        {
            if (!kernel || !kernel->IsValid())
                kernel = ComputeShader::Create(path);
            return kernel && kernel->IsValid() ? 1u : 0u;
        };
        const char* shadowCull = s_ShadowCullSourceOverride.empty() ? kShadowCullSource : s_ShadowCullSourceOverride.c_str();
        const u32 valid = ensure(s_CullKernels.Cull, "assets/shaders/compute/CrowdCull.comp") +
                          ensure(s_CullKernels.ShadowCull, shadowCull);
        // Both live: a later failure retries at once, not after an old backoff.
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
        for (auto& [key, batch] : m_Batches)
            std::erase_if(batch->Views, [serial](const auto& view)
                          { return view.second.LastFrame != std::numeric_limits<u64>::max() && view.second.LastFrame + kViewRetainFrames < serial; });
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
        if (std::ranges::none_of(placements, [](const InstanceData& m)
                                 { return m.GetCrowdClipIndex() >= 0; }))
            return SubmitGroup(owner, -1, pickingID, source, rig, animation, settings, placements, materials, castShadows);

        // Members keep the same canonical (owner, StableID) when changing clips.
        // An override samples its chosen clip at the owner's normalised playback
        // phase; its independent offset remains in Custom. Batches with distinct
        // native playback rates use separate clock owners.
        std::map<i32, TArray<InstanceData>> groups;
        for (sizet i = 0; i < placements.size(); ++i)
        {
            const auto& member = placements[i];
            const i32 clip = member.GetCrowdClipIndex();
            const bool valid = clip >= 0 && static_cast<sizet>(clip) < animation.m_AvailableClips.size() && animation.m_AvailableClips[clip];
            groups[valid ? clip : -1].Add(member);
        }
        for (auto& [index, group] : groups)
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
        // Clamped, not masked: the generated C# setter stores any value, and
        // YAML, save-games, Lua and the MCP field range all clamp to 0..15, so
        // 16 means every cascade there; masking would read it as 0, no shadow.
        const u8 shadowCascadeMask = static_cast<u8>(std::min(settings.m_ShadowCascadeMask, 0xFu));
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
            if (!candidate->Init(source, rig, animation.m_CurrentClip, sameBody))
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
            const bool sortable = !material.GetFlag(MaterialFlag::Blend) && material.GetAlphaMode() != AlphaMode::Blend &&
                                  material.GetTransmissionFactor() <= 0.0f && !material.GetShader();
            const std::array<Ref<Mesh>, 3> meshes{ batch.Tiers[0].Meshes[part], batch.Tiers[1].Meshes[part], batch.Tiers[2].Meshes[part] };
            const bool batched = sortable && cull.Dispatch(members, batch.Baked, batch.Clock, batch.PreviousClock, animation.m_Loop, batch.Discontinuous, settings, batch.LocalSphere, batch.CullSphere, ranges, std::span(batch.VertexFrames.GetData() + part * 3, 3u)) &&
                                 Renderer3D::SubmitCrowdTiers(meshes, material, static_cast<u32>(members.size()), cull);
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
                                                 { view.ProxyIndices.GetData(), static_cast<sizet>(view.ProxyIndices.Num()) }, batch.Proxies);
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
            const bool finite = std::isfinite(bounds.Min.x) && std::isfinite(bounds.Max.x) && std::isfinite(bounds.Min.y) &&
                                std::isfinite(bounds.Max.y) && std::isfinite(bounds.Min.z) && std::isfinite(bounds.Max.z);
            const u64 shadowKey = (owner * 0x9E3779B97F4A7C15ull) ^ static_cast<u64>(static_cast<u32>(clipIndex));
            Renderer3D::AddCrowdShadowCaster(view.Shadow, finite ? bounds : NoBounds, shadowKey, shadowCascadeMask);
        }
        RendererProfiler::GetInstance().RecordAnimatedSubmission(packets, 0.0);
        return true;
    }
} // namespace OloEngine
