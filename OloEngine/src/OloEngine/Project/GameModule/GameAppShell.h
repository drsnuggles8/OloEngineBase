#pragma once

// The app-shell seam (issue #1983, owner decision D-5): a front end a game module
// puts around its scenes in OloRuntime, such as a launcher, a title menu or a
// playtest harness, without OloRuntime naming the game.
//
// Who owns what. The hooks are plain functions. Whatever state a shell keeps (its
// menu, its timers, the scene it is on) is the module's own, typically file-static
// in the module. The registry holds only this table, so the table lives exactly as
// long as the registry: a module a test installs with ScopedModuleForTesting takes
// its shell with it when the test ends.
//
// Only OloRuntime calls these hooks. LoadingStyle is a pure theme lookup, available
// on the linked module before activation. All others require GetActive(). With
// no active module (SandboxProject, or a binary configured without a game project)
// or an active module that registered no shell, the runtime runs exactly as it
// would without this file. OloEditor and OloServer never call it.
//
// When each hook fires, in the runtime's order:
//
//   Start         once, after the project, its script assembly and the save-game
//                 manager are ready and the start scene is known, before that
//                 scene opens. Under --verify-package it is called with
//                 Interactive == false: the shell may refuse the package, but must
//                 not start (no other hook follows). Its answer decides whether
//                 any other hook is called.
//   SceneChanged  each time a scene becomes the running one, after its
//                 OnRuntimeStart and before its first update (`started` is that
//                 scene), the start scene included; and when a scene the shell
//                 asked for was refused, so the previous one keeps running
//                 (`started` is null). A request made while another scene is
//                 still opening is refused this way too: one scene opens at a
//                 time, and a request never replaces a pending one.
//   Frame         each frame with a running scene, after its fixed-step update and
//                 before the save-game tick. Its answer is what the runtime does
//                 next: nothing, open a scene, quit, or quit with a failure.
//   Draw          in the ImGui pass, before the runtime's own loading screen, while
//                 a scene runs and no other scene is still opening.
//   DrawOverlay   in each running scene's UI pass, after the scene's own UI, at
//                 framebuffer pixels with UIRenderer begun (Scene::SetUIOverlay): the
//                 game's own styled screens, drawn over any scene, paused or not. It
//                 only draws what Frame or Draw prepared; it changes no state and
//                 creates no GPU resource.
//   KeyPressed    each non-repeat key press while a scene runs, before the
//                 runtime's own keys (F1); true means the shell handled it.
//   MouseEvent    each mouse button and wheel event while a scene runs and no
//                 other scene is still opening, before the runtime's own handling;
//                 true marks it handled. For screens that read the mouse as events
//                 (a click between two frames still counts) while they hold a
//                 ScopedGameplayInputCapture, which hides polled input from the game.
//   TextTyped     each character the player types while a scene runs and no other
//                 scene is still opening, for a text field on such a screen; true
//                 marks it handled.
//   CloseRequested  when the player closes the window; false keeps the game open,
//                 and the shell then quits when it is ready, through Frame or, since no
//                 frame runs while the window is minimized, Application::Close.
//   Close         once, when the runtime layer detaches, before the running scene
//                 stops.
//
// Every hook but Start is optional.

#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/KeyCodes.h"

#include <glm/vec4.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace OloEngine
{
    class Event;
    class Scene;

    // What OloRuntime knows about this launch when the shell starts.
    struct GameAppShellLaunch
    {
        // The build identity the runtime logged: the packaged manifest's, or this
        // binary's own when there is no manifest.
        std::string_view BuildId;
        std::string_view Commit;
        // The scene the runtime is about to open, as it will open it.
        std::filesystem::path StartScene;
        // The command-line arguments, without the program name.
        std::span<const std::string_view> Arguments;
        // Whether the project's C# assembly loaded.
        bool ScriptAssemblyLoaded = false;
        // False under --verify-package: the runtime only checks the package and
        // exits, so the shell may refuse it but must not start.
        bool Interactive = true;

        [[nodiscard]] bool HasArgument(std::string_view argument) const
        {
            return std::ranges::find(Arguments, argument) != Arguments.end();
        }
    };

    enum class GameAppShellStart : u8
    {
        // Not this launch (another start scene, a package check): no other hook
        // is called.
        Inactive,
        // The shell runs: every other hook is called from now on.
        Active,
        // The launch cannot go on; the runtime exits with the reason as its failure.
        Refused,
    };

    // What the runtime does after a frame, as the shell's Frame hook asks.
    struct GameAppShellRequest
    {
        enum class Kind : u8
        {
            None,
            // Open Scene, a path relative to the scene root the runtime resolves
            // switched-to scenes against, restoring SaveSlot when it is not empty.
            // Without a save, NewGame is what the module's NewWorld starts it with
            // (GameNewWorldParams::Data): one scene can start several games.
            OpenScene,
            // Exit normally.
            Quit,
            // Exit with Reason as the failure.
            Fail,
        };

        Kind Action = Kind::None;
        FString Scene;
        FString SaveSlot;
        FString Reason;
        // An empty object starts the scene as it is authored. A request the module's
        // NewWorld refuses is a refused scene (SceneChanged with null).
        nlohmann::json NewGame = nlohmann::json::object();
        // A new game's seed (GameNewWorldParams::Seed). Empty: the scene's own.
        std::optional<u64> Seed;

        [[nodiscard]] static GameAppShellRequest Open(FString scene, FString saveSlot = {})
        {
            return { Kind::OpenScene, std::move(scene), std::move(saveSlot), {} };
        }
        [[nodiscard]] static GameAppShellRequest OpenNewGame(FString scene, nlohmann::json newGame, std::optional<u64> seed = std::nullopt)
        {
            auto request = Open(std::move(scene));
            request.NewGame = std::move(newGame);
            request.Seed = seed;
            return request;
        }
        [[nodiscard]] static GameAppShellRequest Quit()
        {
            return { Kind::Quit, {}, {}, {} };
        }
        [[nodiscard]] static GameAppShellRequest Fail(FString reason)
        {
            return { Kind::Fail, {}, {}, std::move(reason) };
        }
    };

    struct GameLoadingStyle
    {
        glm::vec4 Background{ 0.04f, 0.07f, 0.10f, 1.0f };
        glm::vec4 Surface{ 0.11f, 0.17f, 0.23f, 1.0f };
        glm::vec4 Text{ 1.0f };
        glm::vec4 Accent{ 0.34f, 0.71f, 0.91f, 1.0f };
        f32 Radius = 10.0f;

        // A picture that fills the screen while the game loads (issue #2208), in place of the panel;
        // empty for none. The runtime reads it once the renderer is up and shows the panel until then,
        // or when the file cannot be read. It covers the screen and keeps its lower edge, whatever the
        // screen's shape.
        std::filesystem::path Picture;
        // Where the progress stands on the picture, in parts of it (left, top, right, bottom), and the
        // colours it is written in there.
        glm::vec4 PictureBand{ 0.06f, 0.84f, 0.94f, 0.96f };
        glm::vec4 PictureText{ 1.0f };
        glm::vec4 PictureAccent{ 0.34f, 0.71f, 0.91f, 1.0f };
        glm::vec4 PictureTrack{ 0.0f, 0.0f, 0.0f, 0.25f };
    };

    // The table a module registers with GameModuleRegistry::SetAppShell. See the
    // header comment for when each one fires.
    struct GameAppShellHooks
    {
        GameAppShellStart (*Start)(const GameAppShellLaunch& launch, FString& outReason) = nullptr;
        void (*SceneChanged)(const std::filesystem::path& scene, Scene* started) = nullptr;
        GameAppShellRequest (*Frame)(Scene& running) = nullptr;
        void (*Draw)() = nullptr;
        void (*DrawOverlay)(u32 width, u32 height) = nullptr;
        bool (*KeyPressed)(KeyCode key, Scene& running) = nullptr;
        bool (*MouseEvent)(Event& event) = nullptr;
        // A character the player typed, for a text field on the shell's screens: the
        // game's own typed text is empty while a screen captures its input. True takes it.
        bool (*TextTyped)(u32 codepoint) = nullptr;
        bool (*CloseRequested)() = nullptr;
        void (*Close)() = nullptr;
        GameLoadingStyle (*LoadingStyle)(std::string_view theme) = nullptr;
    };
} // namespace OloEngine
