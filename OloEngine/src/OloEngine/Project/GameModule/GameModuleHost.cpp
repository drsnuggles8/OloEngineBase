#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Content/ContentDefinitionsAsset.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SystemScheduler.h"

#include <algorithm>
#include <format>
#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

namespace OloEngine
{
    namespace
    {
        struct HostState
        {
            std::unique_ptr<GameModuleRegistry> Linked;
            // What the open project asks for; empty when it asks for nothing or no
            // project is open.
            std::string RequiredModule;
            // Read by scheduler system wrappers, possibly on worker threads, so it
            // is atomic. Written on the game thread only, between ticks.
            std::atomic<const GameModuleRegistry*> Active{ nullptr };
            std::atomic<u64> Generation{ 1 };
            bool GlobalScheduleBuilt = false;
            // The linked module was installed by ScopedModuleForTesting, not at start-up.
            bool LinkedIsScopedForTesting = false;
            // The module registered at start-up (RegisterLinkedModule). Its registry
            // lives either in Linked or, while a test-scoped module is installed, in
            // that scope's saved state; the address is stable either way. The
            // process-wide schedule is built from this one, never from a test's.
            const GameModuleRegistry* StartupModule = nullptr;
            // A module this binary IS linked with but could not install. Kept so
            // the project refusal names the real cause instead of claiming the
            // binary has no module.
            std::string FailedLinkedModule;

            // The active content (GetActiveContent) and what it was built from: the
            // module, the asset manager, and every definition asset's handle and
            // reload generation. Any change in those rebuilds it.
            std::mutex ContentMutex;
            Ref<GameContentState> Content;
            struct ContentAsset
            {
                u64 Handle = 0;
                u32 Generation = 0;
                bool Loaded = false;
                auto operator<=>(const ContentAsset&) const = default;
            };
            struct ContentKey
            {
                u64 ModuleInstance = 0;
                const void* AssetManager = nullptr;
                TArray<ContentAsset> Assets; // by handle

                [[nodiscard]] bool Matches(const ContentKey& other) const
                {
                    return ModuleInstance == other.ModuleInstance && AssetManager == other.AssetManager &&
                           std::ranges::equal(std::span(Assets.GetData(), static_cast<sizet>(Assets.Num())),
                                              std::span(other.Assets.GetData(), static_cast<sizet>(other.Assets.Num())));
                }
            } ContentBuiltFrom;
        };

        HostState& State()
        {
            static HostState s_State;
            return s_State;
        }

        void RecomputeActive()
        {
            HostState& state = State();
            const GameModuleRegistry* active = nullptr;
            if (state.Linked && !state.RequiredModule.empty() && state.RequiredModule == state.Linked->GetModuleName())
                active = state.Linked.get();

            if (state.Active.exchange(active) == active)
                return;
            state.Generation.fetch_add(1);
            if (active)
                OLO_CORE_INFO("[GameModule] '{}' is active for the open project", active->GetModuleName());
            else
                OLO_CORE_INFO("[GameModule] no game module is active for the open project");
        }

        void AppendSystemsOf(const GameModuleRegistry& module, SystemScheduler& scheduler)
        {
            for (const GameSystemInfo& system : module.GetSystems())
            {
                // The schedule is process-wide and frozen once built, while the open
                // project can change (ADR 0027 §1), so the gate is per call: the
                // system runs only while its own module is the active one. Identified
                // by instance id, not by address: the wrapper can outlive the
                // registry it was built from (a test's scoped module).
                auto builder = scheduler.AddSystem(system.Name, [exec = system.Exec, id = module.GetInstanceId()](Scene& scene, Timestep ts)
                                                   {
                                                       const GameModuleRegistry* active = GameModuleHost::GetActive();
                                                       if (active && active->GetInstanceId() == id)
                                                           exec(scene, ts); });
                for (const std::string& resource : system.Reads)
                    builder.Reads(resource);
                for (const std::string& resource : system.Writes)
                    builder.Writes(resource);
                for (const std::string& other : system.After)
                    builder.After(other);
                for (const std::string& other : system.Before)
                    builder.Before(other);
                if (system.Parallel)
                    builder.Parallelizable();
            }
        }

        // Builds and checks a registry. Null, with every problem logged, when the
        // module's registration recorded an error.
        std::unique_ptr<GameModuleRegistry> BuildRegistry(std::string_view moduleName, GameModuleHost::RegisterFn registerFn)
        {
            if (moduleName.empty() || !registerFn)
            {
                OLO_CORE_ERROR("[GameModule] cannot register a game module without a name and a registration function");
                return nullptr;
            }
            auto registry = std::make_unique<GameModuleRegistry>(std::string(moduleName));
            registerFn(*registry);
            registry->FinishRegistration();
            if (!registry->GetErrors().empty())
            {
                OLO_CORE_ERROR("[GameModule] '{}' was not installed: its registration reported {} error(s), listed above",
                               moduleName, registry->GetErrors().size());
                return nullptr;
            }

            // The systems must fit the engine's schedule: an After/Before naming a
            // system that does not exist, a name an engine system already has, or a
            // cycle would otherwise surface only when the process-wide schedule is
            // first built, on the first Play of ANY project, as an exception thrown
            // from a function-local static, and again on every Play after it.
            if (!registry->GetSystems().empty())
            {
                SystemScheduler trial;
                Scene::AddEngineGameplaySystems(trial);
                AppendSystemsOf(*registry, trial);
                try
                {
                    trial.Build();
                }
                catch (const SystemSchedulerError& error)
                {
                    OLO_CORE_ERROR("[GameModule] '{}' was not installed: its systems do not fit the gameplay schedule: {}",
                                   moduleName, error.what());
                    return nullptr;
                }
            }
            return registry;
        }
    } // namespace

    bool GameModuleHost::RegisterLinkedModule(std::string_view moduleName, RegisterFn registerFn)
    {
        HostState& state = State();
        if (state.Linked)
        {
            OLO_CORE_ERROR("[GameModule] cannot register '{}': this binary already registered the game module '{}'",
                           moduleName, state.Linked->GetModuleName());
            return false;
        }

        auto registry = BuildRegistry(moduleName, registerFn);
        if (!registry)
        {
            state.FailedLinkedModule = std::string(moduleName);
            return false;
        }

        if (state.GlobalScheduleBuilt && !registry->GetSystems().empty())
        {
            OLO_CORE_ERROR("[GameModule] cannot register '{}': the gameplay schedule was already built, so its {} "
                           "system(s) would never run. Register the module before the Application is created",
                           moduleName, registry->GetSystems().size());
            state.FailedLinkedModule = std::string(moduleName);
            return false;
        }

        OLO_CORE_INFO("[GameModule] linked game module '{}': {} component(s), {} system(s), {} command(s), {} state view(s)",
                      registry->GetModuleName(), registry->GetComponents().size(), registry->GetSystems().size(),
                      registry->GetCommands().size(), registry->GetStateViews().size());
        state.StartupModule = registry.get();
        state.Linked = std::move(registry);
        RecomputeActive();
        return true;
    }

    bool GameModuleHost::RegisterNoLinkedModule()
    {
        OLO_CORE_INFO("[GameModule] this binary was built without a game module (OLO_GAME_PROJECT is not set)");
        return false;
    }

    const GameModuleRegistry* GameModuleHost::GetLinked()
    {
        return State().Linked.get();
    }

    std::string_view GameModuleHost::GetLinkedName()
    {
        const HostState& state = State();
        return state.Linked ? std::string_view(state.Linked->GetModuleName()) : std::string_view();
    }

    bool GameModuleHost::CanSatisfy(std::string_view requiredModule, std::string* outReason)
    {
        if (requiredModule.empty())
            return true;

        const HostState& state = State();
        if (state.Linked && state.Linked->GetModuleName() == requiredModule)
            return true;

        if (outReason)
        {
            *outReason = "it requires the native game module '" + std::string(requiredModule) + "', but this binary ";
            if (state.Linked)
            {
                *outReason += "is linked with the game module '" + state.Linked->GetModuleName() + "'";
            }
            else if (!state.FailedLinkedModule.empty())
            {
                // Rebuilding would not help: the module is there and broken.
                *outReason += "could not install its linked game module '" + state.FailedLinkedModule +
                              "' at start-up (the registration errors are at the top of the log)";
                return false;
            }
            else
            {
                *outReason += "was built without a game module";
            }
            *outReason += ". Configure the build with -DOLO_GAME_PROJECT=<the project's directory under OloEditor/> "
                          "and rebuild";
        }
        return false;
    }

    void GameModuleHost::SetRequiredModule(std::string_view requiredModule)
    {
        State().RequiredModule = std::string(requiredModule);
        RecomputeActive();
    }

    const GameModuleRegistry* GameModuleHost::GetActive()
    {
        return State().Active.load();
    }

    std::string_view GameModuleHost::GetActiveName()
    {
        const GameModuleRegistry* active = GetActive();
        return active ? std::string_view(active->GetModuleName()) : std::string_view();
    }

    std::optional<GameStateDigest> GameModuleHost::ComputeActiveStateDigest(const Scene& scene, std::string* outReason)
    {
        const GameModuleRegistry* active = GetActive();
        if (!active)
        {
            if (outReason)
                *outReason = "No game module is active: the open project names none, or this binary was built without it.";
            return std::nullopt;
        }
        if (!active->GetStateDigest())
        {
            if (outReason)
                *outReason = "The active game module '" + active->GetModuleName() + "' registers no state digest.";
            return std::nullopt;
        }
        return active->GetStateDigest()(scene);
    }

    namespace
    {
        Ref<GameContentState> Unavailable(std::string_view reason)
        {
            auto state = Ref<GameContentState>::Create();
            state->Reason = FString(reason);
            return state;
        }

        Ref<GameContentState> Refused(const GameModuleRegistry& module, Ref<GameContentState> state, TArray<ContentError> errors)
        {
            state->Errors = std::move(errors);
            state->Reason = FString(std::format("The content of game module '{}' was refused: {} error(s) in {} definition file(s); the first is: {}",
                                                module.GetModuleName(), state->Errors.Num(), state->SourceCount, state->Errors[0].Format()));
            OLO_CORE_ERROR("[GameContent] {}", state->Reason.ToView());
            for (const ContentError& error : state->Errors)
                OLO_CORE_ERROR("[GameContent]   {}", error.Format());
            return state;
        }

        Ref<GameContentState> BuildContent(const GameModuleRegistry& module)
        {
            auto state = Ref<GameContentState>::Create();
            CollectedContentSources collected = CollectContentSourcesFromAssetManager();
            state->SourceCount = static_cast<u32>(collected.Sources.Num());

            // A file that could not be loaded refuses the content on its own: building
            // without it would report its definitions as dangling references and hide
            // the real cause. Content is never built from a silently shorter list.
            if (!collected.Errors.IsEmpty())
                return Refused(module, state, std::move(collected.Errors));
            if (collected.Sources.IsEmpty())
            {
                ContentError error;
                error.File = FString(Project::GetAssetDirectory().generic_string());
                error.Message = FString("holds no .olocontent definition file, but the game module declares content types");
                TArray<ContentError> errors;
                errors.Add(std::move(error));
                return Refused(module, state, std::move(errors));
            }

            auto result = ContentDatabase::Build(module.GetContentScheme(), module.GetContentTypes(),
                                                 { collected.Sources.GetData(), static_cast<sizet>(collected.Sources.Num()) });
            if (!result.Succeeded())
                return Refused(module, state, std::move(result.Errors));

            state->Database = result.Database;
            OLO_CORE_INFO("[GameContent] '{}': {} definitions from {} file(s), fingerprint {}", module.GetModuleName(),
                          state->Database->GetFingerprint().DefinitionCount, state->SourceCount,
                          state->Database->GetFingerprint().ToString());
            return state;
        }
    } // namespace

    Ref<GameContentState> GameModuleHost::GetActiveContent()
    {
        const GameModuleRegistry* active = GetActive();
        if (!active)
            return Unavailable("No game module is active: the open project names none, or this binary was built without it.");
        if (active->GetContentTypes().empty())
            return Unavailable("The active game module '" + active->GetModuleName() + "' declares no content types.");
        if (!Project::HasAssetManager())
            return Unavailable("No asset manager is running, so there are no content definition files to read.");

        // The load state as well as the generation: a reload that fails leaves the
        // generation alone and the asset unloaded, and must not keep serving the
        // content built from its previous text.
        const auto currentKey = [active]
        {
            HostState::ContentKey key;
            key.ModuleInstance = active->GetInstanceId();
            key.AssetManager = Project::GetAssetManager().Raw();
            for (const AssetHandle handle : AssetManager::GetAllAssetsWithType<ContentDefinitionsAsset>())
                key.Assets.Add({ static_cast<u64>(handle), AssetManager::GetAssetGeneration(handle), AssetManager::IsAssetLoaded(handle) });
            std::ranges::sort(std::span(key.Assets.GetData(), static_cast<sizet>(key.Assets.Num())));
            return key;
        };

        HostState& state = State();
        std::scoped_lock lock(state.ContentMutex);
        if (!state.Content || !state.ContentBuiltFrom.Matches(currentKey()))
        {
            state.Content = BuildContent(*active);
            // Taken after the build, which loads every definition asset: the key
            // from before it (assets not yet loaded) would never match again.
            state.ContentBuiltFrom = currentKey();
        }
        return state.Content;
    }

    Ref<GameContentState> GameModuleHost::GetLastActiveContent()
    {
        HostState& state = State();
        {
            std::scoped_lock lock(state.ContentMutex);
            const GameModuleRegistry* active = GetActive();
            if (state.Content && active && state.ContentBuiltFrom.ModuleInstance == active->GetInstanceId() &&
                Project::HasAssetManager() && state.ContentBuiltFrom.AssetManager == Project::GetAssetManager().Raw())
                return state.Content;
        }
        return GetActiveContent();
    }

    std::optional<ContentFingerprint> GameModuleHost::GetActiveContentFingerprint(std::string* outReason)
    {
        const Ref<GameContentState> content = GetActiveContent();
        if (!content->Database)
        {
            if (outReason)
                *outReason = content->Reason.ToStdString();
            return std::nullopt;
        }
        return content->Database->GetFingerprint();
    }

    std::span<const GameComponentInfo> GameModuleHost::GetActiveComponents()
    {
        const GameModuleRegistry* active = GetActive();
        return active ? active->GetComponents() : std::span<const GameComponentInfo>();
    }

    const GameComponentInfo* GameModuleHost::FindActiveComponent(std::string_view name)
    {
        const GameModuleRegistry* active = GetActive();
        return active ? active->FindComponent(name) : nullptr;
    }

    u64 GameModuleHost::GetGeneration()
    {
        return State().Generation.load();
    }

    void GameModuleHost::AppendSystems(SystemScheduler& scheduler)
    {
        if (const GameModuleRegistry* linked = State().Linked.get())
            AppendSystemsOf(*linked, scheduler);
    }

    void GameModuleHost::AppendSystemsToGlobalSchedule(SystemScheduler& scheduler)
    {
        HostState& state = State();
        // The start-up module, even while a test has another one installed: a
        // test-scoped module must neither enter the process-wide schedule nor keep
        // the real one out of it.
        if (state.StartupModule)
            AppendSystemsOf(*state.StartupModule, scheduler);
        state.GlobalScheduleBuilt = true;
    }

    struct GameModuleHost::ScopedModuleForTesting::SavedState
    {
        std::unique_ptr<GameModuleRegistry> Linked;
        std::string RequiredModule;
        bool LinkedWasScopedForTesting = false;
    };

    GameModuleHost::ScopedModuleForTesting::ScopedModuleForTesting(std::string_view moduleName, RegisterFn registerFn)
    {
        auto registry = BuildRegistry(moduleName, registerFn);
        if (!registry)
            return;

        HostState& state = State();
        m_Saved = new SavedState{ std::move(state.Linked), state.RequiredModule, state.LinkedIsScopedForTesting };
        state.Linked = std::move(registry);
        state.LinkedIsScopedForTesting = true;
        state.RequiredModule = std::string(moduleName);
        RecomputeActive();
        m_Installed = true;
    }

    GameModuleHost::ScopedModuleForTesting::~ScopedModuleForTesting()
    {
        if (!m_Saved)
            return;

        HostState& state = State();
        // Deactivate before the test registry dies: a reader must never be handed
        // a pointer into a registry that is being destroyed.
        state.Active.store(nullptr);
        state.Generation.fetch_add(1);
        state.Linked = std::move(m_Saved->Linked);
        state.RequiredModule = std::move(m_Saved->RequiredModule);
        state.LinkedIsScopedForTesting = m_Saved->LinkedWasScopedForTesting;
        delete m_Saved;
        RecomputeActive();
    }
} // namespace OloEngine
