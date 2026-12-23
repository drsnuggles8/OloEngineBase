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
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/LookAhead.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <glm/glm.hpp>

#include <array>
#include <limits>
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
        // At the lifts (#2175): held at a phase, never left running.
        Shuffle,
        Wait,
        BoardBar,
        BoardChair,
        Attendant,
        WaitCold,
        WaitTalk,
        // Two linked turns in one clip (#1748), held at the phase of the weave the
        // skier is in: by ability on gentle ground, then on steep ground.
        TurnsBeginner,
        TurnsIntermediate,
        TurnsGood,
        TurnsExpert,
        TurnsBeginnerSteep,
        TurnsIntermediateSteep,
        TurnsGoodSteep,
        TurnsExpertSteep,
        // Down backwards, a beginner's; over the front, at speed.
        FallBack,
        FallForward,
        Count
    };
    inline constexpr u32 kClipCount = static_cast<u32>(Clip::Count);

    // The clip names in the #1930 skier (Assets/Models/Skier/README.md).
    [[nodiscard]] std::span<const std::string_view> ClipNames();

    // The three #1930 bodies; a guest's body is fixed by its ID.
    inline constexpr u32 kBodyCount = 3;
    [[nodiscard]] std::span<const std::string_view> BodyModels();

    // How the skiers of an ability turn on such ground: the clip, and the line it
    // was made for. Two turns take Length metres of the run and swing Width metres
    // to either side. The numbers are the clip generator's (skier_turns.py MANNERS).
    struct Turns
    {
        Clip Pose = Clip::TurnsBeginner;
        f32 Length = 14.0f;
        f32 Width = 2.8f;
    };
    // `skill` 0 to 1000 as in the guest's record; `grade` is the run's mean fall, metres a metre.
    [[nodiscard]] const Turns& TurnsOf(u32 skill, f32 grade);

    // What a guest looks like this frame. Position is absolute world metres
    // (the caller rebases it); Yaw turns the model's +Z towards the direction of
    // travel. Seconds drives a looping clip; Hold, when set, is the fixed phase
    // (0..1) of a pose the skier stays in. Ground is the snow's normal under a
    // skier: the skis lie on the slope and the body stands on them.
    struct Proxy
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        Clip Pose = Clip::Queue;
        f32 Seconds = 0.0f;
        f32 Hold = -1.0f;
        u8 Body = 0;
        f32 Roll = 0.0f;
        glm::vec3 Ground{ 0.0f, 1.0f, 0.0f };
    };

    // ── The read-only presentation world ────────────────────────────────────

    // A run's centre line, metres, with its cumulative length.
    struct Path
    {
        OloEngine::TArray<glm::vec3> Points;
        OloEngine::TArray<f32> HalfWidth;  // metres, per point
        OloEngine::TArray<f32> CrossGrade; // rise per metre towards the skier's +X, from the terrain; 0 without it
        OloEngine::TArray<f32> Along;      // cumulative length at each point
        f32 Length = 0.0f;
        u64 From = 0; // the nodes it starts and ends at; 0 in a path without a network
        u64 To = 0;
    };

    // A lift as the network has it. Alone it draws a network-only fixture with no
    // engineered construction record; built lifts use the carrier frame and stations.
    struct Line
    {
        glm::vec3 Bottom{ 0.0f };
        glm::vec3 Top{ 0.0f };
        OloEngine::TArray<f32> Ground;      // ground height at evenly spaced points, bottom to top
        OloEngine::TArray<f32> QueueGround; // ground height behind the bottom station, every kQueueGroundStep metres
        u32 RideSeconds = 0;                // loading point to clear of the top station
        bool Aerial = false;
        u64 From = 0; // the nodes its stations are
        u64 To = 0;
        LiftBoarding::Valley Queue; // the queue's shape for a lift without a construction record
    };

    // What stands by a node, for the people who wait there.
    struct Surroundings
    {
        OloEngine::TArray<LiftBoarding::Area> Areas; // ground kept free: stations, queues, tracks
        u64 Record = 0;                              // a built line whose station's snow they stand on, or 0
        i32 End = 0;                                 // that station: 0 the valley's, 1 the top one
        // Everybody who sets off from here came up that one lift, so a guest who
        // was handed back a moment ago is still on its way out of it.
        bool ByLift = false;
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
        u64 Ordinal = 0; // in the queue: its number among the lift's riders today, which no boarding changes
        u64 Since = 0;   // of one who will join (ProxyWorld::Joining): the second it does
        // In the queue: since when the neighbour it talks to stands there too (LiftBoarding::LaterOfTwo).
        f64 Together = std::numeric_limits<f64>::infinity();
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
        std::unordered_map<u64, Surroundings> Places; // of the nodes that are stations
        // The clock's tick. What a guest decides inside one is known, and shown,
        // from its end. 0: shown from the second it happens (fixtures).
        f64 TickSeconds = 0.0;
        // The watch speed (Clock::IsWatching): what a guest decides is known, and
        // shown, at the second it happens (LookAhead).
        bool Watching = false;
        LookAhead::State Ahead;
        OloEngine::TArray<RiderPlace> Riders;  // sorted by Rider
        OloEngine::TArray<RiderPlace> Joining; // who joins a queue within Ahead, sorted by Rider and Since
        u64 NetworkRevision = ~0ull;
        u64 GroundKey = ~0ull;
        u64 ContentFingerprint = ~0ull;
        u64 LiftsKey = ~0ull;
        u64 SeatsAt = ~0ull; // the tick RecallSeats last ran at
    };

    // Gives everybody who came off a lift a moment ago a seat it had there, if nobody saw
    // it ride: a loaded save, or a speed that skipped it. Who was handed back in one second
    // shared a carrier, so they get one each; which side was whose is not recorded.
    void RecallSeats(const KestrelGuestsComponent& guests, u64 now, ProxyWorld& world);

    // Rebuilds what changed. Reads only.
    void Refresh(const OloEngine::Scene& scene, ProxyWorld& world);

    // The clock's instant for presentation: its second plus the part of a tick it
    // owes, paused or not (Present carries it on between steps at the player's speed).
    [[nodiscard]] f64 PresentationSeconds(const OloEngine::Scene& scene);

    // ── The seam (#1928) ────────────────────────────────────────────────────

    // What is known around a guest's record at the watch speed: how it came to be
    // where it began, and what it does next.
    struct Passage
    {
        LookAhead::Came From = LookAhead::Came::Unknown;
        const LookAhead::Act* Next = nullptr;
    };

    // How guest `guest` is drawn at presentation second `now`, with `animation`
    // seconds of real playback time on its clips. False for a guest that is not
    // on the snow: resting inside a building or gone home.
    [[nodiscard]] bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out, const Passage& passage = {});

    // At the watch speed nobody moves faster than this, metres a real second: 0.29 m
    // in a frame of 1/60 s. Skiing and riding stay below it. It only holds back a
    // guest whose place an order has just changed, who then goes there.
    inline constexpr f32 kWatchMetresPerSecond = 17.4f;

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

    // Every guest's member, per body, sorted by StableID (the guest's serial; the
    // lifts' attendants follow, numbered from kAttendantIds).
    // `previous` holds last frame's members per body (same order) for motion
    // vectors. Returns the number of guests drawn.
    inline constexpr u64 kAttendantIds = 1ull << 62;
    struct Frame
    {
        std::array<OloEngine::TArray<OloEngine::InstanceData>, kBodyCount> Members;
    };
    // `reach` is how far anybody may be from where `previous` had them, metres;
    // negative: anywhere. 0: whoever was there stays exactly as they were.
    u32 BuildMembers(const OloEngine::Scene& scene, const ProxyWorld& world, f64 now, f32 animation,
                     const std::array<BodyClips, kBodyCount>& clips, const Frame& previous, Frame& out, f32 reach = -1.0f);

    // Runs the whole presentation for one frame: refreshes the world, builds the
    // members and writes them to the crowd owners, creating the owners on first
    // use. `realSeconds` is the real time since the last call; negative measures
    // it on the wall clock (the frame hook, which skipped frames do not reach). `loadModels` false leaves the owners without a model (headless tests:
    // the members are still built and written). Never writes simulation state.
    // Use the identical bodies, clip lookup and LOD thresholds in the stress scene.
    void CreateRenderOwners(OloEngine::Scene& scene, std::array<OloEngine::UUID, kBodyCount>& owners,
                            std::array<BodyClips, kBodyCount>& clips);
    void Present(OloEngine::Scene& scene, f32 realSeconds, bool loadModels);

    // How often the current crowd was looked ahead for (0 at the numbered speeds).
    [[nodiscard]] u32 LookAheadRuns(const OloEngine::Scene& scene);

    // The sample the current crowd members were built from, until the next Present.
    [[nodiscard]] const LiftVisuals::World* LiftFrame(const OloEngine::Scene& scene);

    // The crowd members the owners hold now, per body (0 before the first Present).
    [[nodiscard]] std::array<std::span<const OloEngine::InstanceData>, kBodyCount> Members(const OloEngine::Scene& scene);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::GuestCrowd
