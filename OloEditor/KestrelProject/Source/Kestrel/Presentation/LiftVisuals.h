#pragma once

#include "Kestrel/Lifts/KestrelLiftLine.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    class MeshSource;
    struct Vertex;
} // namespace OloEngine

namespace Kestrel::LiftVisuals
{
    // A T-bar's carrier is modelled wound in, and the game pays out its cable. Metres below the
    // rope: the drum hangs above kDrumEnd, the T starts at kShankTop, and only the cable between
    // them stretches (DRUM_END, SHANK_TOP and BAR in kestrel_lift_kit.py).
    inline constexpr f32 kDrumEnd = 1.54f;
    inline constexpr f32 kShankTop = 1.62f;
    inline constexpr f32 kBarDrop = 2.97f;
    // A rope tow's handle, the same way: its strap stretches between these two, down to the hand.
    inline constexpr f32 kStrapTop = 0.16f;
    inline constexpr f32 kStrapEnd = 0.33f;
    inline constexpr f32 kHandleDrop = 0.42f;

    // Metres between the rope going up and the one coming back, in the machine's model.
    [[nodiscard]] f32 GaugeOf(const Lifts::Machine& machine);

    // A chair hangs by its weight, turned about the grip with its seat to the front: radians,
    // empty (13 degrees, the models' surfaces weighed) and with somebody in it (6).
    inline constexpr f32 kHangsEmpty = 0.2269f;
    inline constexpr f32 kHangsLoaded = 0.1047f;

    // How far ahead of its own time a queue's departures are worked out.
    inline constexpr f64 kForecastSeconds = 5.0;

    // The camera sees how people move at a station, or in its queue, from here.
    inline constexpr f32 kNearMetres = 400.0f;
    // A queue is judged from this much further: it is wide, and moves up by some metres in a tick.
    inline constexpr f32 kNearSlack = 20.0f;

    // A seat is asked for until its rider has set off from the top station.
    inline constexpr u64 kSeatKnownSeconds = 300;

    // One sample per displayed world frame. All positions here are absolute,
    // including the attachment shared by the carrier and its occupants.
    struct RiderPose
    {
        glm::mat4 Transform{ 1.0f };
        u64 Lift = 0;
        i32 Grip = -1; // unloading
        bool Seated = false;
        // What the rider's own movement at the stations is worked out from (LiftBoarding).
        u32 Seat = 0;
        f64 Since = 0.0;    // drive seconds since its carrier passed the lower wheel
        f64 Delivery = 0.0; // when the lift hands it back
        f32 FromTop = 0.0f; // where the carrier puts it along the line, metres past the upper wheel's axle
        // Towed up a slope: from Transform to the skis, and the snow's normal under them.
        glm::vec3 Ahead{ 0.0f };
        glm::vec3 Snow{ 0.0f, 1.0f, 0.0f };
        f32 Upright = 0.0f; // LiftBoarding::UprightOnTow
    };

    // Whether a lift asks for the player's eye, the most pressing last. A lift that needs nothing
    // shows no symbol; its name, queue and state are in its panel and under the pointer.
    enum class Attention : u8
    {
        None,
        Closed, // by the player, for the day, the weather or safety
        Wind,   // the wind stopped it, and it starts again by itself
        Queue,  // the wait is past what guests accept
        Fault   // it cannot run until something is put right
    };

    // How a pair of skis lies on uneven ground: its height at the boots and its rise a metre ahead.
    struct Footing
    {
        f32 Height = 0.0f;
        f32 Rise = 0.0f;
    };
    // `ground` is the height so many metres ahead of the boots, asked for up to kHalfSki either way. A ski
    // is stiff and somebody crosses an edge of the ground over its length, not at once: the rise is that
    // from tail to tip, or `rise` where that is settled. The skis lie on the highest that is under them.
    // Where that would lift the boots by more than kBootsOver, as at the foot of a station's bank, a
    // metre high at 45 degrees, they go up by a little more than half of it and the ends into the snow by the rest.
    inline constexpr f32 kHalfSki = 0.9f;
    inline constexpr f32 kBootsOver = 0.12f;
    inline constexpr f32 kBootsMost = 0.29f;
    [[nodiscard]] Footing StandOn(const std::function<f32(f32)>& ground, std::optional<f32> rise = std::nullopt);
    // The rise to the side over three metres, `ground` being the height so many metres to that side.
    [[nodiscard]] f32 RiseAcross(const std::function<f32(f32)>& ground);

    // The ground around a station in the station's own frame, one height every Step metres.
    struct GroundGrid
    {
        glm::vec2 First{ 0.0f };
        f32 Step = 2.0f;
        f32 Aside = 0.0f; // metres from column to column, 0: Step
        i32 Across = 0;
        i32 Down = 0;
        static constexpr i32 kFine = 4;
        i32 Coarse = -1; // rows from the first on that are Step apart; the later ones are a kFine-th of it. -1: all are
        OloEngine::TArray<f32> Heights;

        [[nodiscard]] f32 ColumnX(i32 column) const;
        [[nodiscard]] f32 RowZ(i32 row) const;
        // Outside it, the height at its edge.
        [[nodiscard]] f32 At(glm::vec2 local) const;
        // What it rises a metre along x and z there, over a ski's length.
        // `local`, or the nearest place that is on the grid.
        [[nodiscard]] glm::vec2 Within(glm::vec2 local) const;
        [[nodiscard]] glm::vec2 RiseAt(glm::vec2 local) const;
    };

    // One end of a built line.
    struct Station
    {
        glm::vec3 Origin{ 0.0f }; // absolute, the ground under the wheel
        GroundGrid Ground;
        // The model's turning wheel: its instance in each batch.
        struct WheelPart
        {
            u64 Owner = 0;
            i32 Slot = 0;
        };
        OloEngine::TArray<WheelPart> Wheel;

        // Where a stance in its frame is in the world.
        [[nodiscard]] glm::vec3 PointAt(const LiftBoarding::Stance& stance, f32 yaw) const;
        // The normal of what is under that stance: the snow, or a level deck.
        [[nodiscard]] glm::vec3 NormalAt(const LiftBoarding::Stance& stance, f32 yaw) const;
    };

    // Somebody at work on the lift, drawn with the guests.
    struct Attendant
    {
        u64 Lift = 0;
        glm::vec3 Position{ 0.0f }; // absolute
        f32 Yaw = 0.0f;
        LiftBoarding::Duty Doing;
        glm::vec3 Snow{ 0.0f, 1.0f, 0.0f };
    };

    struct Line
    {
        struct Boarding
        {
            f64 Pass;
            u64 Delivery;
            u32 Seat;
        };

        OloEngine::RopePath Rope;
        LiftLine::Layout Layout;
        // What the drawn rope hangs from: Layout with the first and last support at
        // their station's guide wheels, up to which the rope runs level from the wheel.
        LiftLine::Layout Hung;
        Lifts::Machine Drive;   // the type's
        Lifts::Machine Machine; // at the lift's speed now (Lifts::AtSpeed)
        u32 SpeedPercent = 100;
        Lifts::Status Status;
        u64 Fingerprint = 0;
        u64 Lift = 0;
        // Drawn this frame: seats fill between ticks (Board).
        u32 Queue = 0;
        u32 Occupied = 0;
        // Of the last tick, as in the lift's Kestrel.Lifts row; 0 unless the lift serves its queue.
        u32 WaitSeconds = 0;
        f32 Gauge = 0.0f;
        f32 SwingLimit = 0.0f;
        bool Tow = false;
        f64 Travel = 0.0;
        f64 ArcScale = 1.0; // sampled cable metres per machine metre
        f64 TakenAt = 0.0;  // cable metres past the lower wheel where a carrier has its rider for good
        f64 Displayed = -1.0;
        f64 RiderTime = -1.0;
        f64 Started = -1.0;
        OloEngine::TArray<glm::mat4> Grips;
        OloEngine::TArray<f32> HeldRoll;
        // How far the cable hangs aside in the wind, metres to the uphill rope's
        // side per metre of sag, by the support its span ends at. The span's
        // chairs hang from the same place. Nothing moves at the towers
        // and between a station's wheel and its guide wheels.
        OloEngine::TArray<f32> Sway;
        OloEngine::TArray<f32> HeldSway;
        std::unordered_map<u64, Boarding> Delayed; // only when FIFO order obscures a projected pass
        OloEngine::TArray<f64> Arcs;
        OloEngine::TArray<f32> Ground;       // under the rope going up
        OloEngine::TArray<f32> ReturnGround; // under the rope coming back
        std::array<Station, 2> Stations;     // valley, top
        f32 Yaw = 0.0f;                      // the line's heading
        u64 GroundRevision = ~0ull;          // the construction site's when Stations were read
        f32 GroundBehind = 0.0f;             // metres behind the valley station they were read
        u32 GroundNearby = 0;                // and under how many of Bottom.Nearby
        u64 QueueKey = 0;                    // World's when the queue was laid, 0 before it is
        LiftBoarding::Valley Bottom;
        LiftBoarding::Summit Top;
        // Whether the camera is near enough to a station or the queue to see how people move there.
        bool Near = true;
        u64 Boarded = 0;                                    // today, as of the last tick: numbers the queue
        OloEngine::TArray<LiftBoarding::Departure> Leaving; // from the queue's head; empty when not Near
        bool Foreseen = false;                              // Leaving is this frame's forecast, even if nobody leaves soon
        OloEngine::TArray<f32> DrawnDown;                   // per grip: 0 a T-bar wound in or a handle hanging, 1 with its riders
        OloEngine::TArray<f32> HandAt;                      // per grip of a rope tow: the height its rider's hand has the handle at
        OloEngine::TArray<f32> Loaded;                      // per grip: 0 an empty chair, 1 with somebody in it
        f64 LastBoarded = 1.0e9;                            // drive seconds since a carrier passed the wheel for somebody
        i32 LastGrip = -1;                                  // that carrier
        // The T-bar the attendant hands out: its end is where the hand has it.
        struct
        {
            i32 Grip = -1;
            glm::vec3 End{ 0.0f }; // absolute
            f32 Weight = 0.0f;
        } Handed;
        OloEngine::TArray<u64> Owners;
        // Owners[0, Cables): the cable round the wheels, then span by span. One
        // piece in all on a line whose cable does not sway.
        i32 Cables = 0;
        u64 Moving = 0;
        i32 FirstCarrier = 0;
        std::array<u64, 2> Drawn{}; // a T-bar's cable and its T, at the same slots as Moving
        u64 Symbol = 0;             // over the valley station
    };

    struct World
    {
        struct SymbolSlot
        {
            u64 Record = 0;
            u64 Entity = 0;
            Attention Shown = Attention::None;
            f32 Depth = 0.0f;
            // In the view's pixels, from its top left.
            glm::vec2 Min{ 0.0f };
            glm::vec2 Max{ 0.0f };
        };

        std::unordered_map<u64, Line> Lines;       // construction object
        std::optional<glm::vec3> Eye;              // the camera, absolute; nothing without one: then all is near
        OloEngine::TArray<u64> SharedOwners;       // one owner per compatible mesh batch
        std::unordered_map<u64, RiderPose> Riders; // guest or fixture rider ID
        // Where on its carrier each rider sat who came to the top a moment ago.
        struct Seat
        {
            u64 Lift = 0;
            u32 Index = 0;
            f64 Delivery = 0.0;
        };
        std::unordered_map<u64, Seat> Seats;
        std::unordered_map<u64, u32> Boarded; // who boarded each operated lift since this tick, those who joined since too
        std::unordered_map<u64, u64> Records; // the construction object of each operated lift drawn
        // Who is known to join which operated lift's queue, set before Present, and how
        // far ahead of its own time each queue's departures are worked out.
        const std::unordered_map<u64, OloEngine::TArray<LiftBoarding::Joiner>>* Joining = nullptr;
        f64 ForecastSeconds = kForecastSeconds;
        // Roads, buildings and pistes, which no queue stands on, the last metres of the pistes, which it keeps off where it
        // can, and the buildings again, which the ways to it go round: set before Present, with a key of all of them.
        std::span<const LiftBoarding::KeepOut> KeepOut;
        std::span<const LiftBoarding::KeepOut> Aprons;
        std::span<const LiftBoarding::Area> Buildings;
        u64 KeepOutKey = 0;
        u64 QueueKey = 0; // of those and every lift drawn, when the queues were laid: where they are goes by it
        // Set before Present: that what was built may take some pictures to show in the queues. Laying one takes milliseconds,
        // so each picture lays a part of those that change, and until the last one has its place all stay where they are.
        bool Gradual = false;
        bool Laying = false; // that is going on
        u64 QueueWanted = 0; // the key they are laid for
        struct LaidQueue
        {
            u64 FitKey = 0, WaitKey = 0;
            LiftBoarding::Valley Fit, Whole; // without and with the groups nearby
        };
        std::unordered_map<u64, LaidQueue> Laid; // what every lift's came to, to be laid again only where something changed
        u32 Fits = 0, Waits = 0;                 // how many queues, and groups near their ends, were laid in all
        OloEngine::TArray<u64> Drawn;            // the lifts with a layout, in the order they were built
        OloEngine::TArray<Attendant> Attendants;
        OloEngine::TArray<SymbolSlot> SymbolCandidates;
        OloEngine::TArray<SymbolSlot> PlacedSymbols; // on screen this frame
    };

    // Shared part selection and placement between built lifts (LiftVisuals) and the
    // placement preview (BuildPreview), so preview and built geometry cannot diverge.
    struct SupportParts
    {
        std::string_view Tower;
        u64 TowerAsset = 0;
        f32 TowerNominalHeight = 0.0f;
        std::array<std::string_view, 2> Station{};
        std::array<u64, 2> StationAsset{};
        f32 StationRopeHeight = 0.0f;
        f32 Gauge = 0.0f;
    };

    [[nodiscard]] SupportParts SupportPartsFor(const Lifts::Machine& machine);
    [[nodiscard]] glm::mat4 SupportFrame(const LiftLine::Layout& layout, const LiftLine::Support& support);
    void FitTowerVertices(OloEngine::TArray<OloEngine::Vertex>& vertices, f32 nominal, f32 height);
    [[nodiscard]] OloEngine::Ref<OloEngine::MeshSource> BuildFittedTowerMesh(const OloEngine::MeshSource& source, f32 nominal, f32 height);

    // Where the queue of every lift in World::Drawn stands, in that order, with these places to keep off: what Present
    // lays, and what it would lay if something else were built (the preview of a ski school's meadow).
    // `added` is the one building that is not there yet: a queue it does not touch stays as it is laid.
    [[nodiscard]] std::vector<LiftBoarding::Valley> PlanQueues(const World& world, std::span<const LiftBoarding::KeepOut> keepOut, std::span<const LiftBoarding::KeepOut> aprons,
                                                               std::span<const LiftBoarding::Area> buildings,
                                                               const LiftBoarding::Area* added = nullptr);

    // The same CPU path is used by the headless contract tests. loadModels
    // controls only asset and GPU access, never the pose or simulation.
    void Present(OloEngine::Scene& scene, World& world, f64 displayed, bool loadModels);
    // The cable's chords (RopePath::Strands) by the piece they are drawn in,
    // Line::Cables of them.
    [[nodiscard]] OloEngine::TArray<OloEngine::TArray<OloEngine::InstanceData>> CablePieces(const Line& line);
    [[nodiscard]] Attention AttentionOf(const Line& line);
    // The construction record of the lift whose symbol is drawn at a pixel of the view, or 0.
    [[nodiscard]] u64 SymbolAt(const World& world, glm::vec2 pixel);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::LiftVisuals
