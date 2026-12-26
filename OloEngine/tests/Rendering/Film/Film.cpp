#include "OloEnginePCH.h"

#include "Film.h"

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Project/ContentPath.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameStateViews.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainFrame.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace OloEngine::Tests::Film
{
    namespace
    {
        [[noreturn]] void Refuse(const std::string& where, const std::string& what)
        {
            throw std::invalid_argument("film plan: " + where + " " + what);
        }

        // One JSON object of the plan. Every key must be known: a misspelt one
        // would otherwise film something else than what was written.
        class Block
        {
          public:
            Block(const Json& value, std::string where, std::initializer_list<std::string_view> keys)
                : m_Value(value), m_Where(std::move(where))
            {
                if (!value.is_object())
                    Refuse(m_Where, "must be an object");
                for (const auto& [key, entry] : value.items())
                {
                    if (std::ranges::find(keys, std::string_view(key)) != keys.end())
                        continue;
                    std::string known;
                    for (const auto name : keys)
                        known += (known.empty() ? "" : ", ") + std::string(name);
                    Refuse(m_Where, "has the unknown key '" + key + "' (known: " + known + ")");
                }
            }

            [[nodiscard]] bool Has(const char* key) const
            {
                return m_Value.contains(key);
            }

            [[nodiscard]] const Json& At(const char* key) const
            {
                const auto found = m_Value.find(key);
                if (found == m_Value.end())
                    Refuse(m_Where, std::string("needs '") + key + "'");
                return *found;
            }

            [[nodiscard]] std::string Name(const char* key) const
            {
                return m_Where + "." + key;
            }

            [[nodiscard]] std::string Text(const char* key, std::string fallback = {}) const
            {
                if (!Has(key))
                    return fallback;
                const auto& value = At(key);
                if (!value.is_string() || value.get_ref<const std::string&>().empty())
                    Refuse(Name(key), "must be a nonempty string");
                return value.get<std::string>();
            }

            [[nodiscard]] f32 Number(const char* key, f32 low, f32 high) const
            {
                return ReadNumber(At(key), Name(key), low, high);
            }

            [[nodiscard]] f32 Number(const char* key, f32 low, f32 high, f32 fallback) const
            {
                return Has(key) ? Number(key, low, high) : fallback;
            }

            [[nodiscard]] u32 Count(const char* key, u32 low, u32 high) const
            {
                const auto& value = At(key);
                if (!IsWhole(value) || value.get<u64>() < low || value.get<u64>() > high)
                    Refuse(Name(key), std::format("must be a whole number from {} to {}", low, high));
                return value.get<u32>();
            }

            [[nodiscard]] u32 Count(const char* key, u32 low, u32 high, u32 fallback) const
            {
                return Has(key) ? Count(key, low, high) : fallback;
            }

            // Seeds and instants pass 2^53: accepted as a number or, like every other
            // KESTREL file, as a decimal string.
            [[nodiscard]] u64 Whole(const char* key) const
            {
                const auto& value = At(key);
                if (IsWhole(value))
                    return value.get<u64>();
                if (value.is_string())
                {
                    const auto& text = value.get_ref<const std::string&>();
                    u64 parsed = 0;
                    if (const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                        error == std::errc{} && end == text.data() + text.size())
                        return parsed;
                }
                Refuse(Name(key), "must be an unsigned whole number");
            }

            [[nodiscard]] bool Flag(const char* key, bool fallback) const
            {
                if (!Has(key))
                    return fallback;
                if (!At(key).is_boolean())
                    Refuse(Name(key), "must be true or false");
                return At(key).get<bool>();
            }

            [[nodiscard]] glm::vec3 Vec3(const char* key) const
            {
                const auto& value = At(key);
                if (!value.is_array() || value.size() != 3)
                    Refuse(Name(key), "must be three numbers");
                glm::vec3 out{ 0.0f };
                for (glm::length_t i = 0; i < 3; ++i)
                    out[i] = ReadNumber(value.at(static_cast<sizet>(i)), Name(key), -1.0e7f, 1.0e7f);
                return out;
            }

            // One number, or two for the first and last picture.
            [[nodiscard]] glm::vec2 Range(const char* key, f32 low, f32 high, f32 fallback) const
            {
                if (!Has(key))
                    return glm::vec2(fallback);
                const auto& value = At(key);
                if (value.is_array())
                {
                    if (value.size() != 2)
                        Refuse(Name(key), "must be one number, or two for the first and last picture");
                    return { ReadNumber(value.at(0), Name(key), low, high), ReadNumber(value.at(1), Name(key), low, high) };
                }
                return glm::vec2(ReadNumber(value, Name(key), low, high));
            }

            [[nodiscard]] std::vector<std::string> Texts(const char* key) const
            {
                std::vector<std::string> out;
                if (!Has(key))
                    return out;
                if (!At(key).is_array())
                    Refuse(Name(key), "must be a list of names");
                for (const auto& entry : At(key))
                {
                    if (!entry.is_string() || entry.get_ref<const std::string&>().empty())
                        Refuse(Name(key), "must be a list of nonempty names");
                    out.push_back(entry.get<std::string>());
                }
                return out;
            }

            // `at` holds a world position; `above_<at>` the same with y as a height
            // over the terrain. nullopt when the block has neither.
            [[nodiscard]] std::optional<Point> Place(const char* at) const
            {
                const std::string above = std::string(at) + "_above_ground";
                const bool ground = Has(above.c_str());
                if (ground && Has(at))
                    Refuse(m_Where, std::string("gives both '") + at + "' and '" + above + "'");
                if (ground)
                    return Point{ Vec3(above.c_str()), true };
                if (Has(at))
                    return Point{ Vec3(at), false };
                return std::nullopt;
            }

            [[nodiscard]] const std::string& Where() const
            {
                return m_Where;
            }

          private:
            // Parsed text holds a whole number as unsigned, a document built in
            // code as signed: the value decides, not how it is stored.
            static bool IsWhole(const Json& value)
            {
                return value.is_number_unsigned() || (value.is_number_integer() && value.get<i64>() >= 0);
            }

            static f32 ReadNumber(const Json& value, const std::string& where, f32 low, f32 high)
            {
                if (!value.is_number())
                    Refuse(where, "must be a number");
                const f64 number = value.get<f64>();
                if (!std::isfinite(number) || number < low || number > high)
                    Refuse(where, std::format("must be from {} to {}", low, high));
                return static_cast<f32>(number);
            }

            const Json& m_Value;
            std::string m_Where;
        };

        // A fixed direction: `look_at`, or yaw and pitch, never both.
        template<typename T>
        void ReadDirection(const Block& block, T& out)
        {
            out.LookAt = block.Place("look_at");
            if (out.LookAt && (block.Has("yaw") || block.Has("pitch")))
                Refuse(block.Where(), "gives both look_at and yaw or pitch");
            out.YawDegrees = block.Number("yaw", -360.0f, 360.0f, 0.0f);
            out.PitchDegrees = block.Number("pitch", -89.9f, 89.9f, 0.0f);
        }

        CameraFlight ReadFlight(const Json& list)
        {
            if (!list.is_array() || list.size() < 2)
                Refuse("camera.flight", "must be a list of at least two places");
            CameraFlight flight;
            for (sizet i = 0; i < list.size(); ++i)
            {
                const Block block(list.at(i), std::format("camera.flight[{}]", i),
                                  { "position", "position_above_ground", "look_at", "look_at_above_ground", "yaw", "pitch" });
                CameraKey key;
                const auto place = block.Place("position");
                if (!place)
                    Refuse(block.Where(), "needs 'position' or 'position_above_ground'");
                key.Position = *place;
                ReadDirection(block, key);
                flight.Places.push_back(key);
            }
            return flight;
        }

        std::vector<CameraKey> ReadKeys(const Json& list)
        {
            if (!list.is_array() || list.empty())
                Refuse("camera.path", "must be a nonempty list of keys");
            std::vector<CameraKey> keys;
            for (sizet i = 0; i < list.size(); ++i)
            {
                const Block block(list.at(i), std::format("camera.path[{}]", i),
                                  { "at", "position", "position_above_ground", "look_at", "look_at_above_ground", "yaw", "pitch", "cut" });
                CameraKey key;
                key.At = block.Number("at", 0.0f, 1.0f, 0.0f);
                const auto place = block.Place("position");
                if (!place)
                    Refuse(block.Where(), "needs 'position' or 'position_above_ground'");
                key.Position = *place;
                ReadDirection(block, key);
                key.Cut = block.Flag("cut", false);
                if (i == 0 && key.At > 0.0f)
                    Refuse(block.Name("at"), "must be 0: the first key is where the film starts");
                if (i > 0 && !(key.At > keys.back().At))
                    Refuse(block.Name("at"), "must be later than the key before it");
                keys.push_back(key);
            }
            return keys;
        }

        CameraPlan ReadCamera(const Json& value)
        {
            const Block block(value, "camera", { "fov", "near", "far", "path", "zoom", "follow", "flight" });
            CameraPlan camera;
            camera.FovDegrees = block.Number("fov", 1.0f, 170.0f, camera.FovDegrees);
            camera.NearMetres = block.Number("near", 0.001f, 1000.0f, camera.NearMetres);
            camera.FarMetres = block.Number("far", 1.0f, 1.0e6f, camera.FarMetres);
            if (!(camera.FarMetres > camera.NearMetres))
                Refuse("camera.far", "must be beyond camera.near");
            const int moves = static_cast<int>(block.Has("path")) + static_cast<int>(block.Has("zoom")) + static_cast<int>(block.Has("follow")) +
                              static_cast<int>(block.Has("flight"));
            if (moves != 1)
                Refuse("camera", "needs exactly one of 'path', 'flight', 'zoom' and 'follow'");
            if (block.Has("path"))
            {
                camera.Move = ReadKeys(block.At("path"));
            }
            else if (block.Has("flight"))
            {
                camera.Move = ReadFlight(block.At("flight"));
            }
            else if (block.Has("zoom"))
            {
                const Block zoom(block.At("zoom"), "camera.zoom", { "target", "target_above_ground", "from", "to", "yaw", "pitch" });
                CameraZoom out;
                const auto target = zoom.Place("target");
                if (!target)
                    Refuse(zoom.Where(), "needs 'target' or 'target_above_ground'");
                out.Target = *target;
                out.FromMetres = zoom.Number("from", 0.01f, 1.0e6f);
                out.ToMetres = zoom.Number("to", 0.01f, 1.0e6f);
                out.YawDegrees = zoom.Range("yaw", -360.0f, 360.0f, 0.0f);
                out.PitchDegrees = zoom.Range("pitch", -89.9f, 89.9f, 30.0f);
                camera.Move = out;
            }
            else
            {
                const Block follow(block.At("follow"), "camera.follow",
                                   { "entity", "instance", "offset", "look_at", "look_at_above_ground", "yaw", "pitch" });
                CameraFollow out;
                (void)follow.At("entity");
                out.Entity = follow.Text("entity");
                if (follow.Has("instance"))
                    out.Instance = follow.Count("instance", 0, std::numeric_limits<i32>::max());
                if (follow.Has("offset"))
                    out.Offset = follow.Vec3("offset");
                ReadDirection(follow, out);
                camera.Move = out;
            }
            return camera;
        }

        void ReadInput(const Json& value, Plan& plan)
        {
            const Block block(value, "input", { "scene", "fixture", "configuration", "configuration_id", "seed", "save", "trace" });
            plan.Scene = block.Text("scene");
            plan.Fixture = block.Text("fixture");
            plan.Save = block.Text("save");
            plan.Trace = block.Text("trace");
            const int inputs = static_cast<int>(!plan.Scene.empty()) + static_cast<int>(!plan.Fixture.empty()) +
                               static_cast<int>(!plan.Save.empty()) + static_cast<int>(!plan.Trace.empty());
            if (inputs != 1)
                Refuse("input", "needs exactly one of 'scene', 'fixture', 'save' and 'trace'");
            plan.Configuration = block.Text("configuration");
            plan.ConfigurationId = block.Text("configuration_id");
            if (plan.Fixture.empty() != plan.Configuration.empty() || plan.Fixture.empty() != plan.ConfigurationId.empty())
                Refuse("input", "takes 'configuration' and 'configuration_id' with 'fixture', and only with it");
            if (block.Has("seed"))
            {
                if (!plan.Save.empty() || !plan.Trace.empty())
                    Refuse("input.seed", "belongs to a scene or a fixture: a save and a trace hold their own");
                plan.Seed = block.Whole("seed");
            }
            if (plan.Scene.empty() && plan.Project.empty())
                Refuse("project", "is needed to play a fixture, a save or a trace");
        }

        void ReadPicture(const Json& value, Plan& plan)
        {
            const Block block(value, "picture", { "width", "height", "path", "quality", "upscale", "msaa", "taa", "exposure" });
            plan.Width = block.Count("width", 64, 7680, plan.Width);
            plan.Height = block.Count("height", 64, 4320, plan.Height);
            if (block.Has("path"))
            {
                const auto path = TryParseRenderingPath(block.Text("path"));
                if (!path)
                    Refuse("picture.path", "must be Forward, ForwardPlus or Deferred");
                plan.Path = *path;
            }
            if (block.Has("quality"))
            {
                const auto text = block.Text("quality");
                const auto preset = QualityPresetFromString(text);
                // The engine's reader answers an unknown name with a default.
                if (QualityPresetToString(preset) != text)
                    Refuse("picture.quality", "names no quality preset: '" + text + "'");
                plan.Quality = preset;
            }
            if (block.Has("upscale"))
            {
                constexpr std::array<std::pair<std::string_view, UpscaleMode>, 5> kModes{ {
                    { "Off", UpscaleMode::Off },
                    { "Quality", UpscaleMode::Quality },
                    { "Balanced", UpscaleMode::Balanced },
                    { "Performance", UpscaleMode::Performance },
                    { "UltraPerformance", UpscaleMode::UltraPerformance },
                } };
                const auto text = block.Text("upscale");
                const auto found = std::ranges::find(kModes, std::string_view(text), &std::pair<std::string_view, UpscaleMode>::first);
                if (found == kModes.end())
                    Refuse("picture.upscale", "must be Off, Quality, Balanced, Performance or UltraPerformance");
                plan.Upscale = found->second;
            }
            if (block.Has("msaa"))
            {
                const u32 samples = block.Count("msaa", 1, 8);
                if (samples != 1 && samples != 2 && samples != 4 && samples != 8)
                    Refuse("picture.msaa", "must be 1, 2, 4 or 8");
                if (samples > 1 && plan.Path != RenderingPath::Deferred)
                    Refuse("picture.msaa", "is Deferred's: the forward paths have no sample count");
                plan.Msaa = samples;
            }
            if (block.Has("taa"))
                plan.Taa = block.Flag("taa", false);
            if (block.Has("exposure"))
                plan.Exposure = block.Number("exposure", 1.0e-4f, 1.0e4f);
        }

        CameraPose PoseOf(const CameraKey& key)
        {
            const auto& at = key.Position.Value;
            return key.LookAt ? LookingAt(at, key.LookAt->Value) : CameraPose{ at, key.YawDegrees, key.PitchDegrees };
        }

        u32 EditDistance(std::string_view a, std::string_view b)
        {
            std::vector<u32> row(b.size() + 1);
            std::iota(row.begin(), row.end(), 0u);
            for (sizet i = 1; i <= a.size(); ++i)
            {
                u32 diagonal = row[0];
                row[0] = static_cast<u32>(i);
                for (sizet j = 1; j <= b.size(); ++j)
                {
                    const u32 above = row[j];
                    const bool same = std::tolower(static_cast<unsigned char>(a[i - 1])) == std::tolower(static_cast<unsigned char>(b[j - 1]));
                    row[j] = std::min({ above + 1, row[j - 1] + 1, diagonal + (same ? 0u : 1u) });
                    diagonal = above;
                }
            }
            return row.back();
        }
    } // namespace

    // ── The plan ────────────────────────────────────────────────────────────

    Plan ParsePlan(const Json& document)
    {
        const Block block(document, "the document",
                          { "schema_version", "id", "note", "project", "input", "start_instant", "pace_level", "step_seconds", "pictures",
                            "steps_per_picture", "warmup_frames", "picture", "camera", "ground_clearance", "may_be_inside", "entities", "hide",
                            "interface", "views" });
        if (block.Count("schema_version", 0, 1'000'000) != kPlanSchemaVersion)
            Refuse("schema_version", std::format("must be {}", kPlanSchemaVersion));
        Plan plan;
        (void)block.At("id");
        plan.Id = block.Text("id");
        if (!std::ranges::all_of(plan.Id, [](char c)
                                 { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }))
            Refuse("id", "names the output folder: lowercase letters, digits and '-' only");
        (void)block.Text("note");
        plan.Project = block.Text("project");
        ReadInput(block.At("input"), plan);
        if (block.Has("start_instant"))
            plan.StartInstant = block.Whole("start_instant");
        if (block.Has("pace_level"))
            plan.PaceLevel = block.Count("pace_level", 1, 100);
        plan.StepSeconds = block.Number("step_seconds", 1.0e-4f, 1.0f, plan.StepSeconds);
        plan.Pictures = block.Count("pictures", 1, 10'000);
        plan.StepsPerPicture = block.Count("steps_per_picture", 1, 10'000, plan.StepsPerPicture);
        plan.WarmupFrames = block.Count("warmup_frames", 0, 3'000, plan.WarmupFrames);
        if (block.Has("picture"))
            ReadPicture(block.At("picture"), plan);
        plan.Camera = ReadCamera(block.At("camera"));
        plan.GroundClearance = block.Number("ground_clearance", 0.0f, 1000.0f, plan.GroundClearance);
        plan.MayBeInside = block.Texts("may_be_inside");
        plan.Entities = block.Texts("entities");
        plan.Hide = block.Texts("hide");
        plan.Interface = block.Flag("interface", true);
        if (!plan.Interface && !plan.Hide.empty())
            Refuse("hide", "names nothing when interface is false: none of the interface is drawn");
        if (block.Has("views"))
        {
            const auto& views = block.At("views");
            if (!views.is_array())
                Refuse("views", "must be a list");
            for (sizet i = 0; i < views.size(); ++i)
            {
                const Block view(views.at(i), std::format("views[{}]", i), { "view", "column", "row" });
                (void)view.At("view");
                (void)view.At("column");
                plan.Views.push_back({ view.Text("view"), view.Text("column"), view.Count("row", 0, std::numeric_limits<i32>::max(), 0) });
            }
        }
        return plan;
    }

    Plan LoadPlan(const std::filesystem::path& file)
    {
        std::ifstream stream(file);
        if (!stream)
            throw std::invalid_argument("film plan: cannot open " + file.string());
        try
        {
            return ParsePlan(Json::parse(stream));
        }
        catch (const Json::parse_error& error)
        {
            throw std::invalid_argument("film plan: " + file.string() + ": " + error.what());
        }
    }

    // ── Camera ──────────────────────────────────────────────────────────────

    void ResolveGroundPoints(CameraPlan& camera, const GroundHeight& ground, const f32 clearance)
    {
        const auto resolve = [&ground](Point& point, std::string_view what)
        {
            if (!point.AboveGround)
                return;
            const auto height = ground(point.Value.x, point.Value.z);
            if (!height)
                throw std::invalid_argument(std::format("film plan: {} is above the ground at x {}, z {}, and there is no terrain there",
                                                        what, point.Value.x, point.Value.z));
            point.Value.y += *height;
            point.AboveGround = false;
        };
        const auto resolveKeys = [&resolve](std::vector<CameraKey>& keys, std::string_view what)
        {
            for (sizet i = 0; i < keys.size(); ++i)
            {
                resolve(keys[i].Position, std::format("camera.{}[{}].position", what, i));
                if (keys[i].LookAt)
                    resolve(*keys[i].LookAt, std::format("camera.{}[{}].look_at", what, i));
            }
        };
        if (auto* keys = std::get_if<std::vector<CameraKey>>(&camera.Move))
            resolveKeys(*keys, "path");
        else if (auto* flight = std::get_if<CameraFlight>(&camera.Move))
        {
            resolveKeys(flight->Places, "flight");
            std::vector<CameraPath::Point> places;
            for (const auto& place : flight->Places)
                places.push_back({ PoseOf(place), camera.FovDegrees });
            flight->Path = CameraPath::Flight(places, ground, clearance);
        }
        else if (auto* zoom = std::get_if<CameraZoom>(&camera.Move))
            resolve(zoom->Target, "camera.zoom.target");
        else if (auto& follow = std::get<CameraFollow>(camera.Move); follow.LookAt)
            resolve(*follow.LookAt, "camera.follow.look_at");
    }

    CameraPose PoseAt(const CameraPlan& camera, f32 t, const glm::vec3& target)
    {
        t = std::clamp(t, 0.0f, 1.0f);
        if (const auto* keys = std::get_if<std::vector<CameraKey>>(&camera.Move))
        {
            sizet next = 0;
            while (next < keys->size() && (*keys)[next].At <= t)
                ++next;
            const auto& from = (*keys)[next == 0 ? 0 : next - 1];
            if (next == keys->size() || next == 0 || (*keys)[next].Cut)
                return PoseOf(from);
            const auto& to = (*keys)[next];
            const f32 u = (t - from.At) / (to.At - from.At);
            const auto a = PoseOf(from);
            const auto b = PoseOf(to);
            CameraPose pose{ glm::mix(a.Position, b.Position, u), CameraPath::LerpAngle(a.YawDegrees, b.YawDegrees, u), glm::mix(a.PitchDegrees, b.PitchDegrees, u) };
            // Two keys that watch the same place watch it all the way between them.
            if (from.LookAt && to.LookAt)
            {
                const auto watched = LookingAt(pose.Position, glm::mix(from.LookAt->Value, to.LookAt->Value, u));
                pose.YawDegrees = watched.YawDegrees;
                pose.PitchDegrees = watched.PitchDegrees;
            }
            return pose;
        }
        if (const auto* zoom = std::get_if<CameraZoom>(&camera.Move))
        {
            const f32 distance = zoom->FromMetres * std::pow(zoom->ToMetres / zoom->FromMetres, t);
            const f32 yaw = glm::mix(zoom->YawDegrees.x, zoom->YawDegrees.y, t);
            const f32 pitch = glm::mix(zoom->PitchDegrees.x, zoom->PitchDegrees.y, t);
            return { zoom->Target.Value - CameraPath::Forward(yaw, pitch) * distance, yaw, pitch };
        }
        if (const auto* flight = std::get_if<CameraFlight>(&camera.Move))
            return flight->Path.At(t).At;
        const auto& follow = std::get<CameraFollow>(camera.Move);
        const glm::vec3 at = target + follow.Offset;
        return follow.LookAt ? LookingAt(at, follow.LookAt->Value) : CameraPose{ at, follow.YawDegrees, follow.PitchDegrees };
    }

    std::optional<glm::vec3> FindTarget(Scene& scene, const CameraFollow& follow, std::string& reason)
    {
        Entity entity = scene.FindEntityByName(follow.Entity);
        if (!entity)
        {
            const auto closest = NearestEntityName(scene, follow.Entity);
            reason = "camera.follow names the entity '" + follow.Entity + "', which the scene does not have" +
                     (closest.empty() ? "" : " (did you mean '" + closest + "'?)");
            return std::nullopt;
        }
        glm::mat4 world = scene.ComputeWorldTransform(entity);
        if (follow.Instance)
        {
            if (!entity.HasComponent<InstancedMeshComponent>())
            {
                reason = "camera.follow asks for an instance of '" + follow.Entity + "', which has no instanced mesh";
                return std::nullopt;
            }
            // Inline and placement-asset instances together, as the renderer draws them. Their
            // transforms are world space: the entity's own transform is not applied on top.
            const auto instances = scene.ResolveInstancedBatch(entity.GetComponent<InstancedMeshComponent>());
            if (*follow.Instance >= instances.size())
            {
                reason = std::format("camera.follow asks for instance {} of '{}', which has {}", *follow.Instance, follow.Entity, instances.size());
                return std::nullopt;
            }
            world = instances[*follow.Instance].Transform;
        }
        return scene.RebasedToAbsolute(glm::vec3(world[3]));
    }

    UUID FreeEntityId(const Scene& scene, u64 wanted)
    {
        while (wanted == 0 || scene.TryGetEntityWithUUID(UUID(wanted)))
            ++wanted;
        return UUID(wanted);
    }

    // ── The picture ─────────────────────────────────────────────────────────

    void ApplyPicture(const Plan& plan, const Scene& scene, const QualityTieringSettings* projectTier, RendererSettings& renderer,
                      PostProcessSettings& post, ShadowSettings& shadows)
    {
        // The hosts' order (SceneTransition::ApplySceneRenderSettings): what the
        // scene was authored with, the quality tier over it, then the plan.
        post = scene.GetPostProcessSettings();
        std::optional<QualityTieringSettings> tier;
        if (plan.Quality)
            tier = GetPresetSettings(*plan.Quality);
        else if (projectTier)
            tier = *projectTier;
        if (tier)
        {
            ApplyTieringToSettings(*tier, post, shadows);
            ApplyTieringToRendererSettings(*tier, renderer);
        }
        renderer.Path = plan.Path;
        renderer.ShowGrid = false;
        if (plan.Msaa)
            renderer.Deferred.MSAASampleCount = *plan.Msaa;
        if (plan.Upscale)
            post.Upscale = *plan.Upscale;
        if (plan.Taa)
            post.TAAEnabled = *plan.Taa;
        if (plan.Exposure)
        {
            post.AutoExposureEnabled = false;
            post.Exposure = *plan.Exposure;
        }
    }

    bool ReadFrame(u32 frameBefore, Json& row)
    {
        const auto& profiler = RendererProfiler::GetInstance();
        const u32 views = profiler.GetCurrentFrameNumber() - frameBefore;
        if (views == 0)
            return false;
        // The profiler counts every view as a frame of its own, and a scene may ask
        // for more than the camera's, before or after it: their work is the step's.
        // Not GetLastCompletedFrameData: that is published when the NEXT one begins.
        const auto history = profiler.GetFrameHistoryCopy();
        if (views > static_cast<u32>(history.Num()))
            return false;
        u64 drawCalls = 0;
        u64 triangles = 0;
        u64 crowdMembers = 0;
        f64 cpuMs = 0.0;
        for (i32 i = history.Num() - static_cast<i32>(views); i < history.Num(); ++i)
        {
            drawCalls += history[i].m_DrawCalls;
            triangles += history[i].m_TrianglesRendered;
            crowdMembers += history[i].m_CrowdMembersSubmitted;
            cpuMs += history[i].m_CPUTime;
        }
        row["frame"] = { { "views", views }, { "draw_calls", drawCalls }, { "triangles", triangles }, { "crowd_members", crowdMembers } };
        // The GPU's timestamps come back some frames late, so this one belongs to
        // an earlier frame, and its name says so.
        const auto& last = history[history.Num() - 1];
        row["timing"]["cpu_ms"] = cpuMs;
        row["timing"]["gpu_ms_of_an_earlier_frame"] = last.m_GPUTimeStatus == GpuTimingStatus::Valid ? Json(last.m_GPUTime) : Json(nullptr);
        return true;
    }

    // ── Clearance ───────────────────────────────────────────────────────────

    void LoadGround(Scene& scene)
    {
        const auto terrains = scene.GetAllEntitiesWith<TerrainComponent>();
        for (const auto entity : terrains)
        {
            auto& terrain = terrains.get<TerrainComponent>(entity);
            if (terrain.m_StreamingEnabled || terrain.m_TerrainData)
                continue;
            TArray<f32> heights;
            std::span<const f32> samples;
            u32 resolution = 0;
            if (Scene::CpuTerrainHeights(terrain, heights, samples, resolution))
                terrain.m_TerrainData = TerrainData::FromCPUHeights(resolution, std::move(heights));
        }
    }

    bool PlantShape::Contains(const glm::vec3& at) const
    {
        if (Slices.empty() || at.y < Low || at.y > High)
            return false;
        const f32 up = (at.y - Low) / (High - Low);
        const auto& slice = Slices[std::min(static_cast<sizet>(up * static_cast<f32>(Slices.size())), Slices.size() - 1)];
        const glm::vec2 flat(at.x, at.z);
        return glm::length(flat) < slice.Radius && glm::all(glm::greaterThan(flat, slice.Min)) && glm::all(glm::lessThan(flat, slice.Max));
    }

    f32 PlantShape::Widest() const
    {
        f32 widest = 0.0f;
        for (const auto& slice : Slices)
            widest = std::max(widest, slice.Radius);
        return widest;
    }

    f32 PlantShape::Farthest() const
    {
        return std::max({ Widest(), std::abs(Low), std::abs(High) });
    }

    std::optional<PlantShape> ReadPlantShape(const std::filesystem::path& mesh)
    {
        constexpr sizet kSlices = 16;
        std::error_code error;
        if (!std::filesystem::is_regular_file(mesh, error))
            return std::nullopt;
        const auto model = Ref<Model>::Create(mesh.generic_string());
        if (!model || model->GetMeshCount() == 0)
            return std::nullopt;
        const auto source = model->CreateCombinedMeshSource();
        if (!source || source->GetVertices().IsEmpty())
            return std::nullopt;

        PlantShape shape;
        shape.Low = std::numeric_limits<f32>::max();
        shape.High = std::numeric_limits<f32>::lowest();
        for (const auto& vertex : source->GetVertices())
        {
            const glm::vec3& v = vertex.Position;
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                return std::nullopt;
            shape.Low = std::min(shape.Low, v.y);
            shape.High = std::max(shape.High, v.y);
        }
        if (!(shape.High > shape.Low))
            return std::nullopt;
        shape.Slices.resize(kSlices);
        for (const auto& vertex : source->GetVertices())
        {
            const f32 up = (vertex.Position.y - shape.Low) / (shape.High - shape.Low);
            auto& slice = shape.Slices[std::min(static_cast<sizet>(up * static_cast<f32>(kSlices)), kSlices - 1)];
            const glm::vec2 flat(vertex.Position.x, vertex.Position.z);
            slice.Min = slice.Radius < 0.0f ? flat : glm::min(slice.Min, flat);
            slice.Max = slice.Radius < 0.0f ? flat : glm::max(slice.Max, flat);
            slice.Radius = std::max(slice.Radius, glm::length(flat));
        }
        // A slice no vertex lies in is crossed by the faces between its neighbours. The
        // first and the last hold the lowest and the highest vertex.
        for (sizet i = 1; i < kSlices; ++i)
        {
            if (shape.Slices[i].Radius >= 0.0f)
                continue;
            sizet above = i + 1;
            while (shape.Slices[above].Radius < 0.0f)
                ++above;
            const auto& below = shape.Slices[i - 1];
            const auto& next = shape.Slices[above];
            const f32 share = 1.0f / static_cast<f32>(above - i + 1);
            shape.Slices[i] = { glm::mix(below.Min, next.Min, share), glm::mix(below.Max, next.Max, share), glm::mix(below.Radius, next.Radius, share) };
        }
        return shape;
    }

    struct Clearance::Plants
    {
        static constexpr f32 kCellMetres = 16.0f;

        struct Plant
        {
            glm::vec3 Base{ 0.0f }; // terrain-local
            f32 Height = 0.0f;      // times the mesh's own units
            f32 Rotation = 0.0f;
            u32 Layer = 0;
        };

        struct Layer
        {
            std::string Name;
            PlantShape Shape;
        };

        struct Field
        {
            entt::entity Terrain = entt::null;
            const TerrainData* Data = nullptr;
            std::vector<Layer> Layers;
            std::unordered_map<u64, std::vector<Plant>> Cells;
            f32 Widest = 0.0f;
        };

        static u64 Key(i32 x, i32 z)
        {
            return static_cast<u64>(static_cast<u32>(x)) << 32u | static_cast<u32>(z);
        }

        static i32 Cell(f32 metres)
        {
            return static_cast<i32>(std::floor(metres / kCellMetres));
        }

        std::vector<Field> Fields;
    };

    Clearance::Clearance(Scene& scene, f32 groundMetres, std::vector<std::string> mayBeInside)
        : m_Scene(scene), m_GroundMetres(groundMetres), m_MayBeInside(std::move(mayBeInside))
    {
    }

    Clearance::~Clearance() = default;

    void Clearance::Note(std::string note)
    {
        if (std::ranges::find(m_Notes, note) == m_Notes.end())
            m_Notes.push_back(std::move(note));
    }

    const PlantShape* Clearance::ShapeOf(const std::string& meshPath)
    {
        if (meshPath.empty())
            return nullptr;
        auto [found, added] = m_Shapes.try_emplace(meshPath);
        if (added)
            found->second = ReadPlantShape(ResolveContentPath(meshPath));
        return found->second ? &*found->second : nullptr;
    }

    void Clearance::BuildPlants()
    {
        m_Plants = std::make_unique<Plants>();
        const auto view = m_Scene.GetAllEntitiesWith<TerrainComponent, FoliageComponent>();
        for (const auto entity : view)
        {
            const auto& terrain = view.get<TerrainComponent>(entity);
            const auto& foliage = view.get<FoliageComponent>(entity);
            if (!foliage.m_Enabled || foliage.m_Layers.IsEmpty())
                continue;
            // Check has said so: no ground, no plants.
            const TerrainFrame frame{ m_Scene.ComputeWorldTransform(entity) };
            if (terrain.m_StreamingEnabled || !terrain.m_TerrainData || terrain.m_TerrainData->GetResolution() < 2 || !frame.SupportsVerticalHeight())
                continue;
            Plants::Field field;
            field.Terrain = entity;
            field.Data = terrain.m_TerrainData.Raw();
            auto masks = FoliagePlacement::SnapshotMasks(terrain.m_Material ? terrain.m_Material.Raw() : nullptr, field.Data);
            // Every plant the layer can have: Check asks the clearings of the moment,
            // which a film may cut and give back.
            masks.Clearings.Reset();
            TArray<FoliagePlacement::Placement> placed;
            for (i32 i = 0; i < foliage.m_Layers.Num(); ++i)
            {
                const auto& layer = foliage.m_Layers[i];
                // Ground cover is placed round the camera while it draws: Check has said so.
                if (!layer.Enabled || layer.CoverRadius > 0.0f)
                    continue;
                Plants::Layer info;
                info.Name = layer.Name.ToStdString();
                if (const auto* shape = ShapeOf(layer.MeshPath.ToStdString()))
                    info.Shape = *shape;
                else
                {
                    // A plain cylinder as wide as a slim crown. Said aloud: the
                    // check is coarser for this layer.
                    info.Shape.Slices.assign(1, { glm::vec2(-0.25f), glm::vec2(0.25f), 0.25f });
                    Note("the plants of layer '" + info.Name + "' are checked as cylinders: their mesh did not load");
                }
                if (masks.Resolution == 0 && (layer.SplatmapChannel >= 0 || layer.ExclusionSplatmapChannel >= 0))
                    Note("layer '" + info.Name + "' reads a splat map, which is not made without a GPU: more plants are checked than are drawn");
                const f32 widest = info.Shape.Widest();
                FoliagePlacement::GenerateLayer(layer, static_cast<u32>(i), field.Data->GetHeightData(), field.Data->GetResolution(), masks,
                                                terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale, placed);
                for (const auto& plant : placed)
                {
                    const auto& row = plant.m_Row;
                    const f32 height = row.RotationHeight.y * row.PositionScale.w;
                    if (!(height > 0.0f))
                        continue;
                    field.Widest = std::max(field.Widest, widest * height);
                    field.Cells[Plants::Key(Plants::Cell(row.PositionScale.x), Plants::Cell(row.PositionScale.z))].push_back(
                        { glm::vec3(row.PositionScale), height, row.RotationHeight.x, static_cast<u32>(field.Layers.size()) });
                }
                field.Layers.push_back(std::move(info));
            }
            m_Plants->Fields.push_back(std::move(field));
        }
    }

    std::vector<std::string> Clearance::Check(const glm::vec3& absolute)
    {
        std::vector<std::string> found;
        const glm::vec3 position = m_Scene.AbsoluteToRebased(absolute);

        // Terrain by terrain, not through TerrainGroundSampler: that one answers from
        // the first terrain it can read, and is silent about the others.
        std::optional<f32> height;
        bool amongPlants = false;
        const auto terrains = m_Scene.GetAllEntitiesWith<TerrainComponent>();
        for (const auto entity : terrains)
        {
            const auto& terrain = terrains.get<TerrainComponent>(entity);
            const std::string name = Entity{ entity, &m_Scene }.GetName();
            const TerrainFrame frame{ m_Scene.ComputeWorldTransform(entity) };
            const auto local = frame.ToLocal(position);
            if (terrain.m_StreamingEnabled)
            {
                Note("the ground of '" + name + "' and its plants were not checked: its tiles are not loaded without a GPU");
                continue;
            }
            if (!terrain.m_TerrainData || terrain.m_TerrainData->GetResolution() < 2)
            {
                Note("the ground of '" + name + "' and its plants were not checked: its height field did not load");
                continue;
            }
            if (!local || !frame.SupportsVerticalHeight())
            {
                Note("the ground of '" + name + "' and its plants were not checked: the terrain is tilted, so it has no height at a place");
                continue;
            }
            // Placing every plant takes seconds on a 10 km terrain, so only for a
            // camera low enough to meet one, over the terrain or beside its edge.
            f32 tallest = 0.0f;
            f32 cover = 0.0f;
            if (Entity owner{ entity, &m_Scene }; owner.HasComponent<FoliageComponent>() && owner.GetComponent<FoliageComponent>().m_Enabled)
            {
                // A clump's core grows its plants by up to half (GenerateLayer).
                // A rock's mesh is larger than the one unit a tree's is.
                for (const auto& layer : owner.GetComponent<FoliageComponent>().m_Layers)
                {
                    if (!layer.Enabled)
                        continue;
                    const f32 size = 1.5f * std::max(layer.MinHeight, layer.MaxHeight) * std::max(layer.MinScale, layer.MaxScale);
                    if (layer.CoverRadius > 0.0f)
                    {
                        cover = std::max(cover, size);
                        continue;
                    }
                    const auto* shape = ShapeOf(layer.MeshPath.ToStdString());
                    tallest = std::max(tallest, size * (shape ? std::max(1.0f, shape->Farthest()) : 1.0f));
                }
            }
            const f32 u = local->x / terrain.m_WorldSizeX;
            const f32 v = local->z / terrain.m_WorldSizeZ;
            if (u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f)
            {
                const f32 surface = terrain.m_TerrainData->GetHeightAt(u, v) * terrain.m_HeightScale;
                const f32 world = (frame.Model * glm::vec4(local->x, surface, local->z, 1.0f)).y;
                height = std::max(height.value_or(world), world);
                if (cover > 0.0f && local->y <= surface + cover)
                    Note("the camera is as low as the grass of '" + name + "', which was not checked: ground cover is placed only where a frame is drawn");
                // Twice: a tree up to its own height away may stand that much higher.
                amongPlants |= tallest > 0.0f && local->y >= surface - tallest && local->y <= surface + 2.0f * tallest;
                continue;
            }
            if (const auto& recipe = terrain.m_TerrainData->GetRecipe(); recipe && recipe->Radius > 0)
                Note("the camera leaves the height field of '" + name + "', and the distant terrain around it was not checked");
            amongPlants |= local->x > -tallest && local->x < terrain.m_WorldSizeX + tallest && local->z > -tallest && local->z < terrain.m_WorldSizeZ + tallest;
        }
        if (height && position.y < *height + m_GroundMetres)
        {
            const f32 above = position.y - *height;
            found.push_back(above < 0.0f ? std::format("the ground ({:.1f} m deep)", -above)
                                         : std::format("the ground's {:.1f} m clearance ({:.1f} m above it)", m_GroundMetres, above));
        }

        if (amongPlants)
        {
            if (!m_Plants)
                BuildPlants();
            for (const auto& field : m_Plants->Fields)
            {
                const auto inTerrain = TerrainFrame{ m_Scene.ComputeWorldTransform(field.Terrain) }.ToLocal(position);
                if (!inTerrain)
                    continue;
                const glm::vec3 local(*inTerrain);
                const i32 reach = static_cast<i32>(std::ceil(field.Widest / Plants::kCellMetres));
                const i32 cx = Plants::Cell(local.x);
                const i32 cz = Plants::Cell(local.z);
                for (i32 z = cz - reach; z <= cz + reach; ++z)
                {
                    for (i32 x = cx - reach; x <= cx + reach; ++x)
                    {
                        const auto cell = field.Cells.find(Plants::Key(x, z));
                        if (cell == field.Cells.end())
                            continue;
                        for (const auto& plant : cell->second)
                        {
                            // A clearing cut since the plants were placed takes away what is
                            // rooted in it. A crown from outside still reaches over its edge.
                            const auto& layer = field.Layers[plant.Layer];
                            const glm::vec3 from = (local - plant.Base) / plant.Height;
                            // Back from foliageInstanceRotation (FoliageInstanceGeometry.glsl).
                            const f32 cosR = std::cos(plant.Rotation);
                            const f32 sinR = std::sin(plant.Rotation);
                            const glm::vec3 inMesh(from.x * cosR + from.z * sinR, from.y, from.z * cosR - from.x * sinR);
                            if (!layer.Shape.Contains(inMesh) || IsForestCleared(field.Data->GetForestClearings(), { plant.Base.x, plant.Base.z }))
                                continue;
                            found.push_back(std::format("a plant of layer '{}' ({:.1f} m tall, {:.1f} m from its root)", layer.Name,
                                                        plant.Height * (layer.Shape.High - layer.Shape.Low),
                                                        std::hypot(local.x - plant.Base.x, local.z - plant.Base.z)));
                        }
                    }
                }
            }
        }

        const auto inside = [&](Entity entity, const glm::mat4& world, const BoundingBox& box)
        {
            const f32 determinant = glm::determinant(world);
            if (!std::isfinite(determinant) || !(std::abs(determinant) > 0.0f))
                return;
            const glm::vec3 local = glm::vec3(glm::inverse(world) * glm::vec4(position, 1.0f));
            if (!glm::all(glm::greaterThan(local, box.Min)) || !glm::all(glm::lessThan(local, box.Max)))
                return;
            const std::string name = entity.GetName();
            if (std::ranges::find(m_MayBeInside, name) != m_MayBeInside.end())
                return;
            auto what = "the box of the object '" + name + "'";
            if (std::ranges::find(found, what) == found.end())
                found.push_back(std::move(what));
        };
        u32 unknown = 0;
        for (const auto id : m_Scene.GetAllEntitiesWith<TransformComponent, MeshComponent>())
        {
            Entity entity{ id, &m_Scene };
            if (const auto& mesh = entity.GetComponent<MeshComponent>(); mesh.m_MeshSource)
                inside(entity, m_Scene.ComputeWorldTransform(id), mesh.m_MeshSource->GetBoundingBox());
            else if (mesh.m_Primitive != MeshPrimitive::None)
                ++unknown;
        }
        for (const auto id : m_Scene.GetAllEntitiesWith<TransformComponent, ModelComponent>())
        {
            Entity entity{ id, &m_Scene };
            const auto& model = entity.GetComponent<ModelComponent>();
            if (!model.m_Visible)
                continue;
            if (model.IsLoaded())
                inside(entity, m_Scene.ComputeWorldTransform(id), model.m_Model->GetBoundingBox());
            else
                ++unknown;
        }
        for (const auto id : m_Scene.GetAllEntitiesWith<TransformComponent, InstancedMeshComponent>())
        {
            Entity entity{ id, &m_Scene };
            auto& group = entity.GetComponent<InstancedMeshComponent>();
            // Inline and placement-asset instances, in world space like the renderer's.
            const auto instances = m_Scene.ResolveInstancedBatch(group);
            if (instances.empty())
                continue;
            if (!group.MeshSource)
            {
                ++unknown;
                continue;
            }
            for (const auto& instance : instances)
                inside(entity, instance.Transform, group.MeshSource->GetBoundingBox());
        }
        for (const auto id : m_Scene.GetAllEntitiesWith<TransformComponent, VirtualMeshComponent>())
        {
            const auto& mesh = Entity{ id, &m_Scene }.GetComponent<VirtualMeshComponent>();
            if (mesh.m_Enabled && mesh.m_MeshSource != 0)
                ++unknown;
        }
        if (unknown > 0)
            Note("some objects have no mesh loaded here, so the camera was not checked against them");
        return found;
    }

    // ── Reads for a row ─────────────────────────────────────────────────────

    std::string NearestEntityName(Scene& scene, std::string_view name)
    {
        std::string best;
        u32 bestDistance = std::max(3u, static_cast<u32>(name.size() / 3));
        const auto tags = scene.GetAllEntitiesWith<TagComponent>();
        for (const auto entity : tags)
        {
            const std::string candidate = Entity{ entity, &scene }.GetName();
            const u32 distance = EditDistance(name, candidate);
            // The tie goes to the alphabet, not to the registry's order.
            if (distance < bestDistance || (distance == bestDistance && !best.empty() && candidate < best))
            {
                bestDistance = distance;
                best = candidate;
            }
        }
        return best;
    }

    std::optional<Json> ReadViewColumn(const Scene& scene, const ViewColumn& wanted, std::string& reason)
    {
        const std::string name = "the state view column '" + wanted.View + "." + wanted.Column + "'";
        const auto* state = scene.FindGameState();
        GameStateViewColumn column;
        if (!state || !state->Views.TryGetColumn(wanted.View, wanted.Column, column))
        {
            reason = name + " does not exist or was never published";
            return std::nullopt;
        }
        if (wanted.Row >= column.RowCount)
        {
            reason = std::format("{} has {} rows, and row {} was asked for", name, column.RowCount, wanted.Row);
            return std::nullopt;
        }
        const auto* bytes = static_cast<const std::byte*>(column.Data) + static_cast<sizet>(column.Stride) * wanted.Row;
        const auto as = [bytes]<typename T>(T value)
        {
            std::memcpy(&value, bytes, sizeof(T));
            return value;
        };
        // The forms olo_game_state_views answers in: 64-bit values as decimal
        // strings, and a float JSON has no number for by its name.
        const auto real = [](f32 value) -> Json
        {
            if (std::isnan(value))
                return "NaN";
            if (std::isinf(value))
                return value > 0.0f ? "Infinity" : "-Infinity";
            return value;
        };
        const auto list = [&real](const auto& vector)
        {
            Json out = Json::array();
            for (glm::length_t i = 0; i < vector.length(); ++i)
                out.push_back(real(vector[i]));
            return out;
        };
        switch (column.Type)
        {
            case GameViewColumnType::F32:
                return real(as(f32{}));
            case GameViewColumnType::I32:
                return Json(as(i32{}));
            case GameViewColumnType::U32:
                return Json(as(u32{}));
            case GameViewColumnType::U64:
                return Json(std::to_string(as(u64{})));
            case GameViewColumnType::I64:
                return Json(std::to_string(as(i64{})));
            case GameViewColumnType::Vec2:
                return list(as(glm::vec2{}));
            case GameViewColumnType::Vec3:
                return list(as(glm::vec3{}));
            case GameViewColumnType::Vec4:
                return list(as(glm::vec4{}));
        }
        reason = name + " has a type this tool does not read";
        return std::nullopt;
    }

    GameModuleEntry& LinkedGameModule()
    {
        static GameModuleEntry s_Entry;
        return s_Entry;
    }
} // namespace OloEngine::Tests::Film
