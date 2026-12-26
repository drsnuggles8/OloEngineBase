#include "OloEnginePCH.h"

#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Project/ProjectSerializer.h"

#include <system_error>

namespace OloEngine
{
    namespace
    {
        // True when `path` begins with every component of `prefix`, compared
        // exactly (case-sensitively) on every platform. The spelling of the first
        // component is what picks the base, so "assets/..." must not match an
        // "Assets" asset directory even on a case-insensitive filesystem.
        bool StartsWithComponents(const std::filesystem::path& path, const std::filesystem::path& prefix)
        {
            auto it = path.begin();
            bool any = false;
            for (const std::filesystem::path& component : prefix)
            {
                if (component.empty() || component == ".")
                    continue;
                if (it == path.end() || it->generic_string() != component.generic_string())
                    return false;
                ++it;
                any = true;
            }
            return any;
        }
    } // namespace

    std::filesystem::path ResolveContentPath(std::string_view storedPath)
    {
        if (storedPath.empty())
            return {};

        const std::filesystem::path path(storedPath);
        if (!path.is_relative())
            return path;

        // The path's own spelling picks exactly ONE base; nothing is probed. Probing
        // both bases was ambiguous: on a case-insensitive filesystem the engine path
        // "assets/models/CesiumMan/CesiumMan.gltf" (OloEditor/assets/...) also names
        // SandboxProject/Assets/Models/CesiumMan/..., and the base tried first won.
        //   - "<AssetDirectory>/..." (exact case, e.g. "Assets/...") -> the project directory;
        //   - "../..." -> the project directory: the asset registry keys content outside
        //     the project that way ("../assets/textures/pbr/wall/albedo.png");
        //   - anything else ("assets/...", "Resources/...") -> the working directory.
        const Ref<Project> project = Project::GetActive();
        // ProjectSerializer stores AssetDirectory canonicalised to an absolute path, so
        // compare the stored path against its spelling RELATIVE to the project ("Assets").
        // std::filesystem::relative canonicalises both sides, so a drive-letter or case
        // difference between the two absolute spellings does not break the match.
        std::filesystem::path assetDirectory;
        if (project)
        {
            assetDirectory = project->GetConfig().AssetDirectory;
            if (assetDirectory.is_absolute())
            {
                std::error_code relativeError;
                assetDirectory = std::filesystem::relative(assetDirectory, project->GetDirectory(), relativeError);
                if (relativeError)
                    assetDirectory.clear();
            }
        }
        const bool projectRooted =
            project && (StartsWithComponents(path, assetDirectory) || *path.begin() == "..");

        std::filesystem::path resolved;
        std::string base;
        if (projectRooted)
        {
            resolved = project->GetDirectory() / path;
            base = "the active project directory '" + project->GetDirectory().string() + "'";
        }
        else
        {
            resolved = path;
            std::error_code cwdError;
            base = "the working directory '" + std::filesystem::current_path(cwdError).string() + "'";
            if (!project && *path.begin() == "Assets")
                base += " (no project is open to resolve an 'Assets/...' path against)";
        }

        std::error_code ec;
        if (std::filesystem::exists(resolved, ec) && !ec)
            return resolved;

        // Not under the one base the path names. Say so and refuse: handing the
        // relative path to a loader anyway would read it against whatever the
        // working directory is, the silent failure this helper exists to remove
        // (#1067, #1496).
        OLO_CORE_ERROR("ResolveContentPath: '{}' does not exist under {}; refusing to open it. Project content is "
                       "spelled '<AssetDirectory>/...' (e.g. 'Assets/...'), engine content 'assets/...' relative to "
                       "the working directory",
                       storedPath, base);
        return {};
    }

    namespace
    {
        // The refusal ADR 0027 §4 asks for. A project that names a native game
        // module can only be opened by a binary linked with that module: any other
        // binary would load its scenes without the game components it cannot see
        // and write them back out without them. Returns false, with the sentence
        // for the user in `outError`, when the project must not be opened.
        bool CanOpenWithLinkedGameModule(const ProjectConfig& config, const std::string& where, std::string& outError)
        {
            std::string reason;
            if (GameModuleHost::CanSatisfy(config.GameModule, &reason))
                return true;
            outError = "Cannot open project '" + config.Name + "' (" + where + "): " + reason + ".";
            OLO_CORE_ERROR("{}", outError);
            return false;
        }
    } // namespace

    Ref<Project> Project::New()
    {
        s_ActiveProject = Ref<Project>::Create();
        GameModuleHost::SetRequiredModule({});
        return s_ActiveProject;
    }

    Ref<Project> Project::NewInMemory(const std::filesystem::path& directory, const ProjectConfig& config)
    {
        s_LastLoadError.clear();
        if (!CanOpenWithLinkedGameModule(config, directory.string(), s_LastLoadError))
            return nullptr;

        Ref<Project> project = Ref<Project>::Create();
        project->m_Config = config;
        project->m_ProjectDirectory = directory;
        s_ActiveProject = project;
        GameModuleHost::SetRequiredModule(config.GameModule);
        return s_ActiveProject;
    }

    void Project::Unload()
    {
        s_AssetManager = nullptr;
        s_ActiveProject = nullptr;
        GameModuleHost::SetRequiredModule({});
    }

    void Project::RestoreActive(const Ref<Project>& project, const Ref<AssetManagerBase>& assetManager)
    {
        s_AssetManager = assetManager;
        s_ActiveProject = project;
        // The project being put back was opened by this binary, so its module
        // requirement was satisfiable then; if the linked module has changed since
        // (a test's scoped module ended), the host simply reports none active.
        GameModuleHost::SetRequiredModule(project ? std::string_view(project->m_Config.GameModule) : std::string_view());
    }

    Ref<Project> Project::Load(const std::filesystem::path& path, bool shutdownPreviousAssets)
    {
        Ref<Project> project = Ref<Project>::Create();
        s_LastLoadError.clear();

        ProjectSerializer serializer(project);
        if (serializer.Deserialize(path))
        {
            // Before anything global changes (the physics settings below, the
            // previous project's assets): a refused project leaves the open one
            // exactly as it was.
            if (!CanOpenWithLinkedGameModule(project->m_Config, path.string(), s_LastLoadError))
                return nullptr;
            serializer.ApplyPhysicsSettings();

            if (shutdownPreviousAssets && s_AssetManager)
            {
                s_AssetManager->Shutdown();
                s_AssetManager = nullptr;
            }
            project->m_ProjectDirectory = path.parent_path();
            project->m_ProjectFile = path;
            s_ActiveProject = project;
            GameModuleHost::SetRequiredModule(project->m_Config.GameModule);
            return s_ActiveProject;
        }

        s_LastLoadError = "Cannot open project file '" + path.string() + "': it is missing or malformed (see the log).";
        return nullptr;
    }

    bool Project::SaveActive(const std::filesystem::path& path)
    {
        if (ProjectSerializer serializer(s_ActiveProject); serializer.Serialize(path))
        {
            s_ActiveProject->m_ProjectDirectory = path.parent_path();
            s_ActiveProject->m_ProjectFile = path;
            return true;
        }

        return false;
    }
} // namespace OloEngine
