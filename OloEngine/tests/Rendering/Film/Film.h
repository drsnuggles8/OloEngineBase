#pragma once

// =============================================================================
// The play-and-film check (issue #2161): play an input at fixed steps, move the
// camera along a planned path, and save numbered pictures with one data row
// each. docs/guides/play-and-film.md is the user's side; scripts/film/film.py
// is the front end that runs this and makes the contact sheet.
//
// This header is the part with no renderer and no test framework: the plan, the
// camera path, the clearance check and the reads a row is made of. FilmTest.cpp
// drives it, with pictures (FilmCapture) or without a GPU (FilmDryRun). Both run
// the same steps, so the dry run's rows are also the proof that taking pictures
// did not change the run.
// =============================================================================

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/Camera/CameraPath.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/RenderingPath.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace OloEngine
{
    class Scene;
    struct ShadowSettings;
} // namespace OloEngine

namespace OloEngine::Tests::Film
{
    using Json = nlohmann::json;

    inline constexpr u32 kPlanSchemaVersion = 1;
    inline constexpr u32 kRowSchemaVersion = 1;

    // ── The plan ────────────────────────────────────────────────────────────

    // A place in absolute world metres. AboveGround: Value.y is a height over
    // the terrain, replaced by a world height when the film starts.
    struct Point
    {
        glm::vec3 Value{ 0.0f };
        bool AboveGround = false;
    };

    // Yaw and pitch are the editor camera's (olo_camera_set_pose): yaw 0 looks
    // along -Z and grows to the right, pitch is positive looking down.
    using CameraPose = CameraPath::Pose;

    struct CameraKey
    {
        f32 At = 0.0f; // 0 the first picture, 1 the last
        Point Position;
        std::optional<Point> LookAt; // instead of Yaw and Pitch
        f32 YawDegrees = 0.0f;
        f32 PitchDegrees = 0.0f;
        bool Cut = false; // jump to this key at its time instead of travelling to it
    };

    // The camera backs away from (or closes on) one target; the distance changes
    // by the same factor in every picture, so the scale changes evenly.
    struct CameraZoom
    {
        Point Target;
        f32 FromMetres = 0.0f;
        f32 ToMetres = 0.0f;
        glm::vec2 YawDegrees{ 0.0f };   // first and last picture
        glm::vec2 PitchDegrees{ 0.0f }; // first and last picture
    };

    // The camera rides on an entity, or on one instance of its instanced mesh (a
    // chair, a skier). It reads where the target was drawn one step ago.
    struct CameraFollow
    {
        std::string Entity;
        std::optional<u32> Instance;
        glm::vec3 Offset{ 0.0f }; // absolute axes, metres
        std::optional<Point> LookAt;
        f32 YawDegrees = 0.0f;
        f32 PitchDegrees = 0.0f;
    };

    // A game's own camera flight (its picture mode): one smooth curve through the
    // places, at one speed, with a soft start and stop. It passes them where the
    // curve does, so they have no times.
    struct CameraFlight
    {
        std::vector<CameraKey> Places;
        // Made by ResolveGroundPoints, which knows the ground.
        CameraPath::Flight Path;
    };

    struct CameraPlan
    {
        f32 FovDegrees = 45.0f;
        f32 NearMetres = 0.2f;
        f32 FarMetres = 20'000.0f;
        std::variant<std::vector<CameraKey>, CameraZoom, CameraFollow, CameraFlight> Move;
    };

    struct ViewColumn
    {
        std::string View;
        std::string Column;
        u32 Row = 0;
    };

    struct Plan
    {
        std::string Id;
        // An .oloproj; empty films a scene with no project open.
        std::string Project;
        // Exactly one of these four. Every path in a plan is relative to OloEditor/,
        // except Scene with a Project: that one is relative to the project's asset
        // directory ("Scenes/X.olo"), like a scene named anywhere else in a project.
        std::string Scene;
        std::string Fixture;
        std::string Save;
        std::string Trace;
        // With Fixture.
        std::string Configuration;
        std::string ConfigurationId;
        u64 Seed = 42;

        // Simulate to this instant of the game's clock before the first picture.
        std::optional<u64> StartInstant;
        // The clock's pacing level while filming (KESTREL: speed 1 to 5). Empty:
        // whatever speed the world runs at.
        std::optional<u32> PaceLevel;
        f32 StepSeconds = 1.0f / 60.0f;
        u32 Pictures = 0;
        // Steps from one picture to the next. Every step is rendered, so motion
        // vectors and temporal effects are those of play.
        u32 StepsPerPicture = 1;
        // Frames rendered at the first pose with the world held, before step 0.
        u32 WarmupFrames = 60;

        u32 Width = 1920;
        u32 Height = 1080;
        RenderingPath Path = RenderingPath::Deferred;
        // Empty: the project's own quality setting.
        std::optional<QualityPreset> Quality;
        std::optional<UpscaleMode> Upscale;
        std::optional<u32> Msaa;
        std::optional<bool> Taa;
        // Fixed exposure; empty keeps what the scene uses, auto exposure included.
        std::optional<f32> Exposure;

        CameraPlan Camera;
        // Metres the camera keeps from the ground.
        f32 GroundClearance = 0.5f;
        // Entities the camera may be inside of (a sky dome, a room).
        std::vector<std::string> MayBeInside;

        // Must exist; each row records where they are.
        std::vector<std::string> Entities;
        // Root entities whose UI is taken off the picture.
        std::vector<std::string> Hide;
        // False: none of the scene's own interface is drawn, world-anchored signs included, as in
        // a game's picture mode. The plan then names no `hide`.
        bool Interface = true;
        std::vector<ViewColumn> Views;

        [[nodiscard]] u32 TotalSteps() const
        {
            return (Pictures - 1) * StepsPerPicture + 1;
        }
    };

    // Throws std::invalid_argument naming the field: an unknown key, a wrong type,
    // a value that is not finite or out of range, two inputs or none.
    [[nodiscard]] Plan ParsePlan(const Json& document);
    [[nodiscard]] Plan LoadPlan(const std::filesystem::path& file);

    // ── Camera ──────────────────────────────────────────────────────────────

    using GroundHeight = std::function<std::optional<f32>(f32 x, f32 z)>;

    // Turns every "above ground" point into a world position, and lays out a
    // flight, which stays `clearance` metres above the ground. Throws
    // std::invalid_argument when there is no terrain under a point.
    void ResolveGroundPoints(CameraPlan& camera, const GroundHeight& ground, f32 clearance);

    // The pose at `t` in [0, 1] of a film. `target` is where a followed entity is
    // (ignored by the other moves). The points must be resolved.
    [[nodiscard]] CameraPose PoseAt(const CameraPlan& camera, f32 t, const glm::vec3& target);
    using CameraPath::LookingAt;

    // The followed target in absolute metres; nullopt with the reason when the
    // entity or the instance is not there.
    [[nodiscard]] std::optional<glm::vec3> FindTarget(Scene& scene, const CameraFollow& follow, std::string& reason);

    // `wanted`, or the next id no entity of the scene has: CreateEntityWithUUID
    // takes the id from an entity that has it, and the game then finds the wrong one.
    [[nodiscard]] UUID FreeEntityId(const Scene& scene, u64 wanted);

    // ── The picture ─────────────────────────────────────────────────────────

    // The settings a film draws with: the scene's authored post-processing, the
    // plan's quality preset (else `projectTier`, null without a project), and what
    // the plan sets itself.
    void ApplyPicture(const Plan& plan, const Scene& scene, const QualityTieringSettings* projectTier, RendererSettings& renderer,
                      PostProcessSettings& post, ShadowSettings& shadows);

    // Adds `frame` and `timing` of the step just drawn, all its views together.
    // `frameBefore` is the profiler's frame number before it; false when nothing
    // was drawn since.
    [[nodiscard]] bool ReadFrame(u32 frameBefore, Json& row);

    // ── Clearance ───────────────────────────────────────────────────────────

    // Gives every terrain that is not streamed the height field its first rendered
    // frame would build (an image, a noise recipe or flat), so the ground is there
    // before that frame, and in a run that renders none.
    void LoadGround(Scene& scene);

    // The space a foliage layer's mesh takes, in the mesh's own units (a tree is
    // one unit high; a rock face is authored in metres). Per slice of its height a
    // circle, which fits a crown, and a box, which fits a slab: inside is in both.
    struct PlantShape
    {
        struct Slice
        {
            glm::vec2 Min{ 0.0f }; // x and z
            glm::vec2 Max{ 0.0f };
            f32 Radius = -1.0f; // below 0: no vertex
        };
        f32 Low = 0.0f;
        f32 High = 1.0f;
        std::vector<Slice> Slices;

        [[nodiscard]] bool Contains(const glm::vec3& at) const;
        // The farthest any of it lies from its root, across the ground and at all.
        [[nodiscard]] f32 Widest() const;
        [[nodiscard]] f32 Farthest() const;
    };
    // The loader the renderer reads a layer's mesh with, which needs no GPU.
    // nullopt when the file does not load.
    [[nodiscard]] std::optional<PlantShape> ReadPlantShape(const std::filesystem::path& mesh);

    // Says what a camera position is inside of, from the CPU copies of the world:
    // the terrain's height field, the plants its foliage layers place (the
    // renderer's own generator, each with its mesh's crown), and the boxes of
    // meshes and models. Nothing here needs a GPU.
    class Clearance
    {
      public:
        Clearance(Scene& scene, f32 groundMetres, std::vector<std::string> mayBeInside);
        ~Clearance();
        Clearance(const Clearance&) = delete;
        Clearance& operator=(const Clearance&) = delete;

        // Empty when the position is free; otherwise what it is inside of.
        [[nodiscard]] std::vector<std::string> Check(const glm::vec3& absolute);
        // What could not be checked, once each: say so rather than pass quietly.
        [[nodiscard]] const std::vector<std::string>& Notes() const
        {
            return m_Notes;
        }

      private:
        struct Plants;
        void Note(std::string note);
        void BuildPlants();
        // The shape of a layer's mesh; nullptr when it has none that loads.
        [[nodiscard]] const PlantShape* ShapeOf(const std::string& meshPath);

        Scene& m_Scene;
        f32 m_GroundMetres = 0.0f;
        std::vector<std::string> m_MayBeInside;
        std::vector<std::string> m_Notes;
        std::unordered_map<std::string, std::optional<PlantShape>> m_Shapes;
        std::unique_ptr<Plants> m_Plants;
    };

    // ── Reads for a row ─────────────────────────────────────────────────────

    // The active project's entity whose name is closest to `name`, for "did you
    // mean"; empty when nothing is close.
    [[nodiscard]] std::string NearestEntityName(Scene& scene, std::string_view name);

    // One cell of a published state view as JSON. nullopt with the reason when the
    // view, column or row does not exist.
    [[nodiscard]] std::optional<Json> ReadViewColumn(const Scene& scene, const ViewColumn& column, std::string& reason);

    // ── The game module ─────────────────────────────────────────────────────

    // A build with a game project registers its module here from a file its
    // CMakeLists adds to this binary; an engine-only build never calls it, and a
    // plan that opens the game's project is then refused by Project::Load.
    struct GameModuleEntry
    {
        std::string_view Name;
        GameModuleHost::RegisterFn Register = nullptr;
    };
    [[nodiscard]] GameModuleEntry& LinkedGameModule();
} // namespace OloEngine::Tests::Film
