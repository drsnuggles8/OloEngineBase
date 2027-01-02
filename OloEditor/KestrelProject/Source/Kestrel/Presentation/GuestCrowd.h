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
#include "Kestrel/Presentation/GuestMotion.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/LookAhead.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Signs/PisteSigns.h"
#include "Kestrel/Presentation/SkiClass.h"
#include "Kestrel/Presentation/ValleyVisuals.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <glm/glm.hpp>

#include <array>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::GuestCrowd
{
    using GuestMotion::Clip;
    using GuestMotion::kClipCount;

    // Bodies of every movement set, as a table's size: how many there are is in the
    // project's files. A guest's body is fixed by its ID and the year.
    inline constexpr u32 kMaxBodies = GuestMotion::kMostBodies;
    [[nodiscard]] u32 BodyCount();

    // What a guest looks like this frame. Position is absolute world metres
    // (the caller rebases it); Yaw turns the model's +Z towards the direction of
    // travel, seen from above. Seconds drives a looping clip; Hold, when set, is the fixed phase
    // (0..1) of a pose the skier stays in. Ground is the normal of the snow the skis lie
    // on. Upright, 0 to 1, is how little the body leans with it: a skier under way stands square
    // on the slope, somebody waiting on it stands nearly straight up.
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
        f32 Upright = 0.0f;
        f32 Along = 0.0f;  // skiing: metres down its run, for whoever comes to it there
        f32 Snow = 0.0f;   // 1 on the ground itself, 0 on something built, in a chair or on a lift's track
        f32 Yields = 0.0f; // how much it steps aside for others: 1 on its way somewhere on foot, 0 where it belongs
    };

    // Which way the body of that member stands up: hands and hips are along it.
    [[nodiscard]] glm::vec3 BodyUp(const Proxy& proxy);

    // ── The read-only presentation world ────────────────────────────────────

    // A run's centre line, metres, with its cumulative length.
    struct Path
    {
        OloEngine::TArray<glm::vec3> Points;
        OloEngine::TArray<f32> HalfWidth;       // metres, per point
        OloEngine::TArray<f32> CrossGrade;      // rise per metre towards the skier's +X, from the terrain; 0 without it
        OloEngine::TArray<f32> Along;           // cumulative length at each point
        OloEngine::TArray<glm::vec3> Direction; // the way it goes at each point; without it, each stretch its own
        f32 Length = 0.0f;
        f32 Narrowest = 0.0f; // the least half width; 0: not known, so wide enough for everybody
        u64 From = 0;         // the nodes it starts and ends at; 0 in a path without a network
        u64 To = 0;
    };

    // Path::Direction for these points: at a corner, between the two stretches that meet there.
    [[nodiscard]] OloEngine::TArray<glm::vec3> DirectionsOf(std::span<const glm::vec3> points);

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
        OloEngine::TArray<LiftBoarding::Area> Areas;      // ground kept free: stations, queues, tracks
        OloEngine::TArray<LiftBoarding::KeepOut> KeepOut; // roads, buildings and pistes within 35 m of this node
        std::optional<glm::vec2> Stop;                    // where people who ski there stop before it (#2377)
        u64 Record = 0;                                   // a built line whose station's snow they stand on, or 0
        i32 End = 0;                                      // that station: 0 the valley's, 1 the top one
        // Everybody who sets off from here came up that one lift, so a guest who
        // was handed back a moment ago is still on its way out of it.
        bool ByLift = false;
    };

    // A restaurant or hut, for those who walk over to it from their stop: its box on the ground.
    struct Shelter
    {
        glm::vec3 Middle{ 0.0f };
        glm::vec2 Half{ 0.0f };
        f32 Heading = 0.0f;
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
        f32 Slower = 1.0f; // on the line: how many times longer its lift takes now than its type does
    };

    // Who stands with whom beside the start of a run (#2358). A picture only: the simulation knows nobody's company.
    struct Companies
    {
        struct Company
        {
            u64 Id = 0;
            glm::vec2 Heart{ 0.0f };
            u32 Size = 1;                 // how many it has room for
            std::array<u64, 4> Members{}; // 0: gone, or not here yet
        };
        struct Seat
        {
            u64 Node = 0;
            u64 Company = 0; // 0: no room there
            u32 Index = 0;
            glm::vec2 Heart{ 0.0f };
            bool Left = false; // it has skied off since
        };
        std::unordered_map<u64, std::vector<Company>> ByNode;
        std::unordered_map<u64, Seat> Seats; // by guest; kept after it has skied off, since its run begins there
        u64 Last = 0;
        u64 ReadAt = ~0ull; // the tick those who left were last looked for
    };

    // Everything MapGuest reads besides the guest: derived from the piste
    // network, the lifts and the content, rebuilt when they change, never saved
    // or digested. Riders are re-read every frame (queues move every tick).
    // Where one guest stands and stops by one node. The same until something is built there, so it is looked for once.
    struct Settled
    {
        u64 Node = 0;
        u64 Guest = 0;
        bool Known = false;
        std::optional<glm::vec2> Stop; // its own, short of a station (#2377)
        LiftBoarding::Place Beside;
        Companies::Seat Company; // at the top of a lift: instead of Beside
    };

    struct ProxyWorld
    {
        LiftVisuals::World Cableways;
        const GuestMotion::Library* Motion = nullptr; // the open project's; Refresh sets it
        i32 Year = 0;                                 // the calendar's: which sets have begun
        std::unordered_map<u64, Path> Runs;
        std::unordered_map<u64, Line> Lifts;
        std::unordered_map<u64, glm::vec3> Nodes;              // node positions, metres, with their heights
        std::unordered_map<u64, LiftVisuals::GroundGrid> Snow; // the ground round each node, from it; none without a terrain
        std::unordered_map<u64, glm::vec2> Ways;               // which way (x, z) people come to a node on skis, or else leave it (FindWays)
        std::unordered_map<u64, glm::vec2> Aside;              // from a node towards where people ski in from, or else out to (FindWays)
        std::unordered_map<u64, Surroundings> Places;          // of the nodes that are stations
        // Of the plain nodes: the buildings within reach of those who stop there.
        std::unordered_map<u64, OloEngine::TArray<LiftBoarding::KeepOut>> Junctions;
        std::unordered_map<u64, Shelter> Shelters; // by construction record
        ValleyVisuals::World Valley;                           // the way in and out (#2209)
        CalendarConfig Calendar;
        // The clock's tick. What a guest decides inside one is known, and shown,
        // from its end. 0: shown from the second it happens (fixtures).
        f64 TickSeconds = 0.0;
        // The watch speed or speed 1 (Clock::LooksAhead): what a guest decides is known, and
        // shown, at the second it happens (LookAhead).
        bool Watching = false;
        LookAhead::State Ahead;
        OloEngine::TArray<RiderPlace> Riders;  // sorted by Rider
        OloEngine::TArray<RiderPlace> Joining; // who joins a queue within Ahead, sorted by Rider and Since
        // Looked up by node and guest; whoever lands on a taken one replaces it. Refresh sizes it for the guests present and
        // empties it with Nodes and Places. Empty, as in a world made by hand, everything is worked out each time.
        mutable std::vector<Settled> Standing;
        mutable Companies Together;
        SkiClass::World Classes; // the ski schools and their pupils (#1859)
        // Roads, buildings and pistes: nobody waits, queues, rests or has a lesson there. A key of what is in it, and of what it was read from.
        OloEngine::TArray<LiftBoarding::KeepOut> KeepOut;
        OloEngine::TArray<LiftBoarding::KeepOut> Aprons;       // the last metres of the pistes, and where people wait by themselves
        OloEngine::TArray<LiftBoarding::Area> Buildings;       // what stands there, which the ways on foot go round
        OloEngine::TArray<LiftBoarding::KeepOut> ClassKeepOut; // all of that, the lifts and their queues: no lesson there
        u64 ClassKey = ~0ull;
        u64 KeepOutKey = 0;
        u64 KeepOutRead = ~0ull;
        u64 NetworkRevision = ~0ull;
        u64 GroundKey = ~0ull;
        u64 ContentFingerprint = ~0ull;
        u64 LiftsKey = ~0ull;
        bool Busy = false; // what was built is still being worked in, or took this picture's time
        u64 LinksKey = 0; // of the lifts and the places they join, when LiftsKey was set
        u64 SeatsAt = ~0ull; // the tick RecallSeats last ran at
    };

    // Gives everybody who came off a lift a moment ago a seat it had there, if nobody saw
    // it ride: a loaded save, or a speed that skipped it. Who was handed back in one second
    // shared a carrier, so they get one each; which side was whose is not recorded. Reads
    // the world's lifts, runs and drawn lines.
    void RecallSeats(const KestrelGuestsComponent& guests, u64 now, ProxyWorld& world);

    // ProxyWorld::Ways and Aside of the world's runs.
    void FindWays(ProxyWorld& world);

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
        LookAhead::Trail By{};
        std::span<const ValleyVisuals::Coach> Coaches{}; // on the map at that instant
    };

    // Somebody hurt to whom help comes (#1857): it skis until its WakeAt, falls there and stays
    // down until help takes it away. Without this whoever is hurt gets up again and skis on,
    // for nobody would ever come.
    struct Casualty
    {
        f32 Share = 0.5f; // about how far down the run it falls, 0 to 1; Proxy::Along says where it lies
        f32 Taken = 0.0f; // from there (0) to the run's end (1), lying on a sled
    };

    // How guest `guest` is drawn at presentation second `now`, with `animation`
    // seconds of real playback time on its clips. False for a guest that is not
    // on the snow: inside a building or a coach, or gone home.
    [[nodiscard]] bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out, const Passage& passage = {},
                                const Casualty* casualty = nullptr);

    // Where the crowd looks ahead nobody moves faster than this, metres a second of the
    // time shown: 0.29 m in a frame of 1/60 s at the watch speed. Skiing and riding stay below it. It only holds back a
    // guest whose place an order has just changed, who then goes there.
    inline constexpr f32 kWatchMetresPerSecond = 17.4f;

    // ── The ski patrol (#1857) ──────────────────────────────────────────────

    // Somebody hurt in a world with a ski patrol: `rescue` is the patrol's call for it, null while
    // it has none. MapGuest without a call draws it down in the snow; with one also on the sled.
    [[nodiscard]] bool MapGuest(const Guests::Guest& guest, const ProxyWorld& world, f64 now, f32 animation, Proxy& out, const Patrol::Task* rescue,
                                const Passage& passage = {});

    // The people at work have IDs above every guest serial, and bodies no guest wears (GuestMotion::Library): the
    // lifts' attendants, the ski schools' instructors by school and group, the patrol's crew by place, then the
    // rescuers by call.
    inline constexpr u64 kAttendantIds = 1ull << 62;
    inline constexpr u64 kInstructorIds = kAttendantIds | (1ull << 60);
    inline constexpr u64 kStaffSerial = kInstructorIds - kAttendantIds - 1; // of a lift, or a school's group, below those bits
    inline constexpr u64 kPatrolMember = kAttendantIds | (1ull << 61);
    inline constexpr u64 kRescuerMember = kPatrolMember | (1ull << 60);
    inline constexpr u64 kHelperMember = kRescuerMember | (1ull << 59); // | the serial of the guest on the sled
    // A patroller standing by at its node or skiing the run it sweeps, `index`
    // its place in the crew. False while it is on its way (the state holds no
    // route) and on a call, where MapRescuer draws it.
    [[nodiscard]] bool MapPatroller(const Patrol::Patroller& patroller, u32 index, const ProxyWorld& world, f64 now, f32 animation, Proxy& out);
    // Whoever comes to `casualty`, the resort's patroller or outside help: down
    // the run to where it lies (Proxy::Along, not the simulation's share of the run),
    // beside it while treating, then ahead of the sled. False before it is on that run.
    [[nodiscard]] bool MapRescuer(const Patrol::Task& task, const Guests::Guest& casualty, const ProxyWorld& world, f64 now, f32 animation, Proxy& out);

    // ── The ski schools' instructors (#1748) ────────────────────────────────

    // Beside the class: teaches (Clip::Instruct), then watches for a while. False once the school is gone.
    [[nodiscard]] bool MapInstructor(const SkiClass::Teaching& teaching, const ProxyWorld& world, f32 animation, Proxy& out);

    // ── Crowd members ───────────────────────────────────────────────────────

    // Per body: the model's clip index for each Clip (-1 when the model lacks
    // it) and the clip's length in seconds.
    struct BodyClips
    {
        std::array<i32, kClipCount> Index{};
        std::array<f32, kClipCount> Duration{};
    };

    // Puts somebody who stands on the ground itself onto it as `ground` has it there, `weight` of the
    // way (0 to 1): the runs and the snow round a station are known every few metres only, and skis
    // three centimetres under the snow are gone (LiftVisuals::StandOn). In the picture `ground` is the
    // ground as it is drawn (Construction::WithDrawnHeights).
    using GroundHeight = std::function<std::optional<f32>(glm::vec2)>;
    void FollowGround(const GroundHeight& ground, f32 weight, Proxy& proxy, const ValleyVisuals::World* valley = nullptr);
    // Where a point of the clip's own space is in the world on somebody drawn like that (not rolled).
    [[nodiscard]] glm::vec3 BodyPoint(const Proxy& proxy, const glm::vec3& local);

    // The crowd member for a proxy: transform, previous transform (`previous`, or
    // the transform itself for a guest that just appeared), clip and phase.
    [[nodiscard]] OloEngine::InstanceData ToMember(const Proxy& proxy, u64 stableId, const glm::vec3& rebasedOrigin,
                                                   const BodyClips& clips, const glm::mat4* previous);

    // Every guest's member, per body, sorted by StableID (the guest's serial; the
    // lifts' attendants follow, numbered from kAttendantIds).
    // `previous` holds last frame's members per body (same order) for motion
    // vectors. Returns the number of guests drawn. The ski patrol's members come last, and
    // after them whoever leads a sled on to the coach stop (kHelperMember).
    struct Frame
    {
        std::array<OloEngine::TArray<OloEngine::InstanceData>, kMaxBodies> Members;
        // What some of them ride in or lie on.
        OloEngine::TArray<ValleyVisuals::Coach> Coaches;
        OloEngine::TArray<ValleyVisuals::Sled> Sleds;
        // At the watch speed: who has stepped aside for others (#2377) and how far, metres along world X and Z, by StableID.
        struct Sidestep
        {
            u64 Id = 0;
            glm::vec2 By{ 0.0f };
        };
        std::vector<Sidestep> Aside;
        [[nodiscard]] glm::vec2 AsideOf(u64 id) const;
        f64 At = 0.0; // the instant shown
        // Scratch of that, kept for its memory.
        struct Walker
        {
            u64 Id = 0;
            u32 Body = 0;
            i32 Index = 0;
            f32 Yields = 0.0f; // 0: only back to where it belongs
            f32 Room = 0.75f;  // metres to whom it passes
            f32 Yaw = 0.0f;
            glm::vec3 Ground{ 0.0f, 1.0f, 0.0f };
        };
        struct Neighbour
        {
            u64 Cell = 0;
            u64 Id = 0;
            glm::vec3 At{ 0.0f };
            glm::vec2 Ahead{ 0.0f }; // where it looks
        };
        // Where each member stands, so that looking for those near a walker reads no matrices.
        struct Spot
        {
            glm::vec2 At{ 0.0f }; // world X and Z
            u32 Body = 0;
            i32 Index = 0;
        };
        std::vector<Walker> Walkers;
        std::vector<Spot> Spots;
        std::vector<u64> Cells;
        std::vector<u64> CellMarks; // a bit for each of Cells by its hash: no bit, not one of them
        std::vector<Neighbour> Around;
    };
    // `reach` is how far anybody may be from where `previous` had them, metres;
    // negative: anywhere. 0: whoever was there stays exactly as they were.
    u32 BuildMembers(const OloEngine::Scene& scene, const ProxyWorld& world, f64 now, f32 animation,
                     const std::array<BodyClips, kMaxBodies>& clips, const Frame& previous, Frame& out, f32 reach = -1.0f);

    // Runs the whole presentation for one frame: refreshes the world, builds the
    // members and writes them to the crowd owners, creating the owners on first
    // use. `realSeconds` is the real time since the last call; negative measures
    // it on the wall clock (the frame hook, which skipped frames do not reach). `loadModels` false leaves the owners without a model (headless tests:
    // the members are still built and written). Never writes simulation state.
    // Use the identical bodies, clip lookup and LOD thresholds in the stress scene.
    void CreateRenderOwners(OloEngine::Scene& scene, std::array<OloEngine::UUID, kMaxBodies>& owners,
                            std::array<BodyClips, kMaxBodies>& clips);
    void Present(OloEngine::Scene& scene, f32 realSeconds, bool loadModels);

    // How often the current crowd was looked ahead for (0 at the numbered speeds).
    [[nodiscard]] u32 LookAheadRuns(const OloEngine::Scene& scene);

    // The sample the current crowd members were built from, until the next Present.
    [[nodiscard]] const LiftVisuals::World* LiftFrame(const OloEngine::Scene& scene);
    // The valley road, the coach stop and the village, likewise.
    [[nodiscard]] const ValleyVisuals::World* ValleyFrame(const OloEngine::Scene& scene);
    // The built pistes' marks as the last Present left them (#2206).
    [[nodiscard]] const PisteMarks::World* MarkFrame(const OloEngine::Scene& scene);
    // The coaches as the last Present drew them.
    // Where a ski school's classes practise; nothing where nothing is drawn, or before its trees are known.
    [[nodiscard]] const SkiClass::Meadow* MeadowOf(const OloEngine::Scene& scene, u64 school);
    // Where they would if `school` were built there (its Center, Size): found by the very search the lessons use.
    [[nodiscard]] std::optional<SkiClass::Meadow> MeadowFor(const OloEngine::Scene& scene, const SkiSchool::School& school, f32 heading);
    [[nodiscard]] std::span<const ValleyVisuals::Coach> CoachFrame(const OloEngine::Scene& scene);
    // The signs on the slopes as the last Present left them (#2186).
    [[nodiscard]] const Signs::World* SignFrame(const OloEngine::Scene& scene);

    // The crowd members the owners hold now, per body (0 before the first Present).
    [[nodiscard]] std::array<std::span<const OloEngine::InstanceData>, kMaxBodies> Members(const OloEngine::Scene& scene);

    // The record a guest is drawn from now, or null: the simulation's, or at the watch speed the one
    // foreseen for the instant shown, which is ahead of it. Valid until the next Present or step.
    [[nodiscard]] const Guests::Guest* GuestShown(const OloEngine::Scene& scene, u64 id);

    // Once per displayed frame (GameModuleRegistry::SetFramePresentation).
    void PresentFrame(OloEngine::Scene& scene, f32 frameSeconds);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::GuestCrowd
