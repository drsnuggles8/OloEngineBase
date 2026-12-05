#include "OloEnginePCH.h"
#include "SceneStreamer.h"
#include "StreamingRegionSerializer.h"
#include "StreamingVolumeComponent.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Audio/AudioTransform.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Templates/UnrealTemplate.h"
#include "OloEngine/Threading/UniqueLock.h"

// Box2D
#include <box2d/box2d.h>

#include <algorithm>
#include <filesystem>

namespace OloEngine
{
    // The only writer of StreamingRegion::m_State. A profiler section spans each
    // Loading and Unloading phase, so a region's whole trip from request to
    // instantiation (or cancellation) shows as one span on the timeline.
    static void SetRegionState(StreamingRegion& region, StreamingRegion::State next)
    {
        using enum StreamingRegion::State;
        if (region.m_State == next)
        {
            return;
        }
        OLO_PROFILE_SECTION_LEAVE(region.m_ProfileSection);
        region.m_ProfileSection = 0;
        if (next == Loading)
        {
            region.m_ProfileSection = OLO_PROFILE_SECTION_ENTER(EProfileSection::Streaming, "Stream in %s", region.m_Name.ToStdString().c_str());
        }
        else if (next == Unloading)
        {
            region.m_ProfileSection = OLO_PROFILE_SECTION_ENTER(EProfileSection::Streaming, "Stream out %s", region.m_Name.ToStdString().c_str());
        }
        region.m_State = next;
    }

    const char* ToString(StreamingRegion::State state) noexcept
    {
        switch (state)
        {
            case StreamingRegion::State::Unloaded:
                return "Unloaded";
            case StreamingRegion::State::Loading:
                return "Loading";
            case StreamingRegion::State::Ready:
                return "Ready";
            case StreamingRegion::State::Unloading:
                return "Unloading";
        }
        return "Unknown";
    }

    const char* ToString(EStreamingAdmissionStatus status) noexcept
    {
        switch (status)
        {
            case EStreamingAdmissionStatus::None:
                return "None";
            case EStreamingAdmissionStatus::Deferred:
                return "Deferred";
            case EStreamingAdmissionStatus::Rejected:
                return "Rejected";
        }
        return "Unknown";
    }

    const char* ToString(EStreamingAdmissionReason reason) noexcept
    {
        switch (reason)
        {
            case EStreamingAdmissionReason::None:
                return "None";
            case EStreamingAdmissionReason::ResidentBudget:
                return "ResidentBudget";
            case EStreamingAdmissionReason::FrameBudget:
                return "FrameBudget";
            case EStreamingAdmissionReason::LargerThanResidentBudget:
                return "LargerThanResidentBudget";
        }
        return "Unknown";
    }

    const char* ToString(EStreamingAdmission admission) noexcept
    {
        switch (admission)
        {
            case EStreamingAdmission::Admitted:
                return "Admitted";
            case EStreamingAdmission::NotRequestable:
                return "NotRequestable";
            case EStreamingAdmission::Deferred:
                return "Deferred";
            case EStreamingAdmission::Rejected:
                return "Rejected";
        }
        return "Unknown";
    }

    void ApplyPerFrameStreamingSettings(SceneStreamerConfig& config, const StreamingSettings& settings)
    {
        config.LoadRadius = settings.DefaultLoadRadius;
        config.UnloadRadius = settings.DefaultUnloadRadius;
        config.MaxLoadedRegions = settings.MaxLoadedRegions;
        config.MaxResidentBytes = StreamingBudgetMegabytesToBytes(settings.MaxResidentMegabytes);
        config.MaxAdmittedBytesPerFrame = StreamingBudgetMegabytesToBytes(settings.MaxAdmittedMegabytesPerFrame);
    }

    SceneStreamerConfig MakeSceneStreamerConfig(const StreamingSettings& settings)
    {
        SceneStreamerConfig config;
        ApplyPerFrameStreamingSettings(config, settings);
        config.RegionDirectory = settings.RegionDirectory;
        return config;
    }

    SceneStreamer::~SceneStreamer()
    {
        Shutdown();
    }

    void SceneStreamer::Initialize(Scene* scene, const SceneStreamerConfig& config)
    {
        OLO_PROFILE_FUNCTION();

        m_Scene = scene;
        m_Config = config;
        m_CurrentFrame = 0;
        TArray<FRegionLoadRecord> dropped;
        m_Loads.Clear(dropped);
        m_Loads.ResetCounters();
        m_Stats = {};
        m_AdmittedBytesThisFrame = 0;
        m_AdmittedRegionsThisFrame = 0;
        m_DeferredDemandBytes = 0;

        DiscoverRegions();
    }

    void SceneStreamer::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        // Withdraw every load a worker has not started, then wait for every task,
        // live and abandoned, so none outlives the streamer. A withdrawn load's body
        // still runs, sees its Cancelled ticket and returns without parsing.
        m_Loads.CancelUnstarted();
        TArray<Tasks::TTask<FRegionLoadResult>> tasks;
        m_Loads.CollectTasks(tasks);
        for (const auto& task : tasks)
        {
            if (task.IsValid())
            {
                task.Wait();
            }
        }
        TArray<FRegionLoadRecord> dropped;
        m_Loads.Clear(dropped);

        {
            // Regions whose load was withdrawn above never reached Ready; put them back.
            TUniqueLock<FMutex> lock(m_RegionMutex);
            for (auto& [id, region] : m_Regions)
            {
                if (region->m_State == StreamingRegion::State::Loading)
                {
                    SetRegionState(*region, StreamingRegion::State::Unloaded);
                }
            }
        }

        // Unload all ready regions
        TArray<RegionID> toUnload;
        {
            TUniqueLock<FMutex> lock(m_RegionMutex);
            for (auto& [id, region] : m_Regions)
            {
                if (region->m_State == StreamingRegion::State::Ready)
                {
                    toUnload.Add(id);
                }
            }
        }

        for (auto id : toUnload)
        {
            UnloadRegion(id);
        }

        TUniqueLock<FMutex> lock(m_RegionMutex);
        m_Regions.clear();
        m_Scene = nullptr;
    }

    void SceneStreamer::DiscoverRegions()
    {
        OLO_PROFILE_FUNCTION();

        if (m_Config.RegionDirectory.IsEmpty())
        {
            return;
        }

        // Spelled like every other stored content path: "Assets/..." is
        // project-relative, anything else is against the working directory.
        // ResolveContentPath reports a path that is not there.
        const std::filesystem::path regionDir = ResolveContentPath(m_Config.RegionDirectory.ToView());
        if (regionDir.empty())
        {
            return;
        }
        if (std::error_code ec; !std::filesystem::is_directory(regionDir, ec))
        {
            OLO_CORE_ERROR("SceneStreamer: region directory '{}' resolves to '{}', which is not a directory",
                           m_Config.RegionDirectory.ToView(), regionDir.string());
            return;
        }

        TUniqueLock<FMutex> lock(m_RegionMutex);

        for (const auto& entry : std::filesystem::directory_iterator(regionDir))
        {
            if (entry.path().extension() != ".oloregion")
            {
                continue;
            }

            auto data = StreamingRegionSerializer::ParseRegionFile(entry.path());
            if (!data || !data["Region"])
            {
                continue;
            }

            auto meta = StreamingRegionSerializer::ReadMetadata(data);

            auto region = Ref<StreamingRegion>::Create();
            region->m_RegionID = meta.RegionID;
            region->m_Name = meta.Name;
            region->m_SourcePath = entry.path();
            region->m_BoundsMin = meta.BoundsMin;
            region->m_BoundsMax = meta.BoundsMax;
            SetRegionState(*region, StreamingRegion::State::Unloaded);

            // The file's size is the region's byte estimate: known before any load,
            // and proportional to what instantiating it costs. An unreadable size is
            // unknown, not zero.
            std::error_code sizeError;
            const auto fileBytes = std::filesystem::file_size(entry.path(), sizeError);
            region->m_EstimatedSize = (!sizeError && fileBytes > 0) ? FAssetByteSize::Estimate(static_cast<u64>(fileBytes))
                                                                    : FAssetByteSize::Unknown();

            m_Regions[meta.RegionID] = region;

            OLO_CORE_TRACE("SceneStreamer: Discovered region '{0}' (ID: {1})", meta.Name, static_cast<u64>(meta.RegionID));
        }
    }

    void SceneStreamer::Update(const glm::vec3& activationPoint, u64 frameNumber)
    {
        OLO_PROFILE_FUNCTION();

        if (frameNumber != m_CurrentFrame)
        {
            m_AdmittedBytesThisFrame = 0;
            m_AdmittedRegionsThisFrame = 0;
            m_DeferredDemandBytes = 0;
        }
        m_CurrentFrame = frameNumber;

        // Sync config from Scene's authoritative StreamingSettings each frame. Only the
        // scalars: the region directory is read once, at Initialize.
        if (m_Scene)
        {
            ApplyPerFrameStreamingSettings(m_Config, m_Scene->m_StreamingSettings);
        }

        ProcessCompletedLoads();

        if (!m_Scene)
        {
            return;
        }

        // A manual request the budget deferred (or rejected) is retried every frame
        // until it is admitted or unloaded: nothing else would ever re-ask for it.
        {
            TUniqueLock<FMutex> lock(m_RegionMutex);
            for (auto& [id, region] : m_Regions)
            {
                if (region->m_LoadRequested && region->m_State == StreamingRegion::State::Unloaded)
                {
                    RequestRegionLoad(id);
                }
            }
        }

        // Query all streaming volume entities for distance-based activation
        auto view = m_Scene->GetAllEntitiesWith<StreamingVolumeComponent, TransformComponent>();
        for (auto e : view)
        {
            auto& vol = view.get<StreamingVolumeComponent>(e);
            if (vol.ActivationMode == StreamingActivationMode::Manual)
            {
                continue;
            }

            // Squared-distance comparison (no sqrt)
            const glm::vec3 offset = activationPoint - m_Scene->ComputeWorldPosition(e);
            const f32 distSq = glm::dot(offset, offset);

            RegionID regionId(static_cast<u64>(vol.RegionAssetHandle));

            TDynamicUniqueLock<FMutex> lock(m_RegionMutex);
            auto it = m_Regions.find(regionId);
            if (it == m_Regions.end())
            {
                continue;
            }

            auto& region = it->second;

            const bool insideLoad = distSq < vol.LoadRadius * vol.LoadRadius;
            const bool outsideUnload = distSq > vol.UnloadRadius * vol.UnloadRadius;
            if (insideLoad)
            {
                // Wanted this frame. EvictOverBudget will not free this region to make
                // room for a deferred one.
                region->m_InLoadRadiusFrame = frameNumber;
            }

            // A region refused for its game module would be read and refused again on
            // every frame: it waits for the active module to change (or LoadRegion).
            const bool refusedForModule = region->m_GameModuleRefusal == GameModuleHost::GetGeneration() + 1;
            if (insideLoad && region->m_State == StreamingRegion::State::Unloaded && !refusedForModule)
            {
                region->m_LastUsedFrame = frameNumber;
                RequestRegionLoad(regionId);
            }
            else if (outsideUnload && region->m_State == StreamingRegion::State::Ready)
            {
                // Release lock before UnloadRegion (it acquires lock internally)
                lock.Unlock();
                UnloadRegion(regionId);
                vol.IsLoaded = false;
            }
            else if (outsideUnload && region->m_State == StreamingRegion::State::Loading)
            {
                // Left the radius before its load finished: nothing wants it now.
                lock.Unlock();
                CancelRegionLoad(regionId);
            }
            else if (!insideLoad && region->m_State == StreamingRegion::State::Unloaded && !region->m_LoadRequested)
            {
                // A deferred or rejected request that nothing wants any more.
                region->m_AdmissionStatus = EStreamingAdmissionStatus::None;
                region->m_AdmissionReason = EStreamingAdmissionReason::None;
            }
            else if (region->m_State == StreamingRegion::State::Ready)
            {
                region->m_LastUsedFrame = frameNumber;
            }
            else
            {
                // No additional handling required.
            }
        }

        EvictOverBudget();
    }

    EStreamingAdmission SceneStreamer::LoadRegion(RegionID regionId)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_RegionMutex);
        auto it = m_Regions.find(regionId);
        if (it == m_Regions.end())
        {
            OLO_CORE_WARN("SceneStreamer: Region not found for manual load: {0}", static_cast<u64>(regionId));
            return EStreamingAdmission::NotRequestable;
        }

        it->second->m_GameModuleRefusal = 0; // an explicit request retries a refused region
        if (it->second->m_State != StreamingRegion::State::Unloaded)
        {
            return EStreamingAdmission::NotRequestable;
        }

        // An explicit request stands until it is admitted or unloaded; Update retries
        // it while the budget defers it.
        it->second->m_LoadRequested = true;
        return RequestRegionLoad(regionId);
    }

    void SceneStreamer::UnloadRegion(RegionID regionId)
    {
        OLO_PROFILE_FUNCTION();

        TDynamicUniqueLock<FMutex> lock(m_RegionMutex);
        auto it = m_Regions.find(regionId);
        if (it == m_Regions.end())
        {
            return;
        }
        Ref<StreamingRegion> region = it->second;
        region->m_LoadRequested = false;

        if (region->m_State == StreamingRegion::State::Loading)
        {
            // Unloading a region that is still loading means its load is unwanted.
            lock.Unlock();
            if (CancelRegionLoad(regionId) == EAssetLoadCancelResult::NotPending)
            {
                // Its load already left the pending set: ProcessCompletedLoads is
                // instantiating it right now (this call comes from a streamed entity's
                // OnCreate). Honour the unload once instantiation finishes.
                TUniqueLock<FMutex> relock(m_RegionMutex);
                region->m_UnloadRequested = true;
            }
            return;
        }
        if (region->m_State != StreamingRegion::State::Ready)
        {
            return;
        }

        SetRegionState(*region, StreamingRegion::State::Unloading);
        region->m_ManuallyLoaded = false;

        // Physics bodies must be destroyed BEFORE entity destruction
        // 3D (Jolt)
        if (auto* jolt = m_Scene->GetPhysicsScene(); jolt)
        {
            for (auto uuid : region->m_EntityUUIDs)
            {
                if (auto entity = m_Scene->TryGetEntityWithUUID(uuid); entity)
                {
                    jolt->DestroyBody(*entity);
                }
            }
        }

        // 2D (Box2D)
        if (b2World_IsValid(m_Scene->m_PhysicsWorld))
        {
            for (auto uuid : region->m_EntityUUIDs)
            {
                if (auto entity = m_Scene->TryGetEntityWithUUID(uuid); entity)
                {
                    if (entity->HasComponent<Rigidbody2DComponent>())
                    {
                        auto& rb2d = entity->GetComponent<Rigidbody2DComponent>();
                        if (b2Body_IsValid(rb2d.RuntimeBody))
                        {
                            b2DestroyBody(rb2d.RuntimeBody);
                            rb2d.RuntimeBody = b2_nullBodyId;
                        }
                    }
                }
            }
        }

        // Destroy entities from scene
        for (auto uuid : region->m_EntityUUIDs)
        {
            if (auto entity = m_Scene->TryGetEntityWithUUID(uuid); entity)
            {
                m_Scene->DestroyEntity(*entity);
            }
        }

        region->m_EntityUUIDs.Reset();
        SetRegionState(*region, StreamingRegion::State::Unloaded);

        OLO_CORE_TRACE("SceneStreamer: Unloaded region '{0}'", region->m_Name.ToView());
    }

    void SceneStreamer::SetActivationEntity(UUID entityId)
    {
        m_ActivationEntityId = entityId;
    }

    u32 SceneStreamer::GetLoadedRegionCount() const
    {
        TUniqueLock<FMutex> lock(m_RegionMutex);
        u32 count = 0;
        for (auto& [id, region] : m_Regions)
        {
            if (region->m_State == StreamingRegion::State::Ready)
            {
                ++count;
            }
        }
        return count;
    }

    u32 SceneStreamer::GetPendingLoadCount() const
    {
        return static_cast<u32>(m_Loads.LiveCount());
    }

    FSceneStreamingStats SceneStreamer::GetStats() const
    {
        FSceneStreamingStats stats = m_Stats;
        stats.MaxLoadedRegions = m_Config.MaxLoadedRegions;
        stats.MaxResidentBytes = m_Config.MaxResidentBytes;
        stats.MaxAdmittedBytesPerFrame = m_Config.MaxAdmittedBytesPerFrame;
        stats.AdmittedBytesThisFrame = m_AdmittedBytesThisFrame;
        stats.PendingLoads = static_cast<u32>(m_Loads.LiveCount());
        stats.AbandonedLoadsRunning = m_Loads.AbandonedRunningCount();

        const FCancellableLoadCounters& counters = m_Loads.Counters();
        stats.CancelledBeforeStart = counters.CancelledBeforeStart;
        stats.AbandonedInFlight = counters.AbandonedInFlight;
        stats.DiscardedCompleted = counters.DiscardedCompleted;
        stats.AbandonedResultsDropped = counters.AbandonedResultsDropped;

        TUniqueLock<FMutex> lock(m_RegionMutex);
        for (const auto& [id, region] : m_Regions)
        {
            if (region->m_State == StreamingRegion::State::Ready)
            {
                ++stats.LoadedRegions;
                stats.ResidentBytes.Add(region->m_EstimatedSize);
            }
            else if (region->m_State == StreamingRegion::State::Loading)
            {
                stats.PendingBytes.Add(region->m_EstimatedSize);
            }

            if (region->m_AdmissionStatus == EStreamingAdmissionStatus::Deferred)
            {
                ++stats.DeferredRegions;
            }
            else if (region->m_AdmissionStatus == EStreamingAdmissionStatus::Rejected)
            {
                ++stats.RejectedRegions;
            }
        }
        return stats;
    }

    void SceneStreamer::SetTestHooks(FRegionLoadTestHooks hooks)
    {
        m_TestHooks = std::move(hooks);
    }

    u64 SceneStreamer::CommittedBytesLocked() const
    {
        // Caller holds m_RegionMutex. Loading regions count: their bytes are on the
        // way, and admitting against Ready alone would let a burst of requests
        // overshoot the budget before any of them lands.
        u64 committed = 0;
        for (const auto& [id, region] : m_Regions)
        {
            if (region->m_State == StreamingRegion::State::Ready || region->m_State == StreamingRegion::State::Loading)
            {
                committed += region->m_EstimatedSize.GetBytes().value_or(0);
            }
        }
        return committed;
    }

    EStreamingAdmission SceneStreamer::AdmitLocked(StreamingRegion& region)
    {
        // Caller holds m_RegionMutex.
        auto refuse = [this, &region](EStreamingAdmissionStatus status, EStreamingAdmissionReason reason)
        {
            region.m_AdmissionStatus = status;
            region.m_AdmissionReason = reason;
            if (status == EStreamingAdmissionStatus::Rejected)
            {
                ++m_Stats.RejectedRequests;
                if (!region.m_WarnedAdmission)
                {
                    region.m_WarnedAdmission = true;
                    OLO_CORE_WARN("SceneStreamer: Region '{0}' rejected: its estimate of {1} bytes exceeds the resident byte budget of {2} bytes",
                                  region.m_Name.ToView(), region.m_EstimatedSize.GetBytes().value_or(0), m_Config.MaxResidentBytes);
                }
                return EStreamingAdmission::Rejected;
            }
            ++m_Stats.DeferredRequests;
            return EStreamingAdmission::Deferred;
        };

        const std::optional<u64> bytes = region.m_EstimatedSize.GetBytes();
        const bool anyByteBudget = m_Config.MaxResidentBytes != 0 || m_Config.MaxAdmittedBytesPerFrame != 0;

        if (anyByteBudget && !bytes)
        {
            // No figure to check against either budget. Admitting keeps the region
            // loadable; the counter and the one-time warning keep the gap visible.
            ++m_Stats.AdmittedUnknownSize;
            if (!region.m_WarnedAdmission)
            {
                region.m_WarnedAdmission = true;
                OLO_CORE_WARN("SceneStreamer: Region '{0}' has no byte estimate; admitted without a byte budget check",
                              region.m_Name.ToView());
            }
        }
        else if (bytes && m_Config.MaxResidentBytes != 0)
        {
            if (*bytes > m_Config.MaxResidentBytes)
            {
                return refuse(EStreamingAdmissionStatus::Rejected, EStreamingAdmissionReason::LargerThanResidentBudget);
            }
            if (CommittedBytesLocked() + *bytes > m_Config.MaxResidentBytes)
            {
                // Tell EvictOverBudget how much room is wanted, so it can free regions
                // held only by hysteresis instead of starving this one.
                m_DeferredDemandBytes += *bytes;
                return refuse(EStreamingAdmissionStatus::Deferred, EStreamingAdmissionReason::ResidentBudget);
            }
        }

        // The first region of a frame is always admitted, so a region larger than the
        // per-frame budget still loads.
        if (bytes && m_Config.MaxAdmittedBytesPerFrame != 0 && m_AdmittedRegionsThisFrame > 0 &&
            m_AdmittedBytesThisFrame + *bytes > m_Config.MaxAdmittedBytesPerFrame)
        {
            return refuse(EStreamingAdmissionStatus::Deferred, EStreamingAdmissionReason::FrameBudget);
        }

        m_AdmittedBytesThisFrame += bytes.value_or(0);
        ++m_AdmittedRegionsThisFrame;
        region.m_AdmissionStatus = EStreamingAdmissionStatus::None;
        region.m_AdmissionReason = EStreamingAdmissionReason::None;
        return EStreamingAdmission::Admitted;
    }

    EStreamingAdmission SceneStreamer::RequestRegionLoad(RegionID id)
    {
        // Caller must hold m_RegionMutex
        auto it = m_Regions.find(id);
        if (it == m_Regions.end())
        {
            return EStreamingAdmission::NotRequestable;
        }

        Ref<StreamingRegion> region = it->second;
        if (const EStreamingAdmission admission = AdmitLocked(*region); admission != EStreamingAdmission::Admitted)
        {
            return admission;
        }

        SetRegionState(*region, StreamingRegion::State::Loading);
        region->m_ManuallyLoaded = region->m_LoadRequested;
        region->m_LoadRequested = false;
        region->m_UnloadRequested = false;

        // The worker gets copies of everything it needs and never touches the region
        // or the streamer: its only output is its task result.
        m_Loads.Launch(
            "SceneRegionLoad", id, region,
            [path = region->m_SourcePath, id, onStarted = m_TestHooks.OnLoadStarted,
             onFinished = m_TestHooks.OnLoadFinished]() -> FRegionLoadResult
            {
                OLO_PROFILE_SCOPE("StreamingRegion::Parse");
                if (onStarted)
                {
                    onStarted(id);
                }
                FRegionLoadResult result;
                result.Data = StreamingRegionSerializer::ParseRegionFile(path);
                result.Success = result.Data && result.Data["Region"];
                if (onFinished)
                {
                    onFinished(id);
                }
                return result;
            },
            m_TestHooks.StartGate);

        OLO_CORE_TRACE("SceneStreamer: Requested load for region '{0}'", region->m_Name.ToView());
        return EStreamingAdmission::Admitted;
    }

    EAssetLoadCancelResult SceneStreamer::CancelRegionLoad(RegionID regionId)
    {
        OLO_PROFILE_FUNCTION();

        TArray<FRegionLoadRecord> dropped;
        const EAssetLoadCancelResult result = m_Loads.Cancel(regionId, dropped);
        if (result == EAssetLoadCancelResult::NotPending)
        {
            return result;
        }

        TUniqueLock<FMutex> lock(m_RegionMutex);
        if (auto it = m_Regions.find(regionId); it != m_Regions.end() && it->second->m_State == StreamingRegion::State::Loading)
        {
            SetRegionState(*it->second, StreamingRegion::State::Unloaded);
            it->second->m_ManuallyLoaded = false;
        }
        OLO_CORE_TRACE("SceneStreamer: Cancelled load for region {0}: {1}", static_cast<u64>(regionId), ToString(result));
        return result;
    }

    void SceneStreamer::ProcessCompletedLoads()
    {
        OLO_PROFILE_FUNCTION();

        // Take the finished loads out of the pending set BEFORE instantiating any of
        // them. Instantiation runs script OnCreate, which may load, unload or cancel
        // regions; none of that can disturb records this function already owns.
        TArray<FRegionLoadRecord> dropped;
        m_Loads.ReapAbandoned(dropped);
        TArray<FRegionLoadRecord> completed;
        m_Loads.ExtractCompleted(completed);

        for (FRegionLoadRecord& load : completed)
        {
            // Only a load still live reaches here: a cancelled one left the set, so its
            // result is never instantiated.
            const FRegionLoadResult& loadResult = load.Task.GetResult();
            Ref<StreamingRegion> region = load.Payload; // non-const: Ref is const-propagating

            bool unloadRequested = false;
            StreamingRegion::State regionState;
            {
                TUniqueLock<FMutex> lock(m_RegionMutex);
                regionState = region->m_State;
                unloadRequested = region->m_UnloadRequested;
            }

            // A region saved with a native game module this binary or project does
            // not have would load with that module's components silently dropped
            // (issue #1731); it is refused like a full scene and stays unloaded.
            const bool moduleOk = !loadResult.Success ||
                                  SceneSerializer::CheckSceneGameModule(loadResult.Data, region->m_Name.ToView(), /*logRefusal=*/true);
            if (loadResult.Success && moduleOk && regionState == StreamingRegion::State::Loading && !unloadRequested && m_Scene)
            {
                // Main-thread entity instantiation
                Ref<Scene> sceneRef{ m_Scene };
                SceneSerializer serializer{ sceneRef };
                if (auto entitiesNode = loadResult.Data["Entities"])
                {
                    // YAML installs settings, colliders and relationships after
                    // some component-added hooks would otherwise create live state.
                    const TGuardValue<bool> loading(m_Scene->m_DeserializingStreamedEntities, true);
                    auto createdUUIDs = serializer.DeserializeAdditive(entitiesNode);
                    region->m_EntityUUIDs.Reset(static_cast<i32>(createdUUIDs.Num()));
                    for (const UUID uuid : createdUUIDs)
                    {
                        region->m_EntityUUIDs.Add(uuid);
                    }
                }

                // The region's hierarchy is complete now. Publish it before
                // audio and script callbacks consume world placement.
                m_Scene->PropagateWorldTransforms();
                InitializeStreamedEntities(region->m_EntityUUIDs);
                if (m_TestHooks.OnRegionInstantiated)
                {
                    m_TestHooks.OnRegionInstantiated(load.Key);
                }

                {
                    TUniqueLock<FMutex> lock(m_RegionMutex);
                    SetRegionState(*region, StreamingRegion::State::Ready);
                    unloadRequested = region->m_UnloadRequested;
                    region->m_UnloadRequested = false;
                }

                if (unloadRequested)
                {
                    // An OnCreate asked for this region to go while it was coming in.
                    UnloadRegion(load.Key);
                    continue;
                }

                // Update volume component IsLoaded flag
                auto volView = m_Scene->GetAllEntitiesWith<StreamingVolumeComponent>();
                for (auto&& [ve, vol] : volView.each())
                {
                    if (RegionID(static_cast<u64>(vol.RegionAssetHandle)) == load.Key)
                    {
                        vol.IsLoaded = true;
                    }
                }

                OLO_CORE_TRACE("SceneStreamer: Region '{0}' is now Ready ({1} entities)",
                               region->m_Name.ToView(), region->m_EntityUUIDs.Num());
            }
            else
            {
                if (!loadResult.Success)
                {
                    OLO_CORE_ERROR("SceneStreamer: Failed to load region '{0}'", region->m_Name.ToView());
                }
                TUniqueLock<FMutex> lock(m_RegionMutex);
                if (region->m_State == StreamingRegion::State::Loading)
                {
                    SetRegionState(*region, StreamingRegion::State::Unloaded);
                    region->m_ManuallyLoaded = false;
                }
                region->m_UnloadRequested = false;
                if (!moduleOk)
                    region->m_GameModuleRefusal = GameModuleHost::GetGeneration() + 1;
            }
        }
    }

    void SceneStreamer::EvictOverBudget()
    {
        OLO_PROFILE_FUNCTION();

        TDynamicUniqueLock<FMutex> lock(m_RegionMutex);

        struct ReadyRegion
        {
            RegionID Id;
            u64 LastUsedFrame;
            u64 Bytes;
            bool HeldOnlyByHysteresis; // not in any load radius this frame, not manually loaded
        };
        TArray<ReadyRegion> sortedRegions;
        for (auto& [id, region] : m_Regions)
        {
            if (region->m_State == StreamingRegion::State::Ready)
            {
                sortedRegions.Add(ReadyRegion{ id, region->m_LastUsedFrame, region->m_EstimatedSize.GetBytes().value_or(0),
                                               region->m_InLoadRadiusFrame != m_CurrentFrame && !region->m_ManuallyLoaded });
            }
        }

        u32 readyCount = static_cast<u32>(sortedRegions.Num());
        u64 committedBytes = CommittedBytesLocked();
        auto overCount = [&]
        { return readyCount > m_Config.MaxLoadedRegions; };
        auto overBytes = [&]
        { return m_Config.MaxResidentBytes != 0 && committedBytes > m_Config.MaxResidentBytes; };
        // Room wanted by requests the resident budget deferred this frame. Only a
        // region nothing wants right now may be freed for it.
        auto overDemand = [&]
        { return m_Config.MaxResidentBytes != 0 && m_DeferredDemandBytes != 0 &&
                 committedBytes + m_DeferredDemandBytes > m_Config.MaxResidentBytes; };

        if (!overCount() && !overBytes() && !overDemand())
        {
            return;
        }

        std::ranges::sort(sortedRegions,
                          [](const auto& a, const auto& b)
                          { return a.LastUsedFrame < b.LastUsedFrame; });

        // Evict oldest until the count, the byte budget and the deferred demand all
        // hold. Loading regions count against the bytes but cannot be evicted, so the
        // loop may run out of candidates first.
        for (const ReadyRegion& victim : sortedRegions)
        {
            const bool count = overCount();
            const bool bytes = overBytes();
            if (!count && !bytes && !overDemand())
            {
                break;
            }
            if (!count && !bytes && !victim.HeldOnlyByHysteresis)
            {
                continue; // demand alone never evicts a region that is still wanted
            }
            ++(count ? m_Stats.EvictedForCount : m_Stats.EvictedForBytes);

            // Release lock before UnloadRegion (it acquires lock internally)
            lock.Unlock();
            UnloadRegion(victim.Id);
            lock.Lock();

            --readyCount;
            committedBytes -= std::min(committedBytes, victim.Bytes);
        }
    }

    void SceneStreamer::InitializeStreamedEntities(const TArray<UUID>& entityUUIDs) const
    {
        OLO_PROFILE_FUNCTION();

        auto* jolt = m_Scene->GetPhysicsScene();
        const bool haveJolt = jolt && jolt->IsInitialized();
        const bool haveBox2D = b2World_IsValid(m_Scene->m_PhysicsWorld);
        for (const UUID uuid : entityUUIDs)
        {
            const auto found = m_Scene->TryGetEntityWithUUID(uuid);
            if (!found)
                continue;
            Entity entity = *found;
            if (haveJolt && entity.HasComponent<Rigidbody3DComponent>())
                jolt->CreateBody(entity);
            if (haveJolt && entity.HasComponent<CharacterController3DComponent>())
                (void)jolt->CreateCharacterController(entity);
            if (haveBox2D && entity.HasComponent<Rigidbody2DComponent>())
                m_Scene->CreatePhysics2DBody(entity);
        }

        if (haveJolt)
        {
            bool hasJoints = false;
            // Both bodies in a joint can be streamed in the same region.
            for (const UUID uuid : entityUUIDs)
            {
                const auto found = m_Scene->TryGetEntityWithUUID(uuid);
                if (!found)
                    continue;
                Entity entity = *found;
                if (entity.HasComponent<PhysicsJoint3DComponent>())
                {
                    (void)jolt->CreateConstraint(entity);
                    hasJoints = true;
                }
                if (entity.HasComponent<VehicleComponent>())
                    (void)jolt->CreateVehicle(entity);
            }
            if (hasJoints)
                jolt->ApplyJointCollisionFilters();
        }

        for (const UUID uuid : entityUUIDs)
        {
            const auto found = m_Scene->TryGetEntityWithUUID(uuid);
            if (!found)
                continue;
            Entity entity = *found;

            // Audio starts only once the world transforms are available.
            if (m_Scene->m_AudioEventsManager && entity.HasComponent<AudioSoundGraphComponent>() && entity.HasComponent<TransformComponent>())
            {
                m_Scene->InitializeAudioSoundGraph(entity, entity.GetComponent<AudioSoundGraphComponent>());
            }

            if (entity.HasComponent<AudioSourceComponent>() && entity.HasComponent<TransformComponent>())
            {
                auto& ac = entity.GetComponent<AudioSourceComponent>();
                if (ac.Source)
                {
                    const auto pose = m_Scene->GetAudioSourceWorldPose(entity);
                    ac.Source->SetConfig(ac.GetConfig());
                    ac.Source->SetPosition(pose.Position);
                    ac.Source->SetDirection(pose.Orientation);
                    if (ac.GetConfig().PlayOnAwake)
                    {
                        ac.Source->Play();
                    }
                }
            }

            // 3. Scripts (C# via Mono)
            if (entity.HasComponent<ScriptComponent>() && m_Scene->IsRunning())
            {
                ScriptEngine::OnCreateEntity(entity);
            }

            // 4. Animation state
            if (entity.HasComponent<AnimationStateComponent>())
            {
                auto& animState = entity.GetComponent<AnimationStateComponent>();
                if (animState.m_CurrentClip)
                {
                    animState.m_IsPlaying = true;
                    animState.m_CurrentTime = 0.0f;
                }
            }
        }
    }
} // namespace OloEngine
