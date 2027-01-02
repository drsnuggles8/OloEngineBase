#pragma once

// The way into the start valley and out of it, as it is seen (issue #2209): the
// road, the coach stop, the village, the coaches on their way and everybody who
// walks, waits, gets in or out, or is brought down on a sled. Presentation only
// (G-17): the simulation says when and where to (KestrelArrival.h, Guests::Errand),
// and everything here is a function of that and of the instant.
//
// Nobody appears or disappears in the open. A coach comes out of a gallery whose far
// end is closed, 5 km down the valley, and goes back into it; people step out of a
// coach's door or out of a house, and leave through one.
//
// The gallery and the stop are plain stand-ins until their models are in the
// game (#2147). The coach's parts are the model's: a body, and the load on its roof,
// which is there while its passengers still have their skis up there.

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/LookAhead.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture.h"

#include <unordered_map>
#include <limits>
#include <array>
#include <glm/glm.hpp>

#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::ValleyVisuals
{
    // A line over the ground, absolute metres, with its cumulative length.
    struct Track
    {
        OloEngine::TArray<glm::vec3> Points;
        OloEngine::TArray<f32> Along;

        void Add(const glm::vec3& point);
        [[nodiscard]] f32 Length() const
        {
            return Along.IsEmpty() ? 0.0f : Along.Last();
        }
        struct Place
        {
            glm::vec3 Position{ 0.0f };
            glm::vec3 Forward{ 0.0f, 0.0f, 1.0f };
        };
        [[nodiscard]] Place At(f32 distance) const;
    };

    // Where somebody stands and looks.
    struct Spot
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
    };

    struct Coach
    {
        u64 Run = 0;
        u64 Leaves = 0;
        u32 Index = 0; // in its convoy, 0 in front
        Spot At;
        f32 Pitch = 0.0f;
        f32 Load = 0.0f;     // of the skis, on its roof: 1 all of them
        u32 Of = 1;          // as many coaches has its run
        bool Hidden = false; // all of it inside the gallery
        f32 Along = 0.0f;    // how far it has driven, for its wheels
        f32 Door = 0.0f;     // 1 is open
        // HoldCoachesForPeople:
        bool Late = false;    // behind the timetable
        bool Came = false;    // it has been at the stop
        bool Inbound = false; // not at the stop yet, though by the timetable it has been
        f64 Delay = 0.0;      // seconds after its time it came there
    };

    struct Sled
    {
        u64 Guest = 0;
        Spot At;                          // on the snow
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f }; // the snow's
        bool OnRun = false;               // still on the run it fell on, with the ski patrol
    };

    // The entity that draws one material of a part of every coach, or of every sled.
    struct Mover
    {
        u64 Owner = 0;
        u32 Part = 0;
        u32 Share = 0; // of the load on the roof
    };

    struct World
    {
        // Null outside the start valley: then there is nothing to show.
        const Arrival::Valley* Valley = nullptr;
        u64 GroundKey = ~0ull;  // of the ground the road and the village are laid on: GroundRead
        u64 GroundSeen = ~0ull; // of all the mountain's, when that was last looked at
        // The squares of the mountain, kGroundSquare metres wide, whose height was read for them.
        static constexpr i32 kGroundSquares = 625;
        static constexpr f32 kGroundSquare = 16.0f;
        OloEngine::TArray<u8> GroundRead;
        u32 TimesLaid = 0; // how often the road was laid

        Track Road;                     // its middle, from the valley's lower edge upwards
        f32 StopAlong = 0;              // where the coaches' part of it ends
        OloEngine::TArray<bool> Banked; // by point of Road: whether snow banks are drawn along the stretch that ends there
        glm::vec2 RoadMin{ 0.0f };      // XZ bounds of Road + Circle + Yard for fast rejection
        glm::vec2 RoadMax{ 0.0f };
        // Those bounds in squares: which stretches of Road reach into each. Everybody is asked for every frame.
        struct RoadCell
        {
            i32 First = 0, Last = 0; // Road.Points [First, Last): the ends of those stretches
            bool Reached = false;    // by one of them, the circle or the yard
        };
        OloEngine::TArray<RoadCell> RoadCells;
        i32 RoadColumns = 0;
        Track Drive;      // a coach's way: in on the right, round the circle, out on the right
        f32 StandsAt = 0; // along Drive, at the stop
        glm::vec3 Circle{ 0.0f };
        Spot Platform;                   // the middle of the people waiting, looking at the coach
        glm::vec2 PlatformGrade{ 0.0f }; // its ground's rise per metre along world X and Z
        // The door of each house of the village (Arrival::Places::kHouses), by its model.
        struct Entrance
        {
            glm::vec3 Threshold{ 0.0f }; // on its sill, in the wall
            glm::vec3 Out{ 0.0f };       // away from the house, level
            f32 Steps = 0.0f;            // metres from the wall to the foot of its steps
        };
        OloEngine::TArray<Entrance> Doors;
        // A place to stand there: alone, or with one or two others who turn to each other (the same Group).
        struct Standing
        {
            glm::vec3 At{ 0.0f };
            f32 Yaw = 0.0f;
            i32 Group = 0;
            bool Free = true; // no building there, nor between there and the middle of the stop
        };
        OloEngine::TArray<Standing> Spots; // where people can stand there; the first WideSpots with room for skis
        i32 WideSpots = 0;
        u64 SpotsKey = ~0ull;        // the construction revision whose buildings they are clear of (Standing::Free)
        std::map<u64, i32> StandsOn; // who has which of them (GiveSpots)
        std::vector<u64> Here;       // its scratch
        // Whether snow lies there, as the simulation has it: at the stop, in the village and along the road. What stands
        // there is built with snow or without.
        struct Cover
        {
            glm::vec2 At{ 0.0f };
            bool Known = false;
            bool Snow = true;
        };
        std::vector<Cover> Covers;
        bool Built = false; // what stands there, on the ground as it is now

        // A lift's valley station, for whoever walks there or away (GuestCrowd::Refresh).
        struct Station
        {
            glm::vec2 At{ 0.0f };
            glm::vec2 Stop{ 0.0f };                       // where their ways end, in sight of everybody's own place
            OloEngine::TArray<LiftBoarding::Area> Solids; // what they go round
        };
        std::vector<Station> Stations;

        // The ways guests are on, by the places they join (Arrival::Pack).
        std::map<std::pair<u64, u64>, Track> Ways;
        std::map<u64, f32> Points; // the ground's height at those places
        u64 WaysKey = ~0ull;

        // The ground before a ticket office's two windows, in metres from its middle. Buildings look along +Z, turned by Heading.
        struct Office
        {
            static constexpr i32 kAcross = 9, kDeep = 9; // samples, two metres apart
            glm::vec2 Middle{ 0.0f };
            f32 Heading = 0.0f;
            f32 Boards = 0.0f; // the duckboards at the windows
            std::array<f32, static_cast<sizet>(kAcross* kDeep)> Ground{};
            std::array<std::vector<std::pair<f64, u64>>, 2> Lines; // per window: from when it is whose turn, in order
            // FitOffices: the places beside the lines that are not free, and how far apart people stand in the lines.
            static constexpr i32 kBeside = 60;
            std::array<std::array<bool, static_cast<sizet>(kBeside)>, 2> Taken{};
            f32 Spacing = 1.0f;
        };
        std::map<u64, Office> Offices; // by the place where the simulation has people pay
        u64 OfficesKey = ~0ull;
        // What somebody does there while the simulation has it pay for a minute (GiveSpots).
        struct Turn
        {
            u64 Place = 0;
            f64 Arrives = 0.0;
            i32 Window = -1; // none: a friend buys for it
            f64 From = 0.0;  // steps up to the window
            f64 To = 0.0;    // and away from it
            i32 Beside = 0;  // where it waits for the others, on the side of its window
            bool Seen = false;
        };
        std::unordered_map<u64, Turn> Turns;       // by guest
        std::vector<std::pair<f64, u64>> Arriving; // GiveSpots' scratch

        // What stands there is built in parts: the road in kRoadParts and its round places, the gallery with the stop, the
        // village, and what drives, which no ground changes.
        static constexpr u32 kRoadParts = 4, kPlacesPart = kRoadParts, kStopPart = kRoadParts + 1, kVillagePart = kRoadParts + 2, kMoversPart = kRoadParts + 3;
        std::array<OloEngine::TArray<u64>, kMoversPart + 1> Owners;
        u32 Part = 0;                               // the one that is built next, while not Built
        OloEngine::Ref<OloEngine::Texture2D> Unlit; // one black pixel, for where no light gets to
        OloEngine::TArray<Mover> Movers;            // coaches and sleds, written every frame

        // HoldCoachesForPeople (the picture only, never saved or digested): the coaches as they were drawn last, and when.
        mutable OloEngine::TArray<Coach> CoachesWere;
        mutable f64 CoachAt = -1.0;
        // Who came by a coach that was late: its run, and how long after its stop they get out.
        mutable std::unordered_map<u64, std::pair<u64, f64>> Aboard;
        mutable OloEngine::TArray<glm::vec3> OnRoad; // who was by the road then, kept for its memory
    };

    // The coaches on the map at `now`, whether anybody sits in them or not.
    void PlaceCoaches(const World& world, const KestrelGuestsComponent* guests, const CalendarConfig& config, f64 now,
                      OloEngine::TArray<Coach>& out, std::span<const Guests::CoachRun> ahead = {});

    // Whether any of them drives, or was still driving when last drawn: only then does it matter who is on the road.
    [[nodiscard]] bool CoachesMove(const World& world, std::span<const Coach> coaches);

    // Last-safety check: holds moving coaches before any person standing on the road so a coach
    // never drives through anybody. `people` are absolute XZ positions of drawn people on the snow.
    // A coach that was held drives on from there, never back, and its passengers stay in it until it is at the stop.
    void HoldCoachesForPeople(const World& world, f64 now, std::span<const glm::vec3> people, OloEngine::TArray<Coach>& coaches);

    // Metres the drawn road bed, turning circle, yard and snow banks rise above the raw terrain
    // height `rawHeight` at `point` (0 far from the road). Fast-skips outside the road's bounds.
    [[nodiscard]] f32 SurfaceRise(const World& world, glm::vec2 point, f32 rawHeight);

    // Appends where nobody waits, rests or has a lesson: the road with its banks, the turning circle and the yard as
    // `valley` has laid them (null: by the line they follow), every building and village house, and every piste but its
    // last metres at a station. Those go to `aprons`: people come together there, but no queue needs to lie across them.
    void CollectKeepOuts(const OloEngine::Scene& scene, const World& valley, OloEngine::TArray<LiftBoarding::KeepOut>& out,
                         OloEngine::TArray<LiftBoarding::KeepOut>* aprons = nullptr);
    // Every building that stands, and every house of the village, as its box on the ground.
    void CollectBuildings(const OloEngine::Scene& scene, const World& valley, OloEngine::TArray<LiftBoarding::Area>& out);
    // Where people wait by themselves, which a queue keeps off: before the ticket offices' windows and at the coach stop.
    void CollectForecourts(const World& valley, OloEngine::TArray<LiftBoarding::KeepOut>& out);
    // Finds the ticket offices again when something was built: before FitOffices and CollectForecourts.
    void ReadOffices(const OloEngine::Scene& scene, World& world);
    // Gives nobody at a ticket office a place on any of `keepOut`, and no two the same one while there are others.
    void FitOffices(World& world, std::span<const LiftBoarding::KeepOut> keepOut);

    // How somebody on the way in or out is drawn.
    enum class Look : u8
    {
        Stand,     // on skis
        Walk,      // the skis carried
        Carry,     // stands with them on the shoulder
        OnFoot,    // walks with nothing in the hands: the skis are on the coach
        TakeSkis,  // down from the coach; backwards up onto it
        PutOnSkis, // at the lift; backwards off
        Lie,       // on a sled
    };
    struct Figure
    {
        Spot At;
        Look Pose = Look::Stand;
        f32 Walked = 0.0f;                // metres on this way, for the step
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f }; // the ground's
        f32 Share = 0.0f;                 // of TakeSkis and PutOnSkis
        f32 Left = 0.0f;                  // metres to the end of this way
    };

    // What Person needs besides the record: from which second the picture may show it, the
    // coaches on the map at that instant, and the guest's own place by its station.
    struct Seen
    {
        f64 From = 0.0;
        bool AtOnce = false; // the watch speed: nothing is known late
        std::span<const Coach> Coaches;
        CalendarConfig Calendar;
        std::optional<Spot> Station;
    };
    // 1 on the snow beside the road, the circle and the yard, 0 on them: their driven snow lies over the ground.
    [[nodiscard]] f32 OffRoad(const World& world, const glm::vec3& at);

    // Empty for somebody inside a coach or a house. `guest` is on its way (Guests::Errand).
    [[nodiscard]] std::optional<Figure> Person(const World& world, const Guests::Guest& guest, f64 now, const Seen& seen);

    // Lays the road and the coaches' way on the ground when it changed. Reads only.
    void Refresh(const OloEngine::Scene& scene, World& world);
    // Lays the ways `guests` are on. Before Person.
    void LayWays(const OloEngine::Scene& scene, World& world, const KestrelGuestsComponent& guests);
    // Lays the way for a single guest record (e.g. from LookAhead). Before Person.
    void LayWay(const OloEngine::Scene& scene, World& world, const Guests::Guest& guest);
    // Gives everybody at the coach stop, or on the way to it, a place of their own. They keep it until they have left.
    // The same for who buys a ticket: a turn at a window, one after the other. Whoever comes there within a minute of `now` has one.
    void GiveSpots(World& world, const KestrelGuestsComponent* guests, std::span<const LookAhead::Act> ahead = {}, f64 now = std::numeric_limits<f64>::max());
    // Whether snow is shown where it lies `depth` metres deep, and was shown before: from 5 cm on, and until less than 2 cm.
    [[nodiscard]] bool ShowsSnow(f32 depth, bool known, bool before);
    // Puts road, gallery, stop and village into the scene when they are not there.
    // With `gradual` one part in each call where there is something already: what stands is replaced part by part.
    void Build(OloEngine::Scene& scene, World& world, bool gradual = false);
    // Writes the coaches and sleds of this frame.
    void Draw(OloEngine::Scene& scene, World& world, std::span<const Coach> coaches, std::span<const Sled> sleds);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::ValleyVisuals
