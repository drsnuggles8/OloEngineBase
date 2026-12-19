#pragma once

#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Scene/Scene.h"

#include <filesystem>
#include "OloEngine/Containers/String.h"
#include <string_view>

namespace OloEngine::SceneTransition
{
    // Runtime scene load/switch support (issue #642).
    //
    // A script requests a scene change by name (`Scene::SetPendingSceneLoad`);
    // the host — OloRuntime's RuntimeLayer or the editor's Play mode — services
    // the request once the tick has returned. These two helpers are the shared
    // half of that servicing, so both hosts resolve names and validate the
    // loaded scene the same way.

    /// Scene file extensions the loader accepts, matching the editor's
    /// "Open Scene" filter.
    [[nodiscard]] bool IsSceneFileExtension(const std::filesystem::path& path);

    /// Resolve a script-supplied scene request to an existing file on disk.
    ///
    /// `request` is whatever the script passed — a bare name ("Level2"), a
    /// file name ("Level2.olo"), or a relative path ("Scenes/Level2.olo").
    /// Candidates are tried in this order, each with and without an appended
    /// `.olo`:
    ///   1. `rootDirectory / request`
    ///   2. `rootDirectory / "Scenes" / request`
    ///   3. `request` as given (relative to the current working directory)
    ///   4. a recursive search of `rootDirectory / "Scenes"` for a file whose
    ///      name matches (sorted, so the answer is deterministic)
    ///
    /// An empty `rootDirectory` means the current working directory, which is
    /// where a shipped game's data lives.
    ///
    /// Returns an empty path when nothing matches, when the request names a
    /// non-scene file, or when it is ABSOLUTE or contains a `..` component — a
    /// scene request has no legitimate reason to climb out of the game's data
    /// directory. Both forms are refused, not just `..`: appending an absolute
    /// path replaces the root, so allowing one would make the `..` check
    /// pointless.
    [[nodiscard]] std::filesystem::path ResolveScenePath(std::string_view request,
                                                         const std::filesystem::path& rootDirectory = {});

    struct LoadResult
    {
        /// The deserialized scene, or null when the load failed. It has NOT
        /// been started — the caller still owns `OnViewportResize` /
        /// `OnRuntimeStart` and the ordering against the outgoing scene's
        /// `OnRuntimeStop`.
        Ref<Scene> LoadedScene;
        /// Human-readable reason the load failed. Empty on success.
        FString Error;

        [[nodiscard]] explicit operator bool() const
        {
            return static_cast<bool>(LoadedScene);
        }
    };

    /// Deserialize `path` into a brand-new Scene.
    ///
    /// Deliberately loads into a fresh Scene and validates it BEFORE the caller
    /// tears anything down, so a bad path or a camera-less scene leaves the
    /// running game on its current scene instead of dropping it into a black
    /// screen (or, worse, closing it).
    ///
    /// `requirePrimaryCamera` refuses a scene with no primary CameraComponent —
    /// the runtime has no editor camera to fall back on, so such a scene would
    /// render nothing.
    /// When `saveSlot` is non-empty, restore it into the successfully
    /// deserialized scene before returning. A restore failure discards the new
    /// scene so the host has not yet stopped its current one.
    [[nodiscard]] LoadResult LoadSceneFile(const std::filesystem::path& path, bool requirePrimaryCamera,
                                           std::string_view saveSlot = {});

    /// The scene-level render settings Renderer3D mirrors as process-global
    /// state. A scene stores them; the renderer only sees them once they are
    /// published, which every host must do when a scene becomes the one it
    /// draws (issue #1563).
    struct SceneRenderSettings
    {
        PostProcessSettings PostProcess;
        SnowSettings Snow;
        WindSettings Wind;
        SnowAccumulationSettings SnowAccumulation;
        SnowEjectaSettings SnowEjecta;
        SkinDiffusionSettings SkinDiffusion;
        PrecipitationSettings Precipitation;
        FogSettings Fog;
        /// Issue #1601. Mirrors RendererSettings::Path; publishing it is what
        /// makes a shipped game draw on the path the scene was authored on.
        RenderingPath Path = RenderingPath::Forward;

        // Exact identity: the runtime keeps the running scene on screen while
        // the next one's pipelines compile only when both draw under the same
        // settings (#1886).
        bool operator==(const SceneRenderSettings&) const = default;

        [[nodiscard]] static SceneRenderSettings Capture(const Scene& scene);
        /// What the renderer currently draws with, quality tiering included.
        [[nodiscard]] static SceneRenderSettings CaptureRenderer();
        void Apply(Scene& scene) const;
        void PublishToRenderer() const;
        /// The world half of PublishToRenderer: everything but the post-process
        /// stack and the path, which are the view's configuration (#1689).
        void PublishWorldToRenderer() const;
    };

    /// Make `scene`'s authored render settings the renderer's effective ones:
    /// publish them, overlay the quality tier (when `tiering` is non-null), then
    /// push the result into the render graph if Renderer3D is up. The order is
    /// the contract: authored first, tier on top. In OloRuntime the tier is the
    /// player's graphics setting (UserSettings, #1759) once they have saved one:
    /// the runtime writes it into the project's QualityTiering.
    ///
    /// The shared activation seam for the editor's scene open, the editor's
    /// Play-mode scene switch, and the runtime's initial load, reload and
    /// script-driven switch.
    void ApplySceneRenderSettings(const Scene& scene, const QualityTieringSettings* tiering);

    /// As above, with the active project's quality tier (none without a project).
    void ApplySceneRenderSettings(const Scene& scene);

    /// Only the tier half of ApplySceneRenderSettings: overlay `tiering` on the
    /// renderer's live post-process, shadow and renderer settings and push them
    /// into the render graph. For a tier change while a scene runs (a player's
    /// graphics setting), so the scene's authored and script-set values stay.
    void ApplyQualityTier(const QualityTieringSettings& tiering);

    /// Publish only `scene`'s world settings (snow, skin diffusion, fog, wind,
    /// snow accumulation, snow ejecta, precipitation): the ones that live in
    /// the renderer's scene state and that Renderer3D::ResetSceneState drops
    /// (#1689). Scene::OnRuntimeStart and OnSimulationStart call it right after
    /// their reset, so a scene that starts running draws with its own. The
    /// post-process stack and the path are the view's configuration and stay
    /// as they are.
    void PublishSceneWorldSettings(const Scene& scene);

    /// Copy the renderer's live world settings into `scene`: the editor's edit
    /// buffer into the Play or Simulate copy, which publishes from its own
    /// settings when it starts.
    void CaptureRendererWorldSettings(Scene& scene);
} // namespace OloEngine::SceneTransition
