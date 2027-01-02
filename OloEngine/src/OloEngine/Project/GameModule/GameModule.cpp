#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameModule.h"

#include "OloEngine/Content/ContentDatabase.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Scene/Components.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <string>
#include <unordered_set>

namespace OloEngine
{
    GameModuleRegistry::SystemBuilder& GameModuleRegistry::SystemBuilder::Reads(std::string_view resource)
    {
        m_Owner.m_Systems[m_Index].Reads.emplace_back(resource);
        return *this;
    }

    GameModuleRegistry::SystemBuilder& GameModuleRegistry::SystemBuilder::Writes(std::string_view resource)
    {
        m_Owner.m_Systems[m_Index].Writes.emplace_back(resource);
        return *this;
    }

    GameModuleRegistry::SystemBuilder& GameModuleRegistry::SystemBuilder::ReadsWrites(std::string_view resource)
    {
        Reads(resource);
        return Writes(resource);
    }

    GameModuleRegistry::SystemBuilder& GameModuleRegistry::SystemBuilder::After(std::string_view systemName)
    {
        m_Owner.m_Systems[m_Index].After.emplace_back(systemName);
        return *this;
    }

    GameModuleRegistry::SystemBuilder& GameModuleRegistry::SystemBuilder::Before(std::string_view systemName)
    {
        m_Owner.m_Systems[m_Index].Before.emplace_back(systemName);
        return *this;
    }

    GameModuleRegistry::SystemBuilder& GameModuleRegistry::SystemBuilder::Parallelizable()
    {
        m_Owner.m_Systems[m_Index].Parallel = true;
        return *this;
    }

    GameModuleRegistry::GameModuleRegistry(std::string moduleName)
        : m_ModuleName(std::move(moduleName))
    {
        static std::atomic<u64> s_NextInstanceId{ 1 };
        m_InstanceId = s_NextInstanceId.fetch_add(1);
    }

    void GameModuleRegistry::RecordError(std::string message)
    {
        OLO_CORE_ERROR("[GameModule] '{}': {}", m_ModuleName, message);
        m_Errors.push_back(std::move(message));
    }

    namespace
    {
#include "OloEngine/Scene/Generated/ComponentTypes.Generated.inl"

        // True for the name of an engine component: a module component with the
        // same name would share its scene-file key, and the generator already
        // refuses one; this covers a component registered by hand.
        bool IsEngineComponentName(std::string_view name)
        {
            static const std::unordered_set<std::string> s_Names = []
            {
                std::unordered_set<std::string> names;
                VisitComponentTypes([&names]<typename T, bool>(const char* typeName)
                                    { names.emplace(typeName); });
                return names;
            }();
            return s_Names.contains(std::string(name));
        }
    } // namespace

    void GameModuleRegistry::AddComponent(GameComponentInfo info)
    {
        if (info.Name.empty())
        {
            RecordError("a component was registered without a name");
            return;
        }
        if (FindComponent(info.Name))
        {
            RecordError("component '" + info.Name + "' is registered twice");
            return;
        }
        if (IsEngineComponentName(info.Name))
        {
            RecordError("component '" + info.Name +
                        "' has the name of an engine component; scene files would not tell them apart, rename it");
            return;
        }
        if (!info.Has || !info.TryGet || !info.AddDefault || !info.Remove || !info.CopyAll || !info.CopyIfExists ||
            !info.Snapshot || !info.Restore || !info.MakeDefault)
        {
            RecordError("component '" + info.Name +
                        "' is missing a structural callback; build its record with MakeGameComponentInfo<T>()");
            return;
        }
        if (!info.SerializeYaml || !info.DeserializeYaml)
        {
            // A component with no scene serializer would be added in the editor,
            // look fine, and be gone after the next save and reload.
            RecordError("component '" + info.Name +
                        "' has no scene serializer; every game component must round-trip through scene YAML");
            return;
        }
        if (const GameComponentInfo* clash = FindComponentBySaveGameHash(info.SaveGameHash))
        {
            RecordError("components '" + info.Name + "' and '" + clash->Name +
                        "' hash to the same save-game block id; rename one of them");
            return;
        }
        if (info.DisplayName.empty())
            info.DisplayName = info.Name;
        m_Components.push_back(std::move(info));
    }

    GameModuleRegistry::SystemBuilder GameModuleRegistry::AddSystem(std::string name, SystemScheduler::ExecFn exec)
    {
        if (name.empty())
            RecordError("a system was registered without a name");
        else if (!exec)
            RecordError("system '" + name + "' was registered without a function");
        else if (std::ranges::any_of(m_Systems, [&name](const GameSystemInfo& system)
                                     { return system.Name == name; }))
            RecordError("system '" + name + "' is registered twice");

        // The record is appended even after an error so the returned builder has
        // something to write to; a registry with errors is never installed.
        GameSystemInfo& system = m_Systems.emplace_back();
        system.Name = std::move(name);
        system.Exec = std::move(exec);
        return SystemBuilder(*this, m_Systems.size() - 1);
    }

    void GameModuleRegistry::AddCommandInfo(GameCommandInfo info)
    {
        if (info.Name.empty())
        {
            RecordError("a command was registered without a name");
            return;
        }
        if (FindCommand(info.Name))
        {
            RecordError("command '" + info.Name + "' is registered twice");
            return;
        }
        if (!info.Validate || !info.Apply)
        {
            RecordError("command '" + info.Name + "' needs both a validator and an apply function");
            return;
        }
        m_Commands.push_back(std::move(info));
    }

    std::string GameStateDigest::ToString() const
    {
        if (SchemaFingerprint)
            return std::format("{}-v{}@{:016x}:{:016x}", Scheme, Version, *SchemaFingerprint, Value);
        return std::format("{}-v{}:{:016x}", Scheme, Version, Value);
    }

    void GameModuleRegistry::SetSaveVersion(u32 version, u32 oldest)
    {
        if (version == 0)
        {
            RecordError("a save version must be at least 1");
            return;
        }
        if (oldest > version)
        {
            RecordError("the oldest save version still read is newer than the one written");
            return;
        }
        if (m_SaveVersionSet)
        {
            RecordError("the save version is set twice; a module has one");
            return;
        }
        m_SaveVersion = version;
        m_OldestSaveVersion = oldest == 0 ? version : oldest;
        m_SaveVersionSet = true;
    }

    void GameModuleRegistry::AddLoadedContent(std::string fingerprint)
    {
        if (fingerprint.empty())
        {
            RecordError("older content is named by its fingerprint, which is not empty");
            return;
        }
        m_LoadedContent.push_back(std::move(fingerprint));
    }

    std::string GameModuleRegistry::DescribeLoadedSaveVersions() const
    {
        return m_OldestSaveVersion == m_SaveVersion ? std::to_string(m_SaveVersion) : std::format("{} to {}", m_OldestSaveVersion, m_SaveVersion);
    }

    void GameModuleRegistry::SetStateDigest(GameStateDigestFn digest)
    {
        if (!digest)
        {
            RecordError("a state digest was registered without a function");
            return;
        }
        if (m_StateDigest)
        {
            RecordError("a state digest is registered twice; a module has at most one");
            return;
        }
        m_StateDigest = std::move(digest);
    }

    void GameModuleRegistry::SetWorldStart(GameWorldStartFn start)
    {
        if (!start || m_WorldStart)
        {
            RecordError("a module must register a valid world start callback at most once");
            return;
        }
        m_WorldStart = start;
    }

    void GameModuleRegistry::StartWorld(Scene& scene) const
    {
        if (m_WorldStart)
            m_WorldStart(scene);
    }

    void GameModuleRegistry::SetWorldRebase(GameWorldRebaseFn rebase)
    {
        if (!rebase || m_WorldRebase)
        {
            RecordError("a module must register a valid world rebase callback at most once");
            return;
        }
        m_WorldRebase = rebase;
    }

    void GameModuleRegistry::RebaseWorld(Scene& scene, const glm::vec3& shift) const
    {
        if (m_WorldRebase)
            m_WorldRebase(scene, shift);
    }

    void GameModuleRegistry::SetRestorePresentation(GameRestorePresentationFn restore)
    {
        if (!restore || m_RestorePresentation)
        {
            RecordError("a module must register a valid checkpoint presentation callback at most once");
            return;
        }
        m_RestorePresentation = restore;
    }

    void GameModuleRegistry::RestorePresentation(Scene& scene) const
    {
        if (m_RestorePresentation)
            m_RestorePresentation(scene);
    }

    void GameModuleRegistry::SetLoadPresentation(GameLoadPresentationFn load)
    {
        if (!load || m_LoadPresentation)
        {
            RecordError("a module must register a valid scene-load presentation callback at most once");
            return;
        }
        m_LoadPresentation = load;
    }

    void GameModuleRegistry::LoadPresentation(Scene& scene) const
    {
        if (m_LoadPresentation)
            m_LoadPresentation(scene);
    }

    void GameModuleRegistry::SetFramePresentation(GameFramePresentationFn present)
    {
        if (!present || m_FramePresentation)
        {
            RecordError("a module must register a valid frame presentation callback at most once");
            return;
        }
        m_FramePresentation = present;
    }

    void GameModuleRegistry::PresentFrame(Scene& scene, f32 frameSeconds) const
    {
        if (m_FramePresentation)
            m_FramePresentation(scene, frameSeconds);
    }

    void GameModuleRegistry::AddPackagedContent(std::string path)
    {
        if (path.empty())
        {
            RecordError("packaged content needs a path");
            return;
        }
        if (std::ranges::find(m_PackagedContent, path) == m_PackagedContent.end())
            m_PackagedContent.push_back(std::move(path));
    }

    void GameModuleRegistry::SetNewWorld(GameNewWorldFn newWorld)
    {
        if (!newWorld || m_NewWorld)
        {
            RecordError("a module must register a valid new-world callback at most once");
            return;
        }
        m_NewWorld = std::move(newWorld);
    }

    void GameModuleRegistry::NewWorld(Scene& scene, const GameNewWorldParams& params) const
    {
        if (m_NewWorld)
            m_NewWorld(scene, params);
    }

    void GameModuleRegistry::SetReplayHooks(GameReplayHooks hooks)
    {
        if (!hooks.IsComplete() || m_ReplayHooks.IsComplete())
        {
            RecordError("a module must register replay hooks with an instant and a drive, at most once");
            return;
        }
        m_ReplayHooks = std::move(hooks);
    }

    void GameModuleRegistry::SetAppShell(GameAppShellHooks hooks)
    {
        if (!hooks.Start)
        {
            RecordError("an app shell needs a start function");
            return;
        }
        if (m_AppShell.Start)
        {
            RecordError("an app shell is registered twice; a module has at most one");
            return;
        }
        m_AppShell = hooks;
    }

    void GameModuleRegistry::SetFixtureHooks(GameFixtureHooks hooks)
    {
        if (!hooks.Prepare || !hooks.ReadWork || !hooks.Inspect)
        {
            RecordError("a fixture runner needs prepare, work and inspect functions");
            return;
        }
        if (m_FixtureHooks.Prepare)
        {
            RecordError("fixture hooks are registered twice; a module has at most one set");
            return;
        }
        m_FixtureHooks = std::move(hooks);
    }

    void GameModuleRegistry::AddStateView(GameStateViewDecl view)
    {
        if (view.Name.empty())
        {
            RecordError("a state view was registered without a name");
            return;
        }
        if (FindStateView(view.Name))
        {
            RecordError("state view '" + view.Name + "' is registered twice");
            return;
        }
        if (view.Columns.empty())
        {
            RecordError("state view '" + view.Name + "' declares no columns");
            return;
        }
        for (sizet i = 0; i < view.Columns.size(); ++i)
        {
            if (view.Columns[i].Name.empty())
            {
                RecordError("state view '" + view.Name + "' declares a column without a name");
                return;
            }
            for (sizet j = 0; j < i; ++j)
            {
                if (view.Columns[j].Name == view.Columns[i].Name)
                {
                    RecordError("state view '" + view.Name + "' declares column '" + view.Columns[i].Name + "' twice");
                    return;
                }
            }
        }
        m_StateViews.push_back(std::move(view));
    }

    void GameModuleRegistry::AddScriptBinding(std::string qualifiedManagedName, const void* function)
    {
        if (qualifiedManagedName.empty() || !function)
        {
            RecordError("a script binding was registered without a name or without a function");
            return;
        }
        if (std::ranges::any_of(m_ScriptBindings, [&qualifiedManagedName](const GameScriptBinding& binding)
                                { return binding.QualifiedName == qualifiedManagedName; }))
        {
            RecordError("script binding '" + qualifiedManagedName + "' is registered twice");
            return;
        }
        m_ScriptBindings.push_back({ std::move(qualifiedManagedName), function });
    }

    GameComponentInfo* GameModuleRegistry::FindComponentByType(entt::id_type typeHash)
    {
        const auto it = std::ranges::find_if(m_Components, [typeHash](const GameComponentInfo& info)
                                             { return info.TypeHash == typeHash; });
        return it != m_Components.end() ? &*it : nullptr;
    }

    void GameModuleRegistry::SetSaveGameSerializerByType(entt::id_type typeHash,
                                                         std::function<void(FArchive&, void*)> serialize)
    {
        GameComponentInfo* info = FindComponentByType(typeHash);
        if (!info)
        {
            RecordError("SetSaveGameSerializer was called for a component type that is not registered; call "
                        "RegisterGeneratedGameComponents first");
            return;
        }
        if (info->SerializeSaveGame || !info->SaveGameExclusionReason.empty())
        {
            RecordError("component '" + info->Name + "' declares its save-game behaviour twice");
            return;
        }
        if (!serialize)
        {
            RecordError("component '" + info->Name + "' was given an empty save-game serializer");
            return;
        }
        info->SerializeSaveGame = std::move(serialize);
    }

    void GameModuleRegistry::ExcludeFromSaveGamesByType(entt::id_type typeHash, std::string reason)
    {
        GameComponentInfo* info = FindComponentByType(typeHash);
        if (!info)
        {
            RecordError("ExcludeFromSaveGames was called for a component type that is not registered; call "
                        "RegisterGeneratedGameComponents first");
            return;
        }
        if (info->SerializeSaveGame || !info->SaveGameExclusionReason.empty())
        {
            RecordError("component '" + info->Name + "' declares its save-game behaviour twice");
            return;
        }
        if (reason.empty())
        {
            RecordError("component '" + info->Name + "' is excluded from save-games without a reason");
            return;
        }
        info->SaveGameExclusionReason = std::move(reason);
    }

    void GameModuleRegistry::SetContentScheme(std::string scheme)
    {
        if (scheme.empty())
        {
            RecordError("SetContentScheme: the content scheme has no name");
            return;
        }
        if (!m_ContentScheme.empty())
        {
            RecordError("SetContentScheme: the content scheme is already '" + m_ContentScheme + "'");
            return;
        }
        m_ContentScheme = std::move(scheme);
    }

    void GameModuleRegistry::AddContentType(ContentTypeSchema schema)
    {
        if (schema.Type.IsEmpty())
        {
            RecordError("AddContentType: a content type has no name");
            return;
        }
        for (const ContentTypeSchema& existing : m_ContentTypes)
        {
            if (existing.Type == schema.Type)
            {
                RecordError("AddContentType: content type '" + schema.Type.ToStdString() + "' is registered twice");
                return;
            }
        }
        m_ContentTypes.Add(std::move(schema));
    }

    void GameModuleRegistry::FinishRegistration()
    {
        if (m_FixtureHooks.Prepare && !m_StateDigest)
            RecordError("a module with fixture hooks must register a state digest");

        if (!m_ContentTypes.IsEmpty())
        {
            if (m_ContentScheme.empty())
                RecordError("the module declares content types but no content scheme; call SetContentScheme(\"<game>-content\") in RegisterGameModule");
            // A schema mistake (a reference to an undeclared type, a default outside
            // its own range) is code, so it refuses the module at start-up instead
            // of waiting for the first content load.
            const auto check = ContentDatabase::Build(m_ContentScheme, GetContentTypes(), {});
            for (const ContentError& error : check.Errors)
                RecordError("content schema: " + error.Format());
        }

        for (const GameComponentInfo& info : m_Components)
        {
            if (!info.SerializeSaveGame && info.SaveGameExclusionReason.empty())
                RecordError("component '" + info.Name +
                            "' does not say how it behaves in save-games; call SetSaveGameSerializer<" + info.Name +
                            ">(...) or ExcludeFromSaveGames<" + info.Name + ">(\"why\") in RegisterGameModule");
        }
    }

    const GameComponentInfo* GameModuleRegistry::FindComponent(std::string_view name) const
    {
        const auto it = std::ranges::find_if(m_Components, [name](const GameComponentInfo& info)
                                             { return info.Name == name; });
        return it != m_Components.end() ? &*it : nullptr;
    }

    const GameComponentInfo* GameModuleRegistry::FindComponentBySaveGameHash(u32 hash) const
    {
        const auto it = std::ranges::find_if(m_Components, [hash](const GameComponentInfo& info)
                                             { return info.SaveGameHash == hash; });
        return it != m_Components.end() ? &*it : nullptr;
    }

    const GameCommandInfo* GameModuleRegistry::FindCommand(std::string_view name) const
    {
        const auto it = std::ranges::find_if(m_Commands, [name](const GameCommandInfo& info)
                                             { return info.Name == name; });
        return it != m_Commands.end() ? &*it : nullptr;
    }

    const GameStateViewDecl* GameModuleRegistry::FindStateView(std::string_view name) const
    {
        const auto it = std::ranges::find_if(m_StateViews, [name](const GameStateViewDecl& view)
                                             { return view.Name == name; });
        return it != m_StateViews.end() ? &*it : nullptr;
    }
} // namespace OloEngine
