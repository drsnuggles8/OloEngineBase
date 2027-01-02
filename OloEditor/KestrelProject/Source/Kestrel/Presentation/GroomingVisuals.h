#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <array>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::GroomingVisuals
{
    // The crews at work on a piste in the hour before the lifts open. Presentation only (G-17): where they are is read
    // from the shift the simulation works (Snow::CrewAt), and the comb lines begin behind them because the snow map is
    // told the same place. Nothing here is saved, digested or read back.

    enum class Kind : u8
    {
        Groomer, // with its drag
        Roller   // drawn by two men in boots (GuestCrowd draws them)
    };

    struct Puller
    {
        glm::vec3 Position{ 0.0f }; // absolute metres, where his feet are
        glm::vec3 Ground{ 0.0f, 1.0f, 0.0f };
    };

    struct Vehicle
    {
        u64 Id = 0; // its crew
        Kind What = Kind::Groomer;
        glm::vec3 Position{ 0.0f }; // absolute metres, on the ground under its middle
        f32 Yaw = 0.0f;
        f32 Pitch = 0.0f; // up is positive
        f32 Roll = 0.0f;  // the left side up is positive
        glm::vec3 Drag{ 0.0f };
        f32 DragYaw = 0.0f;
        f32 DragPitch = 0.0f;
        f32 DragRoll = 0.0f;
        f32 Driven = 0.0f;         // metres down this piste
        std::array<Puller, 2> Men; // at a roller's crossbar
    };

    // More crews than this are not drawn: they would not fit beside each other.
    inline constexpr i64 kMostCrews = 4;
    // The second crew drives this far behind the first, and so on, each in its own lane.
    inline constexpr f32 kCrewGap = 9.0f;

    // Every vehicle on the pistes at `now` (GuestCrowd::PresentationSeconds). Empty with crews on foot, by night, and by day.
    [[nodiscard]] OloEngine::TArray<Vehicle> Place(const OloEngine::Scene& scene, f64 now);

    // Draws them and tells the snow map where the comb lines end. After WinterLook::Present.
    void Present(OloEngine::Scene& scene);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::GroomingVisuals
