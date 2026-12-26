// OLO_TEST_LAYER: plumbing
// =============================================================================
// FilmTest.cpp — the play-and-film tool runs (issue #2161).
//
// Both cases are TOOL RUNS, not checks the suite makes: `--olo-film=<plan.json>`
// narrows the filter to one of them, the way --olo-capture-manifest does.
//
//   FilmCapture.RunWhenRequested   plays the plan and saves a picture and a data
//                                  row every steps_per_picture steps, on the
//                                  backend --olo-rhi names. No window.
//   FilmDryRun.RunWhenRequested    (--olo-film-dry-run) plays the same steps with
//                                  rendering off, needs no GPU, and checks what a
//                                  capture would trip over: files, names, and a
//                                  camera inside the ground, a tree or an object.
//
// Written to --olo-film-out: rows.jsonl (one row per picture), film.json (the
// plan as played, the build, the problems found) and frames/NNNN.png. Neither
// says whether the pictures look right. docs/guides/play-and-film.md.
// =============================================================================

#include "OloEnginePCH.h"

#include "Film.h"

#include "../../TestOptions.h"
#include "../PropertyTests/RenderPropertyTest.h"
#include "../PropertyTests/RendererAttachedTest.h"
#include "../PropertyTests/TestRenderBackend.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/BuildInfo.h"
#include "OloEngine/Core/FastRandom.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/Project/GameModule/GameWorld.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/UI/UIDataLayer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Scripting/Lua/LuaScriptEngine.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glad/gl.h>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        using namespace Film;
        namespace fs = std::filesystem;
        using Clock = std::chrono::steady_clock;

        // The instant of the engine's mocked clock at step 0. Warm-up frames count
        // up to it, so a dry run, which has none, gives every step the same time.
        constexpr f32 kFirstStepSeconds = 100.0f;
        constexpr f32 kWarmupSeconds = 1.0f / 60.0f;

        // The engine's time before warm-up frame `frame` (0 also while loading).
        f32 WarmupTime(const Plan& plan, u32 frame)
        {
            return kFirstStepSeconds - static_cast<f32>(plan.WarmupFrames - frame) * kWarmupSeconds;
        }

        // Fixed, so a run's entity ids do not depend on a random draw. The next free
        // one when the scene has an entity with this id.
        constexpr u64 kCameraId = 0x4F4C4F46494C4D31ull; // "OLOFILM1"

        // Thrown out of a replay when the last picture is taken.
        struct FilmComplete
        {
        };

        // Thrown when a plan's names or camera are wrong: nothing worth playing.
        struct Stopped
        {
        };

        struct Moment
        {
            u32 Step = 0;
            std::optional<u32> Picture;
            CameraPose Pose;
        };

        // What a capture does with a step that a dry run does not, and the reverse.
        class Stage
        {
          public:
            virtual ~Stage() = default;
            // Whether the scene renders: a game loads its models only when it does.
            [[nodiscard]] virtual bool Renders() const = 0;
            // Loading a scene may upload to the GPU, which a backend only takes
            // inside a frame.
            virtual void Load(const std::function<void()>& work) = 0;
            // The scene is ready and the camera stands at the first pose.
            virtual void Begin(const Plan& plan, Ref<Scene> scene) = 0;
            // Exactly one simulation step of the scene.
            virtual void Tick(Scene& scene, f32 seconds) = 0;
            // After the tick. Adds what it knows to a picture's row.
            virtual void Taken(const Moment& moment, Json& row) = 0;
        };

        // The project a plan names, open with a read-only asset manager, for the
        // life of the object. The ProjectIsolation listener puts the previous one back.
        class OpenProject
        {
          public:
            explicit OpenProject(const Plan& plan)
            {
                if (plan.Project.empty())
                    return;
                if (!fs::is_regular_file(plan.Project))
                    throw std::invalid_argument("the project does not exist: " + fs::absolute(plan.Project).string());
                if (const auto& module = LinkedGameModule(); module.Register && !GameModuleHost::GetLinked() &&
                                                             !GameModuleHost::RegisterLinkedModule(module.Name, module.Register))
                    throw std::runtime_error("the game module '" + std::string(module.Name) + "' did not register (see the log)");
                if (!Project::Load(plan.Project))
                    throw std::runtime_error("the project did not open: " + Project::GetLastLoadError());
                m_Assets = Ref<EditorAssetManager>::Create();
                m_Assets->InitializeReadOnly();
                Project::SetAssetManager(m_Assets);
            }

            ~OpenProject()
            {
                if (!m_Assets)
                    return;
                m_Assets->UnloadLoadedAssets();
                m_Assets->Shutdown();
            }

            OpenProject(const OpenProject&) = delete;
            OpenProject& operator=(const OpenProject&) = delete;

          private:
            Ref<EditorAssetManager> m_Assets;
        };

        Json ReadJsonFile(const std::string& path, std::string_view what)
        {
            std::ifstream stream(path);
            if (!stream)
                throw std::invalid_argument("the " + std::string(what) + " cannot be opened: " + fs::absolute(path).string());
            try
            {
                return Json::parse(stream);
            }
            catch (const Json::parse_error& error)
            {
                throw std::invalid_argument(path + ": " + error.what());
            }
        }

        Json ToJson(const glm::vec3& v)
        {
            return Json::array({ v.x, v.y, v.z });
        }

        // ── One playing of a plan ───────────────────────────────────────────

        class Player
        {
          public:
            Player(Plan plan, fs::path directory, Stage& stage)
                : m_Plan(std::move(plan)), m_Directory(std::move(directory)), m_Stage(stage)
            {
            }

            // Plays the plan and writes the rows. Problems are collected, so a dry
            // run reports all it finds; whatever stops the play is the last one.
            void Run()
            {
                fs::create_directories(m_Directory);
                m_Rows.open(m_Directory / "rows.jsonl", std::ios::trunc);
                if (!m_Rows)
                    throw std::runtime_error("cannot write " + (m_Directory / "rows.jsonl").string());
                try
                {
                    Time::SetMockTime(WarmupTime(m_Plan, 0));
                    RandomUtils::SetGlobalSeed(m_Plan.Seed);
                    const OpenProject project(m_Plan);
                    struct Stop
                    {
                        Ref<Scene>& World;
                        ~Stop()
                        {
                            if (World && World->IsRunning())
                                World->OnRuntimeStop();
                            World.Reset();
                        }
                    } stop{ m_Scene };
                    m_Stage.Load([this]
                                 { LoadInput(); });
                    StartClock();
                    Play();
                }
                catch (const Stopped&)
                {
                    // The problems say why.
                }
                catch (const std::exception& error)
                {
                    Problem("run", error.what());
                }
                Time::ClearMockTime();
                m_Rows.close();
            }

            void WriteReport(const std::string& mode, const Json& host) const
            {
                Json report = {
                    { "schema_version", kRowSchemaVersion },
                    { "mode", mode },
                    { "id", m_Plan.Id },
                    { "pictures_planned", m_Plan.Pictures },
                    { "pictures", m_Pictures },
                    { "complete", m_Pictures == m_Plan.Pictures && m_Problems.empty() },
                    { "step_seconds", m_Plan.StepSeconds },
                    { "steps_per_picture", m_Plan.StepsPerPicture },
                    { "size", { m_Plan.Width, m_Plan.Height } },
                    { "path", ToToken(m_Plan.Path) },
                    { "build", { { "id", BuildInfo::GetBuildId() }, { "commit", BuildInfo::GetGitHash() }, { "dirty", BuildInfo::IsWorkingTreeDirty() } } },
                    { "digest", m_DigestNote.empty() ? Json("in every row") : Json("none: " + m_DigestNote) },
                    { "content_fingerprint", m_Fingerprint },
                    { "replay", m_Replay },
                    { "problems", m_Problems },
                    { "notes", m_Notes },
                };
                report.update(host);
                std::ofstream out(m_Directory / "film.json", std::ios::trunc);
                out << report.dump(2) << '\n';
                if (!out)
                    throw std::runtime_error("cannot write " + (m_Directory / "film.json").string());
            }

            void Problem(std::string_view check, std::string message)
            {
                m_Problems.push_back({ { "check", check }, { "message", std::move(message) } });
            }

            void Note(std::string note)
            {
                m_Notes.push_back(std::move(note));
            }

            [[nodiscard]] const Json& Problems() const
            {
                return m_Problems;
            }

          private:
            void LoadInput()
            {
                if (!m_Plan.Trace.empty())
                {
                    std::string error;
                    m_Trace = LoadGameTrace(m_Plan.Trace, &error);
                    if (!m_Trace)
                        throw std::invalid_argument("the trace did not load: " + error);
                    m_Scene = CreateGameTraceScene(*m_Trace, &error);
                    if (!m_Scene)
                        throw std::runtime_error("the trace's starting world could not be built: " + error);
                    return;
                }
                if (!m_Plan.Fixture.empty())
                {
                    const auto fixture = ReadJsonFile(m_Plan.Fixture, "fixture");
                    const auto configurations = ReadJsonFile(m_Plan.Configuration, "configuration").at("configurations");
                    const auto found = std::ranges::find_if(configurations, [this](const Json& entry)
                                                            { return entry.at("id") == m_Plan.ConfigurationId; });
                    if (found == configurations.end())
                        throw std::invalid_argument(m_Plan.Configuration + " has no configuration '" + m_Plan.ConfigurationId + "'");
                    m_Scene = PrepareGameFixtureScene(fixture, *found, m_Plan.Seed);
                    m_Scene->OnRuntimeStart();
                    if (fixture.contains("commands"))
                        throw std::invalid_argument("the fixture lists commands, which only its runner injects: record its trace "
                                                    "(OloServer --run-fixture ... --record-traces) and film that");
                    return;
                }
                auto scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                if (!m_Plan.Save.empty())
                {
                    std::vector<u8> payload;
                    if (!fs::is_regular_file(m_Plan.Save))
                        throw std::invalid_argument("the save-game does not exist: " + fs::absolute(m_Plan.Save).string());
                    if (!SaveGameFile::ReadPayload(m_Plan.Save, payload))
                        throw std::runtime_error("the save-game cannot be read (see the log): " + m_Plan.Save);
                    scene->PinGameContent();
                    scene->OnRuntimeStart();
                    m_Scene = scene;
                    if (!SaveGameSerializer::RestoreSceneState(*scene, payload))
                        throw std::runtime_error("the save-game did not restore (see the log): " + m_Plan.Save);
                    return;
                }
                const fs::path file = m_Plan.Project.empty() ? fs::path(m_Plan.Scene) : Project::GetAssetDirectory() / m_Plan.Scene;
                if (!fs::is_regular_file(file))
                    throw std::invalid_argument("the scene does not exist: " + fs::absolute(file).string());
                if (!SceneSerializer(scene).Deserialize(file))
                    throw std::runtime_error("the scene did not load (see the log): " + file.string());
                scene->PinGameContent();
                GameNewWorldParams params;
                params.Seed = m_Plan.Seed;
                scene->PrepareNewGameWorld(params);
                scene->OnRuntimeStart();
                m_Scene = scene;
            }

            void StartClock()
            {
                auto& scene = *m_Scene;
                const auto* module = GameModuleHost::GetActive();
                m_Hooks = module ? module->GetReplayHooks() : nullptr;
                if (const auto fingerprint = GameModuleHost::GetSceneContentFingerprint(scene))
                    m_Fingerprint = fingerprint->ToString();
                (void)GameModuleHost::ComputeActiveStateDigest(scene, &m_DigestNote);

                if ((m_Plan.StartInstant || m_Plan.PaceLevel) && !m_Hooks)
                    throw std::invalid_argument("start_instant and pace_level drive a game's clock, and no game module with one is active");
                if (m_Plan.PaceLevel && *m_Plan.PaceLevel > m_Hooks->MaxPaceLevel)
                    throw std::invalid_argument(std::format("pace_level {} is above the game's highest, {}", *m_Plan.PaceLevel, m_Hooks->MaxPaceLevel));
                if (!m_Trace && m_Plan.StartInstant)
                    AdvanceTo(*m_Plan.StartInstant);
                if (!m_Trace && m_Plan.PaceLevel)
                    m_Hooks->SetDrive(scene, { .Pace = GameReplayPace::Level, .Level = *m_Plan.PaceLevel });
            }

            // Everything between the world the film starts from and its first step.
            // Each check here reports and carries on, so one dry run finds them all.
            void Settle()
            {
                auto& scene = *m_Scene;
                if (!m_Plan.Interface)
                    scene.GetUIData().Enabled = false;
                for (const auto& name : m_Plan.Hide)
                {
                    Entity entity = scene.FindEntityByName(name);
                    if (!entity)
                        Problem("name", "hide: " + Missing(name));
                    else if (!entity.HasComponent<UICanvasComponent>())
                        Problem("name", "hide: '" + name + "' has no UI canvas to hide");
                    else
                        entity.RemoveComponent<UICanvasComponent>();
                }

                TakeCamera();
                LoadGround(scene);
                try
                {
                    ResolveGroundPoints(m_Plan.Camera, [&scene](f32 x, f32 z) -> std::optional<f32>
                                        {
                                            const glm::vec3 at = scene.AbsoluteToRebased({ x, 0.0f, z });
                                            const auto height = SampleTerrainGroundHeight(scene, at.x, at.z);
                                            if (!height)
                                                return std::nullopt;
                                            return scene.RebasedToAbsolute({ at.x, *height, at.z }).y; },
                                        // A hair over what the clearance check asks for.
                                        m_Plan.GroundClearance + 0.05f);
                }
                catch (const std::invalid_argument& error)
                {
                    Problem("camera", error.what());
                }
                // What a game draws from its state (a lift's chairs, its guests) exists
                // after its first presented frame. Held still, so nothing moves on.
                scene.SetPaused(true);
                scene.SetRenderingEnabled(m_Stage.Renders());
                m_Stage.Load([&scene]
                             {
                    if (const auto* module = GameModuleHost::GetActive())
                        module->PresentFrame(scene, 0.0f); });
                scene.SetPaused(false);

                for (const auto& name : m_Plan.Entities)
                    if (!scene.FindEntityByName(name))
                        Problem("name", "entities: " + Missing(name));
                for (const auto& name : m_Plan.MayBeInside)
                    if (!scene.FindEntityByName(name))
                        Problem("name", "may_be_inside: " + Missing(name));
                if (const auto* follow = std::get_if<CameraFollow>(&m_Plan.Camera.Move))
                {
                    std::string reason;
                    if (!FindTarget(scene, *follow, reason))
                        Problem("name", reason);
                }
                if (!m_Problems.empty())
                    throw Stopped{};
                SetCamera(Pose(0));
                m_Stage.Begin(m_Plan, m_Scene);
                // A capture's warm-up frames may have drawn from the shared stream.
                RandomUtils::SetGlobalSeed(m_Plan.Seed);
                m_Settled = true;
            }

            void Play()
            {
                if (!m_Trace)
                {
                    Settle();
                    for (m_Step = 0; m_Step < m_Plan.TotalSteps(); ++m_Step)
                        Step();
                    return;
                }
                GameReplayOptions options;
                options.Pace = m_Plan.PaceLevel ? GameReplayPace::Level : GameReplayPace::Own;
                options.Level = m_Plan.PaceLevel.value_or(0);
                options.StepSeconds = m_Plan.StepSeconds;
                u32 checkpoints = 0;
                options.BeforeCheckpoint = [&checkpoints](Scene&, const GameTraceCheckpoint&)
                { ++checkpoints; };
                options.Step = [this](Scene& scene)
                {
                    // Not there yet, or this step applies recorded commands: the held
                    // frames before the first picture would apply them without a step.
                    if (!m_Settled && (m_Hooks->Instant(scene) < m_Plan.StartInstant.value_or(0) || scene.GetGameState().Commands.GetPendingCount() != 0))
                    {
                        scene.OnUpdateRuntime(Timestep{ m_Plan.StepSeconds });
                        return;
                    }
                    if (!m_Settled)
                        Settle();
                    // The film is over, and the checkpoint the last step reached has
                    // been compared since: leave the rest of the trace alone.
                    if (m_Step == m_Plan.TotalSteps())
                        throw FilmComplete{};
                    Step();
                    ++m_Step;
                };
                try
                {
                    const auto report = ReplayGameTrace(*m_Scene, *m_Trace, options);
                    m_Replay = GameReplayReportToJson(report);
                    if (!report.Matched)
                        Problem("trace", "the trace did not replay: " + report.Mismatch->Message);
                    else if (m_Step < m_Plan.TotalSteps())
                        Problem("trace", std::format("the trace ended after {} of {} pictures", m_Pictures, m_Plan.Pictures));
                }
                catch (const FilmComplete&)
                {
                    m_Replay = { { "matched", true }, { "checkpoints_reached", checkpoints }, { "ended", "after the last picture" } };
                }
            }

            // One rendered step: the camera first, then the world, then the row.
            void Step()
            {
                auto& scene = *m_Scene;
                Moment moment;
                moment.Step = m_Step;
                moment.Pose = Pose(m_Step);
                if (m_Step % m_Plan.StepsPerPicture == 0)
                    moment.Picture = m_Step / m_Plan.StepsPerPicture;
                SetCamera(moment.Pose);
                Time::SetMockTime(kFirstStepSeconds + static_cast<f32>(m_Step) * m_Plan.StepSeconds);
                const auto start = Clock::now();
                m_Stage.Tick(scene, m_Plan.StepSeconds);
                const f64 wall = std::chrono::duration<f64, std::milli>(Clock::now() - start).count();
                Json row = moment.Picture ? Describe(moment) : Json::object();
                m_Stage.Taken(moment, row);
                if (!moment.Picture)
                    return;
                row["timing"]["step_ms"] = wall;
                m_Rows << row.dump() << '\n';
                if (!m_Rows)
                    throw std::runtime_error("writing rows.jsonl failed (is the disk full?)");
                ++m_Pictures;
            }

            [[nodiscard]] Json Describe(const Moment& moment)
            {
                auto& scene = *m_Scene;
                Json row = {
                    { "picture", *moment.Picture },
                    { "step", moment.Step },
                    { "seconds", static_cast<f64>(moment.Step) * static_cast<f64>(m_Plan.StepSeconds) },
                    { "instant", m_Hooks ? Json(m_Hooks->Instant(scene)) : Json(nullptr) },
                    { "tick", scene.GetSimulationTick() },
                    { "digest", nullptr },
                    { "camera", { { "position", ToJson(moment.Pose.Position) }, { "yaw", moment.Pose.YawDegrees }, { "pitch", moment.Pose.PitchDegrees } } },
                };
                if (const auto digest = GameModuleHost::ComputeActiveStateDigest(scene))
                    row["digest"] = digest->ToString();
                auto& entities = row["entities"] = Json::object();
                for (const auto& name : m_Plan.Entities)
                {
                    Entity entity = scene.FindEntityByName(name);
                    entities[name] = entity ? ToJson(scene.RebasedToAbsolute(scene.ComputeWorldPosition(entity))) : Json(nullptr);
                }
                auto& views = row["views"] = Json::object();
                for (const auto& column : m_Plan.Views)
                {
                    std::string reason;
                    const auto value = ReadViewColumn(scene, column, reason);
                    // A view the game has not published yet is a fact about the run on
                    // the first picture and a mistake in the plan on the last.
                    if (!value && *moment.Picture + 1 == m_Plan.Pictures)
                        Problem("view", reason);
                    views[std::format("{}.{}[{}]", column.View, column.Column, column.Row)] = value ? *value : Json(nullptr);
                }
                return row;
            }

            [[nodiscard]] CameraPose Pose(u32 step)
            {
                const u32 last = m_Plan.TotalSteps() - 1;
                const f32 t = last == 0 ? 0.0f : static_cast<f32>(step) / static_cast<f32>(last);
                glm::vec3 target{ 0.0f };
                if (const auto* follow = std::get_if<CameraFollow>(&m_Plan.Camera.Move))
                {
                    std::string reason;
                    const auto found = FindTarget(*m_Scene, *follow, reason);
                    if (!found)
                        throw std::runtime_error(std::format("at step {} {}", step, reason));
                    target = *found;
                }
                return PoseAt(m_Plan.Camera, t, target);
            }

            // The film has its own camera: the scene's may carry a script, a rig or a
            // parent that moves it.
            void TakeCamera()
            {
                auto& scene = *m_Scene;
                const auto cameras = scene.GetAllEntitiesWith<CameraComponent>();
                for (const auto entity : cameras)
                    cameras.get<CameraComponent>(entity).Primary = false;
                m_CameraId = FreeEntityId(scene, kCameraId);
                Entity camera = scene.CreateEntityWithUUID(m_CameraId, "Film Camera");
                scene.MarkRuntimeOwned(camera);
                auto& component = camera.AddComponent<CameraComponent>();
                component.Primary = true;
                component.Camera.SetPerspective(glm::radians(m_Plan.Camera.FovDegrees), m_Plan.Camera.NearMetres, m_Plan.Camera.FarMetres);
                component.Camera.SetViewportSize(m_Plan.Width, m_Plan.Height);
            }

            void SetCamera(const CameraPose& pose)
            {
                auto& scene = *m_Scene;
                Entity camera = scene.TryGetEntityWithUUID(m_CameraId).value();
                auto& transform = camera.GetComponent<TransformComponent>();
                transform.Translation = scene.AbsoluteToRebased(pose.Position);
                transform.SetRotationEuler({ -glm::radians(pose.PitchDegrees), -glm::radians(pose.YawDegrees), 0.0f });
            }

            // Runs the world, unrendered, to an instant of its own clock.
            void AdvanceTo(u64 instant)
            {
                auto& scene = *m_Scene;
                if (m_Hooks->Instant(scene) > instant)
                    throw std::invalid_argument(std::format("start_instant {} is before the world's own start, {}", instant, m_Hooks->Instant(scene)));
                m_Hooks->SetDrive(scene, { .Limit = instant, .Pace = GameReplayPace::AsFastAsPossible });
                u64 last = m_Hooks->Instant(scene);
                for (u32 idle = 0; m_Hooks->Instant(scene) < instant;)
                {
                    scene.OnUpdateRuntime(Timestep{ m_Plan.StepSeconds });
                    const u64 now = m_Hooks->Instant(scene);
                    idle = now == last ? idle + 1 : 0;
                    last = now;
                    if (idle > 10'000)
                        throw std::runtime_error(std::format("the world's clock stopped at {} on the way to start_instant {}", now, instant));
                }
                m_Hooks->SetDrive(scene, {});
            }

            [[nodiscard]] std::string Missing(const std::string& name)
            {
                const auto closest = NearestEntityName(*m_Scene, name);
                return "the scene has no entity '" + name + "'" + (closest.empty() ? "" : " (did you mean '" + closest + "'?)");
            }

            Plan m_Plan;
            fs::path m_Directory;
            Stage& m_Stage;
            // First in, last out: nothing the module does may read a wall clock.
            GameModuleHost::ScopedFixedHostTime m_FixedTime;
            std::ofstream m_Rows;
            Ref<Scene> m_Scene;
            std::optional<GameTrace> m_Trace;
            const GameReplayHooks* m_Hooks = nullptr;
            UUID m_CameraId{ kCameraId };
            std::string m_DigestNote;
            Json m_Fingerprint;
            Json m_Replay;
            Json m_Problems = Json::array();
            Json m_Notes = Json::array();
            bool m_Settled = false;
            u32 m_Step = 0;
            u32 m_Pictures = 0;
        };

        void ReportProblems(const Player& player)
        {
            for (const auto& problem : player.Problems())
                ADD_FAILURE() << "[Film] " << problem.at("check").get<std::string>() << ": " << problem.at("message").get<std::string>();
        }

        // ── The dry run ─────────────────────────────────────────────────────

        class DryRunStage final : public Stage
        {
          public:
            struct Finding
            {
                std::string What;
                Moment First;
                u32 Steps = 0;
            };

            [[nodiscard]] bool Renders() const override
            {
                return false;
            }

            void Load(const std::function<void()>& work) override
            {
                work();
            }

            void Begin(const Plan& plan, Ref<Scene> scene) override
            {
                m_Clearance = std::make_unique<Clearance>(*scene, plan.GroundClearance, plan.MayBeInside);
            }

            void Tick(Scene& scene, f32 seconds) override
            {
                scene.OnUpdateRuntime(Timestep{ seconds });
                // The renderer asks for this once per drawn frame. What a camera
                // follows is made here, so the dry run moves the same camera.
                if (const auto* module = GameModuleHost::GetActive())
                    module->PresentFrame(scene, seconds);
            }

            void Taken(const Moment& moment, Json&) override
            {
                for (auto& what : m_Clearance->Check(moment.Pose.Position))
                {
                    // One finding per thing: the numbers in brackets change every step.
                    const std::string key = what.substr(0, what.find(" ("));
                    auto [found, added] = m_Findings.try_emplace(key);
                    if (added)
                        found->second = { std::move(what), moment, 0 };
                    ++found->second.Steps;
                }
                m_Notes = m_Clearance->Notes();
            }

            void Report(Player& player, u32 stepsPerPicture) const
            {
                for (const auto& [key, finding] : m_Findings)
                {
                    const auto& at = finding.First.Pose.Position;
                    player.Problem("camera", std::format("the camera is inside {} from step {} (picture {}) at {:.1f}, {:.1f}, {:.1f}; {} steps in all",
                                                         finding.What, finding.First.Step, finding.First.Step / stepsPerPicture, at.x, at.y, at.z,
                                                         finding.Steps));
                }
                for (const auto& note : m_Notes)
                    player.Note(note);
            }

            // Before the scene goes: it holds a reference to it.
            void End()
            {
                m_Clearance.reset();
            }

          private:
            std::unique_ptr<Clearance> m_Clearance;
            std::map<std::string, Finding> m_Findings;
            std::vector<std::string> m_Notes;
        };
    } // namespace

    TEST(FilmDryRun, RunWhenRequested)
    {
        const auto& options = Options();
        if (options.FilmPlan.empty() || !options.FilmDryRun)
            GTEST_SKIP() << "pass --olo-film=<plan.json> --olo-film-out=<dir> --olo-film-dry-run to check a film without a GPU (scripts/film/film.py check)";
        ASSERT_TRUE(RenderPropertyFixture::ChangeToOloEditorDir()) << "could not find OloEditor/ to run from";
        // Every host starts these before it runs a scene; this one has no Application.
        LuaScriptEngine::Init();
        if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0u)
            LowLevelTasks::FScheduler::Get().StartWorkers();

        std::optional<Plan> plan;
        try
        {
            plan = LoadPlan(options.FilmPlan);
        }
        catch (const std::invalid_argument& error)
        {
            FAIL() << error.what();
        }
        DryRunStage stage;
        Player player(*plan, options.FilmOut, stage);
        player.Run();
        stage.End();
        stage.Report(player, plan->StepsPerPicture);
        player.WriteReport("dry-run", { { "backend", nullptr } });
        ReportProblems(player);
    }

    // ── The capture ─────────────────────────────────────────────────────────

    class FilmCapture : public RendererAttachedTest, private Stage
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void SetUp() override
        {
            const auto& options = Options();
            if (options.FilmPlan.empty() || options.FilmDryRun)
                GTEST_SKIP() << "pass --olo-film=<plan.json> --olo-film-out=<dir> to film a plan (scripts/film/film.py run)";
            try
            {
                m_Loaded = LoadPlan(options.FilmPlan);
            }
            catch (const std::invalid_argument& error)
            {
                FAIL() << error.what();
            }
            LuaScriptEngine::Init();
            // Before the renderer comes up: its time steps are measured from here,
            // so a later start would make the first one depend on the machine.
            Time::SetMockTime(WarmupTime(*m_Loaded, 0));
            m_Attached = true;
            RendererAttachedTest::SetUp();
            // The fixture skips without a usable card, before the body's own check: a film
            // someone asked for fails instead (a failure outranks the skip in the result).
            if (IsSkipped())
                FAIL() << "--olo-film was given and the renderer could not come up: no usable GPU context"
                       << RenderPropertyFixture::GpuUnavailableDetail();
        }

        void TearDown() override
        {
            if (m_Attached)
                RendererAttachedTest::TearDown();
            Time::ClearMockTime();
        }

        // The plan builds the scene.
        void BuildScene() override
        {
        }

        void Shoot()
        {
            const auto& options = Options();
            m_Directory = options.FilmOut;
            fs::create_directories(m_Directory / "frames");
            Player player(*m_Loaded, m_Directory, *this);
            player.Run();
            // The scene the pictures were taken of ends here; the fixture's
            // teardown expects one it can release.
            SetScene(Scene::Create());
            player.WriteReport("film", { { "backend", TestRenderBackend::IsVulkanProcess() ? "vulkan" : "opengl" }, { "gpu", Gpu() } });
            ReportProblems(player);
        }

      private:
        static std::string Gpu()
        {
            if (TestRenderBackend::IsVulkanProcess())
                return TestRenderBackend::EnsureWindowlessContext().DeviceName;
            const auto* name = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
            return name ? name : "unknown";
        }

        [[nodiscard]] bool Renders() const override
        {
            return true;
        }

        void Load(const std::function<void()>& work) override
        {
            // An exception must not cross the backend's frame bracket.
            std::exception_ptr failure;
            RunInFrame([&]
                       {
                try
                {
                    work();
                }
                catch (...)
                {
                    failure = std::current_exception();
                } });
            if (failure)
                std::rethrow_exception(failure);
        }

        void Begin(const Plan& plan, Ref<Scene> scene) override
        {
            m_Plan = &plan;
            SetScene(scene);
            const auto project = Project::GetActive();
            auto shadows = Renderer3D::GetShadowMap().GetSettings();
            ApplyPicture(plan, *scene, project ? &project->GetConfig().QualityTiering : nullptr, Renderer3D::GetRendererSettings(),
                         Renderer3D::GetPostProcessSettings(), shadows);
            Renderer3D::GetShadowMap().SetSettings(shadows);
            Renderer3D::ApplyRendererSettings();
            EnableRendering(plan.Width, plan.Height);

            // The world stands still while pipelines, textures and temporal history
            // settle. RunFrames also waits for the foliage.
            scene->SetPaused(true);
            for (u32 i = 0; i < plan.WarmupFrames; ++i)
            {
                Time::SetMockTime(WarmupTime(plan, i));
                RunFrames(1, kWarmupSeconds);
            }
            scene->SetPaused(false);
        }

        void Tick(Scene&, f32 seconds) override
        {
            m_FrameBefore = RendererProfiler::GetInstance().GetCurrentFrameNumber();
            RunFramesInFlight(1, seconds);
        }

        void Taken(const Moment& moment, Json& row) override
        {
            if (!moment.Picture)
                return;
            if (!ReadFrame(m_FrameBefore, row))
                throw std::runtime_error(std::format("step {} drew no frame, so picture {} would show an older one", moment.Step, *moment.Picture));

            std::vector<u8> pixels;
            u32 width = 0;
            u32 height = 0;
            if (!ReadbackComposite(pixels, width, height))
                throw std::runtime_error(std::format("picture {} could not be read back", *moment.Picture));
            if (width != m_Plan->Width || height != m_Plan->Height)
                throw std::runtime_error(std::format("picture {} came back {}x{}, not {}x{}", *moment.Picture, width, height, m_Plan->Width, m_Plan->Height));
            // Bottom row first, on both backends (ReadbackRgba8). The composite's
            // alpha is not coverage, so the file has none.
            std::vector<u8> rgb(static_cast<sizet>(width) * height * 3);
            f64 sum = 0.0;
            f64 squares = 0.0;
            for (u32 y = 0; y < height; ++y)
            {
                const u8* from = pixels.data() + static_cast<sizet>(height - 1 - y) * width * 4;
                u8* to = rgb.data() + static_cast<sizet>(y) * width * 3;
                for (u32 x = 0; x < width; ++x, from += 4, to += 3)
                {
                    std::copy_n(from, 3, to);
                    const f64 luminance = 0.2126 * from[0] + 0.7152 * from[1] + 0.0722 * from[2];
                    sum += luminance;
                    squares += luminance * luminance;
                }
            }
            const f64 count = static_cast<f64>(width) * height;
            const f64 mean = sum / count;
            u64 changed = 0;
            if (m_Previous.size() == rgb.size())
            {
                for (sizet i = 0; i < rgb.size(); i += 3)
                    if (std::abs(rgb[i] - m_Previous[i]) > 2 || std::abs(rgb[i + 1] - m_Previous[i + 1]) > 2 || std::abs(rgb[i + 2] - m_Previous[i + 2]) > 2)
                        ++changed;
            }
            row["image"] = { { "mean_luminance", mean }, { "spread", std::sqrt(std::max(0.0, squares / count - mean * mean)) }, { "changed_from_previous", m_Previous.empty() ? Json(nullptr) : Json(static_cast<f64>(changed) / count) } };
            const std::string name = std::format("frames/{:04}.png", *moment.Picture);
            ::stbi_flip_vertically_on_write(0);
            if (::stbi_write_png((m_Directory / name).string().c_str(), static_cast<int>(width), static_cast<int>(height), 3, rgb.data(), static_cast<int>(width * 3)) == 0)
                throw std::runtime_error("cannot write " + (m_Directory / name).string());
            row["file"] = name;
            m_Previous = std::move(rgb);
        }

        bool m_Attached = false;
        std::optional<Plan> m_Loaded;
        fs::path m_Directory;
        const Plan* m_Plan = nullptr;
        u32 m_FrameBefore = 0;
        std::vector<u8> m_Previous;
    };

    TEST_F(FilmCapture, RunWhenRequested)
    {
        // A film someone asked for cannot pass by skipping.
        if (!RenderPropertyFixture::IsGpuAvailable())
            FAIL() << "--olo-film was given and no usable GPU context is available" << RenderPropertyFixture::GpuUnavailableDetail();
        try
        {
            Shoot();
        }
        catch (const std::exception& error)
        {
            FAIL() << error.what();
        }
    }
} // namespace OloEngine::Tests
