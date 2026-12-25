#include "OloEnginePCH.h"

#include "Kestrel/Playtest/KestrelStress.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestMotion.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/TerrainGround.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <format>
#include <glm/gtc/constants.hpp>
#include <numeric>
#include <stdexcept>
#include <nlohmann/json.hpp>

namespace Kestrel::Stress
{
    // Private to the running preview. No serializer, save state or bindings.
    struct PreviewState
    {
        Run Work;
        u32 Frame = 0;
        bool Failed = false;
    };
} // namespace Kestrel::Stress

namespace OloEngine
{
    template<>
    void Scene::OnComponentAdded<Kestrel::Stress::PreviewState>(Entity, Kestrel::Stress::PreviewState&)
    {
    }
} // namespace OloEngine

namespace Kestrel::Stress
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::array<Pose, 7> Poses{ {
            { "station", { 0, 644.30f, 25 }, 0, 60 },
            { "slope", { 0, 818.01f, 125 }, 0, 60 },
            { "valley", { 0, 1467.53f, 500 }, 0, 60 },
            { "ridge", { 0, 2601, -3464.10f }, 180, 30 },
            { "massif", { 0, 8566.75f, 739.96f }, 0, 84.693f },
            { "close", { -10, 612, 12 }, -40, 35 },
            { "mountain", { 0, 6210, 5600 }, 0, 45 },
        } };
        constexpr std::array<const char*, 6> Art{
            "Models/Buildings/Hut/Hut.gltf", "Models/Buildings/TicketOffice/TicketOffice.gltf",
            "Models/Lifts/DoubleChair/DoubleChairValleyStation.gltf", "Models/Lifts/DoubleChair/DoubleChairTopStation.gltf",
            "Models/Lifts/DoubleChair/DoubleChairTower.gltf", "Models/Lifts/DoubleChair/DoubleChairCarrier.gltf"
        };
        constexpr auto Fixture = "Benchmarks/stress-guests.json";
        constexpr auto Speeds = "Benchmarks/stress-speeds.json";

        f32 LineX(u32 i)
        {
            return static_cast<f32>(i) * 195.0f;
        }

        // Stable per-member phase, independent of order, camera, rung and FPS.
        f32 Phase(u64 seed, u32 id)
        {
            u64 x = seed + (static_cast<u64>(id) + 1) * 0x9e3779b97f4a7c15ull;
            x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
            x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
            return static_cast<f32>((x ^ (x >> 31)) >> 40) / 16'777'216.0f;
        }

        using Wall = std::chrono::steady_clock;
        f64 Milliseconds(Wall::time_point start)
        {
            return std::chrono::duration<f64, std::milli>(Wall::now() - start).count();
        }
    } // namespace

    Pose Camera(std::string_view name, u32 frame, u32 count)
    {
        if (count == 0 || frame >= count)
            throw std::invalid_argument("invalid stress camera frame");
        if (name == "tour")
        {
            const u32 section = count / 5;
            if (section == 0)
                throw std::invalid_argument("short stress tour");
            if (frame < section)
                return Poses[5];
            if (frame < 3 * section)
                return Camera("zoom", frame - section, 2 * section);
            if (frame < 4 * section)
                return Poses[6];
            return Camera("cuts", frame - 4 * section, count - 4 * section);
        }
        if (name == "cuts")
            return Poses[static_cast<u64>(frame) * 5 / count];
        if (name == "zoom")
        {
            const f32 t = static_cast<f32>(frame) / static_cast<f32>(std::max(1u, count - 1));
            const f32 distance = 50.0f * std::pow(160.0f, t);
            const f32 pitch = std::lerp(60.0f, Poses[4].Pitch, t);
            const f32 angle = glm::radians(pitch);
            if (frame == 0 || frame + 1 == count)
                return frame == 0 ? Poses[0] : Poses[4];
            return { "zoom", { 0, 601.0f + distance * std::sin(angle), distance * std::cos(angle) }, 0, pitch };
        }
        for (const auto& pose : Poses)
            if (pose.Name == name)
                return pose;
        throw std::invalid_argument("unknown stress camera");
    }

    void Pistes::Build(const std::function<f32(f32, f32)>& height)
    {
        for (u32 line = 0; line < Lines; ++line)
        {
            const f32 base = LineX(line);
            for (u32 i = 0; i <= Sections; ++i)
            {
                const f32 t = static_cast<f32>(i) / Sections;
                const f32 z = -1200.0f * t;
                const f32 x = base + 45.0f * std::sin(t * 12.56637f);
                m_Runs[line][i] = { x, height(x, z), z };
                m_Lifts[line][i] = { base, height(base, z) + 10.41f, z };
            }
        }
    }

    GuestCrowd::Proxy Pistes::Skier(u64 seed, u32 id, f32 seconds) const
    {
        const auto& path = m_Runs[id % Lines];
        const f32 phase = Phase(seed, id);
        const f32 s = glm::fract(phase + seconds / 100.0f) * Sections;
        const u32 i = std::min(static_cast<u32>(s), Sections - 1);
        GuestCrowd::Proxy proxy;
        proxy.Position = glm::mix(path[Sections - i], path[Sections - i - 1], glm::fract(s));
        proxy.Position.x += (Phase(seed + 1, id) - 0.5f) * 14.0f;
        const auto forward = path[Sections - i - 1] - path[Sections - i];
        proxy.Yaw = std::atan2(forward.x, forward.z);
        proxy.Pose = forward.x < 0 ? GuestCrowd::Clip::ParallelLeft : GuestCrowd::Clip::ParallelRight;
        proxy.Seconds = seconds + phase;
        return proxy;
    }

    glm::vec3 Pistes::Carrier(u32 line, u32 chair, f32 seconds) const
    {
        const f32 phase = glm::fract(static_cast<f32>(chair) / Chairs + seconds / 600.0f);
        const f32 s = (1.0f - std::abs(2.0f * phase - 1.0f)) * Sections;
        const u32 i = std::min(static_cast<u32>(s), Sections - 1);
        auto p = glm::mix(m_Lifts[line][i], m_Lifts[line][i + 1], s - static_cast<f32>(i));
        p.x += phase < 0.5f ? 2.1f : -2.1f;
        return p;
    }

    Ref<Scene> BusyWorld(u32 speed)
    {
        if (speed == 0 || speed > Clock::kMaxSpeed)
            throw std::invalid_argument("invalid stress speed");
        const auto read = [](const char* path)
        {
            std::ifstream input(Project::GetAssetDirectory() / path);
            return nlohmann::json::parse(input);
        };
        const auto config = read(Speeds).at("configurations").at(speed - 1);
        if (config.at("data").at("speed") != speed)
            throw std::runtime_error("stress fixture speed mismatch");
        return PrepareGameFixtureScene(read(Fixture), config, Seed);
    }

    Activity Observe(const Scene& world)
    {
        const auto* guests = Guests::Find(world);
        const auto* clock = Clock::Find(world);
        const auto* lifts = Lifts::Find(world);
        if (!guests || !clock || !lifts)
            throw std::runtime_error("incomplete stress world");
        Activity result;
        const auto census = Guests::CensusOf(*guests);
        result.Skiing = census.Skiing;
        result.Deciding = census.Deciding;
        result.Resting = census.Resting;
        result.Arrived = guests->ArrivedToday;
        for (const auto& lift : lifts->Operated)
        {
            result.Queued += lift.QueueLength();
            result.Riding += lift.OnLine();
        }
        if (result.Queued + result.Riding != census.WithLifts || result.Active() + result.Resting != census.Present)
            throw std::runtime_error("stress activity census mismatch");
        result.Rides = guests->RidesToday;
        result.Revenue = guests->RevenueToday;
        result.Second = clock->State.Now;
        result.Events = std::accumulate(clock->State.Delivered.begin(), clock->State.Delivered.end(), u64{ 0 });
        result.SaturatedWindows = clock->Rate.SaturatedWindows;
        result.RequestedRate = Clock::RateOf(*clock, clock->Pacing.Speed);
        return result;
    }

    void RegisterAssets(GameModuleRegistry& registry)
    {
        for (const auto* path : Art)
            registry.AddPackagedContent(path);
        registry.AddPackagedContent(Fixture);
        registry.AddPackagedContent(Speeds);
    }

    bool Preview(Scene& scene, f32 elapsed)
    {
        static const auto preview = Env::Get("OLO_KESTREL_PREVIEW");
        if (!preview || !scene.TryGetEntityWithUUID(UUID(175700000000001ull)))
            return false;
        auto camera = scene.GetPrimaryCameraEntity();
        if (!camera || scene.IsPaused())
            return true;
        auto& state = camera.HasComponent<PreviewState>() ? camera.GetComponent<PreviewState>() : camera.AddComponent<PreviewState>();
        if (state.Failed || state.Frame >= PassFrames)
            return true;
        try
        {
            if (state.Frame == 0)
                state.Work.Start(scene, {});
            state.Work.Step(scene, Camera(*preview, state.Frame, PassFrames), std::max(elapsed, 0.001f));
            ++state.Frame;
        }
        catch (const std::exception& e)
        {
            state.Failed = true;
            OLO_CORE_ERROR("[KestrelStress] Preview stopped: {}", e.what());
        }
        return true;
    }

    void Run::Start(Scene& view, Options options)
    {
        if (!std::ranges::contains(Arms, options.Arm) || !std::ranges::contains(Ladder, options.Population) ||
            (options.Speed && options.Population != 20'000))
            throw std::invalid_argument("invalid stress arm, speed or population");
        m_Options = options;
        // The camera and carriers advance once per host frame. Fixed-tick
        // snapshots can still contain the pose from before a cut.
        view.SetRenderInterpolationEnabled(false);
        const bool terrain = options.Arm == "Terrain";
        if (options.Speed)
        {
            m_World = BusyWorld(options.Speed);
            m_Counts = Observe(*m_World);
        }
        const TerrainGroundSampler ground(view);
        if (ground.IsEmpty())
            throw std::runtime_error("KestrelStress requires the pinned Slice Valley heightfield");
        m_Paths.Build([&](f32 x, f32 z)
                      { return ground.HeightAt(x, z).value(); });
        if (terrain || options.Arm == "NoForest")
            view.FindEntityByName("Slice Valley").GetComponent<FoliageComponent>().m_Enabled = false;
        if (terrain || options.Arm == "NoWeather")
        {
            view.GetSnowSettings().Enabled = false;
            view.GetSnowAccumulationSettings().Enabled = false;
            view.GetPrecipitationSettings().Enabled = false;
            view.FindEntityByName("Sun").GetComponent<CloudscapeComponent>().m_Enabled = false;
        }
        if (terrain || options.Arm == "NoUI")
            view.FindEntityByName("Stress HUD").RemoveComponent<UICanvasComponent>();
        if (!terrain && options.Arm != "NoCrowd")
        {
            GuestCrowd::CreateRenderOwners(view, m_Owners, m_Clips);
            m_SkierBodies = GuestMotion::Active().GuestBodies();
            if (m_SkierBodies.empty())
                throw std::runtime_error("no stress skiers");
            for (const u32 body : m_SkierBodies)
                if (std::ranges::contains(m_Clips[body].Index, -1))
                    throw std::runtime_error("missing stress skier model or clip");
        }
        if (!terrain)
            Populate(view);
    }

    void Run::Populate(Scene& view)
    {
        const TerrainGroundSampler ground(view);
        std::array<Ref<Model>, Art.size()> models;
        const auto place = [&](u32 kind, f32 x, f32 z, f32 yaw)
        {
            const auto path = (Project::GetAssetDirectory() / Art[kind]).generic_string();
            auto& model = models[kind];
            if (!model)
            {
                model = Ref<Model>::Create(path);
                if (model->GetMeshCount() == 0)
                    throw std::runtime_error(std::format("could not load stress model {}", Art[kind]));
            }
            Entity entity = view.CreateEntity(Art[kind]);
            view.MarkRuntimeOwned(entity);
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = { x, ground.HeightAt(x, z).value(), z };
            transform.SetRotationEuler({ 0, yaw, 0 });
            auto& visual = entity.AddComponent<ModelComponent>();
            visual.m_Model = model;
            visual.m_FilePath = path;
            return entity.GetUUID();
        };
        if (m_Options.Arm != "NoBuildings")
            for (u32 i = 0; i < Buildings; ++i)
                place(i % 2, LineX(i / 4) + (i % 2 ? 28.0f : -28.0f), 12.0f + 32.0f * static_cast<f32>((i / 2) % 2), 0);
        if (m_Options.Arm == "NoLifts")
            return;
        for (u32 i = 0; i < Lines; ++i)
        {
            const f32 x = LineX(i);
            place(2, x, 0, glm::pi<f32>());
            place(3, x, -1200, glm::pi<f32>());
            for (u32 j = 1; j <= 19; ++j)
                place(4, x, -60.0f * static_cast<f32>(j), 0);
            for (u32 j = 0; j < Chairs; ++j)
                m_Chairs.Add(place(5, x, 0, j < Chairs / 2 ? 0.0f : glm::pi<f32>()));
        }
    }

    void Run::Submit(Scene& view)
    {
        m_Members = 0;
        if (m_Options.Arm == "Terrain" || m_Options.Arm == "NoCrowd")
            return;
        const TerrainGroundSampler ground(view);
        const auto origin = view.RebasedToAbsolute(glm::vec3(0));
        const u32 bodies = GuestCrowd::BodyCount();
        std::array<TArray<InstanceData>*, GuestCrowd::kMaxBodies> instances{};
        std::array<i32, GuestCrowd::kMaxBodies> sizes{};
        for (u32 i = 0; i < bodies; ++i)
            instances[i] = &view.TryGetEntityWithUUID(m_Owners[i]).value().GetComponent<InstancedMeshComponent>().Instances;
        const auto submit = [&](GuestCrowd::Proxy proxy, u64 id)
        {
            auto& p = proxy.Position;
            if (m_World)
            {
                // Project CP1's 64 parallel groups into ten presentation corridors.
                // Keep the lateral queue offset and the rider's clearance above
                // the 25% proxy plane. Never edit navigation or guest positions.
                const f32 clearance = std::clamp(p.y - p.z * 0.25f, 0.0f, 11.0f);
                const f32 group = std::round(p.x / 400.0f);
                p.x = std::fmod(group, static_cast<f32>(Lines)) * 195.0f + (p.x - group * 400.0f);
                p.z *= -0.4f;
                p.y = ground.HeightAt(p.x, p.z).value() + clearance;
                proxy.Yaw = glm::pi<f32>() - proxy.Yaw;
            }
            else
                p.y = ground.HeightAt(p.x, p.z).value();
            auto& list = *instances[proxy.Body];
            const i32 slot = sizes[proxy.Body]++;
            const auto* previous = slot < list.Num() && list[slot].StableID == id ? &list[slot].Transform : nullptr;
            auto member = GuestCrowd::ToMember(proxy, id, origin, m_Clips[proxy.Body], previous);
            if (slot < list.Num())
                list[slot] = member;
            else
                list.Add(member);
            ++m_Members;
        };
        if (m_World)
        {
            GuestCrowd::Refresh(*m_World, m_Proxy);
            const auto now = GuestCrowd::PresentationSeconds(*m_World);
            for (const auto& guest : Guests::Find(*m_World)->Present)
            {
                GuestCrowd::Proxy proxy;
                if (GuestCrowd::MapGuest(guest, m_Proxy, now, m_Time, proxy))
                    submit(proxy, guest.Id & ~Lifts::kGuestRiderBit);
            }
            if (m_Members != m_Counts.Active())
                throw std::runtime_error("missing active guest in stress presentation");
        }
        else
            for (u32 i = 0; i < m_Options.Population; ++i)
            {
                auto proxy = m_Paths.Skier(Seed, i, m_Time);
                proxy.Body = static_cast<u8>(m_SkierBodies[i % m_SkierBodies.size()]);
                submit(proxy, i + 1);
            }
        for (u32 i = 0; i < bodies; ++i)
            instances[i]->SetNum(sizes[i], EAllowShrinking::No);
    }

    void Run::Prime(Scene& view, Pose pose)
    {
        if (m_Time > 0.0f)
            throw std::logic_error("cannot interleave warm-up and measured frames");
        Present(view, pose);
    }

    void Run::Step(Scene& view, Pose pose, f32 elapsed)
    {
        if (!std::isfinite(elapsed) || elapsed <= 0.0f)
            throw std::invalid_argument("invalid stress frame duration");
        m_Time += elapsed;
        if (m_World)
        {
            const auto start = Wall::now();
            m_World->OnUpdateRuntimeFixed(Timestep(elapsed), elapsed);
            m_SimulationMs = Milliseconds(start);
            m_Counts = Observe(*m_World);
            if (m_Counts.Active() < 20'000)
                throw std::runtime_error("fewer than 20000 active guests in busy window");
        }
        Present(view, pose);
    }

    void Run::Present(Scene& view, Pose pose)
    {
        auto camera = view.GetPrimaryCameraEntity();
        auto& transform = camera.GetComponent<TransformComponent>();
        transform.Translation = pose.Position;
        transform.SetRotationEuler({ -glm::radians(pose.Pitch), glm::radians(pose.Yaw), 0 });
        const auto start = Wall::now();
        Submit(view);
        m_MappingMs = Milliseconds(start);
        for (u32 i = 0; i < static_cast<u32>(m_Chairs.Num()); ++i)
        {
            auto chair = view.TryGetEntityWithUUID(m_Chairs[static_cast<i32>(i)]).value();
            auto& current = chair.GetComponent<TransformComponent>();
            current.Translation = m_Paths.Carrier(i / Chairs, i % Chairs, m_Time);
            current.SetRotationEuler({ 0, current.Translation.x < LineX(i / Chairs) ? glm::pi<f32>() : 0.0f, 0 });
        }
        if (m_Options.Arm != "NoUI" && m_Options.Arm != "Terrain")
        {
            const auto label = [&](const char* name, const std::string& value)
            { view.FindEntityByName(name).GetComponent<UITextComponent>().m_Text = value; };
            label("Stress view", std::format("SLICE VALLEY   /   {}", pose.Name));
            label("Stress flow", m_World ? std::format("{} active   /   {} skiing", m_Counts.Active(), m_Counts.Skiing)
                                         : std::format("{} synthetic skiers", m_Options.Population));
            label("Stress lifts", m_World ? std::format("{} queued   /   {} riding", m_Counts.Queued, m_Counts.Riding)
                                          : std::format("{} moving chairs", m_Chairs.Num()));
        }
    }
} // namespace Kestrel::Stress
