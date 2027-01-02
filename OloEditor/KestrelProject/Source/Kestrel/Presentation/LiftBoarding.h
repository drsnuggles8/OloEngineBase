#pragma once

// How people move at a lift's two stations (issue #2175): the queue behind the
// valley station, the way to the boarding mark, taking the carrier, letting go
// at the top and the way out. Presentation only (G-17). The simulation decides
// who boards which carrier and when; everything here is a function of that and
// of the instant, so a pause, any speed and a loaded save show the same picture.
//
// Positions are in a station's own frame, metres: +X towards the rope going up,
// +Y up from the station's ground, +Z up the line, the wheel's axle at the
// origin. The marks follow the station models (Assets/Models/Lifts/README.md).

#include "Kestrel/Lifts/KestrelLiftsComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <array>
#include <limits>
#include <optional>
#include <span>

namespace Kestrel::LiftBoarding
{
    enum class Kind : u8
    {
        RopeTow,
        TBar,
        Chair,
    };

    [[nodiscard]] Kind KindOf(const Lifts::Machine& machine);

    // A point on a way. Floor 1 stands on something built, At.y above the
    // station's ground; 0 on the snow, wherever that is.
    struct Waypoint
    {
        glm::vec3 At{ 0.0f };
        f32 Floor = 0.0f;
    };

    // Where somebody is and which way they face.
    struct Stance
    {
        glm::vec3 At{ 0.0f };
        f32 Floor = 0.0f;
        f32 Yaw = 0.0f;          // from the station's +Z towards its +X
        glm::vec2 Slope{ 0.0f }; // how the way itself climbs, along the station's x and z: a ramp's, on top of the snow's
    };

    // A polyline whose corners are rounded and whose ends are exact.
    struct Way
    {
        std::array<Waypoint, 16> Points{};
        std::array<f32, 16> Along{};
        u32 Count = 0;

        void Add(const Waypoint& point);
        [[nodiscard]] f32 Length() const
        {
            return Count ? Along[Count - 1] : 0.0f;
        }
        // `radius`: metres before and after a corner in which it is rounded.
        [[nodiscard]] Stance At(f32 distance, f32 radius = 0.6f) const;
    };

    // A 2D capsule (world XZ metres) that nobody waits, queues, rests or takes lessons on:
    // a road segment, a turning circle (A == B), a piste corridor segment, or a building margin.
    struct KeepOut
    {
        glm::vec2 A{ 0.0f };
        glm::vec2 B{ 0.0f };
        f32 HalfWidth = 0.0f;
        // Where it ends square instead of round: a piste is not there past its last cross-section.
        bool SquareA = false;
        bool SquareB = false;
        bool Road = false; // vehicles drive there, the land ends or another lift stands there: no queue goes over it, however little room there is

        [[nodiscard]] bool Contains(glm::vec2 point, f32 margin = 0.0f) const;
        [[nodiscard]] bool Crosses(glm::vec2 from, glm::vec2 to, f32 margin = 0.0f) const;
    };

    // Ground nobody waits on: a rectangle in a station's frame.
    struct Area
    {
        glm::vec2 Origin{ 0.0f }; // world XZ
        glm::vec2 Forward{ 0.0f, 1.0f };
        glm::vec4 Bounds{ 0.0f }; // x0, z0, x1, z1

        [[nodiscard]] bool Contains(glm::vec2 world) const;
        // Whether the straight line between two points leads through it; `room` metres wider on every side.
        [[nodiscard]] bool Crosses(glm::vec2 from, glm::vec2 to, f32 room = 0.0f) const;
    };

    // ── The valley station ──────────────────────────────────────────────────

    struct Valley
    {
        Kind Type = Kind::Chair;
        u32 Seats = 1;
        f32 RopeSpeed = 2.0f; // metres a second
        f32 HalfGauge = 1.0f;
        Way Queue;                 // the middle of the queue, from its head backwards
        Way Path;                  // from the queue's head to the place beside the mark
        glm::vec3 Mark{ 0.0f };    // where the carrier takes the rider (seat offset added)
        f32 MarkFloor = 0.0f;      // as Waypoint::Floor
        f32 CarrierForward = 0.0f; // a rider ahead of the grip, metres
        f32 TakeSeconds = 1.0f;    // from standing still to the rope's speed
        f32 HeadSpread = 0.0f;     // half the distance between two people at the head
        // Seconds before its carrier passes the wheel: beside the mark by then, off that place, and on the mark.
        f32 BesideBefore = 4.6f;
        f32 StepInFrom = 3.8f;
        f32 StepInTo = 1.4f;
        glm::vec3 Attendant{ 0.0f };
        f32 AttendantFloor = 0.0f;
        f32 AttendantYaw = 0.0f;
        glm::vec4 Footprint{ 0.0f }; // x0, z0, x1, z1 of what is built
        glm::vec4 Ramp{ 0.0f };      // the same of the snow heaped up for the way in, where it stands out of that; empty without one
        // FitQueue: how close people stand (1: as usual), and whether there was too little room for that.
        f32 Tightness = 1.0f;
        bool Cramped = false;
        u32 Head = 0;      // of a folded Queue: the point its first lane ends at. 0: it goes straight back
        bool Ends = false; // what lies past the end of Queue is not free
        // Whoever finds no place in it stands in a loose group nearby (WaitNearby) until there is one: x, z and heading
        // in the station's frame, one place after the other, kLooseGroup of them to a group.
        OloEngine::TArray<glm::vec3> Nearby;
        u32 Holds = 0; // the last place, counted from 0, that is still in the queue while there are some of those
        // Buildings nearby, in the station's frame (KeepHouses): nobody goes to the queue through them.
        std::array<Area, 6> Houses{};
        u32 HouseCount = 0;
        // Where on a folded Queue few stand, metres along it: from where to where, round each corner.
        std::array<glm::vec2, 16> Corners{};
        u32 CornerCount = 0;

        // Metres the rope runs while a rider gets up to its speed, halved.
        [[nodiscard]] f32 TakeReach() const
        {
            return 0.5f * RopeSpeed * TakeSeconds;
        }
        // Seconds after its carrier passed the wheel at which the rider is on it for good.
        [[nodiscard]] f32 TakenAfter() const
        {
            return (Mark.z + TakeReach() - CarrierForward) / RopeSpeed;
        }
    };

    [[nodiscard]] Valley PlanValley(const Lifts::Machine& machine, f32 halfGauge);

    // Metres of queue that are to fit off roads and pistes: some 250 people, more than ever wait before they leave.
    inline constexpr f32 kQueueRoom = 100.0f;
    // Where the ground straight behind the station is not free, folds `plan.Queue` into lanes beside what is in the
    // way: one joined line, square to the station, no lane nearer to another than people need. With too little
    // room for that people stand closer (Tightness) and Cramped is set; a queue that has no room even then goes on
    // over the piste, never over the road. Where there is another way it also keeps off `better`: the last metres of a
    // piste, where others ski in. No queue, however long, goes on past the ground that was found free (Valley::Ends).
    void FitQueue(Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut, std::span<const KeepOut> better = {}, f32 room = kQueueRoom);

    // Places for the people a laid queue has no room for: loose groups on free ground around its end, the nearest
    // first, off everything in `keepOut`, so that up to kMostInLine people find a place of their own. Lay every queue
    // before it: `keepOut` holds the others, and the groups of the lifts that had their turn.
    inline constexpr u32 kLooseGroup = 4;
    inline constexpr u32 kMostInLine = 800;
    void WaitNearby(Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut);
    // The first `most` of those places as ground that others keep off.
    void AddNearby(const Valley& plan, glm::vec2 origin, glm::vec2 forward, u32 most, OloEngine::TArray<KeepOut>& out);

    // What the answers of the two go by, as a number: where it is the same, so is what they lay. Of `plan` as it is before
    // the call, and of what there is near enough to be in the way.
    [[nodiscard]] u64 FitKey(const Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut, std::span<const KeepOut> better = {}, f32 room = kQueueRoom);
    [[nodiscard]] u64 WaitKey(const Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut);
    // Gives `plan` the queue that was laid for `laid`: all that FitQueue, WaitNearby and KeepHouses set.
    void TakeQueue(Valley& plan, const Valley& laid);

    // `area` as ground that nobody stands on, like a road.
    [[nodiscard]] KeepOut Solid(const Area& area);

    // The buildings round the station that the ways to its queue go round (Valley::Houses), the nearest first.
    void KeepHouses(Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const Area> buildings);

    // What the queue of a lift beside this one keeps off: what is built at the station, the line going up and the head of
    // its queue, or with `laid` all of the queue that FitQueue makes room for.
    void AddKeepOuts(const Valley& plan, glm::vec2 origin, glm::vec2 forward, bool laid, OloEngine::TArray<KeepOut>& out);

    // Metres behind the queue's head for the person with `ahead` others before
    // it (a fraction while it moves up).
    [[nodiscard]] f32 QueueDistance(const Valley& plan, f32 ahead);

    // The place of that person. `ordinal` is its number in the lift's day
    // (boarded today + its place in the queue): it never changes, so it keeps
    // its file; `look` in [0, 1)^2 is its own untidiness.
    [[nodiscard]] Stance QueuePlace(const Valley& plan, u64 ordinal, f32 ahead, glm::vec2 look);

    // Across the carrier's middle for the rider in `seat`.
    [[nodiscard]] f32 SeatAcross(Kind kind, u32 seats, u32 seat);

    // ── Who boards what, and when ───────────────────────────────────────────

    // One rider from the front of the queue whose turn is coming or has just
    // been. Seconds are the lift's own drive time.
    struct Departure
    {
        u64 Rider = 0;
        f64 First = 0.0; // the first carrier that offered it a seat
        f64 Pass = 0.0;  // the one it gets (a beginner misses seats, G-07)
        f64 Leave = 0.0; // when it leaves its place in the queue
        u32 Seat = 0;
        u32 Slot = 0; // the seat of First it was offered: the second of two sets off a moment later
    };

    // Somebody who will join the queue before the clock's coming ticks end (LookAhead).
    struct Joiner
    {
        u64 Id = 0;
        u64 Since = 0; // the second it joins: carriers after it have a seat for it
        Lifts::Skill Level = Lifts::Skill::Expert;
    };

    // Exactly what the machine will do with the queue it has now and with those
    // who are known to join it, in order from the queue's head, for everyone who
    // leaves its place within `horizon` seconds of `time` (Lifts' Dispatch over
    // the seconds from `now` on).
    [[nodiscard]] OloEngine::TArray<Departure> Forecast(const Lifts::Lift& lift, const Lifts::Machine& machine, const Valley& plan, bool disruption,
                                                        u64 now, f64 time, f64 horizon, std::span<const Joiner> joining = {});
    // Who is `index`-th in line at the lift: from its queue, then from those who will join it.
    [[nodiscard]] Lifts::Rider InLine(const Lifts::Lift& lift, std::span<const Joiner> joining, u32 index);

    // How long before its first carrier a rider leaves the queue.
    [[nodiscard]] f32 LeadSeconds(const Valley& plan, u32 slot);

    // A forecast forgets a rider at the first tick after it boarded, and with it the move of
    // the row it caused. What people do in the queue is worked out from the forecast, so
    // everybody has to leave the queue at least this long before their carrier: by then the
    // row stood still when anything began that is still going on.
    [[nodiscard]] f32 ForgottenAfterSeconds();

    // How many are still ahead of the queue's `index`-th person at `time`: whole
    // while it stands, a fraction while the row moves up, which it does as a wave.
    [[nodiscard]] f32 Ahead(std::span<const Departure> departures, u32 index, f64 time);
    // Until when that person stays where it is at `from`: until the row moves under it or
    // it sets off. Not after `from` if one of the two is happening then.
    [[nodiscard]] f64 StandsUntil(std::span<const Departure> departures, u32 index, f64 from);

    // ── Poses ───────────────────────────────────────────────────────────────

    // Phases of the skier's lift clips (Assets/Models/Skier/README.md).
    enum class Pose : u8
    {
        Stand,    // Queue, running freely
        Shuffle,  // Share: a phase of the clip
        Wait,     // likewise
        BoardBar, // 0 standing, 0.5 ready for the carrier, 1 on it
        BoardChair,
        WaitCold, // Share: a phase of the clip
        WaitTalk,
        SideStep,  // Share: a phase of the clip, one step to the left; backwards to the right
        GetOffBar, // 0 on the carrier, 1 sliding with bent knees
        GetOffChair,
        Slide,  // 0 where it was let go, 1 where it begins to stand up
        Settle, // 0 sliding, 1 standing
    };

    struct Moment
    {
        Stance Place;
        Pose Look = Pose::Stand;
        f32 Share = 0.0f;
        f32 Carried = 0.0f; // 0 on its own skis, 1 where the carrier puts it
        f64 Into = 0.0;     // seconds since it began to look round, stamp or talk; 0 if it does not
        f32 Way = 0.0f;     // the phase of AtEase it stands in where Look is Stand; 0 is Queue
    };

    // What is known about the row around somebody in the queue.
    struct Row
    {
        bool Foreseen = false; // `departures` is the forecast, also where it is empty because nobody leaves soon
        // Since when the person and the one it talks to (LaterOfTwo) both stand in the queue.
        f64 Together = std::numeric_limits<f64>::infinity();
    };

    // The person at `index` in the queue at `time`, from its place there until
    // its carrier passes the wheel. Without a forecast (a lift far from the camera)
    // it stands in its place.
    [[nodiscard]] Moment Waiting(const Valley& plan, std::span<const Departure> departures, u32 index, u64 ordinal, u64 rider, f64 time,
                                 const Row& row = {});

    // Of the two who talk to each other in a row of the queue, the one who came later:
    // `ordinal` itself or the next one. Nothing for the two in the outer files.
    [[nodiscard]] std::optional<u64> LaterOfTwo(u64 ordinal);

    // How somebody who stands about alone passes the time, by their own clock: on one leg,
    // leaning on the poles, stamping, beating the gloves, mostly in a way of their own.
    // Sets Look, Share and Into; in between only Way, a stance of its own. Only what begins at or
    // after `from` and is over by `until`: who comes or goes then does it standing.
    void PassTheTime(u64 person, f64 seconds, Moment& out, f64 from = -std::numeric_limits<f64>::infinity(),
                     f64 until = std::numeric_limits<f64>::infinity());

    // A rider whose carrier passed the wheel `since` seconds ago and would put
    // it at `carried` metres along the line. Past TakenAfter Carried is 1.
    [[nodiscard]] Moment Taking(const Valley& plan, u32 seat, f64 since, f32 carried);

    // What whoever works at the valley station is at, and the phase of the clip for it.
    struct Duty
    {
        enum class Work : u8
        {
            Waits,    // Attendant: stands about, in one of kDutyScenes after another
            Helps,    // AttendantHelp: a chair or a tow's handle
            HandsBar, // AttendantBar: a T-bar
        };
        Work What = Work::Waits;
        f32 Share = 0.0f;
    };
    inline constexpr u32 kDutyScenes = 4;

    // `since` and `until` are the seconds from the last and to the next carrier passing the wheel
    // that somebody boards, `round` numbers the last one (which scene comes first after it), and
    // `time` is the drive's own, to go by when nobody comes. Every scene begins and ends in the pose
    // the help begins and ends in, and the last one before a carrier lasts until it comes: nobody
    // stands frozen for longer than the 2.5 s no scene fits in. A carrier has to be known 8 s before its help begins.
    [[nodiscard]] Duty AttendantDuty(const Valley& plan, f64 since, f64 until, f64 time, u64 round = 0);

    // How far a T-bar is drawn down at `along` metres past the lower wheel.
    [[nodiscard]] f32 BarDrawn(f32 along);

    // Where the hand of whoever hands out a T-bar has the bar's end at a phase of AttendantBar, in
    // that person's own frame (bar_end in skier_motion.py), and how firmly: 1 while it holds it.
    struct BarHold
    {
        glm::vec3 End{ 0.0f };
        f32 Weight = 0.0f;
    };
    [[nodiscard]] BarHold BarInHand(f32 share);
    // From the bar's middle to where that hand has it.
    inline constexpr f32 kBarEndAcross = 0.52f;

    // ── The top station ─────────────────────────────────────────────────────

    struct Summit
    {
        Kind Type = Kind::Chair;
        f32 RopeSpeed = 2.0f;
        f32 HalfGauge = 1.0f;
        f32 Release = 0.0f; // where riders let go, metres from the wheel along the line
        // Where the notice stands that tells them to (the model's; a chairlift has none). Release is so far before it
        // that the hand is open by then: letting go takes kGetOffSeconds, the hand kHandOpenSeconds of them.
        std::optional<f32> Notice;
        Way Path; // from there to clear of the station
        glm::vec3 Clear{ 0.0f };
        glm::vec4 Footprint{ 0.0f };

        f32 Straight = 0.0f; // metres of it that go straight on, at the rope's speed

        [[nodiscard]] f32 ExitSeconds() const
        {
            return (Straight + 2.0f * (Path.Length() - Straight)) / RopeSpeed;
        }
    };

    [[nodiscard]] Summit PlanSummit(const Lifts::Machine& machine, f32 halfGauge);

    // `since` seconds after letting go: straight on while getting up, then out to the side
    // and to a stop at the end of the way, two riders side by side.
    [[nodiscard]] Moment Leaving(const Summit& plan, u32 seats, u32 seat, f64 since);
    // Where that ends: two who rode together stand beside each other there too.
    [[nodiscard]] Stance ClearPlace(const Summit& plan, u32 seats, u32 seat);

    // Seconds from the handover to the guest's own place beside the station.
    inline constexpr f32 kSettleSeconds = 6.0f;
    // Seconds it takes to get up from the carrier, and to stand up straight at the end.
    inline constexpr f32 kGetOffSeconds = 0.5f;
    // The hand that held on is off the rope or bar this long after letting go began. get_off in skier_motion.py
    // opens the arms after the body, by ease((u - .25) / .75) of kGetOffSeconds: the hand leaves at 0.125 s and
    // the arm is near half way back by now.
    inline constexpr f32 kHandOpenSeconds = 0.3f;
    inline constexpr f32 kSettleUpSeconds = 1.2f;

    // ── Beside a station ────────────────────────────────────────────────────

    // At the top of a lift: what is built there and the line coming up, for the queue of a lift that begins beside it.
    void AddKeepOuts(const Summit& plan, glm::vec2 origin, glm::vec2 forward, OloEngine::TArray<KeepOut>& out);

    // The queue, the tracks and the buildings of a lift, for people who wait by it.
    void AddAreas(const Valley& plan, glm::vec2 origin, glm::vec2 forward, OloEngine::TArray<Area>& areas);
    void AddAreas(const Summit& plan, glm::vec2 origin, glm::vec2 forward, OloEngine::TArray<Area>& areas);

    // What nobody on foot goes through at a valley station (#2377): what is built, its ramp, the line going up and the
    // first kQueueSolid metres of its queue, whoever stands there now.
    inline constexpr f32 kQueueSolid = 45.0f;
    void AddSolids(const Valley& plan, glm::vec2 origin, glm::vec2 forward, OloEngine::TArray<Area>& areas);

    // The shortest way from one place to another round all of them, appended to `way` without its two ends. An area
    // that holds one of the ends does not count. False when there is none: then nothing is appended.
    bool RoundAreas(std::span<const Area> areas, glm::vec2 from, glm::vec2 to, OloEngine::TArray<glm::vec2>& way);

    // Where people who come from `towards` (a direction in the world) stop beside a station: as near to `node` as is
    // clear of `areas` and `keepOut`, with nothing between there and where they come from. `look` in [0, 1)^2 spreads them.
    [[nodiscard]] glm::vec2 StopBefore(std::span<const Area> areas, glm::vec2 node, glm::vec2 towards, glm::vec2 look,
                                       std::span<const KeepOut> keepOut = {});

    // The way over the snow from a place by a valley station to one in its queue (x, z in the
    // station's frame), round what is built there and its snow ramp: behind it, where the queue is, rather than
    // in front, under the ropes. A queue's head can lie beside the wheel, within the station:
    // there the way goes along the queue. The people who stand before that place in the queue are gone round too (#2377).
    [[nodiscard]] Way WayToQueue(const Valley& plan, glm::vec2 from, glm::vec2 to);

    // A guest's own place by a node: the same whenever it is asked for, and
    // clear of `areas`. Yaw is a world heading. Nothing lies between it and any of the points in `from`, which people come from.
    struct Place
    {
        glm::vec2 Offset{ 0.0f };
        f32 Yaw = 0.0f;
    };
    // No further from the node than this.
    inline constexpr f32 kBesideMetres = 13.0f;
    [[nodiscard]] Place PlaceBeside(u64 guest, glm::vec2 node, std::span<const Area> areas, std::span<const glm::vec2> from = {},
                                    std::span<const KeepOut> keepOut = {});

    // ── Small helpers the mapping shares ────────────────────────────────────

    [[nodiscard]] f32 Ease(f32 x);

    // Ease for whoever walks: 0 to 1 at one pace, but for a fifth of the time at either end.
    // At its fastest kSteadyPeak times the average.
    inline constexpr f32 kSteadyPeak = 1.25f;
    [[nodiscard]] f32 Steadily(f32 x);

    // AtEase has this many ways to stand, one after the other, each from Queue and back to it: up to
    // kWayIn of its part into it, from there to the middle a small movement (WAY_IN in skier_motion.py).
    // The last one, a hand over the eyes, is a gesture: rare, and over in a few seconds.
    inline constexpr u32 kWays = 6;
    inline constexpr f32 kWayIn = 0.34f;
    // Seconds from Queue into a way to stand, or out of it.
    inline constexpr f32 kIntoWay = 0.9f;
    // The phase of AtEase `share` of the way from Queue to where it stands at `way`.
    [[nodiscard]] f32 WayTo(f32 way, f32 share);

    // Metres a Shuffle cycle covers, two steps (SHUFFLE_LENGTH in skier_motion.py).
    inline constexpr f32 kStride = 1.8f;

    // Metres a SideStep cycle covers, one step of both skis (SIDE_LENGTH there).
    inline constexpr f32 kSideStride = 0.55f;

    // How far somebody leans, in radians, whose skis lie on snow that rises `rise` metres a metre
    // ahead: with it all the way on the move, hardly when standing about (`upright` 0 to 1). The
    // skis lie on the snow either way (GuestCrowd::ToMember).
    [[nodiscard]] f32 LeanOf(f32 rise, f32 upright);

    // How upright somebody on a surface lift is, `up` metres past where the carrier took them and
    // with `left` to go: like everybody at a station at both ends.
    [[nodiscard]] f32 UprightOnTow(f32 up, f32 left);
    [[nodiscard]] f32 MixAngle(f32 from, f32 to, f32 weight);
    // A value in [0, 1) from an ID and a salt; the same on every machine.
    [[nodiscard]] f32 Unit(u64 id, u64 salt);
} // namespace Kestrel::LiftBoarding
