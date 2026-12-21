#include "OloEnginePCH.h"
#include "OloEngine.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Build/GameBuildPipeline.h"
#include "OloEngine/Core/EntryPoint.h"
#include "OloEngine/Project/GameModule/GameModuleLink.h"
#include "OloEngine/Project/ProjectSelection.h"
#include "OloEngine/Scene/SceneTransition.h"

#include "OloEngine/Renderer/ShaderRegistry.h"
#include "EditorLayer.h"

#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>

namespace OloEngine
{
    namespace
    {
        void BuildGameFromCommandLine(Application& app, ApplicationCommandLineArgs args,
                                      std::string_view output)
        {
            const auto launch = ParseProjectLaunchArguments(args.Count, args.Args);
            if (output.empty() || launch.Project.empty() || !launch.MissingValueFor.empty())
            {
                app.CloseWithFailure("Usage: OloEditor --build-game=<output directory> --project <file.oloproj> [--scene <asset-relative scene>]");
                return;
            }

            const auto selection = ResolveProjectSelection(launch, Application::GetStartupWorkingDirectory());
            const auto project = Project::Load(selection.Path);
            if (!project)
            {
                app.CloseWithFailure(Project::GetLastLoadError());
                return;
            }

            GameBuildSettings settings;
            settings.GameName = project->GetConfig().Name;
            if (settings.GameName.empty() || settings.GameName == "." || settings.GameName == ".." ||
                settings.GameName.find_first_of("\\/:\"<>|?*") != std::string::npos ||
                settings.GameName.back() == '.' || settings.GameName.back() == ' ')
            {
                app.CloseWithFailure("[GameBuild] The project name must be a valid output folder and executable name.");
                return;
            }
            settings.OutputDirectory = std::filesystem::absolute(output);
            if (std::filesystem::exists(settings.OutputDirectory / settings.GameName))
            {
                app.CloseWithFailure("[GameBuild] Choose a fresh output directory for this candidate.");
                return;
            }
            if (!launch.Scene.empty())
            {
                const auto assetRoot = Project::GetAssetDirectory();
                const auto scene = SceneTransition::ResolveScenePath(launch.Scene.generic_string(), assetRoot);
                const auto relative = scene.lexically_relative(assetRoot);
                if (relative.empty() || relative.begin()->string() == "..")
                {
                    app.CloseWithFailure("[GameBuild] The requested scene must exist under the project asset directory.");
                    return;
                }
                settings.StartScene = relative;
            }

            auto assets = Ref<EditorAssetManager>::Create();
            assets->InitializeReadOnly();
            if (!assets->RegisterProjectCacheArtefacts())
            {
                app.CloseWithFailure("[GameBuild] Could not register the project's cached assets. See the log.");
                return;
            }
            Project::SetAssetManager(assets);
            std::atomic<f32> progress = 0.0f;
            const auto result = GameBuildPipeline::Build(settings, progress);
            if (!result.Success)
                app.CloseWithFailure("[GameBuild] " + result.ErrorMessage);
            else
                app.Close();
        }
    } // namespace

    class OloEngineEditor : public Application
    {
      public:
        explicit OloEngineEditor(const ApplicationSpecification& spec, bool pushEditorLayer = true)
            : Application(spec)
        {
            // In `--smoke-test` mode the EditorLayer is skipped: it drives the
            // GL/ImGui editor UI which needs a real OpenGL 4.6 context, and the
            // app runs window-less there. See CreateApplication below.
            //
            // #691: the layer is pushed on BOTH backends and drives a
            // FULL editor session on each. Under --rhi=vulkan the scene
            // renders through the Vulkan graph and the ImGui editor UI
            // composites over the swapchain via the Vulkan ImGui backend
            // (VulkanImGuiBackend) — panels, viewport and overlays all paint,
            // exactly as under GL.
            if (pushEditorLayer)
            {
                PushLayer(std::make_unique<EditorLayer>());
                if (Renderer::GetAPI() != RendererAPI::API::OpenGL)
                {
                    OLO_CORE_INFO("[RHI] EditorLayer under --rhi=vulkan: full editor session — the scene "
                                  "renders through the graph and the ImGui editor UI composites over the "
                                  "swapchain via the Vulkan ImGui backend (#691)");
                }
            }
        }

        ~OloEngineEditor() final = default;
    };

    Application* CreateApplication(ApplicationCommandLineArgs const args)
    {
        // Hand the linked native game module (if this binary was configured with
        // one) to the engine before anything can open a project (issue #1731).
        OLO_REGISTER_LINKED_GAME_MODULE();

        ApplicationSpecification spec;
        spec.Name = "OloEditor";
        spec.IsEditor = true;
        spec.CommandLineArgs = args;

        // Run against a private, initially empty cache. Only the packaging
        // script selects the artifacts that are safe to ship. A normal cook
        // still needs neither the 3D graph nor a second graphics backend.
        if (args.Contains("--bake-launch-shaders"))
        {
            spec.HideWindow = true;
            spec.PreferredRenderer = RendererType::Renderer3D;
            auto app = std::make_unique<OloEngineEditor>(spec, /*pushEditorLayer=*/false);
            // Pass-owned programs can still be linking when Init returns.
            // Finish those too so their program binaries actually get saved.
            auto& registry = ShaderRegistry::Get();
            for (const auto& name : registry.GetAllNames())
            {
                for (auto& shader : registry.FindShaders(name))
                {
                    shader->EnsureLinked();
                    if (!shader->IsReady())
                    {
                        app->CloseWithFailure("Launch shader failed to link: " + name);
                        return app.release();
                    }
                }
                for (const auto& shader : registry.FindComputeShaders(name))
                {
                    if (!shader->IsValid())
                    {
                        app->CloseWithFailure("Launch compute shader failed to compile: " + name);
                        return app.release();
                    }
                }
            }
            app->Close();
            return app.release();
        }

        constexpr std::string_view buildFlag = "--build-game=";
        for (int i = 1; i < args.Count; ++i)
        {
            const std::string_view argument = args[i];
            if (argument.starts_with(buildFlag))
            {
                // Cooking registered textures uses the live renderer, but a
                // command-line cook has no editor UI and must not steal focus.
                spec.HideWindow = true;
                auto app = std::make_unique<OloEngineEditor>(spec, /*pushEditorLayer=*/false);
                BuildGameFromCommandLine(*app, args, argument.substr(buildFlag.size()));
                return app.release();
            }
        }

        // `--smoke-test`: validate that the binary launches and resolves all its
        // statically-imported runtime DLLs (FFmpeg etc.), then exit cleanly. The
        // missing-DLL bug class this guards against (issue #303) kills the process
        // in the OS loader before main() is even reached, so simply reaching a
        // clean exit proves the DLLs are present. The editor's GL/ImGui path needs
        // a real OpenGL 4.6 context that CI runners don't have, so smoke mode runs
        // window-less (IsHeadless) and skips the EditorLayer — mirroring the repo's
        // "degrade gracefully where there's no GL" convention.
        if (args.Contains("--smoke-test"))
        {
            spec.IsHeadless = true;
            spec.SmokeTestTickLimit = SmokeTestTickCount;
            return new OloEngineEditor(spec, /*pushEditorLayer=*/false);
        }

        return new OloEngineEditor(spec);
    }
} // namespace OloEngine
