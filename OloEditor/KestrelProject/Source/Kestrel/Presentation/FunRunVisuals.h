#pragma once

// The toboggan runs as they are seen (issue #2185): the bed with its walls and waves on
// the snow, the start, the finish and the hut that hires out sleds, and everybody who
// climbs, waits, rides and tips over. Presentation only (G-17): the simulation says when
// somebody starts and arrives and where they fall, and everything here is a function of
// that and of the instant.
//
// Walls and waves are drawn as high as they stand today: as today's snow allows and as the
// riders have left them, so a worn run looks worn and a mended one new.

#include "Kestrel/FunAreas/KestrelFunRuns.h"
#include "Kestrel/Guests/KestrelGuestsComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <map>
#include <optional>
#include <span>
#include <unordered_map>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::FunRunVisuals
{
    // One run, laid on the ground in absolute metres.
    struct Track
    {
        u64 Key = 0;
        struct Slice
        {
            glm::vec3 Position{ 0.0f }; // the middle of the bed
            glm::vec3 Forward{ 0.0f, 0.0f, 1.0f };
            glm::vec3 Path{ 0.0f }; // where people walk up beside it
            f32 Tilt = 0.0f;        // the ground's rise per metre to the left
            f32 Outside = 0.0f;     // +1: the curve's wall is on the left, -1 on the right, 0 none
            f32 Wall = 0.0f;        // as it stands, metres
            f32 Wave = 0.0f;        // the snow added in the middle, metres
        };
        OloEngine::TArray<Slice> Slices; // every two metres
        // When an ordinary sled is at each slice, as a share of the whole ride.
        OloEngine::TArray<f32> Passes;
        glm::vec3 Hut{ 0.0f };
        f32 HutYaw = 0.0f;
        // The stations of the lifts that take sleds up, by lift: the valley's and the top one.
        std::map<u64, std::pair<glm::vec3, glm::vec3>> Lifts;
        OloEngine::TArray<u64> Owners; // the entities that draw it
        bool Built = false;
    };

    struct World
    {
        std::unordered_map<u64, Track> Tracks;
        u64 Seen = ~0ull;
        u64 Sleds = 0; // the batch every sled is drawn with
    };

    struct Sled
    {
        u64 Guest = 0;
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        f32 Pitch = 0.0f;
        f32 Roll = 0.0f;
    };

    enum class Look : u8
    {
        Stand,
        Walk,
        Sit,
        Tumble,
    };
    struct Figure
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f }; // square to what it sits or lies on
        Look Pose = Look::Stand;
        f32 Walked = 0.0f;
        std::optional<Sled> With; // the sled it pulls, sits on or stands beside
    };

    // How high the snow stands over the ground at `across` metres to the left of the middle.
    [[nodiscard]] f32 Profile(const Track::Slice& slice, f32 across);

    // Its place in front of the sled hire. Nothing when the run is gone.
    [[nodiscard]] std::optional<Figure> AtHut(const World& world, const Guests::Guest& guest);

    // Where somebody at a run is at `now`; `begin` is from when the picture may show its act.
    // Nothing when the run is gone. `guest` is at a run (Guests::IsAtRun).
    [[nodiscard]] std::optional<Figure> Person(const World& world, const Guests::Guest& guest, f64 begin, f64 now);

    // Lays the runs again when one, its snow or its wear changed. Reads only.
    void Refresh(const OloEngine::Scene& scene, World& world);
    // Puts what stands there into the scene and takes away what is gone.
    void Build(OloEngine::Scene& scene, World& world);
    void Draw(OloEngine::Scene& scene, World& world, std::span<const Sled> sleds);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::FunRunVisuals
