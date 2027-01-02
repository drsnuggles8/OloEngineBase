#pragma once

// What KESTREL's resort sounds like (issue #1756): ten ambience beds around the
// camera, each driven by the state it stands for. Wind and precipitation follow
// the weather, the murmur follows people standing in queues and at junctions,
// skis follow the skiers on each run, and motor, sheaves and clatter follow the
// lifts that turn. At night a snow vehicle works the runs the shift packed.
//
// Presentation only (G-17): it reads the simulation through const references and
// writes nothing but its own runtime-owned entity, which is never saved or
// digested. The voice count is the number of beds, whatever the population:
// guests are counted per lift, junction and run, never played one by one.
//
// The contract is in OloEditor/KestrelProject/docs/experience/resort-sound.md.

#include "OloEngine/Audio/Ambience/AmbientField.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/vec3.hpp>

#include <array>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
    namespace Audio
    {
        class AmbientBeds;
    }
} // namespace OloEngine

namespace Kestrel::ResortSound
{
    enum class Bed : u8
    {
        Wind,
        Gusts,
        Snowfall,
        Rain,
        Crowd,
        Skis,
        LiftMotor,
        LiftSheaves,
        LiftClatter,
        Groomer,
        Count
    };
    inline constexpr u32 kBedCount = static_cast<u32>(Bed::Count);

    // The bed names in Assets/Audio/ResortSound.yaml, in the order of Bed.
    [[nodiscard]] std::string_view NameOf(Bed bed);

    // Where things that make a sound stand, absolute world metres. Derived from
    // the piste network and rebuilt when it changes.
    struct SoundMap
    {
        struct LiftPlace
        {
            glm::vec3 Bottom{ 0.0f };
            glm::vec3 Top{ 0.0f };
        };
        std::unordered_map<u64, OloEngine::TArray<glm::vec3>> Runs; // by ski segment
        std::unordered_map<u64, u64> RunOf;                         // construction object to ski segment
        std::unordered_map<u64, glm::vec3> Nodes;
        std::unordered_map<u64, LiftPlace> Lifts; // by lift segment
        u64 NetworkRevision = ~0ull;
        u64 GroundKey = ~0ull;
        bool HasNetwork = false;
    };
    void Refresh(const OloEngine::Scene& scene, SoundMap& map);

    // What the sound remembers between frames.
    struct Memory
    {
        // A lift's machine, 0 still to 1 as it runs. Both move in real time from the
        // instant the lift starts or stops.
        struct Machine
        {
            f32 Drive = 0.0f; // the motor under power: there or gone at once
            f32 Spin = 0.0f;  // the rope's speed: runs up and coasts down
        };
        std::unordered_map<u64, Machine> Machines; // by lift segment
        // Guests standing at each junction, counted a few times a second.
        std::unordered_map<u64, u32> Waiting;
        f32 SinceCount = 1.0e9f;
        // How much of the world is heard: 0 while an advance goes over days and for a moment after it, 1 as it is.
        f32 Opened = 1.0f;
        f32 SinceAdvance = 1.0e9f;  // real seconds
        std::optional<u64> HeardAt; // the clock at the last call: a short advance is over within one picture
        // The ground under the listener, kept while it is beyond the map's edge.
        std::optional<f32> Ground;
    };
    // Advances the memory by real seconds; `running` is false while the world stands still, and `advancing`
    // true while the clock goes over hours or days at once.
    void Remember(const OloEngine::Scene& scene, Memory& memory, const OloEngine::Audio::AmbientListener& listener, f32 realSeconds, bool running, bool advancing = false);

    struct Mix
    {
        std::array<OloEngine::Audio::BedMix, kBedCount> Beds{};
        std::array<f32, kBedCount> Pitch{};

        [[nodiscard]] const OloEngine::Audio::BedMix& operator[](Bed bed) const
        {
            return Beds[static_cast<u32>(bed)];
        }
    };

    // The resort as heard by `listener` (absolute world metres). Reads only.
    // While `running` is false nothing is heard: the snow stands in the air, and so does its sound.
    [[nodiscard]] Mix Listen(const OloEngine::Scene& scene, const SoundMap& map, const Memory& memory,
                             const OloEngine::Audio::AmbientListener& listener, bool running);

    // The primary camera's ears, absolute world metres; empty without a camera.
    [[nodiscard]] std::optional<OloEngine::Audio::AmbientListener> CameraListener(const OloEngine::Scene& scene);

    // Hears the scene from `listener` and moves the beds on by `realSeconds`,
    // opening them on first use. Does nothing without an audio engine.
    void Present(OloEngine::Scene& scene, const OloEngine::Audio::AmbientListener& listener, f32 realSeconds);
    // Once per displayed frame, from the camera. Moves on by the real time since the last call,
    // which covers the frames the render throttle skipped; `frameSeconds` counts for the first.
    void PresentFrame(OloEngine::Scene& scene, f32 frameSeconds);

    // The beds of this scene; null before the first Present.
    [[nodiscard]] const OloEngine::Audio::AmbientBeds* Beds(const OloEngine::Scene& scene);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::ResortSound
