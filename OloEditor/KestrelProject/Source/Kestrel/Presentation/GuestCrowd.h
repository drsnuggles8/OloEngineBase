#pragma once

// KESTREL's guests on screen (issue #1863): every guest the simulation holds is
// drawn as one member of the engine's crowd renderer (#1749), with the #1930
// pilot skier as the functional stand-in. Presentation only (G-17, AUD-21):
// everything here reads authoritative guest, lift and piste-network state
// through const references and writes nothing but its own runtime-owned render
// entities, which are never saved or digested. Camera, LOD and culling never
// reach the simulation.
//
// The seam is MapGuest: one guest record in, one crowd member description out.
// #1928 replaces the member input with a compact simulation-driven stream and
// switches this one function to it; #1748 swaps the skier asset and clips
// without changing it. The contract is in OloEditor/KestrelProject/docs/gameplay/guests.md
// (section "On screen").

#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Patrol/KestrelPatrolComponent.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/SkiClass.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <glm/glm.hpp>

#include <array>
#include <span>
#include <string_view>
#include <unordered_map>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::GuestCrowd
{
    // The stand-in's clips, in the order of Clips(). Values index the table, not
    // the model: each crowd owner resolves the names to its own clip indices.
    enum class Clip : u8
    {
        Straight,
        Snowplough,
        SnowploughLeft,
        SnowploughRight,
        ParallelLeft,
        ParallelRight,
        Queue,
        Chair,
        TBar,
        Fall,
        Count
    };
    inline constexpr u32 kClipCount = static_cast<u32>(Clip::Count);

    // The clip names in the #1930 skier (Assets/Models/Skier/README.md).
    [[nodiscard]] std::span<const std::string_view> ClipNames();

    // The three #1930 bodies; a guest's body is fixed by its ID.
    inline constexpr u32 kBodyCount = 3;
    [[nodiscard]] std::span<const std::string_view> BodyModels();

    // What a guest looks like this frame. Position is absolute world metres
    // (the caller rebases it); Yaw turns the model's +Z towards the direction of
    // travel. Seconds drives a looping clip; Hold, when set, is the fixed phase
    // (0..1) of a pose the skier stays in.
    struct Proxy
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        Clip Pose = Clip::Queue;
        f32 Seconds = 0.0f;
        f32 Hold = -1.0f;
        u8 Body = 0;
        f32 Roll = 0.0f;
    };

    // ── The read-only presentation world ────────────────────────────────────

    // A run's centre line, metres, with its cumulative length.
    struct Path
    {
        OloEngine::TArray<glm::vec3> Points;
        OloEngine::TArray<f32> HalfWidth;  // metres, per point
        OloEngine::TArray<f32> CrossGrade; // rise per metre towards the skier's +X, from the terrain; 0 without it
        OloEngine::TArray<f32> Bend;       // the run's change of heading per metre at each point
        OloEngine::TArray<f32> Along;      // cumulative length at each point
        f32 Length = 0.0f;
    };

    // How much higher than a station the ground is around it, metres, in even steps of a circle
    // that starts at +Z and turns to +X.
    inline constexpr f32 kSurroundingsRadius = 6.0f;
    using Surroundings = std::array<f32, 16>;

    // Queue positions and the fallback for a network-only fixture with no
    // engineered construction record. Built lifts use the carrier frame.
    struct Line
    {
        glm::vec3 Bottom{ 0.0f };
        glm::vec3 Top{ 0.0f };
        Surroundings TopRise{};             // the ground around the top station
        OloEngine::TArray<f32> Ground;      // ground height at evenly spaced points, bottom to top
        OloEngine::TArray<f32> QueueGround; // ground height behind the bottom station, every kQueueGroundStep metres
        u32 RideSeconds = 0;                // loading point to clear of the top station
        bool Aerial = false;
    };

    inline constexpr f32 kQueueGroundStep = 4.0f;

    // A guest rider's place at a lift this frame.
    struct RiderPlace
    {
        u64 Rider = 0;
        u64 Lift = 0;
        u32 Index = 0;     // queue position from its head
        u64 Arrival = 0;   // on the line: the second it is clear of the top station
        f32 Across = 0.0f; // on the line: metres beside the line, for riders sharing a carrier
        bool OnLine = false;
    };

    // Everything MapGuest reads besides the guest: derived from the piste
    // network, the lifts and the content, rebuilt when they change, never saved
    // or digested. Riders are re-read every frame (queues move every tick).
    struct ProxyWorld
    {
        LiftVisuals::World Cableways;
        std::unordered_map<u64, Path> Runs;
        std::unordered_map<u64, Line> Lifts;
        std::unordered_map<u64, glm::vec3> Nodes;     // node positions, metres, with their heights
        std::unordered_map<u64, Surroundings> Around; // the ground around them; none: level
        OloEngine::TArray<RiderPlace> Riders;         // sorted by Rider
        SkiClass::World Classes;                      // the ski schools and their pupils (#1859)
        u64 NetworkRevision = ~0ull;
        u64 GroundKey = ~0ull;
        u64 ContentFingerprint = ~0ull;
        u64 LiftsKey = ~0ull;
    };

    // Rebuilds what changed. Reads only.
    void Refresh(const OloEngine::Scene& scene, ProxyWorld& world);

    // The clock's instant for presentation: its second plus the part of a tick it
    // owes, paused or not (Present carries it on between steps at the player's speed).
    [[nodiscard]] f64 PresentationSeconds(const OloEngine::Scene& scene);

    // ── The seam (#1928) ────────────────────────────────────────────────────

    // How guest `guest` is drawn at presentation second `now`, with `animation`
    // seconds of real playback time on its clips. False for a guest that is not
    // on the snow: resting inside a building or gone home. `rescue` is the ski
    // patrol's call for a guest that is down (#1857), null when it has none.
    [[nodiscard]] bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out,
                                const Patrol::Task* rescue = nullptr);

    // ── The ski patrol (#1857) ──────────────────────────────────────────────

    // Every patroller wears this body; the guests wear all three.
    inline constexpr u8 kPatrolBody = 1; // Garnet
    // Their members' StableIDs, above every guest serial: the crew by place, then the rescuers by call.
    inline constexpr u64 kPatrolMember = 1ull << 62;
    inline constexpr u64 kRescuerMember = kPatrolMember | (1ull << 61);
    // A patroller standing by at its node or skiing the run it sweeps, `index`
    // its place in the crew. False while it is on its way (the state holds no
    // route) and on a call, where MapRescuer draws it.
    [[nodiscard]] bool MapPatroller(const Patrol::Patroller& patroller, u32 index, const ProxyWorld& world, f64 now, f32 animation, Proxy& out);
    // Whoever comes to `casualty`, the resort's patroller or outside help: down
    // the run to it, beside it while treating, then ahead of the sled. False
    // before it is on that run.
    [[nodiscard]] bool MapRescuer(const Patrol::Task& task, const Guests::Guest& casualty, const ProxyWorld& world, f64 now, f32 animation, Proxy& out);

    // ── Crowd members ───────────────────────────────────────────────────────

    // Per body: the model's clip index for each Clip (-1 when the model lacks
    // it) and the clip's length in seconds.
    struct BodyClips
    {
        std::array<i32, kClipCount> Index{};
        std::array<f32, kClipCount> Duration{};
    };

    // The crowd member for a proxy: transform, previous transform (`previous`, or
    // the transform itself for a guest that just appeared), clip and phase.
    [[nodiscard]] OloEngine::InstanceData ToMember(const Proxy& proxy, u64 stableId, const glm::vec3& rebasedOrigin,
                                                   const BodyClips& clips, const glm::mat4* previous);

    // Every guest's member, per body, sorted by StableID (the guest's serial).
    // `previous` holds last frame's members per body (same order) for motion
    // vectors. Returns the number of guests drawn. The ski patrol's members follow
    // the guests', with IDs above every serial.
    struct Frame
    {
        std::array<OloEngine::TArray<OloEngine::InstanceData>, kBodyCount> Members;
    };
    u32 BuildMembers(const OloEngine::Scene& scene, const ProxyWorld& world, f64 now, f32 animation,
                     const std::array<BodyClips, kBodyCount>& clips, const Frame& previous, Frame& out);

    // Runs the whole presentation for one frame: refreshes the world, builds the
    // members and writes them to the crowd owners, creating the owners on first
    // use. `realSeconds` is the real time since the last call; negative measures
    // it on the wall clock (the frame hook, which skipped frames do not reach). `loadModels` false leaves the owners without a model (headless tests:
    // the members are still built and written). Never writes simulation state.
    // Use the identical bodies, clip lookup and LOD thresholds in the stress scene.
    void CreateRenderOwners(OloEngine::Scene& scene, std::array<OloEngine::UUID, kBodyCount>& owners,
                            std::array<BodyClips, kBodyCount>& clips);
    void Present(OloEngine::Scene& scene, f32 realSeconds, bool loadModels);

    // The sample the current crowd members were built from, until the next Present.
    [[nodiscard]] const LiftVisuals::World* LiftFrame(const OloEngine::Scene& scene);

    // The crowd members the owners hold now, per body (0 before the first Present).
    [[nodiscard]] std::array<std::span<const OloEngine::InstanceData>, kBodyCount> Members(const OloEngine::Scene& scene);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::GuestCrowd
