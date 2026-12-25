#pragma once

#include "Kestrel/Presentation/GuestCrowd.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/UUID.h"

#include <array>
#include <functional>
#include <string_view>

namespace Kestrel::Stress
{
    inline constexpr std::array<u32, 5> Ladder{ 5'000, 20'000, 50'000, 100'000, 200'000 };
    inline constexpr u64 Seed = 42;
    inline constexpr u32 Lines = 10;
    inline constexpr u32 Chairs = 80;
    inline constexpr u32 Buildings = 40;
    inline constexpr auto ScenePath = "Scenes/KestrelStress.olo";
    inline constexpr u32 Width = 1920;
    inline constexpr u32 Height = 1080;
    inline constexpr u32 PassFrames = 300;
    inline constexpr f32 FixedStep = 1.0f / 60.0f;
    inline constexpr std::array<std::string_view, 8> Arms{
        "Full", "NoForest", "NoCrowd", "NoLifts", "NoBuildings", "NoWeather", "NoUI", "Terrain"
    };

    struct Pose
    {
        std::string_view Name;
        glm::vec3 Position;
        f32 Yaw;
        f32 Pitch;
    };
    [[nodiscard]] Pose Camera(std::string_view name, u32 frame, u32 count);

    class Pistes
    {
      public:
        void Build(const std::function<f32(f32, f32)>& height);
        [[nodiscard]] GuestCrowd::Proxy Skier(u64 seed, u32 id, f32 seconds) const;
        [[nodiscard]] glm::vec3 Carrier(u32 line, u32 chair, f32 seconds) const;

      private:
        static constexpr u32 Sections = 128;
        using Route = std::array<glm::vec3, Sections + 1>;
        std::array<Route, Lines> m_Runs{};
        std::array<Route, Lines> m_Lifts{};
    };

    struct Activity
    {
        u64 Second = 0, Events = 0, Rides = 0, Arrived = 0;
        i64 Revenue = 0;
        u32 Skiing = 0, Deciding = 0, Queued = 0, Riding = 0, Resting = 0;
        u32 SaturatedWindows = 0;
        u64 RequestedRate = 0;
        [[nodiscard]] u32 Active() const
        {
            return Skiing + Deciding + Queued + Riding;
        }
    };

    [[nodiscard]] OloEngine::Ref<OloEngine::Scene> BusyWorld(u32 speed);
    [[nodiscard]] Activity Observe(const OloEngine::Scene& world);
    // Explicit editor Play preview, enabled only by OLO_KESTREL_PREVIEW.
    [[nodiscard]] bool Preview(OloEngine::Scene& scene, f32 elapsed);
    void RegisterAssets(OloEngine::GameModuleRegistry& registry);

    struct Options
    {
        std::string_view Arm = "Full";
        u32 Population = 20'000;
        // Zero selects the synthetic mover, never a paused or counted simulation.
        u32 Speed = 1;
    };

    // The CP1 world is headless. Only the presentation reads its state, so
    // switching an arm cannot change a queue, the ledger or a random stream.
    class Run
    {
      public:
        void Start(OloEngine::Scene& view, Options options);
        // Warm the graphics caches at the starting instant, even at speed 5.
        void Prime(OloEngine::Scene& view, Pose pose);
        void Step(OloEngine::Scene& view, Pose pose, f32 elapsed);
        [[nodiscard]] const Activity& Counts() const
        {
            return m_Counts;
        }
        [[nodiscard]] u32 Members() const
        {
            return m_Members;
        }
        [[nodiscard]] f64 SimulationMs() const
        {
            return m_SimulationMs;
        }
        [[nodiscard]] f64 MappingMs() const
        {
            return m_MappingMs;
        }
        [[nodiscard]] const OloEngine::Scene* World() const
        {
            return m_World.Raw();
        }

      private:
        void Present(OloEngine::Scene& view, Pose pose);
        void Populate(OloEngine::Scene& view);
        void Submit(OloEngine::Scene& view);
        Options m_Options;
        Activity m_Counts;
        OloEngine::Ref<OloEngine::Scene> m_World;
        Pistes m_Paths;
        GuestCrowd::ProxyWorld m_Proxy;
        std::array<GuestCrowd::BodyClips, GuestCrowd::kMaxBodies> m_Clips{};
        std::array<OloEngine::UUID, GuestCrowd::kMaxBodies> m_Owners{};
        std::vector<u32> m_SkierBodies; // no staff among the synthetic skiers
        OloEngine::TArray<OloEngine::UUID> m_Chairs;
        f32 m_Time = 0;
        u32 m_Members = 0;
        f64 m_SimulationMs = 0, m_MappingMs = 0;
    };
} // namespace Kestrel::Stress
