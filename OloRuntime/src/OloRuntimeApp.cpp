#include "OloEnginePCH.h"
#include "OloEngine.h"
// A player starts the game again after a crash, and sends the log then: ten runs with this one.
#define OLO_KEPT_LOGS 9
#include "OloEngine/Core/EntryPoint.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPack.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Core/BuildInfo.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/InputAction.h"
#include "OloEngine/Core/InputActionManager.h"
#include "OloEngine/Core/InputActionSerializer.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Debug/CrashReporterPlatform.h"
#include "OloEngine/Events/KeyEvent.h"
#include "OloEngine/Networking/Core/NetworkManager.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameModuleLink.h"
#include "OloEngine/Project/GameModule/GameWorld.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Project/ProjectSelection.h"
#include "OloEngine/Project/ProjectSerializer.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Scripting/Lua/LuaScriptEngine.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ScenePipelineGate.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Scene/ScenePipelineContent.h"
#include "OloEngine/UI/RuntimeInputRebindMenu.h"
#include "OloEngine/UI/UINavigationSystem.h"

#include <filesystem>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>
#include <utility>
#include <imgui.h>
#include <yaml-cpp/yaml.h>
#include "RuntimeLoadingScreen.h"

namespace OloEngine
{
    namespace
    {
        // The player's settings, read before the window exists when the package's manifest
        // names the game (issue #1759), so the window opens in the player's mode. The runtime
        // layer installs them once the project confirms the name.
        struct EarlyUserSettings
        {
            std::string Game;
            std::filesystem::path Path;
            UserSettingsLoadResult Loaded;
        };
        std::optional<EarlyUserSettings> s_EarlyUserSettings;
        // The open project's tier as authored, before the player's settings replaced it: what a
        // player's graphics choice resolves against (UserGraphicsSettings::Resolve).
        std::optional<QualityTieringSettings> s_ProjectTiering;
        // The display settings the window last took, none after it refused some.
        std::optional<UserDisplaySettings> s_AppliedDisplay;

        void ApplyDisplay(const UserDisplaySettings& display)
        {
            const bool applied = ApplyUserDisplaySettings(Application::Get().GetWindow(), display, s_AppliedDisplay);
            UserSettings::ReportDisplayApplied(applied);
            s_AppliedDisplay = applied ? std::optional(display) : std::nullopt;
        }

        // --windowed, --borderless and --fullscreen choose this session's window mode over the
        // saved one; the menu then shows it, and a save keeps the saved one until the player
        // picks a mode (UserSettings::Save).
        [[nodiscard]] std::optional<WindowMode> SessionWindowMode(const ApplicationCommandLineArgs& args)
        {
            if (args.Contains("--windowed"))
                return WindowMode::Windowed;
            if (args.Contains("--borderless"))
                return WindowMode::BorderlessFullscreen;
            if (args.Contains("--fullscreen"))
                return WindowMode::ExclusiveFullscreen;
            return std::nullopt;
        }

        [[nodiscard]] UserSettingsLoadResult LoadUserSettings(const std::filesystem::path& path, const ApplicationCommandLineArgs& args)
        {
            UserSettingsLoadResult loaded = UserSettings::LoadFromFile(path);
            if (const auto mode = SessionWindowMode(args))
            {
                OLO_CORE_INFO("[Settings] {} for this session (command line)", ToString(*mode));
                loaded.SavedWindowMode = loaded.Settings.Display.Mode;
                loaded.Settings.Display.Mode = *mode;
            }
            return loaded;
        }

        // Settings changed in the menu, applied at the top of a frame (outside a Vulkan frame's
        // recording, which a window resize must not happen inside).
        void ApplyChangedUserSettings(const UserSettingsData& settings)
        {
            ApplyDisplay(settings.Display);
            ApplyUserAudioSettings(settings.Audio);
            if (auto project = Project::GetActive())
            {
                auto& tiering = project->GetConfig().QualityTiering;
                tiering = settings.Graphics.Resolve(s_ProjectTiering.value_or(tiering));
                if (Renderer3D::HasInitialized())
                    SceneTransition::ApplyQualityTier(tiering);
            }
            OLO_CORE_INFO("[Settings] Applied: {} {}x{}, vsync {}, graphics {}, master volume {:.2f}", ToString(settings.Display.Mode),
                          Application::Get().GetWindow().GetWidth(), Application::Get().GetWindow().GetHeight(),
                          settings.Display.VSync ? "on" : "off", QualityPresetToString(settings.Graphics.Preset), settings.Audio.MasterVolume);
        }
    } // namespace

    /**
     * @brief Runtime game layer — loads an asset pack and runs the start scene
     *
     * This is the main layer for standalone game builds. It:
     * 1. Loads the asset pack from the game directory
     * 2. Deserializes and starts the configured start scene
     * 3. Runs the scene loop (physics, scripts, rendering) each frame
     * 4. Handles window events (resize, close)
     */
    class RuntimeLayer : public Layer
    {
      public:
        explicit RuntimeLayer(std::unique_ptr<RuntimeLoadingScreen> loading)
            : Layer("RuntimeLayer"), m_Loading(std::move(loading)) {}

        void OnAttach() override
        {
            if (CloseIfCancelled())
                return;
            const auto commandLine = Application::Get().GetSpecification().CommandLineArgs;
            const bool verifyPackage = commandLine.Contains("--verify-package");
            if (!verifyPackage && !m_Loading)
            {
                // Projects without an app shell keep their initial clear.
                RenderCommand::SetClearColor({ 0.1f, 0.1f, 0.1f, 1.0f });
                RenderCommand::Clear();
                Application::Get().GetWindow().SwapBuffers();
            }
            const auto launch = ParseProjectLaunchArguments(commandLine.Count, commandLine.Args);
            if (!launch.MissingValueFor.empty())
            {
                Application::Get().CloseWithFailure("[Runtime] Missing path after " + std::string(launch.MissingValueFor));
                return;
            }

            const auto& workingDirectory = Application::GetStartupWorkingDirectory();
            const auto selection = ResolveProjectSelection(launch, workingDirectory);
            if (selection.Path.empty())
            {
                // ResolveProjectSelection has logged why (an ambiguous scene path).
                Application::Get().CloseWithFailure("[Runtime] No project to open (see the log above)");
                return;
            }
            const std::filesystem::path packPath = "Assets/AssetPack.olopack";
            const bool usePackage = selection.Source == ProjectSelectionSource::SandboxFallback &&
                                    HasPackagedLayout(packPath, selection.Path);
            if (verifyPackage && (!usePackage || !launch.Scene.empty()))
            {
                Application::Get().CloseWithFailure("[Runtime] Package verification requires a packaged working directory.");
                return;
            }

            // Mount an in-memory project rooted at the game directory BEFORE
            // anything loads. A shipped game has no .oloproj — the build
            // pipeline flattens it into game.manifest + the asset pack — but the
            // engine still resolves asset-relative paths through the Project
            // statics, which assert without an active project. The one that
            // bites hardest is `Scene::OnRuntimeStart`'s Lua sweep
            // (`Project::GetAssetFileSystemPath(LuaScriptComponent::ScriptFile)`):
            // without this, a shipped game died the instant it loaded a scene
            // carrying a Lua script, so Lua scripting was editor-only. The
            // asset root mirrors the layout the build pipeline writes —
            // `<game>/Assets/<asset-relative path>` — which is where
            // CopyScriptFiles puts the loose .lua files.
            //
            // The manifest is read once here and handed to each consumer, so
            // the project config, the start scene and the rendering mode can't
            // disagree about what the file said.
            LaunchProgressChannel::Report({ "Opening game files", 0, 4 });
            LaunchTimeline::Mark("manifest_begin");
            std::string manifestError;
            const YAML::Node manifest = usePackage ? LoadGameManifest(manifestError) : YAML::Node{};
            if (!manifestError.empty())
            {
                // A manifest that exists but cannot be read is not "no manifest":
                // starting without it would skip what it requires (its native game
                // module, issue #1731) and pick a start scene by guesswork.
                Application::Get().CloseWithFailure(manifestError);
                return;
            }

            // Build identity (#894) — read from the manifest first so a shipped
            // build (which may be OLDER than the engine that's now reading it,
            // if a player keeps a stale copy) reports the identity it was
            // PACKAGED with, not whatever this binary happens to be. Falls back
            // to this binary's own BuildInfo when the manifest predates the
            // BuildId field.
            const auto buildId = ReadBuildField(manifest, "BuildId", BuildInfo::GetBuildId());
            const auto commit = ReadBuildField(manifest, "Commit", BuildInfo::GetGitHash());
            OLO_CORE_INFO("[Runtime] Build: {}", buildId);
            OLO_CORE_INFO("[Runtime] Commit: {}", commit);

            if (usePackage)
            {
                LaunchTimeline::Mark("mount_begin");
                if (std::string mountError; !MountGameProject(manifest, workingDirectory, mountError))
                {
                    Application::Get().CloseWithFailure(mountError);
                    return;
                }
                LaunchProgressChannel::Report({ "Opening game files", 1, 4 });
                LaunchTimeline::Mark("pack_begin");
                auto assets = Ref<RuntimeAssetManager>::Create();
                Project::SetAssetManager(assets);
                if (std::filesystem::is_regular_file(packPath) && assets->LoadAssetPack(packPath))
                {
                    OLO_CORE_INFO("[Runtime] Asset pack loaded successfully");
                }
                else if (verifyPackage)
                {
                    Application::Get().CloseWithFailure("[Runtime] Package verification could not open the asset pack.");
                    return;
                }
                else if (!std::filesystem::exists(packPath))
                {
                    OLO_CORE_WARN("[Runtime] No asset pack found at: {}", packPath.string());
                }
            }
            else
            {
                const auto project = Project::Load(selection.Path);
                if (!project)
                {
                    Application::Get().CloseWithFailure(Project::GetLastLoadError());
                    return;
                }
                auto assets = Ref<EditorAssetManager>::Create();
                assets->Initialize(/*startFileWatcher=*/false);
                Project::SetAssetManager(assets);
                OLO_CORE_INFO("[Runtime] Opened project '{}' at '{}'", project->GetConfig().Name, selection.Path.string());
            }

            // Match the editor's project-relative string tables for loose and
            // packaged projects before starting scripts or binding UI text.
            LaunchTimeline::Mark("assets_ready");
            const auto locales = Project::GetAssetDirectory() / "localization";
            if (std::error_code ec; std::filesystem::is_directory(locales, ec))
            {
                LocalizationManager::Initialize(locales);
                const auto locale = LocalizationManager::NegotiateLocale();
                if (!locale.empty())
                    (void)LocalizationManager::SetCurrentLocale(locale);
            }

            const auto& config = Project::GetActive()->GetConfig();
            InstallUserSettings(config.Name, !verifyPackage);
            LaunchProgressChannel::Report({ "Opening game files", 2, 4 });
            LaunchTimeline::Mark("assembly_begin");
            const bool scriptLoaded = ScriptEngine::SetProjectAssembly(config.ScriptModulePath);
            LaunchTimeline::Mark("assembly_end");
            SaveGameManager::Initialize();
            m_InputActionsPath = Project::GetInputActionMapPath();
            m_SceneRoot = usePackage ? workingDirectory : Project::GetAssetDirectory();

            std::filesystem::path startScenePath = usePackage ? FindStartScene(manifest) : config.StartScene;
            if (!launch.Scene.empty())
                startScenePath = workingDirectory / launch.Scene;
            // The active game module's front end, if it has one (GameAppShell.h,
            // issue #1983). It sees the launch before the start scene opens and
            // may refuse it, also under --verify-package, where it never runs.
            if (const auto* module = GameModuleHost::GetActive(); module && module->GetAppShell())
            {
                TArray<std::string_view> arguments;
                for (int i = 1; i < commandLine.Count; ++i)
                {
                    if (commandLine.Args[i] != nullptr)
                        arguments.Add(commandLine.Args[i]);
                }
                const auto* shell = module->GetAppShell();
                const GameAppShellLaunch shellLaunch{ buildId, commit, startScenePath, { arguments.GetData(), static_cast<sizet>(arguments.Num()) }, scriptLoaded, !verifyPackage };
                FString reason;
                LaunchProgressChannel::Report({ "Opening game files", 3, 4 });
                LaunchTimeline::Mark("shell_begin");
                switch (shell->Start(shellLaunch, reason))
                {
                    case GameAppShellStart::Refused:
                        Application::Get().CloseWithFailure(reason.IsEmpty() ? std::string("[Runtime] The game module's app shell refused this launch.")
                                                                             : std::string(reason.ToView()));
                        return;
                    case GameAppShellStart::Active:
                        // A package check never runs the shell (GameAppShell.h);
                        // a shell that starts anyway has broken that contract. It
                        // did start, so it is closed before the runtime exits.
                        if (verifyPackage)
                        {
                            if (shell->Close)
                                shell->Close();
                            Application::Get().CloseWithFailure("[Runtime] The game module's app shell started under --verify-package.");
                            return;
                        }
                        LaunchTimeline::Mark("shell_ready");
                        m_AppShellStarted = true;
                        break;
                    case GameAppShellStart::Inactive:
                        break;
                }
            }
            if (startScenePath.empty())
            {
                Application::Get().CloseWithFailure("[Runtime] No scene files found. Cannot start game.");
                return;
            }

            OLO_CORE_INFO("[Runtime] Loading start scene: {}", startScenePath.string());
            if (verifyPackage)
            {
                if (!config.ScriptModulePath.empty() && (!scriptLoaded || ScriptEngine::GetEntityClasses().empty()))
                {
                    Application::Get().CloseWithFailure("[Runtime] Package verification could not load script classes.");
                    return;
                }
                if (const auto loaded = SceneTransition::LoadSceneFile(startScenePath, /*requirePrimaryCamera=*/true); !loaded)
                {
                    Application::Get().CloseWithFailure(std::string(loaded.Error.ToView()));
                    return;
                }
                OLO_CORE_INFO("[Runtime] Package verified: {}", startScenePath.filename().string());
                Application::Get().Close();
                return;
            }

            if (CloseIfCancelled())
                return;
            // Determine rendering mode from manifest
            m_Is3DMode = ReadIs3DModeFromManifest(manifest);

            if (m_Is3DMode)
            {
                // Initialize 3D rendering systems (render graph, UBOs, IBL, etc.)
                // Guard on HasInitialized() ("Init ran"), not IsInitialized()
                // ("render graph ready"): if Init already ran at a 0x0 size the
                // graph isn't built yet, but re-running Init would double-init the
                // one-shot singletons. The OnWindowResize below completes the build.
                if (!Renderer3D::HasInitialized())
                {
                    LaunchTimeline::Mark("renderer3d_begin");
                    Renderer3D::Init(&Application::Get().GetWindow());
                    LaunchTimeline::Mark("renderer3d_ready");
                    if (CloseIfCancelled())
                        return;
                }

                // A packaged game prefers a mesh that appears a frame or two
                // late to a frame that stalls on a pipeline compile (#1651,
                // decided 2026-10-28): a mesh component whose pipeline is
                // requested and still compiling is left out of the frame,
                // whole, and counted. The editor keeps creating synchronously.
                // OLO_PSO_SKIP_WHILE_COMPILING overrides either for an A/B.
                Renderer3D::SetDefaultPipelineNotReadyPolicy(PipelineNotReadyPolicy::SkipComponent);
                OLO_CORE_INFO("[PSO] a mesh whose pipeline is still compiling is {} (the runtime's default is to hold "
                              "it back; OLO_PSO_SKIP_WHILE_COMPILING=1|0 overrides)",
                              Renderer3D::GetPipelineNotReadyPolicy() == PipelineNotReadyPolicy::SkipComponent
                                  ? "held back until its pipelines exist"
                                  : "drawn at once, its pipeline created on the draw thread");

                // ...and it prefers a longer load to a first frame that waits
                // for terrain, water or foliage pipelines on the draw thread
                // (#1886, decided 2026-11-29): a scene being opened is held
                // behind the loading screen, or the scene it replaces, until
                // the pipelines it draws with exist, bounded by a timeout.
                // The editor keeps its first-frame hitch.
                // OLO_SCENE_PIPELINE_GATE overrides either for an A/B.
                ScenePipelineGate::SetEnabledByDefault(true);
                OLO_CORE_INFO("[PSO] a scene being opened is {} (the runtime's default is to wait, at most {:.0f} s; "
                              "OLO_SCENE_PIPELINE_GATE=1|0 and OLO_SCENE_PIPELINE_GATE_TIMEOUT_S override)",
                              ScenePipelineGate::IsEnabled() ? "presented once its pipelines exist"
                                                             : "presented at once, its first frame creating what is missing",
                              ScenePipelineGate::GetTimeoutSeconds());

                // Always ensure proper initial resize — this must run even if
                // Renderer3D was already initialized (e.g. via Renderer::Init
                // with PreferredRenderer == Renderer3D).
                const auto& window = Application::Get().GetWindow();
                u32 fbWidth = window.GetFramebufferWidth();
                u32 fbHeight = window.GetFramebufferHeight();
                if (fbWidth > 0 && fbHeight > 0)
                {
                    Renderer3D::OnWindowResize(fbWidth, fbHeight);
                }
            }
            // Lazy 3D initialization may have put a loading message in the title.
            Application::Get().GetWindow().SetTitle(Renderer::GetAPI() == RendererAPI::API::Vulkan
                                                        ? config.Name + " [Vulkan]"
                                                        : config.Name);

            // Input maps must exist before scene scripts receive OnCreate: the
            // Drift menu selects the Menu context there, and gameplay scripts
            // select Vehicle. The project-authored maps are shipped loose by
            // GameBuildPipeline so saved rebinds can overwrite the same path.
            LoadInputActions();
            UINavigationSystem::InstallDefaultMenuActions();

            // Load + start the runtime (physics, scripts, audio, animations).
            // Shares OpenScene with reload and script-driven scene switching
            // (issue #642), so the start scene is validated by exactly the same
            // rules a switched-to scene is. Under the scene pipeline gate the
            // start happens on the frame its pipelines are ready (#1886).
            if (!OpenScene(startScenePath))
            {
                // OpenScene has logged why the scene was refused.
                Application::Get().CloseWithFailure("[Runtime] Cannot start: the start scene '" + startScenePath.string() +
                                                    "' could not be opened (see the log above)");
                return;
            }

            if (m_PendingScene)
                OLO_CORE_INFO("[Runtime] Start scene loaded; it starts once its pipelines are ready");
            else
                OLO_CORE_INFO("[Runtime] Game started successfully");
        }

        // The player's settings (issue #1759): installed for the app shell's menus, and applied
        // to the window, the audio and the quality tier. A first launch keeps the project's own
        // tier; a saved file replaces it with the player's.
        void InstallUserSettings(const std::string& gameName, const bool interactive)
        {
            const auto& args = Application::Get().GetSpecification().CommandLineArgs;
            std::filesystem::path path;
            UserSettingsLoadResult loaded;
            if (s_EarlyUserSettings && s_EarlyUserSettings->Game == gameName)
            {
                path = std::move(s_EarlyUserSettings->Path);
                loaded = std::move(s_EarlyUserSettings->Loaded);
            }
            else
            {
                path = UserSettings::DefaultPath(gameName);
                loaded = LoadUserSettings(path, args);
            }
            s_EarlyUserSettings.reset();
            if (path.empty())
                OLO_CORE_WARN("[Settings] '{}' has no per-user settings directory on this machine; changed settings will not be kept",
                              gameName);

            auto& tiering = Project::GetActive()->GetConfig().QualityTiering;
            s_ProjectTiering = tiering;
            if (loaded.Source == UserSettingsSource::File)
                tiering = loaded.Settings.Graphics.Resolve(*s_ProjectTiering);
            else
                loaded.Settings.Graphics = UserGraphicsSettings::FromTier(tiering);
            UserSettings::Install(std::move(path), std::move(loaded));
            if (!interactive)
                return;

            const auto& settings = UserSettings::Get();
            ApplyDisplay(settings.Display);
            ApplyUserAudioSettings(settings.Audio);
            OLO_CORE_INFO("[Settings] {} {}x{}, vsync {}, graphics {}, master volume {:.2f}", ToString(settings.Display.Mode),
                          Application::Get().GetWindow().GetWidth(), Application::Get().GetWindow().GetHeight(),
                          settings.Display.VSync ? "on" : "off", QualityPresetToString(settings.Graphics.Preset), settings.Audio.MasterVolume);
        }

        // Restore project and player key bindings so rebinds persist across
        // restarts (issue #475). Generic Gameplay defaults are merged only for
        // hosts/content that still depend on them; authored contexts such as
        // Drift's Vehicle map remain intact for the settings panel to edit.
        void LoadInputActions()
        {
            if (std::filesystem::exists(m_InputActionsPath))
            {
                if (auto loaded = InputActionSerializer::DeserializeContexts(m_InputActionsPath); loaded && !loaded->empty())
                {
                    InputActionManager::ReplaceAllContextMaps(*loaded);

                    // Merge any MISSING default Gameplay actions into the loaded map while keeping
                    // the player's saved rebinds. This covers a fully-empty Gameplay context (never
                    // written because Save skips empty maps) AND a partially-populated one (a
                    // default action added in a newer build that the old save predates), so the
                    // generic gameplay and its F1 fallback always see the full set.
                    InputActionMap& gameplay = InputActionManager::GetActionMapMutable(InputContextType::Gameplay);
                    const InputActionMap defaults = CreateDefaultGameActions();
                    u32 addedDefaults = 0;
                    for (const auto& [name, action] : defaults.Actions)
                    {
                        if (!gameplay.HasAction(name))
                        {
                            gameplay.AddAction(action);
                            ++addedDefaults;
                        }
                    }
                    if (addedDefaults > 0)
                    {
                        OLO_CORE_WARN("[Runtime] Merged {} missing default Gameplay action(s) into loaded input bindings", addedDefaults);
                    }
                    else
                    {
                        OLO_CORE_INFO("[Runtime] Loaded input bindings from {}", m_InputActionsPath.string());
                    }
                    return;
                }
            }

            InputActionManager::SetActionMap(InputContextType::Gameplay, CreateDefaultGameActions());
            OLO_CORE_INFO("[Runtime] No saved input bindings — seeded default game actions");
        }

        void ToggleRebindMenu(std::optional<InputContextType> targetContext = std::nullopt)
        {
            if (!m_ActiveScene)
            {
                return;
            }

            if (m_RebindMenu.IsOpen())
            {
                if (targetContext)
                {
                    m_RebindMenu.Open(*m_ActiveScene, *targetContext, m_InputActionsPath);
                }
                else
                {
                    CloseRebindMenu();
                }
            }
            else
            {
                const InputContextType contextToEdit = targetContext.value_or(InputActionManager::GetInputContext());

                // Suppress gameplay input while remapping by pushing the Menu context; Open()
                // edits the caller-supplied target context rather than always Gameplay.
                InputActionManager::PushContext(InputContextType::Menu);
                m_MenuContextPushed = true;
                // The panel needs a visible cursor to click; restore the game's cursor on close.
                m_PrevCursorMode = Input::GetCursorMode();
                Input::SetCursorMode(CursorMode::Normal);
                m_RebindMenu.Open(*m_ActiveScene, contextToEdit == InputContextType::Menu ? InputContextType::Gameplay : contextToEdit,
                                  m_InputActionsPath);
            }
        }

        // Close the menu and undo the context/cursor changes made when it opened. Safe to call
        // whether the menu was closed by F1 or by its own Close button.
        void CloseRebindMenu()
        {
            m_RebindMenu.Close();
            if (m_MenuContextPushed)
            {
                InputActionManager::PopContext();
                m_MenuContextPushed = false;
                Input::SetCursorMode(m_PrevCursorMode);
            }
        }

        void OnDetach() override
        {
            if (const auto* shell = GetAppShell(); shell && shell->Close)
                shell->Close();
            m_AppShellStarted = false;
            // A scene still waiting for its pipelines never started: it is
            // only released.
            m_PendingScene.reset();
            m_DeferredRequest.reset();
            // Tears the menu down before the scene it built into goes away.
            StopActiveScene();
            // Before the renderer goes.
            m_LoadingPicture = nullptr;
            SaveGameManager::Shutdown();
            UserSettings::Uninstall();
        }

        void OnUpdate(Timestep const ts) override
        {
            m_ShellFrameUpdated = false;
            m_DeferFirstUpdate = false;
            if (CloseIfCancelled())
                return;
            // Integrate any assets the runtime asset thread finished loading in the
            // background. Done before the early-out so async loads still complete while
            // no scene is active (e.g. during a load transition).
            AssetManager::SyncWithAssetThread();

            // Changes are taken at the end of OnImGuiRender; this catches one made after it on a
            // frame whose ImGui pass did not run.
            QueueChangedUserSettings();

            // A Renderer3D::Init that ran at a 0x0 framebuffer leaves the frame
            // graph unbuilt until a non-zero resize. With no running scene yet
            // nothing below would make that call, and the pending scene's
            // content cannot be noted without the graph, so it is made here as
            // soon as the framebuffer has a size.
            if (m_Is3DMode && Renderer3D::HasInitialized() && !Renderer3D::IsInitialized())
            {
                const auto& window = Application::Get().GetWindow();
                if (const u32 w = window.GetFramebufferWidth(), h = window.GetFramebufferHeight(); w > 0 && h > 0)
                    Renderer3D::OnWindowResize(w, h);
            }

            // A scene being opened under the pipeline gate (#1886) becomes the
            // running one on the frame its pipelines are ready. Until then the
            // loading screen stays up, or the scene it replaces keeps running.
            PollPendingScene();

            // Let the selection frame present its loading panel before
            // starting even a synchronous GL load. No extra simulation tick
            // of the outgoing scene, and no nested swap on Vulkan.
            // OpenScene polls once already. Do this after PollPendingScene
            // so two consecutive ready samples always span two frames.
            if (m_Selection)
            {
                const auto selection = std::move(*m_Selection);
                m_Selection.reset();
                if (!OpenScene(selection.Path, selection.Slot, selection.NewGame, selection.Seed))
                {
                    LaunchTimeline::RefuseScene();
                    if (const auto* shell = GetAppShell(); shell && shell->SceneChanged)
                        shell->SceneChanged(selection.Path, /*started=*/nullptr);
                    m_Transition = false;
                    FinishLoading();
                    return;
                }
            }

            if (m_DeferFirstUpdate || (m_Transition && m_PendingScene))
                return;
            if (CloseIfCancelled() || !m_ActiveScene)
                return;

            // Handle window resize
            const auto& window = Application::Get().GetWindow();
            u32 width = window.GetFramebufferWidth();
            u32 height = window.GetFramebufferHeight();

            if (width > 0 && height > 0 && (width != m_ViewportWidth || height != m_ViewportHeight))
            {
                m_ViewportWidth = width;
                m_ViewportHeight = height;
                m_ActiveScene->OnViewportResize(width, height);

                if (m_Is3DMode && Renderer3D::HasInitialized())
                {
                    Renderer3D::OnWindowResize(width, height);
                }
            }

            // Update the scene (physics, scripts, rendering). Deterministic
            // fixed-timestep tick (issue #452): the raw frame delta `ts` is
            // accumulated and gameplay advances in fixed dt steps, rendering once.
            if (m_Loading && !m_PendingScene)
            {
                LaunchProgressChannel::Report({ "Drawing the first frame", 3, 4 });
                LaunchTimeline::ReportWork();
                LaunchTimeline::Mark("first_update_begin");
            }
            m_ActiveScene->OnUpdateRuntimeFixed(ts, Application::Get().GetFixedTimeStep());
            if (m_Loading && !m_PendingScene)
            {
                LaunchTimeline::Mark("first_update_end");
            }
            if (const auto* shell = GetAppShell(); shell && shell->Frame)
            {
                auto request = shell->Frame(*m_ActiveScene);
                switch (request.Action)
                {
                    case GameAppShellRequest::Kind::Fail:
                        Application::Get().CloseWithFailure(request.Reason.IsEmpty() ? std::string("[Runtime] The game module's app shell failed.")
                                                                                     : std::string(request.Reason.ToView()));
                        return;
                    case GameAppShellRequest::Kind::Quit:
                        Application::Get().Close();
                        return;
                    case GameAppShellRequest::Kind::OpenScene:
                    {
                        const auto path = SceneTransition::ResolveScenePath(request.Scene.ToView(), m_SceneRoot);
                        // One scene opens at a time: a request while another is
                        // still waiting for its pipelines is refused, never
                        // queued over it (GameAppShell.h).
                        if (m_PendingScene)
                        {
                            OLO_CORE_WARN("[Runtime] The app shell asked for '{}' while '{}' is still opening; refused",
                                          path.string(), m_PendingScene->Path.string());
                            if (shell->SceneChanged)
                                shell->SceneChanged(path, /*started=*/nullptr);
                            return;
                        }
                        LaunchTimeline::RequestScene(!request.SaveSlot.IsEmpty());
                        if (!m_Loading)
                        {
                            m_Loading = std::make_unique<RuntimeLoadingScreen>();
                            m_Loading->SetPicture(m_LoadingPicture);
                        }
                        LaunchProgressChannel::Report({ "Opening scene", 0, 4 });
                        m_Selection.emplace(Selection{ path, std::string(request.SaveSlot.ToView()), std::move(request.NewGame), request.Seed });
                        m_Transition = true;
                        return;
                    }
                    case GameAppShellRequest::Kind::None:
                        // Only after a full update of the new scene. A synchronous
                        // switch above still has the outgoing frame in the buffer.
                        m_ShellFrameUpdated = !m_PendingScene;
                        break;
                }
            }
            SaveGameManager::Tick(ts, *m_ActiveScene);

            // Drive networking AFTER the simulation step: on a client this polls the
            // transport (spawning/despawning replicated entities and running RPC
            // handlers on this thread) and advances snapshot interpolation; on a
            // listen server it also runs the replication tick, which must observe
            // the state the tick above just produced. Game thread only — see the
            // threading contract on NetworkManager.
            NetworkManager::Tick(ts);

            // A scene script can request the settings panel during its tick. Open
            // it only after the tick returns: Open() creates UI entities, which
            // would invalidate a live script/component view if done inline.
            if (const auto requestedContext = InputActionManager::ConsumeRebindMenuRequest())
            {
                ToggleRebindMenu(*requestedContext);
            }

            // Drive the in-game rebind menu AFTER the scene's UI input pass so its button
            // states and captured gamepad input are current this frame.
            if (m_RebindMenu.IsOpen())
            {
                m_RebindMenu.OnUpdate();
                // The menu may have closed itself via its Close button — route through the same
                // teardown as an F1 close so context/cursor restore isn't duplicated. Close() is a
                // no-op on the already-closed menu; CloseRebindMenu only pops if it pushed.
                if (!m_RebindMenu.IsOpen())
                {
                    CloseRebindMenu();
                }
            }

            // Handle script-triggered scene transitions at the END of the frame
            // (issue #642) — never mid-tick, since the swap destroys the scene
            // the requesting script is running in. A load and a reload are
            // mutually exclusive by construction (Scene's setters clear each
            // other), so the order of these two branches is not a precedence
            // rule, just a check order.
            if (m_ActiveScene->HasPendingSceneLoad())
            {
                const std::string request = m_ActiveScene->GetPendingSceneLoad();
                const std::string saveSlot = m_ActiveScene->GetPendingSceneLoadSaveSlot();
                m_ActiveScene->ClearPendingSceneLoad();
                if (!DeferWhileOpening(request, saveSlot, /*reload=*/false))
                    SwitchScene(request, saveSlot);
            }
            else if (m_ActiveScene->GetPendingReload())
            {
                m_ActiveScene->SetPendingReload(false);
                if (!DeferWhileOpening({}, {}, /*reload=*/true))
                    ReloadScene();
            }
        }

        // Settings changed this frame apply at the top of the next one, as a game-thread task:
        // Application::Run drains those before the next frame records, and a window resize
        // must not happen inside a Vulkan frame's recording.
        static void QueueChangedUserSettings()
        {
            if (auto changed = UserSettings::ConsumePendingApply())
                Tasks::EnqueueGameThreadTask([settings = std::move(*changed)]()
                                             { ApplyChangedUserSettings(settings); }, "ApplyUserSettings");
        }

        void OnImGuiRender() override
        {
            if (CloseIfCancelled())
                return;
            const bool waiting = m_DeferFirstUpdate || m_Selection || (m_PendingScene && (m_Transition || !m_ActiveScene));
            bool preparingOverlay = false;
            if (!waiting && m_ActiveScene && !m_PendingScene)
            {
                if (const auto* shell = GetAppShell(); shell && shell->Draw)
                {
                    // Draw records the styled menu for the NEXT scene UI pass.
                    // Cover the stale overlay and time the first actual draw.
                    preparingOverlay = shell->DrawOverlay && !m_OverlayPrepared;
                    shell->Draw();
                    m_OverlayPrepared = true;
                    if (m_ShellFrameUpdated && !preparingOverlay)
                        LaunchTimeline::Drawn(LaunchTimeline::Frame::Shell);
                }
                m_Transition = false;
                if (preparingOverlay && m_Loading)
                    m_Loading->Draw();
                FinishLoading();
            }
            QueueChangedUserSettings();
            if (!waiting)
                return;
            if (m_Loading)
            {
                m_Loading->Draw();
                return;
            }
            const ImGuiViewport* viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->Pos);
            ImGui::SetNextWindowSize(viewport->Size);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.1f, 0.1f, 0.1f, 1.0f));
            constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs |
                                               ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav;
            if (ImGui::Begin("##RuntimeLoading", nullptr, flags))
            {
                const auto progress = m_GateProgress;
                const f32 width = std::min(400.0f, viewport->Size.x * 0.8f);
                ImGui::SetCursorPos(ImVec2((viewport->Size.x - width) * 0.5f, viewport->Size.y * 0.45f));
                ImGui::Text("%s    %llu / %llu", progress.Label,
                            static_cast<unsigned long long>(progress.Completed), static_cast<unsigned long long>(progress.Total));
                ImGui::ProgressBar(progress.Fraction(), ImVec2(width, 6.0f), "");
                LaunchTimeline::Drawn(LaunchTimeline::Frame::Loading);
            }
            ImGui::End();
            ImGui::PopStyleColor();
        }

        void OnEvent(Event& e) override
        {
            if (e.GetEventType() == EventType::WindowClose)
            {
                if (const auto* shell = GetAppShell(); shell && shell->CloseRequested && !shell->CloseRequested())
                    Application::Get().CancelClose();
                return;
            }
            if (m_Transition && e.IsInCategory(EventCategory::Input))
            {
                e.Handled = true;
                return;
            }
            // Feed keyboard/mouse into an active rebind capture first so it consumes the input.
            if (m_RebindMenu.OnEvent(e))
            {
                e.Handled = true;
                return;
            }

            // The app shell's screens read the mouse as events (GameAppShell.h).
            if (const auto* shell = GetAppShell(); shell && shell->MouseEvent && m_ActiveScene && !m_PendingScene &&
                                                   (e.IsInCategory(EventCategory::MouseButton) || e.GetEventType() == EventType::MouseScrolled) &&
                                                   shell->MouseEvent(e))
            {
                e.Handled = true;
                return;
            }

            EventDispatcher dispatcher(e);
            if (const auto* shell = GetAppShell(); shell && shell->TextTyped && m_ActiveScene && !m_PendingScene)
            {
                dispatcher.Dispatch<KeyTypedEvent>([shell](const KeyTypedEvent& typed)
                                                   { return shell->TextTyped(typed.GetCodepoint()); });
            }
            dispatcher.Dispatch<WindowResizeEvent>(OLO_BIND_EVENT_FN(RuntimeLayer::OnWindowResize));
            dispatcher.Dispatch<KeyPressedEvent>(OLO_BIND_EVENT_FN(RuntimeLayer::OnKeyPressed));
        }

      private:
        // Whether the active module's app shell answered Active at start-up. Its
        // hooks are read through GameModuleHost::GetActive() at each call, never
        // cached: the registry owns them.
        bool m_AppShellStarted = false;
        bool m_ShellFrameUpdated = false;
        bool m_OverlayPrepared = false;
        struct Selection
        {
            std::filesystem::path Path;
            std::string Slot;
            nlohmann::json NewGame;
            std::optional<u64> Seed;
        };
        std::optional<Selection> m_Selection;
        std::unique_ptr<RuntimeLoadingScreen> m_Loading;
        Ref<Texture2D> m_LoadingPicture;
        bool m_Transition = false;
        bool m_DeferFirstUpdate = false;
        LaunchProgress m_GateProgress;

        static bool CloseIfCancelled()
        {
            return !Application::Get().IsRunning();
        }

        void FinishLoading()
        {
            // This frame's ImGui pass still draws the picture, and the next loading screen needs it.
            if (m_Loading)
                m_LoadingPicture = m_Loading->GetPicture();
            m_Loading.reset();
        }

        [[nodiscard]] const GameAppShellHooks* GetAppShell() const
        {
            if (!m_AppShellStarted)
                return nullptr;
            const auto* module = GameModuleHost::GetActive();
            return module ? module->GetAppShell() : nullptr;
        }

        static std::string ReadBuildField(const YAML::Node& manifest, const char* field, std::string fallback)
        {
            if (manifest.IsMap())
            {
                if (const auto game = manifest["Game"]; game && game.IsMap())
                {
                    if (const auto node = game[field]; node && node.IsScalar() && !node.Scalar().empty())
                        return node.Scalar();
                }
            }
            return fallback;
        }

        bool OnWindowResize([[maybe_unused]] WindowResizeEvent const& e)
        {
            // Event carries logical pixels; query real framebuffer size
            const auto& window = Application::Get().GetWindow();
            u32 width = window.GetFramebufferWidth();
            u32 height = window.GetFramebufferHeight();

            if (width == 0 || height == 0)
            {
                return false;
            }

            if (m_ActiveScene)
            {
                m_ActiveScene->OnViewportResize(width, height);
            }

            // Resize Renderer3D framebuffers — Application::OnWindowResize only
            // dispatches to the *preferred* renderer (Renderer2D), so we must
            // handle Renderer3D resize here explicitly.
            if (m_Is3DMode && Renderer3D::HasInitialized())
            {
                Renderer3D::OnWindowResize(width, height);
            }

            m_ViewportWidth = width;
            m_ViewportHeight = height;

            return false;
        }

        bool OnKeyPressed(KeyPressedEvent const& e)
        {
            // Ignore auto-repeat so holding F1 doesn't flip the menu open/closed every frame.
            if (e.IsRepeat())
            {
                return false;
            }
            if (m_Transition)
                return true;
            if (const auto* shell = GetAppShell(); shell && shell->KeyPressed && m_ActiveScene &&
                                                   shell->KeyPressed(e.GetKeyCode(), *m_ActiveScene))
                return true;
            // F1 toggles the in-game input rebind menu.
            if (e.GetKeyCode() == Key::F1)
            {
                ToggleRebindMenu();
                return true;
            }
            return false;
        }

        /// Make the game directory the active (in-memory) project.
        ///
        /// A shipped game has no `.oloproj`, so the config is reconstructed from
        /// `game.manifest` + the fixed layout the build pipeline writes. Only
        /// `AssetDirectory` really matters at runtime — it is what turns a
        /// project-relative `LuaScriptComponent::ScriptFile` into a real file —
        /// but Name/StartScene are filled in so diagnostics read sensibly.
        ///
        /// Returns false, with the reason in `outError`, when the manifest names a
        /// native game module this binary was not built with, or names one in a
        /// form that cannot be read (issue #1731).
        [[nodiscard]] static bool MountGameProject(const YAML::Node& manifest, const std::filesystem::path& gameRoot,
                                                   std::string& outError)
        {
            ProjectConfig config;
            config.AssetDirectory = "Assets";

            // The module key first, and failing closed: a malformed value must not
            // read as "no module", which would run the game with its components
            // silently missing (the same rule ProjectSerializer applies).
            if (manifest.IsMap())
            {
                if (const auto gameModule = manifest["GameModule"]; gameModule)
                {
                    std::string name;
                    if (gameModule.IsScalar())
                        name = gameModule.Scalar();
                    const bool wellFormed = !name.empty() && std::ranges::all_of(name, [](unsigned char c)
                                                                                 { return std::isalnum(c) != 0 || c == '_' || c == '-'; });
                    if (!wellFormed)
                    {
                        outError = "[Runtime] game.manifest has a GameModule entry that is not a module name; refusing to "
                                   "start the game without the components it may need";
                        return false;
                    }
                    config.GameModule = std::move(name);
                }
            }

            try
            {
                if (manifest["Game"] && manifest["Game"]["Name"])
                {
                    config.Name = manifest["Game"]["Name"].as<std::string>();
                }
                if (manifest["StartScene"])
                {
                    config.StartScene = manifest["StartScene"].as<std::string>();
                }
                if (const auto tiering = manifest["QualityTiering"]; tiering && tiering.IsMap())
                {
                    DeserializeQualityTiering(tiering, config.QualityTiering);
                }
            }
            catch (const std::exception& e)
            {
                OLO_CORE_WARN("[Runtime] Failed to read project config from manifest: {}", e.what());
            }

            config.ScriptModulePath = PackagedScriptAssembly(manifest, gameRoot / "Resources" / "Scripts");
            if (!Project::NewInMemory(gameRoot, config))
            {
                outError = Project::GetLastLoadError();
                return false;
            }
            OLO_CORE_INFO("[Runtime] Mounted game project '{}' at '{}' (assets: '{}')",
                          config.Name, Project::GetProjectDirectory().string(), Project::GetAssetDirectory().string());
            return true;
        }

        static bool HasPackagedLayout(const std::filesystem::path& pack, const std::filesystem::path& fallback)
        {
            std::error_code error;
            return std::filesystem::is_regular_file("game.manifest", error) ||
                   std::filesystem::is_regular_file(pack, error) ||
                   (std::filesystem::is_directory("Scenes", error) && !std::filesystem::is_regular_file(fallback, error));
        }

        static std::filesystem::path PackagedScriptAssembly(const YAML::Node& manifest, const std::filesystem::path& directory)
        {
            if (manifest.IsMap() && manifest["ScriptAssembly"])
            {
                const auto assembly = manifest["ScriptAssembly"];
                if (assembly.IsScalar())
                {
                    const std::filesystem::path filename(assembly.Scalar());
                    if (filename.empty())
                        return {};
                    if (filename == filename.filename() && HasAssemblyExtension(filename))
                        return directory / filename;
                }
                OLO_CORE_ERROR("[Runtime] Invalid ScriptAssembly in game.manifest");
                return {};
            }

            // Older packages shipped a single app assembly with no manifest key.
            std::filesystem::path legacyAssembly;
            std::error_code error;
            for (std::filesystem::directory_iterator entry(directory, error), end; entry != end && !error; entry.increment(error))
            {
                const auto& path = entry->path();
                if (path.filename() == "OloEngine-ScriptCore.dll" || !HasAssemblyExtension(path) ||
                    !entry->is_regular_file(error))
                    continue;
                if (!legacyAssembly.empty())
                {
                    OLO_CORE_ERROR("[Runtime] Multiple project assemblies in '{}' without a manifest selection", directory.string());
                    return {};
                }
                legacyAssembly = path;
            }
            return error ? std::filesystem::path{} : legacyAssembly;
        }

        static bool HasAssemblyExtension(const std::filesystem::path& path)
        {
            return std::ranges::equal(path.extension().string(), std::string_view(".dll"), [](unsigned char actual, char expected)
                                      { return std::tolower(actual) == expected; });
        }

        /// Read and parse `game.manifest` once per launch.
        ///
        /// Startup needs three unrelated things out of it (project config, the
        /// start scene, the rendering mode) and each used to open, read and
        /// parse the file for itself — three chances for the same file to be
        /// read inconsistently, and three yaml-cpp throw sites for one small
        /// document. Returns an invalid Node when the manifest is missing or
        /// unparseable; every consumer already treats "key absent" as "use the
        /// default", and an invalid Node answers `operator[]` that way.
        // An absent manifest (a loose build) is an empty node. One that exists but is
        // not a readable mapping sets `outError` and the game refuses to start.
        [[nodiscard]] static YAML::Node LoadGameManifest(std::string& outError)
        {
            const std::filesystem::path manifestPath = "game.manifest";
            if (!std::filesystem::exists(manifestPath))
            {
                return {};
            }

            try
            {
                auto manifest = YAML::LoadFile(manifestPath.string());
                if (manifest.IsMap())
                    return manifest;
                outError = "[Runtime] game.manifest is not a mapping; refusing to start the game from a manifest it cannot read";
                return {};
            }
            catch (const std::exception& e)
            {
                outError = std::string("[Runtime] game.manifest cannot be parsed (") + e.what() +
                           "); refusing to start the game from a manifest it cannot read";
                return {};
            }
        }

        /// Find the start scene path — uses the manifest if it named one, then scans Scenes/
        [[nodiscard]] static std::filesystem::path FindStartScene(const YAML::Node& manifest)
        {
            // 1. An explicit start scene from game.manifest
            try
            {
                if (manifest["StartScene"])
                {
                    auto startScene = manifest["StartScene"].as<std::string>();
                    // Try the path as-is (relative to game root)
                    if (std::filesystem::exists(startScene))
                    {
                        return startScene;
                    }
                    // Try under Scenes/ in case it's just a filename
                    if (std::filesystem::path scenePath = "Scenes" / std::filesystem::path(startScene); std::filesystem::exists(scenePath))
                    {
                        return scenePath;
                    }
                    OLO_CORE_WARN("[Runtime] Start scene from manifest not found: {}", startScene);
                }

                // Check for scene directory override
                if (manifest["Assets"] && manifest["Assets"]["SceneDirectory"])
                {
                    auto sceneDir = manifest["Assets"]["SceneDirectory"].as<std::string>();
                    return FindFirstSceneInDirectory(sceneDir);
                }
            }
            catch (const std::exception& e)
            {
                OLO_CORE_WARN("[Runtime] Failed to read the start scene from the manifest: {}", e.what());
            }

            // 2. Fallback: scan Scenes/ directory for the first .olo file
            return FindFirstSceneInDirectory("Scenes");
        }

        /// Scan a directory recursively for the first .olo scene file (sorted for determinism)
        [[nodiscard]] static std::filesystem::path FindFirstSceneInDirectory(const std::filesystem::path& directory)
        {
            std::error_code ec;
            if (!std::filesystem::exists(directory, ec))
            {
                return {};
            }

            std::vector<std::filesystem::path> scenes;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, ec))
            {
                if (entry.is_regular_file() && entry.path().extension() == ".olo")
                {
                    scenes.push_back(entry.path());
                }
            }

            if (scenes.empty())
            {
                return {};
            }

            std::ranges::sort(scenes);
            return scenes.front();
        }

        /// Read the Is3DMode flag from the manifest. Defaults to true if missing.
        [[nodiscard]] static bool ReadIs3DModeFromManifest(const YAML::Node& manifest)
        {
            try
            {
                if (manifest["Rendering"] && manifest["Rendering"]["Is3DMode"])
                {
                    return manifest["Rendering"]["Is3DMode"].as<bool>();
                }
            }
            catch (const std::exception& e)
            {
                OLO_CORE_WARN("[Runtime] Failed to read rendering mode from manifest: {}", e.what());
            }

            return true; // default to 3D
        }

      private:
        Ref<Scene> m_ActiveScene;
        std::filesystem::path m_ScenePath;
        bool m_Is3DMode = true;
        u32 m_ViewportWidth = 0;
        u32 m_ViewportHeight = 0;

        // In-game input rebind menu (issue #475). Toggled with F1.
        RuntimeInputRebindMenu m_RebindMenu;
        bool m_MenuContextPushed = false;
        CursorMode m_PrevCursorMode = CursorMode::Normal;
        std::filesystem::path m_InputActionsPath;
        std::filesystem::path m_SceneRoot;

        // A scene loaded and waiting for its pipelines (#1886). With
        // KeepsPreviousScene the running scene goes on until it is ready;
        // without, nothing runs and the loading screen is drawn.
        // What the gate waits for: the programs NoteScenePipelineContent
        // found, once it could run. Shared with the hold's sampler.
        struct PendingContent
        {
            TArray<Ref<Shader>> Programs;
            bool Noted = false;
        };

        struct PendingScene
        {
            std::shared_ptr<PendingContent> Content;
            Ref<Scene> LoadedScene;
            std::filesystem::path Path;
            bool KeepsPreviousScene = false;
            bool RenderSettingsApplied = false;
            std::optional<ScenePipelineHold> Hold;
        };
        std::optional<PendingScene> m_PendingScene;

        [[nodiscard]] static f64 NowSeconds()
        {
            return std::chrono::duration<f64>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // A scene request a script made while another scene was still being
        // opened: serviced once that one is running, so the player's last
        // choice is where the game ends up.
        struct DeferredSceneRequest
        {
            std::string Request;
            std::string SaveSlot;
            bool Reload = false;
        };
        std::optional<DeferredSceneRequest> m_DeferredRequest;

        /// The running scene asked for a load or reload while another scene
        /// is still waiting for its pipelines. Opening two at once would race,
        /// so the request waits until the pending one is running; a later
        /// request replaces an earlier one.
        [[nodiscard]] bool DeferWhileOpening(const std::string& request, const std::string& saveSlot, const bool reload)
        {
            if (!m_PendingScene)
                return false;
            OLO_CORE_INFO("[Runtime] Scene {} deferred until '{}' is running (it is waiting for its pipelines)",
                          reload ? std::string("reload") : "switch to '" + request + "'", m_PendingScene->Path.string());
            m_DeferredRequest = DeferredSceneRequest{ request, saveSlot, reload };
            return true;
        }

        void ReloadScene()
        {
            OLO_CORE_INFO("[Runtime] Reloading scene: {}", m_ScenePath.string());
            if (!OpenScene(m_ScenePath))
            {
                // A reload of the scene we are already running is a path we
                // validated at load time, so a failure here means the file
                // changed or vanished underneath us. There is nothing sane
                // left to run.
                Application::Get().CloseWithFailure("[Runtime] Failed to reload scene — closing.");
            }
        }

        /// Service a script-requested scene switch (issue #642). `request` is
        /// whatever the script passed; it is resolved against the game
        /// directory here. A failure is NON-FATAL — the current scene keeps
        /// running — because a bad scene name from script is a content bug, and
        /// killing the game gives the player nothing to act on while the log
        /// says exactly what was wrong.
        void SwitchScene(const std::string& request, const std::string& saveSlot = {})
        {
            // The game's data directory is the working directory (that is where
            // game.manifest and Scenes/ are looked up from at startup).
            const auto resolved = SceneTransition::ResolveScenePath(request, m_SceneRoot);
            if (resolved.empty())
            {
                OLO_CORE_ERROR("[Runtime] Scene switch to '{}' failed: no matching scene file under the game directory. "
                               "Staying on '{}'.",
                               request, m_ScenePath.string());
                return;
            }

            OLO_CORE_INFO("[Runtime] Switching scene: {} -> {}", m_ScenePath.string(), resolved.string());
            if (!OpenScene(resolved, saveSlot))
            {
                OLO_CORE_ERROR("[Runtime] Staying on '{}'.", m_ScenePath.string());
            }
        }

        /// Load `path` and make it the running scene: the shared body of the
        /// start scene, reload and switch.
        ///
        /// The new scene is deserialized and validated BEFORE the current one
        /// is stopped, so a bad target leaves the game running on the scene it
        /// already had instead of dropping it into a torn-down state.
        ///
        /// Under the scene pipeline gate (#1886) the scene's renderer-owned
        /// programs are requested now and it becomes the running scene on the
        /// first frame they are all created (PollPendingScene), or at the
        /// timeout. When both scenes draw under identical render settings the
        /// running scene keeps running and presenting meanwhile; different
        /// settings change the pipelines the running scene would need too, so
        /// that one is stopped and the loading screen shown instead.
        ///
        /// `newGame` starts the module's world with those parameters instead of
        /// the scene's authored ones, and `seed` seeds it instead of the scene's own
        /// (GameAppShell.h). A save has its own world.
        [[nodiscard]] bool OpenScene(const std::filesystem::path& path, const std::string& saveSlot = {},
                                     const nlohmann::json& newGame = nlohmann::json::object(), std::optional<u64> seed = std::nullopt)
        {
            LaunchProgressChannel::Report({ saveSlot.empty() ? "Reading scene" : "Restoring save", 0, 4 });
            LaunchTimeline::Mark("scene_read_begin");
            auto loaded = SceneTransition::LoadSceneFile(path, /*requirePrimaryCamera=*/true, saveSlot);
            LaunchTimeline::Mark("scene_read_end");
            LaunchProgressChannel::Report({ "Preparing scene", 1, 4 });
            if (!loaded)
            {
                OLO_CORE_ERROR("[Runtime] {}", loaded.Error.ToView());
                return false;
            }
            if (saveSlot.empty() && (!newGame.empty() || seed))
            {
                try
                {
                    // Before OnRuntimeStart, which starts the world with no
                    // parameters unless it is already prepared.
                    loaded.LoadedScene->PinGameContent();
                    loaded.LoadedScene->PrepareNewGameWorld({ .Seed = seed, .Data = newGame });
                }
                catch (const std::exception& error)
                {
                    OLO_CORE_ERROR("[Runtime] '{}' cannot start a game with {}: {}", path.string(), newGame.dump(), error.what());
                    return false;
                }
            }

            if (!m_Is3DMode || !ScenePipelineGate::IsEnabled())
            {
                CommitScene(loaded.LoadedScene, path, /*renderSettingsApplied=*/false);
                return true;
            }

            PendingScene pending;
            pending.LoadedScene = loaded.LoadedScene;
            pending.Path = path;
            // The running scene can stay on screen only while the next one's
            // pipelines are chosen under the settings the running one draws
            // with: identical render settings (path, post-process stack,
            // weather and the rest of SceneRenderSettings). Anything else
            // changes the passes, so it changes what both scenes need.
            pending.KeepsPreviousScene =
                m_ActiveScene && SceneTransition::SceneRenderSettings::Capture(*m_ActiveScene) ==
                                     SceneTransition::SceneRenderSettings::Capture(*loaded.LoadedScene);
            if (!pending.KeepsPreviousScene)
            {
                if (m_ActiveScene)
                {
                    OLO_CORE_INFO("[Runtime] '{}' ({} path) does not draw under the render settings of '{}' ({} path): "
                                  "stopping '{}' and showing the loading screen while the new scene's pipelines "
                                  "compile",
                                  path.string(), ToToken(loaded.LoadedScene->GetRenderingPath()),
                                  m_ScenePath.string(), ToToken(m_ActiveScene->GetRenderingPath()),
                                  m_ScenePath.string());
                    StopActiveScene();
                }
                // The routes below are chosen under the settings in force, so
                // the new scene's settings go live first.
                pending.LoadedScene->SetIs3DModeEnabled(m_Is3DMode);
                SceneTransition::ApplySceneRenderSettings(*pending.LoadedScene);
                pending.RenderSettingsApplied = true;
            }

            // Noted now when the renderer is up; otherwise (a window that
            // started at 0x0, so no frame graph yet) on the first poll after
            // it is, and the gate holds until then.
            pending.Content = std::make_shared<PendingContent>();
            NotePendingContent(pending);
            std::string names;
            for (const Ref<Shader>& program : pending.Content->Programs)
            {
                if (!names.empty())
                    names += ", ";
                names += program->GetName();
            }
            if (!pending.Content->Noted)
                names = "noted once the renderer is up";
            const f64 timeout = ScenePipelineGate::GetTimeoutSeconds();
            pending.Hold.emplace(
                FString(path.string()), [this, content = pending.Content, peak = u64{ 1 }]() mutable
                {
                    ScenePipelineGateSample sample = LiveScenePipelineSample(content->Programs);
                    if (!content->Noted)
                        sample.DeclarationsPublished = false; // nothing of the scene is requested yet
                    u64 left = sample.DeclaredPending + (sample.DeclarationsPublished ? 0u : 1u);
                    for (const auto& program : sample.Programs)
                        if (!program.ShaderReady || program.State == PipelineContentState::Compiling)
                            ++left;
                    peak = std::max(peak, left);
                    m_GateProgress = { "Preparing pipelines", peak - left, peak };
                    LaunchProgressChannel::Report(m_GateProgress);
                    return sample; },
                timeout, NowSeconds());
            const bool keepsPrevious = pending.KeepsPreviousScene;
            LaunchTimeline::Mark("gate_begin");
            m_PendingScene = std::move(pending);

            // A backend with no pipeline objects (OpenGL) is ready now: it
            // becomes the running scene without a held frame, and nothing
            // about a wait is logged.
            PollPendingScene();
            if (m_PendingScene)
            {
                OLO_CORE_INFO("[Runtime] '{}': {} until its pipelines are ready (scene programs: {}; at most {:.1f} s)",
                              path.string(), keepsPrevious ? "keeping the running scene up" : "loading screen up",
                              names.empty() ? "none" : names, timeout);
            }
            return true;
        }

        // Note the pending scene's renderer-owned content, once the renderer
        // can request anything for it.
        static void NotePendingContent(PendingScene& pending)
        {
            if (pending.Content->Noted || !Renderer3D::IsInitialized())
                return;
            pending.Content->Programs = NoteScenePipelineContent(*pending.LoadedScene);
            pending.Content->Noted = true;
        }

        void PollPendingScene()
        {
            if (!m_PendingScene)
                return;
            NotePendingContent(*m_PendingScene);
            if (m_PendingScene->Hold->Poll(NowSeconds()) == ScenePipelineGateVerdict::Hold)
                return;
            LaunchTimeline::Mark("gate_end");
            PendingScene pending = std::move(*m_PendingScene);
            m_PendingScene.reset();
            CommitScene(pending.LoadedScene, pending.Path, pending.RenderSettingsApplied);

            if (m_DeferredRequest)
            {
                const DeferredSceneRequest deferred = std::move(*m_DeferredRequest);
                m_DeferredRequest.reset();
                // The scene just started may already have asked for another
                // (its OnRuntimeStart scripts ran in CommitScene). That request
                // is newer, so it stands and OnUpdate services it; the older
                // deferred one is dropped, and said so.
                if (m_ActiveScene && (m_ActiveScene->HasPendingSceneLoad() || m_ActiveScene->GetPendingReload()))
                {
                    OLO_CORE_INFO("[Runtime] Deferred scene {} dropped: '{}' asked for a newer one as it started",
                                  deferred.Reload ? std::string("reload") : "switch to '" + deferred.Request + "'",
                                  m_ScenePath.string());
                    return;
                }
                if (deferred.Reload)
                    ReloadScene();
                else
                    SwitchScene(deferred.Request, deferred.SaveSlot);
            }
        }

        void StopActiveScene()
        {
            // Close the rebind menu first: it holds a Scene* / entity handles
            // into the scene about to be destroyed.
            CloseRebindMenu();
            if (!m_ActiveScene)
                return;
            // Unregister BEFORE the scene is released: the replication drivers
            // hold a raw Scene*, and a tick between the swap and the
            // re-registration would dereference the outgoing scene.
            NetworkManager::SetActiveScene(nullptr);
            m_ActiveScene->OnRuntimeStop();
            m_ActiveScene = nullptr;
        }

        /// Make a loaded, validated scene the running one.
        void CommitScene(const Ref<Scene>& scene, const std::filesystem::path& path, const bool renderSettingsApplied)
        {
            // Reset time scale in case we were paused
            Application::Get().SetTimeScale(1.0f);

            // Stop before starting: ScriptEngine / LuaScriptEngine hold a single
            // process-wide scene context, so the outgoing scene must release it
            // before the incoming one claims it.
            StopActiveScene();

            m_OverlayPrepared = false;
            m_ActiveScene = scene;
            m_ScenePath = path;

            m_ActiveScene->SetIs3DModeEnabled(m_Is3DMode);

            // The scene's authored render settings with the project's quality tier
            // on top: the seam the editor opens scenes through (#1563). Before
            // OnRuntimeStart, so a script or weather system starting this scene
            // overrides authored values rather than being overwritten by them.
            // Already live when the pipeline gate applied them to choose the
            // scene's pipelines.
            if (!renderSettingsApplied)
                SceneTransition::ApplySceneRenderSettings(*m_ActiveScene);

            const auto& window = Application::Get().GetWindow();
            u32 w = window.GetFramebufferWidth();
            u32 h = window.GetFramebufferHeight();
            if (w > 0 && h > 0)
            {
                m_ActiveScene->OnViewportResize(w, h);
                m_ViewportWidth = w;
                m_ViewportHeight = h;
            }

            // The app shell's screens draw over every scene it runs (GameAppShell.h).
            if (const auto* shell = GetAppShell(); shell && shell->DrawOverlay)
                m_ActiveScene->SetUIOverlay(shell->DrawOverlay);

            LaunchProgressChannel::Report({ "Starting scene", 2, 4 });
            LaunchTimeline::Mark("scene_start_begin");
            m_ActiveScene->OnRuntimeStart();
            LaunchTimeline::Mark("scene_start_end");
            // Present the completed load before starting the first world update.
            // No fixed step of the old or the new scene in this handover frame.
            m_DeferFirstUpdate = m_Transition;
            if (m_Transition)
                LaunchProgressChannel::Report({ "Preparing the world", 3, 4 });

            // Register the live scene with networking so replication has something
            // to capture into / apply onto. Without this the whole loop early-outs
            // on a null scene, which is exactly how it stayed dead.
            NetworkManager::SetActiveScene(m_ActiveScene.get());

            if (const auto* shell = GetAppShell(); shell && shell->SceneChanged)
                shell->SceneChanged(path, m_ActiveScene.get());
        }
    };

    /**
     * @brief Standalone game runtime application
     *
     * This is the entry point for shipped games built with OloEngine.
     * It creates a minimal application with only the RuntimeLayer (no editor UI).
     */
    class OloGameRuntime : public Application
    {
      public:
        explicit OloGameRuntime(const ApplicationSpecification& spec, bool pushRuntimeLayer = true,
                                std::unique_ptr<RuntimeLoadingScreen> loading = {})
            : Application(spec)
        {
            // In `--smoke-test` mode the RuntimeLayer is skipped: it loads the
            // asset pack / start scene and renders the full pipeline, which needs
            // a real graphics device. ImGui isn't initialized in that window-less
            // path either, so GetIO() must not be touched. See CreateApplication
            // below.
            //
            // #691: the layer is pushed on BOTH backends, mirroring the
            // editor's un-gate (OloEditorApp.cpp). The two reasons the old
            // gate cited are both gone — the scene renders through the
            // Vulkan graph now, and the ImGui layer is pushed on both
            // backends (platform-only vs. VulkanImGuiBackend is an Application
            // concern, not ours).
            if (pushRuntimeLayer)
            {
                // Disable ImGui ini persistence — the runtime doesn't need it and
                // loading the editor's imgui.ini from CWD would cause stale state.
                if (!spec.IsHeadless)
                    ImGui::GetIO().IniFilename = nullptr;

                PushLayer(std::make_unique<RuntimeLayer>(std::move(loading)));
                if (Renderer::GetAPI() != RendererAPI::API::OpenGL)
                {
                    OLO_CORE_INFO("[RHI] RuntimeLayer under --rhi=vulkan: full game session through "
                                  "the Vulkan graph (#691)");
                }
            }
        }

        ~OloGameRuntime() final = default;
    };

    Application* CreateApplication(ApplicationCommandLineArgs const args)
    {
        // Loading a game traces thousands of lines (four fifths of a playtest's log), which hide what
        // happened in it. A crash report still ends with the last messages of every level.
        if (!args.Contains("--log-trace"))
            Log::Get().SetFileLevel(Log::Level::Info);

        // Hand the linked native game module (if this binary was configured with
        // one) to the engine before anything can open a project (issue #1731).
        LaunchTimeline::Mark("module_begin");
        OLO_REGISTER_LINKED_GAME_MODULE();
        LaunchTimeline::Mark("module_registered");

        ApplicationSpecification spec;
        spec.Name = "OloEngine Game";
        spec.CommandLineArgs = args;

        if (args.Contains("--verify-package"))
        {
            spec.IsHeadless = true;
            return new OloGameRuntime(spec);
        }

        // `--smoke-test`: window-less launch validation — see OloEditorApp.cpp for
        // the rationale. Proves the runtime binary starts and resolves its runtime
        // DLLs (issue #303) without needing a GPU; the GL-dependent RuntimeLayer is
        // skipped and the app auto-closes after a few ticks with EXIT_SUCCESS.
        if (args.Contains("--smoke-test"))
        {
            spec.IsHeadless = true;
            spec.SmokeTestTickLimit = SmokeTestTickCount;
            return new OloGameRuntime(spec, /*pushRuntimeLayer=*/false);
        }

        // The log is the first file a launch writes, and the saves go to the same folder. A
        // game that cannot write there would lose every save, so say so instead (#2163).
        if (const std::string& error = Log::Get().GetLogFileError(); !error.empty())
        {
            std::error_code ec;
            const std::string folder = std::filesystem::current_path(ec).string();
            CrashReporterPlatform::ShowCrashDialog(
                "The game cannot start here",
                "The game cannot write to its folder:\n" + folder + "\n\n" + error +
                    "\n\nIt keeps its saves and its log there. Move it to a folder you can write to, for example one in "
                    "your user folder (not Program Files), and start it again.",
                /*isHeadless=*/false);
            return nullptr;
        }

        // Read game name from manifest if available.
        // PreferredRenderer stays as Renderer2D (the default) — Renderer3D is
        // lazily initialized in RuntimeLayer::OnAttach, matching the editor flow.
        // Setting PreferredRenderer to Renderer3D here would cause Renderer::Init
        // to skip Renderer2D initialization while Scene always needs it for 2D
        // sprite/text overlays.
        if (const std::filesystem::path manifestPath = "game.manifest"; std::filesystem::exists(manifestPath))
        {
            // A packaged game: a player who presses F3 or F4 gets the game's own keys, not the
            // engine's developer windows.
            spec.DebugOverlays = args.Contains("--debug-overlays");
            try
            {
                YAML::Node manifest = YAML::LoadFile(manifestPath.string());
                if (manifest["Game"] && manifest["Game"]["Name"])
                {
                    spec.Name = manifest["Game"]["Name"].as<std::string>();
                    Log::Get().SetGameName(spec.Name);
                    const auto path = UserSettings::DefaultPath(spec.Name);
                    s_EarlyUserSettings = EarlyUserSettings{ spec.Name, path, LoadUserSettings(path, args) };
                }
            }
            catch (const std::exception& e)
            {
                OLO_CORE_WARN("[Runtime] Failed to parse game manifest: {}", e.what());
            }
        }

        // Borderless fullscreen unless the player chose otherwise (the owner's CP1 decision on
        // #1759). Without a manifest the project is only known later; its settings then switch
        // the window once, in RuntimeLayer::OnAttach.
        spec.InitialWindowMode = SessionWindowMode(args).value_or(WindowMode::BorderlessFullscreen);
        if (s_EarlyUserSettings)
        {
            const auto& display = s_EarlyUserSettings->Loaded.Settings.Display;
            spec.InitialWindowMode = display.Mode;
            if (display.Width > 0 && display.Height > 0)
            {
                spec.InitialWindowWidth = display.Width;
                spec.InitialWindowHeight = display.Height;
            }
            // A saved exclusive mode starts in that mode, rate included; none (zero) starts at
            // the desktop's mode, never at the windowed size.
            spec.InitialFullscreenMode = display.Mode == WindowMode::ExclusiveFullscreen
                                             ? VideoMode{ display.Width, display.Height, display.RefreshRate }
                                             : VideoMode{};
        }

        std::unique_ptr<RuntimeLoadingScreen> loading;
        if (const auto* module = GameModuleHost::GetLinked(); module && module->GetAppShell() && s_EarlyUserSettings)
            loading = std::make_unique<RuntimeLoadingScreen>(s_EarlyUserSettings->Loaded.Settings.Interface.Theme);
        return new OloGameRuntime(spec, true, std::move(loading));
    }
} // namespace OloEngine
