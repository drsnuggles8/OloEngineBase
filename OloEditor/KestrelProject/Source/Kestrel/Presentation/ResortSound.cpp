#include "OloEnginePCH.h"

#include "Kestrel/Presentation/ResortSound.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Audio/Ambience/AmbientBeds.h"
#include "OloEngine/Audio/Ambience/WeatherAmbience.h"
#include "OloEngine/Audio/AudioEngine.h"
#include "OloEngine/Audio/AudioTransform.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace Kestrel::ResortSound
{
    // On a runtime-owned entity. Not a component of the module: never saved,
    // digested or registered.
    struct SoundState
    {
        SoundMap Map;
        Memory Past;
        OloEngine::Audio::AmbientBeds Player;
        std::array<i32, kBedCount> Index{};
        std::optional<std::chrono::steady_clock::time_point> LastFrame;
    };
} // namespace Kestrel::ResortSound

namespace OloEngine
{
    template<>
    void Scene::OnComponentAdded<Kestrel::ResortSound::SoundState>(Entity, Kestrel::ResortSound::SoundState&)
    {
    }
} // namespace OloEngine

namespace Kestrel::ResortSound
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::array<std::string_view, kBedCount> kNames{
            "Wind", "Gusts", "Snowfall", "Rain", "Crowd", "Skis", "LiftMotor", "LiftSheaves", "LiftClatter", "Groomer"
        };
        constexpr std::string_view kDefinition = "Audio/ResortSound.yaml";

        // ── Presentation tunables (what is heard only; nothing here reaches the simulation) ──

        // The strength that fills a bed is a count of sources at the reference
        // distance: 40 people within 25 m are a full murmur.
        constexpr Audio::AmbientFalloff kPeople{ 25.0f, 9.0f, 40.0f };
        // Snow swallows a ski's hiss sooner than a voice.
        constexpr Audio::AmbientFalloff kSkiing{ 25.0f, 14.0f, 25.0f };
        constexpr Audio::AmbientFalloff kMachine{ 25.0f, 4.0f, 1.0f };
        constexpr Audio::AmbientFalloff kIron{ 25.0f, 9.0f, 1.0f };
        // A diesel at night carries across a valley.
        constexpr Audio::AmbientFalloff kDiesel{ 40.0f, 2.0f, 1.0f };

        constexpr f32 kSampleSpacing = 40.0f; // metres between sound points on a run or line
        constexpr i32 kMaxTowers = 64;
        constexpr f32 kRopeHeight = 7.0f; // metres above the ground, aerial lifts

        // A drive of this power is one unit of motor sound.
        constexpr f32 kMotorWatts = 40'000.0f;
        // Seconds for a motor to reach 63 % of its sound when it is switched, on or off.
        // With the bed's own attack this is what makes a lift's start and stop heard
        // within a tenth of a second; the rope takes longer.
        constexpr f32 kSwitch = 0.1f;
        // Seconds for the rope to reach 63 % of its speed, and to run down.
        constexpr f32 kRunUp = 0.9f;
        constexpr f32 kRunDown = 1.6f;
        // The rope speed at which the lift clips play as recorded.
        constexpr f32 kClipRopeSpeed = 2.0f;
        constexpr f32 kStillPitch = 0.45f; // a machine about to stop

        // An advance shows another day with every picture, and each has its own rain, gusts, people and lifts:
        // heard, that is a flutter of noises. So it is quiet, and the day it ends on comes up slowly. The
        // player's advance may go from evening to evening: the moment between two of them is part of it.
        constexpr u64 kJump = 1'800; // simulated seconds within one picture: no playing speed does that
        constexpr f32 kAfterAdvance = 0.7f;
        constexpr f32 kOpens = 3.0f;
        constexpr f32 kHush = 8.0f; // times as fast as a bed fades by itself

        constexpr f32 kCountSeconds = 0.2f; // between two counts of the waiting guests

        // The night shift, as Snow::Groom plans it.
        constexpr u64 kShiftSeconds = 8 * 3600;
        constexpr f32 kRollerStrength = 0.5f;

        struct Machines
        {
            Audio::AmbientField Field;
            f32 Pitched = 0.0f; // pitch x power

            void Add(const glm::vec3& at, f32 strength, f32 pitch)
            {
                Pitched += Field.Add(at, strength) * pitch;
            }
            [[nodiscard]] f32 Pitch() const
            {
                return Field.GetPower() > 0.0f ? Pitched / Field.GetPower() : 1.0f;
            }
        };

        const SoundState* FindState(const Scene& scene)
        {
            const auto states = scene.GetAllEntitiesWith<SoundState>();
            return states.begin() == states.end() ? nullptr : &states.get<SoundState>(*states.begin());
        }

        bool Turns(const Scene& scene, const Lifts::Lift& lift)
        {
            // Closing serves its last riders and a test run turns empty.
            return Lifts::StatusOf(scene, lift).State != Lifts::LiftState::Stopped;
        }

        std::optional<Lifts::Machine> MachineFor(const Ref<ContentDatabase>& content, const Lifts::Lift& lift)
        {
            const ContentDefinition* type = content ? content->Find(lift.Type.ToView()) : nullptr;
            auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
            if (machine)
                machine = Lifts::AtSpeed(*machine, lift.SpeedPercent);
            return machine;
        }

        void HearWeather(const Scene& scene, const Memory& memory, const Audio::AmbientListener& listener, Mix& mix)
        {
            auto weather = Audio::ReadSceneWeather(scene);
            // The mountain's own wind at the camera's altitude, not the valley's.
            if (const auto local = Weather::Sample(scene, scene.AbsoluteToRebased(listener.Position)))
            {
                weather.WindMetresPerSecond = local->WindMetresPerSecond;
                weather.GustMetresPerSecond = local->GustMetresPerSecond;
            }
            if (memory.Ground)
                weather.HeightAboveGroundMetres = listener.Position.y - *memory.Ground;
            const auto levels = Audio::WeatherLevels(weather);
            mix.Beds[static_cast<u32>(Bed::Wind)].Level = levels.Wind;
            mix.Beds[static_cast<u32>(Bed::Gusts)].Level = levels.Gusts;
            mix.Beds[static_cast<u32>(Bed::Snowfall)].Level = levels.Snow;
            mix.Beds[static_cast<u32>(Bed::Rain)].Level = levels.Rain;
        }

        void HearPeople(const Scene& scene, const SoundMap& map, const Memory& memory, const Audio::AmbientListener& listener, Mix& mix)
        {
            Audio::AmbientField crowd(listener, kPeople);
            if (const auto* lifts = Lifts::Find(scene))
            {
                for (const auto& lift : lifts->Operated)
                {
                    if (const auto place = map.Lifts.find(lift.Id); place != map.Lifts.end())
                        crowd.Add(place->second.Bottom, static_cast<f32>(lift.QueueLength()));
                }
            }
            for (const auto& [id, count] : memory.Waiting)
            {
                if (const auto node = map.Nodes.find(id); node != map.Nodes.end())
                    crowd.Add(node->second, static_cast<f32>(count));
            }
            mix.Beds[static_cast<u32>(Bed::Crowd)] = crowd.Resolve();

            Audio::AmbientField skis(listener, kSkiing);
            if (const auto* guests = Guests::Find(scene))
            {
                for (const auto& [run, skiers] : guests->Occupancy)
                {
                    const auto points = map.Runs.find(run);
                    if (points == map.Runs.end() || points->second.IsEmpty())
                        continue;
                    const f32 each = static_cast<f32>(skiers) / static_cast<f32>(points->second.Num());
                    for (const auto& point : points->second)
                        skis.Add(point, each);
                }
            }
            mix.Beds[static_cast<u32>(Bed::Skis)] = skis.Resolve();
        }

        void HearLifts(const Scene& scene, const SoundMap& map, const Memory& memory, const Audio::AmbientListener& listener, Mix& mix)
        {
            const auto* lifts = Lifts::Find(scene);
            if (!lifts)
                return;
            const auto content = Content::ForScene(scene);
            Machines motor{ Audio::AmbientField(listener, kMachine) };
            Machines sheaves{ Audio::AmbientField(listener, kIron) };
            Machines clatter{ Audio::AmbientField(listener, kIron) };
            for (const auto& lift : lifts->Operated)
            {
                const auto moving = memory.Machines.find(lift.Id);
                const auto place = map.Lifts.find(lift.Id);
                if (moving == memory.Machines.end() || place == map.Lifts.end() || moving->second.Spin <= 0.0f)
                    continue;
                const auto machine = MachineFor(content, lift);
                if (!machine)
                    continue;
                const auto [drive, turning] = moving->second;
                const f32 speed = std::clamp(0.7f + 0.3f * static_cast<f32>(machine->RopeSpeedMm) * 0.001f / kClipRopeSpeed, 0.7f, 1.4f);
                const f32 pitch = speed * (kStillPitch + (1.0f - kStillPitch) * turning);
                // Sound power goes with the square of the speed.
                const f32 power = turning * turning;
                const auto& [bottom, top] = place->second;

                // A motor is loud from the moment it pulls, and only its pitch follows the rope.
                motor.Add(bottom, drive * drive * std::clamp(static_cast<f32>(machine->PowerWatts) / kMotorWatts, 0.3f, 3.0f), pitch);

                // The clip is a chair's seat and bar, which a rope tow or a T-bar does not have.
                if (machine->Aerial)
                {
                    // Carriers a second at a station, against the clip's one in six.
                    const f32 carriers = std::clamp(6000.0f / static_cast<f32>(std::max(machine->IntervalMs, 1u)), 0.3f, 2.0f);
                    clatter.Add(bottom, power * carriers, speed);
                    clatter.Add(top, power * carriers, speed);
                }

                const i32 towers = std::clamp(static_cast<i32>(glm::distance(bottom, top) / (2.0f * kSampleSpacing)), 1, kMaxTowers);
                const glm::vec3 rope(0.0f, machine->Aerial ? kRopeHeight : 0.0f, 0.0f);
                for (i32 i = 0; i < towers; ++i)
                {
                    const f32 along = (static_cast<f32>(i) + 0.5f) / static_cast<f32>(towers);
                    sheaves.Add(glm::mix(bottom, top, along) + rope, 0.5f * power, pitch);
                }
            }
            const auto put = [&mix](Bed bed, const Machines& machines)
            {
                mix.Beds[static_cast<u32>(bed)] = machines.Field.Resolve();
                mix.Pitch[static_cast<u32>(bed)] = machines.Pitch();
            };
            put(Bed::LiftMotor, motor);
            put(Bed::LiftSheaves, sheaves);
            put(Bed::LiftClatter, clatter);
        }

        // One vehicle per crew, working its way along the runs last night's shift packed, whole or in part.
        void HearGrooming(const Scene& scene, const SoundMap& map, const Audio::AmbientListener& listener, Mix& mix)
        {
            const auto* field = Snow::Find(scene);
            const auto* clock = Clock::Find(scene);
            if (!field || !clock || field->Operations.IsEmpty())
                return;
            const auto& config = Clock::ConfigOf(*clock);
            const f64 now = GuestCrowd::PresentationSeconds(scene);
            if (Calendar::PhaseAt(static_cast<u64>(now), config) != OperatingPhase::Night)
                return;
            const u32 second = Calendar::DateOf(static_cast<u64>(now), config).SecondOfDay;
            const u64 sinceClose = (second + kSecondsPerDay - config.LiftsCloseSecond) % kSecondsPerDay;
            const u64 shift = std::min<u64>(kShiftSeconds, kSecondsPerDay - config.LiftsCloseSecond + config.LiftsOpenSecond);
            if (sinceClose >= shift)
                return;

            const auto content = Content::ForScene(scene);
            const auto known = [&](std::string_view node)
            {
                return content && Research::StatusOf(*content, Research::Find(scene), node, Research::TechYear(scene)) == Research::NodeStatus::Unlocked;
            };
            // Crews on foot make no sound that carries.
            f32 strength = 0.0f;
            if (known("kestrel.tech.machine_grooming"))
                strength = 1.0f;
            else if (known("kestrel.tech.roller_packing"))
                strength = kRollerStrength;
            else
                return;

            i32 crews = 1;
            TArray<const TArray<glm::vec3>*> route;
            i32 total = 0;
            for (const auto& operation : field->Operations)
            {
                if (operation.Kind == Snow::Service::Depot && operation.Result == Snow::Outcome::Working)
                    ++crews;
                if (!Snow::WasGroomed(operation))
                    continue;
                const auto run = map.RunOf.find(operation.Id);
                if (run == map.RunOf.end())
                    continue;
                if (const auto points = map.Runs.find(run->second); points != map.Runs.end() && !points->second.IsEmpty())
                {
                    route.Add(&points->second);
                    total += points->second.Num();
                }
            }
            if (total == 0)
                return;

            const f64 worked = (static_cast<f64>(sinceClose) + now - std::floor(now)) / static_cast<f64>(shift);
            Audio::AmbientField vehicles(listener, kDiesel);
            for (i32 crew = 0; crew < crews; ++crew)
            {
                const f64 along = (static_cast<f64>(crew) + worked) / static_cast<f64>(crews) * static_cast<f64>(total);
                i32 index = std::clamp(static_cast<i32>(along), 0, total - 1);
                for (const auto* points : route)
                {
                    if (index < points->Num())
                    {
                        const f32 part = static_cast<f32>(along - std::floor(along));
                        vehicles.Add(glm::mix((*points)[index], (*points)[std::min(index + 1, points->Num() - 1)], part), strength);
                        break;
                    }
                    index -= points->Num();
                }
            }
            mix.Beds[static_cast<u32>(Bed::Groomer)] = vehicles.Resolve();
        }

        SoundState* EnsureState(Scene& scene)
        {
            {
                auto states = scene.GetAllEntitiesWith<SoundState>();
                if (states.begin() != states.end())
                    return &states.get<SoundState>(*states.begin());
            }
            // Only a world with something to hear: not the menu's shell scene.
            if (!Clock::Find(scene))
                return nullptr;

            Entity root = scene.CreateEntity("Kestrel Resort Sound");
            scene.MarkRuntimeOwned(root);
            auto& state = root.AddComponent<SoundState>();
            state.Index.fill(-1);

            const auto path = Project::GetAssetFileSystemPath(kDefinition);
            std::ifstream input(path, std::ios::binary);
            const std::string text{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
            std::string problem = input ? "" : "the file cannot be read";
            auto definitions = input ? Audio::ParseAmbientBeds(text, problem) : std::nullopt;
            if (!definitions)
            {
                OLO_ERROR("[Kestrel] The resort is silent: {}: {}", path.string(), problem);
                return &state;
            }
            // Open reports each clip that does not load.
            (void)state.Player.Open(std::move(*definitions), Project::GetAssetDirectory());
            for (u32 bed = 0; bed < kBedCount; ++bed)
            {
                state.Index[bed] = state.Player.Find(kNames[bed]);
                if (state.Index[bed] < 0)
                    OLO_ERROR("[Kestrel] {} has no bed named {}: that sound is missing", path.string(), kNames[bed]);
            }
            return &state;
        }
    } // namespace

    std::string_view NameOf(const Bed bed)
    {
        return kNames[static_cast<u32>(bed)];
    }

    void Refresh(const Scene& scene, SoundMap& map)
    {
        const auto* network = PisteNetwork::Find(scene);
        const bool hasNetwork = network != nullptr;
        const u64 revision = hasNetwork ? PisteNetwork::RevisionOf(scene) : 0ull;
        const auto* site = Construction::Find(scene);
        u64 groundKey = 0;
        if (site)
        {
            const auto mix = [](u64 value)
            {
                value += 0x9E3779B97F4A7C15ull;
                value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
                value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
                return value ^ (value >> 31);
            };
            groundKey = mix(site->Revision ^ mix(Construction::ReadHeightFingerprint(scene, *site)));
        }
        if (hasNetwork == map.HasNetwork && revision == map.NetworkRevision && groundKey == map.GroundKey)
            return;
        map = SoundMap{};
        map.HasNetwork = hasNetwork;
        map.NetworkRevision = revision;
        map.GroundKey = groundKey;
        if (!network)
            return;
        const auto metres = [](const PisteNetwork::Point& point, f32 height)
        { return glm::vec3(static_cast<f32>(point.X) * 0.01f, height, static_cast<f32>(point.Z) * 0.01f); };

        std::unordered_map<u64, f32> heights; // a node is as high as a run that meets it
        for (const auto& [id, corridor] : network->GetCorridors())
        {
            if (corridor.Samples.IsEmpty())
                continue;
            if (corridor.Edge.ConstructionObject != 0)
                map.RunOf.emplace(corridor.Edge.ConstructionObject, id);
            heights.emplace(corridor.Edge.From, static_cast<f32>(corridor.Samples[0].Height) * 0.01f);
            heights.emplace(corridor.Edge.To, static_cast<f32>(corridor.Samples.Last().Height) * 0.01f);

            TArray<glm::vec3> points;
            const i32 samples = corridor.Samples.Num();
            for (i32 i = 0; i + 1 < samples; ++i)
            {
                const glm::vec3 from = metres(corridor.Samples[i].Position, static_cast<f32>(corridor.Samples[i].Height) * 0.01f);
                const glm::vec3 to = metres(corridor.Samples[i + 1].Position, static_cast<f32>(corridor.Samples[i + 1].Height) * 0.01f);
                const i32 steps = std::max(static_cast<i32>(std::ceil(glm::distance(from, to) / kSampleSpacing)), 1);
                for (i32 step = 0; step < steps; ++step)
                    points.Add(glm::mix(from, to, static_cast<f32>(step) / static_cast<f32>(steps)));
            }
            points.Add(metres(corridor.Samples.Last().Position, static_cast<f32>(corridor.Samples.Last().Height) * 0.01f));
            map.Runs.emplace(id, std::move(points));
        }

        for (const auto& [id, node] : network->GetNodes())
        {
            f32 height = 0.0f;
            if (const auto known = heights.find(id); known != heights.end())
                height = known->second;
            else if (site)
            {
                height = Construction::ReadGroundHeight(scene, *site, { static_cast<f32>(node.Position.X) * 0.01f, static_cast<f32>(node.Position.Z) * 0.01f })
                             .value_or(0.0f);
            }
            map.Nodes.emplace(id, metres(node.Position, height));
        }
        for (const auto& [id, segment] : network->GetGraph().Segments)
        {
            if (segment.Kind != PisteNetwork::SegmentKind::Lift)
                continue;
            const auto bottom = map.Nodes.find(segment.From);
            const auto top = map.Nodes.find(segment.To);
            if (bottom != map.Nodes.end() && top != map.Nodes.end())
                map.Lifts.emplace(id, SoundMap::LiftPlace{ bottom->second, top->second });
        }
    }

    void Remember(const Scene& scene, Memory& memory, const Audio::AmbientListener& listener, const f32 realSeconds, const bool running, const bool advancing)
    {
        if (const auto* site = Construction::Find(scene))
        {
            if (const auto ground = Construction::ReadGroundHeight(scene, *site, { listener.Position.x, listener.Position.z }))
                memory.Ground = ground;
        }

        const f32 seconds = std::isfinite(realSeconds) ? std::max(realSeconds, 0.0f) : 0.0f;
        const u64 now = Clock::Now(scene);
        const bool jumped = memory.HeardAt && now > *memory.HeardAt + kJump;
        memory.HeardAt = now;
        memory.SinceAdvance = advancing || jumped ? 0.0f : std::min(memory.SinceAdvance + seconds, 1.0e9f);
        memory.Opened = memory.SinceAdvance < kAfterAdvance ? 0.0f : std::min(memory.Opened + seconds / kOpens, 1.0f);

        const auto* lifts = Lifts::Find(scene);
        if (!lifts)
            memory.Machines.clear();
        // A paused world keeps its machines at the speed they had.
        else if (running)
        {
            std::erase_if(memory.Machines, [lifts](const auto& entry)
                          { return !Lifts::FindLift(*lifts, entry.first); });
            for (const auto& lift : lifts->Operated)
            {
                const bool turns = Turns(scene, lift);
                // A lift first met while it runs is already at speed: a load does not start every motor.
                const f32 target = turns ? 1.0f : 0.0f;
                auto& machine = memory.Machines.try_emplace(lift.Id, Memory::Machine{ target, target }).first->second;
                const auto follow = [&](f32& value, f32 timeConstant)
                {
                    value += (target - value) * (1.0f - std::exp(-seconds / timeConstant));
                    // Not sooner: a silent motor has no pitch, and the bed is still fading.
                    if (!turns && value < 1.0e-3f)
                        value = 0.0f;
                };
                follow(machine.Drive, kSwitch);
                follow(machine.Spin, turns ? kRunUp : kRunDown);
            }
        }

        memory.SinceCount += seconds;
        if (memory.SinceCount < kCountSeconds)
            return;
        memory.SinceCount = 0.0f;
        memory.Waiting.clear();
        if (const auto* guests = Guests::Find(scene))
        {
            for (const auto& guest : guests->Present)
            {
                if (guest.Act == Guests::Activity::Deciding)
                    ++memory.Waiting[guest.Where];
            }
        }
    }

    Mix Listen(const Scene& scene, const SoundMap& map, const Memory& memory, const Audio::AmbientListener& listener, const bool running)
    {
        Mix mix;
        mix.Pitch.fill(1.0f);
        if (running && memory.Opened > 0.0f)
        {
            HearWeather(scene, memory, listener, mix);
            HearPeople(scene, map, memory, listener, mix);
            HearLifts(scene, map, memory, listener, mix);
            HearGrooming(scene, map, listener, mix);
            for (auto& bed : mix.Beds)
                bed.Level *= memory.Opened;
        }
        return mix;
    }

    std::optional<Audio::AmbientListener> CameraListener(const Scene& scene)
    {
        const Entity camera = scene.GetPrimaryCameraEntity();
        if (!camera || !camera.HasComponent<TransformComponent>())
            return std::nullopt;
        const auto pose = scene.GetAudioSourceWorldPose(static_cast<entt::entity>(camera));
        return Audio::AmbientListener{ scene.RebasedToAbsolute(pose.Position), -pose.Orientation, pose.Up };
    }

    void Present(Scene& scene, const Audio::AmbientListener& listener, const f32 realSeconds)
    {
        if (!AudioEngine::GetEngine())
            return;
        auto* state = EnsureState(scene);
        if (!state)
            return;
        const auto* clock = Clock::Find(scene);
        const bool running = clock && (clock->Pacing.Advancing || clock->Pacing.Speed > 0) && !scene.IsPaused();
        Refresh(scene, state->Map);
        Remember(scene, state->Past, listener, realSeconds, running, clock && clock->Pacing.Advancing);
        const Mix mix = Listen(scene, state->Map, state->Past, listener, running);
        for (u32 bed = 0; bed < kBedCount; ++bed)
            state->Player.SetTarget(state->Index[bed], mix.Beds[bed], mix.Pitch[bed]);
        state->Player.Update(running && state->Past.Opened > 0.0f ? realSeconds : realSeconds * kHush);
    }

    void PresentFrame(Scene& scene, const f32 frameSeconds)
    {
        OLO_PERF_SCOPE_AUTO("Kestrel.ResortSound");
        const auto listener = CameraListener(scene);
        if (!listener || !AudioEngine::GetEngine())
            return;
        auto* state = EnsureState(scene);
        if (!state)
            return;
        // The render throttle skips this call, and `frameSeconds` is only the last frame's time.
        const auto now = std::chrono::steady_clock::now();
        const f32 elapsed = state->LastFrame ? std::chrono::duration<f32>(now - *state->LastFrame).count() : frameSeconds;
        state->LastFrame = now;
        Present(scene, *listener, elapsed);
    }

    const Audio::AmbientBeds* Beds(const Scene& scene)
    {
        const auto* state = FindState(scene);
        return state ? &state->Player : nullptr;
    }

    void Register(GameModuleRegistry& registry)
    {
        // No scene names the sounds: the module opens them. Build Game follows this file and
        // ships the clips it names.
        registry.AddPackagedContent(std::string(kDefinition));
    }
} // namespace Kestrel::ResortSound
