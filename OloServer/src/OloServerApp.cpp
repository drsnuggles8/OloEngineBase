#include "OloEnginePCH.h"
#include "OloEngine.h"
#include "OloEngine/Core/EntryPoint.h"

#include "FixtureMode.h"

#include "OloEngine/Server/ServerConsole.h"
#include "OloEngine/Server/ServerConfig.h"
#include "OloEngine/Server/ServerConfigSerializer.h"
#include "OloEngine/Server/ServerMonitor.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Networking/Core/NetworkManager.h"
#include "OloEngine/Core/Timer.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameModuleLink.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Project/ProjectSelection.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <charconv>
#include <filesystem>
#include <system_error>

static_assert(OLO_HEADLESS, "OloServer must be compiled with OLO_HEADLESS=1");

namespace OloEngine
{
    class ServerLayer : public Layer
    {
      public:
        explicit ServerLayer(const ServerConfig& config)
            : Layer("ServerLayer"), m_Config(config)
        {
        }

        void OnAttach() override
        {
            OLO_CORE_INFO("[Server] Starting server on port {}, bound to {}{}", m_Config.Port,
                          NetworkBindScopeDescription(m_Config.Bind),
                          m_Config.Bind == ENetworkBindScope::Loopback ? " — pass --bind any to accept remote players" : "");
            OLO_CORE_INFO("[Server] Max players: {}", m_Config.MaxPlayers);
            OLO_CORE_INFO("[Server] Tick rate: {} Hz", m_Config.TickRate);

            // Compute tick budget for monitor
            const f32 tickBudget = m_Config.TickRate > 0 ? 1.0f / static_cast<f32>(m_Config.TickRate) : 0.0f;
            m_Monitor.SetTickBudget(tickBudget);

            // Initialize server console
            m_Console.Initialize();
            RegisterConsoleCommands();

            if (!MountProject())
            {
                // A server that cannot mount its project has nothing to serve:
                // exit non-zero so a launcher or supervisor sees the failure. When
                // the project itself was refused (a native game module this binary
                // was not built with, issue #1731), Project carries the sentence.
                const std::string& loadError = Project::GetLastLoadError();
                Application::Get().CloseWithFailure(
                    loadError.empty() ? std::string_view("[Server] Could not mount the project (see the log above)")
                                      : std::string_view(loadError));
                return;
            }

            // Load scene if specified
            if (!m_Config.ScenePath.empty())
            {
                if (!LoadScene(m_Config.ScenePath))
                {
                    Application::Get().CloseWithFailure("[Server] Aborting startup — scene load failed");
                    return;
                }
            }

            // Start listening for network connections
            if (!NetworkManager::IsInitialized())
            {
                Application::Get().CloseWithFailure("[Server] NetworkManager not initialized — aborting startup");
                return;
            }

            if (!NetworkManager::StartServer(m_Config.Port, m_Config.Bind))
            {
                Application::Get().CloseWithFailure("[Server] Failed to start network server on port " +
                                                    std::to_string(m_Config.Port) + " — aborting startup");
                return;
            }

            if (auto* server = NetworkManager::GetServer())
            {
                server->SetMaxConnections(m_Config.MaxPlayers);
            }

            // The replication tick runs at the configured snapshot rate, which is
            // deliberately independent of the simulation tick rate: 60 Hz of physics
            // does not mean 60 Hz of wire traffic.
            NetworkManager::SetSnapshotRate(m_Config.SnapshotRate);

            OLO_CORE_INFO("[Server] Listening on port {}, bound to {} (snapshot rate {} Hz)", m_Config.Port,
                          NetworkBindScopeDescription(m_Config.Bind), m_Config.SnapshotRate);
        }

        void OnDetach() override
        {
            if (NetworkManager::IsServer())
            {
                NetworkManager::StopServer();
            }

            if (m_ActiveScene)
            {
                // Unregister before releasing — the replication drivers hold a raw
                // Scene* and would dereference it on the next tick.
                NetworkManager::SetActiveScene(nullptr);
                m_ActiveScene->OnRuntimeStop();
                m_ActiveScene = nullptr;
            }

            m_Console.Shutdown();
            OLO_CORE_INFO("[Server] Server shut down.");
        }

        void OnUpdate(Timestep ts) override
        {
            // Measure full tick duration (console + scene + monitoring)
            Timer tickTimer;

            // Process console commands
            m_Console.ProcessInput();

            // Update active scene simulation at the canonical fixed timestep so
            // the authoritative server advances gameplay at the same rate clients
            // do (Application::GetFixedTimeStep), independent of the server's
            // configured tick rate — the lockstep determinism the feature exists
            // for (issue #452). RunHeadless already feeds a fixed `ts` per tick;
            // the accumulator then steps the canonical fixed dt.
            if (m_ActiveScene)
            {
                m_ActiveScene->OnUpdateRuntimeFixed(ts, Application::Get().GetFixedTimeStep());
            }

            // Drive the authoritative networking loop AFTER the simulation step so
            // the snapshot this tick sends describes the state the step produced,
            // and so client inputs that arrived this frame are applied to the sim
            // before it runs. Game thread only — see NetworkManager's threading
            // contract. This is the call site the whole replication stack was
            // missing: without it, capture / delta / broadcast / player lifecycle
            // never ran at all.
            NetworkManager::Tick(ts);

            const f32 tickDuration = tickTimer.Elapsed();

            // Record measured tick execution time for monitoring
            m_Monitor.RecordTick(tickDuration);
        }

      private:
        bool MountProject()
        {
            const auto commandLine = Application::Get().GetSpecification().CommandLineArgs;
            auto launch = ParseProjectLaunchArguments(commandLine.Count, commandLine.Args);
            if (!launch.MissingValueFor.empty())
            {
                OLO_CORE_ERROR("[Server] Missing path after {}", launch.MissingValueFor);
                return false;
            }
            if (launch.Project.empty())
                launch.Project = m_Config.ProjectPath;
            if (launch.Scene.empty())
                launch.Scene = m_Config.ScenePath;

            const auto& workingDirectory = Application::GetStartupWorkingDirectory();
            const auto selection = ResolveProjectSelection(launch, workingDirectory, {}, /*allowLegacyDirectory=*/true);
            if (selection.Path.empty())
                return false;
            if (!launch.Scene.empty())
                m_Config.ScenePath = (workingDirectory / launch.Scene).string();
            std::error_code ec;
            if (std::filesystem::is_regular_file(selection.Path, ec))
            {
                const auto project = Project::Load(selection.Path);
                if (!project)
                    return false;
                const auto& config = project->GetConfig();
                ScriptEngine::SetProjectAssembly(config.ScriptModulePath);
                // A named descriptor starts its configured scene. The legacy directory
                // form keeps the server in lobby mode until a scene is requested.
                if (m_Config.ScenePath.empty() && selection.Source == ProjectSelectionSource::Explicit &&
                    std::filesystem::is_regular_file(workingDirectory / launch.Project, ec))
                    m_Config.ScenePath = config.StartScene.string();
            }
            else if (std::filesystem::is_directory(selection.Path / "Assets", ec))
            {
                ProjectConfig config;
                if (const auto name = selection.Path.filename().string(); !name.empty())
                    config.Name = name;
                config.AssetDirectory = "Assets";
                // Cannot be refused: a legacy directory names no game module.
                Project::NewInMemory(selection.Path, config);
            }
            else if (selection.Source == ProjectSelectionSource::SandboxFallback)
            {
                OLO_CORE_WARN("[Server] No project found at '{}'; project-relative assets are unavailable", selection.Path.string());
                return true;
            }
            else
            {
                OLO_CORE_ERROR("[Server] Project '{}' is neither a descriptor nor a directory with Assets/", selection.Path.string());
                return false;
            }

            OLO_CORE_INFO("[Server] Mounted project '{}' at '{}' (assets: '{}')", Project::GetActive()->GetConfig().Name,
                          Project::GetProjectDirectory().string(), Project::GetAssetDirectory().string());
            return true;
        }

        bool LoadScene(const std::string& scenePath)
        {
            OLO_CORE_INFO("[Server] Loading scene: {}", scenePath);
            auto tempScene = Scene::Create();
            if (SceneSerializer serializer(tempScene); serializer.Deserialize(scenePath))
            {
                // Success — swap in the new scene
                if (m_ActiveScene)
                {
                    // Detach the outgoing scene from replication before it dies;
                    // the drivers hold a raw Scene*.
                    NetworkManager::SetActiveScene(nullptr);
                    m_ActiveScene->OnRuntimeStop();
                }
                m_ActiveScene = tempScene;
                m_ActiveScene->OnRuntimeStart();

                // Register the running scene with networking. Everything downstream
                // — capture, interest scoping, spawn/despawn, RPC handlers — early-
                // outs without it.
                // NOTE: no explicit replication reset here. Every per-client baseline,
                // known-entity set and history snapshot still describes entities from
                // the scene we just destroyed, but SetActiveScene now records the swap
                // and the next NetworkManager::Tick rebuilds the driver against the
                // new scene — keeping the connections, which is what a `reload` with
                // sockets held open requires. Doing it in the facade rather than here
                // means the editor's Stop-then-Play and OloRuntime get it too.
                NetworkManager::SetActiveScene(m_ActiveScene.get());

                OLO_CORE_INFO("[Server] Scene loaded and started");
                // The started world's digest, with authored inputs pinned and
                // before the first simulation step applies queued commands.
                // A module without a digest has nothing to print here (the explicit
                // `digest` command still says why).
                if (const GameModuleRegistry* module = GameModuleHost::GetActive(); module && module->GetStateDigest())
                    CmdDigest();
                return true;
            }

            OLO_CORE_ERROR("[Server] Failed to load scene: {}", scenePath);
            return false;
        }

        void RegisterConsoleCommands()
        {
            m_Console.RegisterCommand("players", [this](const std::vector<std::string>&)
                                      { CmdPlayers(); }, "List connected players and their ping");
            m_Console.RegisterCommand("kick", [this](const std::vector<std::string>& args)
                                      { CmdKick(args); }, "kick <client_id>: disconnect a client");
            m_Console.RegisterCommand("say", [this](const std::vector<std::string>& args)
                                      { CmdSay(args); }, "say <message>: broadcast a message");
            m_Console.RegisterCommand("save", [this](const std::vector<std::string>&)
                                      { CmdSave(); }, "Write the running scene to its scene file");
            m_Console.RegisterCommand("reload", [this](const std::vector<std::string>&)
                                      { CmdReload(); }, "Reload the scene from its scene file");
            m_Console.RegisterCommand("stats", [this](const std::vector<std::string>&)
                                      { CmdStats(); }, "Print the tick and network statistics now");
            m_Console.RegisterCommand("digest", [this](const std::vector<std::string>&)
                                      { CmdDigest(); }, "Print the game module's digest of the simulation state");
            m_Console.RegisterCommand("submit", [this](const std::vector<std::string>& args)
                                      { CmdSubmit(args); }, "Submit a game command: submit <name> <payload hex>");
            m_Console.RegisterCommand("outcome", [this](const std::vector<std::string>& args)
                                      { CmdOutcome(args); }, "Print a submitted game command's outcome: outcome <id>");
            m_Console.RegisterCommand("trace", [this](const std::vector<std::string>& args)
                                      { CmdTrace(args); }, "Record a command trace: trace start | trace save <path> | trace cancel");
        }

        void CmdPlayers() const
        {
            const auto* server = NetworkManager::GetServer();
            if (!server)
            {
                OLO_CORE_INFO("[Server] Network server not running.");
                return;
            }

            const u32 count = server->GetConnectionCount();
            OLO_CORE_INFO("[Server] Connected players: {}/{}", count, m_Config.MaxPlayers);
            // Snapshot first, then query pings — GetClientPingMs re-takes the mutex
            // ForEachConnection holds, so querying inside the iteration deadlocks.
            const auto& driver = NetworkManager::GetServerDriver();
            for (const auto& info : server->GetConnectionSnapshot())
            {
                OLO_CORE_INFO("  Client {} (conn {}): ping {} ms, pawn {}", info.ClientID,
                              static_cast<u32>(info.Handle), server->GetClientPingMs(info.Handle),
                              driver.GetPlayerEntity(info.ClientID));
            }
            OLO_CORE_INFO("[Server] Replication tick: {} @ {} Hz", NetworkManager::GetCurrentTick(),
                          NetworkManager::GetSnapshotRate());
        }

        void CmdKick(const std::vector<std::string>& args) const
        {
            if (args.empty())
            {
                OLO_CORE_WARN("[Server] Usage: kick <client_id>");
                return;
            }

            auto* server = NetworkManager::GetServer();
            if (!server)
            {
                OLO_CORE_INFO("[Server] Network server not running.");
                return;
            }

            u32 targetId = 0;
            const char* val = args[0].c_str();
            const char* end = val + args[0].size();
            auto [ptr, ec] = std::from_chars(val, end, targetId);
            if (ec != std::errc{} || ptr != end)
            {
                OLO_CORE_WARN("[Server] Invalid client ID '{}'. Usage: kick <client_id>", args[0]);
                return;
            }

            HSteamNetConnection targetHandle = k_HSteamNetConnection_Invalid;
            server->ForEachConnection([&targetId, &targetHandle](HSteamNetConnection handle, const NetworkConnection& conn)
                                      {
                if (conn.GetClientID() == targetId)
                {
                    targetHandle = handle;
                } });

            if (targetHandle != k_HSteamNetConnection_Invalid)
            {
                OLO_CORE_INFO("[Server] Kicking client {} (conn {})", targetId, static_cast<u32>(targetHandle));
                server->CloseConnection(targetHandle, 0, "Kicked by server");
            }
            else
            {
                OLO_CORE_WARN("[Server] Client {} not found.", targetId);
            }
        }

        void CmdSay(const std::vector<std::string>& args) const
        {
            if (args.empty())
            {
                OLO_CORE_WARN("[Server] Usage: say <message>");
                return;
            }

            // Join all args into a single message
            std::string message;
            for (const auto& arg : args)
            {
                if (!message.empty())
                {
                    message += ' ';
                }
                message += arg;
            }

            OLO_CORE_INFO("[Server] Broadcast: {}", message);

            auto* server = NetworkManager::GetServer();
            if (server)
            {
                // Broadcast as a chat message to all connected clients
                server->BroadcastMessage(ENetworkMessageType::ChatReceive,
                                         reinterpret_cast<const u8*>(message.data()),
                                         static_cast<u32>(message.size()),
                                         k_nSteamNetworkingSend_Reliable);
            }
        }

        void CmdSave() const
        {
            if (!m_ActiveScene || m_Config.ScenePath.empty())
            {
                OLO_CORE_WARN("[Server] No active scene to save.");
                return;
            }

            SceneSerializer serializer(m_ActiveScene);
            if (!serializer.Serialize(m_Config.ScenePath))
            {
                OLO_CORE_ERROR("[Server] Scene NOT saved to '{}'", m_Config.ScenePath);
                return;
            }
            OLO_CORE_INFO("[Server] Scene saved to '{}'", m_Config.ScenePath);
        }

        void CmdReload()
        {
            if (m_Config.ScenePath.empty())
            {
                OLO_CORE_WARN("[Server] No scene path configured for reload.");
                return;
            }

            OLO_CORE_INFO("[Server] Reloading scene from '{}'...", m_Config.ScenePath);
            LoadScene(m_Config.ScenePath);
        }

        void CmdStats()
        {
            m_Monitor.ForceReport();
        }

        // The active game module's digest of the running scene's authoritative
        // state (issue #1841), in the form the editor's olo_game_state_digest and
        // the module's tests print, and the fingerprint of the content definitions
        // the run uses (issue #1843).
        void CmdDigest() const
        {
            if (!m_ActiveScene)
            {
                OLO_CORE_WARN("[Server] No state digest: no scene is loaded.");
                return;
            }
            std::string contentReason;
            if (const auto content = GameModuleHost::GetSceneContentFingerprint(*m_ActiveScene, &contentReason))
                OLO_CORE_INFO("[Server] Content fingerprint: {} ({} definitions)", content->ToString(), content->DefinitionCount);
            else
                OLO_CORE_WARN("[Server] No content fingerprint: {}", contentReason);
            std::string reason;
            const auto digest = GameModuleHost::ComputeActiveStateDigest(*m_ActiveScene, &reason);
            if (!digest)
            {
                OLO_CORE_WARN("[Server] No state digest: {}", reason);
                return;
            }
            OLO_CORE_INFO("[Server] State digest at tick {}: {}", m_ActiveScene->GetSimulationTick(), digest->ToString());
            if (digest->NaNCount > 0)
                OLO_CORE_WARN("[Server] The digested state holds {} NaN value(s); authoritative state should hold none.", digest->NaNCount);
        }

        // A game command from the console (issue #1849): the same submit path C#
        // and MCP use, validated now and applied at the next command point.
        void CmdSubmit(const std::vector<std::string>& args)
        {
            if (!m_ActiveScene)
            {
                OLO_CORE_WARN("[Server] No scene is loaded to submit to.");
                return;
            }
            if (args.empty() || args.size() > 2)
            {
                OLO_CORE_WARN("[Server] Usage: submit <command name> <payload hex>");
                return;
            }
            std::string error;
            const auto payload = DecodeGameCommandPayloadHex(args.size() == 2 ? args[1] : std::string(), &error);
            if (!payload)
            {
                OLO_CORE_WARN("[Server] Not submitted: {}", error);
                return;
            }
            const auto receipt = m_ActiveScene->GetGameState().Commands.SubmitBytes(*m_ActiveScene, args[0], *payload);
            if (receipt.Accepted)
                OLO_CORE_INFO("[Server] '{}' accepted as command {}; it applies at the next command point.", args[0], receipt.Id);
            else
                OLO_CORE_WARN("[Server] '{}' refused: {}", args[0], receipt.Reason);
        }

        void CmdOutcome(const std::vector<std::string>& args)
        {
            u64 id = 0;
            const auto parsed = args.size() == 1 ? std::from_chars(args[0].data(), args[0].data() + args[0].size(), id)
                                                 : std::from_chars_result{ nullptr, std::errc::invalid_argument };
            if (!m_ActiveScene || args.size() != 1 || parsed.ec != std::errc{} || parsed.ptr != args[0].data() + args[0].size())
            {
                OLO_CORE_WARN("[Server] Usage: outcome <command id> (with a scene loaded)");
                return;
            }
            const auto outcome = m_ActiveScene->GetGameState().Commands.GetOutcome(id);
            static constexpr const char* kNames[] = { "unknown", "queued", "applied", "refused" };
            OLO_CORE_INFO("[Server] Command {}: {}{}{}", id, kNames[static_cast<u32>(outcome.Status)], outcome.Reason.empty() ? "" : ": ",
                          outcome.Reason);
        }

        void CmdTrace(const std::vector<std::string>& args)
        {
            if (!m_ActiveScene || args.empty())
            {
                OLO_CORE_WARN("[Server] Usage: trace start | trace save <path> | trace cancel (with a scene loaded)");
                return;
            }
            std::string error;
            if (args[0] == "start" && args.size() == 1)
            {
                if (GameTraceRecorder::Start(*m_ActiveScene, {}, &error))
                    OLO_CORE_INFO("[Server] Recording a command trace.");
                else
                    OLO_CORE_WARN("[Server] No trace: {}", error);
                return;
            }
            const auto recorder = GameTraceRecorder::Find(*m_ActiveScene);
            if (!recorder)
            {
                OLO_CORE_WARN("[Server] No trace is being recorded; `trace start` first.");
                return;
            }
            if (args[0] == "cancel" && args.size() == 1)
            {
                recorder->Cancel(*m_ActiveScene);
                OLO_CORE_INFO("[Server] Trace recording cancelled.");
                return;
            }
            if (args[0] != "save" || args.size() != 2)
            {
                OLO_CORE_WARN("[Server] Usage: trace start | trace save <path> | trace cancel");
                return;
            }
            // Written first, detached after: a failed write keeps the recording.
            const auto trace = recorder->Preview(*m_ActiveScene, &error);
            if (!trace || !SaveGameTrace(std::filesystem::path(args[1]), *trace, &error))
            {
                OLO_CORE_WARN("[Server] The trace was not saved{}: {}", trace ? " (still recording; save again or cancel)" : "", error);
                return;
            }
            recorder->Cancel(*m_ActiveScene);
            OLO_CORE_INFO("[Server] Saved a trace of {} commands and {} checkpoints to {}", trace->Commands.size(), trace->Checkpoints.size(), args[1]);
        }

      private:
        ServerConfig m_Config;
        ServerConsole m_Console;
        ServerMonitor m_Monitor{ 30.0f };
        Ref<Scene> m_ActiveScene;
    };

    class OloServerApplication : public Application
    {
      public:
        explicit OloServerApplication(const ApplicationSpecification& spec, const ServerConfig& config)
            : Application(spec)
        {
            if (spec.CommandLineArgs.Contains("--run-fixture") || spec.CommandLineArgs.Contains("--replay-trace"))
                RunFixtureMode(*this);
            else
                PushLayer(std::make_unique<ServerLayer>(config));
        }

        ~OloServerApplication() final = default;
    };

    Application* CreateApplication(ApplicationCommandLineArgs const args)
    {
        // Hand the linked native game module (if this binary was configured with
        // one) to the engine before anything can open a project (issue #1731).
        OLO_REGISTER_LINKED_GAME_MODULE();

        // Parse server configuration from command line
        const bool runner = args.Contains("--run-fixture") || args.Contains("--replay-trace");
        const ServerConfig config = runner ? ServerConfig{} : ServerConfigSerializer::ParseCommandLine(args.Count, args.Args);

        ApplicationSpecification spec;
        spec.Name = "OloEngine Server";
        spec.IsHeadless = true;
        spec.HeadlessTickRate = config.TickRate;
        spec.CommandLineArgs = args;

        // `--smoke-test`: run the full headless startup (DLL load, subsystem
        // init, scene load if configured, network listen) and then auto-close
        // after a few ticks with EXIT_SUCCESS. Used by CI and the in-suite
        // AppLaunchSmokeTest to prove the shipped binary launches with all its
        // runtime DLLs present (issue #303).
        if (args.Contains("--smoke-test"))
        {
            spec.SmokeTestTickLimit = SmokeTestTickCount;
        }

        return new OloServerApplication(spec, config);
    }
} // namespace OloEngine
