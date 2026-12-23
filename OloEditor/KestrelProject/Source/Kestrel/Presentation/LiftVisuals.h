#pragma once

#include "Kestrel/Lifts/KestrelLiftLine.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"

#include <array>
#include <string>
#include <unordered_map>

namespace Kestrel::LiftVisuals
{
    // A T-bar's carrier is modelled wound in, and the game pays out its cable. Metres below the
    // rope: the drum hangs above kDrumEnd, the T starts at kShankTop, and only the cable between
    // them stretches (DRUM_END, SHANK_TOP and BAR in kestrel_lift_kit.py).
    inline constexpr f32 kDrumEnd = 1.54f;
    inline constexpr f32 kShankTop = 1.62f;
    inline constexpr f32 kBarDrop = 2.97f;

    // One sample per displayed world frame. All positions here are absolute,
    // including the attachment shared by the carrier and its occupants.
    struct RiderPose
    {
        glm::mat4 Transform{ 1.0f };
        u64 Lift = 0;
        i32 Grip = -1; // unloading
        bool Seated = false;
    };

    struct Line
    {
        struct DeckContact
        {
            i64 Pass = 0;
            f32 Roll = 0.0f;
            bool Valid = false;
        };

        struct Boarding
        {
            f64 Pass;
            u64 Delivery;
            u32 Seat;
        };

        OloEngine::RopePath Rope;
        LiftLine::Layout Layout;
        Lifts::Machine Machine;
        Lifts::Status Status;
        u64 Fingerprint = 0;
        u64 Lift = 0;
        // Drawn this frame: seats fill between ticks (Board).
        u32 Queue = 0;
        u32 Occupied = 0;
        // The sign's figures, all three of the last tick, as in the lift's Kestrel.Lifts row.
        u32 Waiting = 0;
        u32 Riding = 0;
        u32 WaitSeconds = 0; // 0 unless the lift serves its queue
        f32 Gauge = 0.0f;
        f32 UnloadDeck = 0.0f; // metres above the upper support's ground
        f32 SwingLimit = 0.0f;
        bool Tow = false;
        f64 Travel = 0.0;
        f64 ArcScale = 1.0; // sampled cable metres per machine metre
        f64 Displayed = -1.0;
        f64 RiderTime = -1.0;
        f64 Started = -1.0;
        OloEngine::TArray<glm::mat4> Grips;
        OloEngine::TArray<f32> HeldRoll;
        // How far the cable hangs aside in the wind, metres to the uphill rope's
        // side per metre of sag, by the support its span ends at. The span's
        // chairs hang from the same place. Nothing moves at the towers.
        OloEngine::TArray<f32> Sway;
        OloEngine::TArray<f32> HeldSway;
        OloEngine::TArray<DeckContact> Contacts;   // one per unloading pass, shared by both seats
        std::unordered_map<u64, Boarding> Delayed; // only when FIFO order obscures a projected pass
        OloEngine::TArray<f64> Arcs;
        OloEngine::TArray<f32> Ground;       // under the rope going up
        OloEngine::TArray<f32> ReturnGround; // under the rope coming back
        OloEngine::TArray<u64> Owners;
        // Owners[0, Cables): the cable round the wheels, then span by span. One
        // piece in all on a line whose cable does not sway.
        i32 Cables = 0;
        u64 Moving = 0;
        i32 FirstCarrier = 0;
        std::array<u64, 2> Drawn{}; // a T-bar's cable and its T, at the same slots as Moving
        u64 Signals = 0;
        i32 FirstSignal = 0;
        std::array<u64, 2> Labels{};
        std::array<std::string, 2> LabelText{};
        std::array<f32, 2> LabelFontPx{};
    };

    struct World
    {
        struct LabelSlot
        {
            u64 Record = 0;
            i32 End = 0;
            u64 Entity = 0;
            f32 DepthW = 0.0f;
            f32 DepthZ = 0.0f;
            glm::vec2 Min{ 0.0f };
            glm::vec2 Max{ 0.0f };
        };

        std::unordered_map<u64, Line> Lines;       // construction object
        OloEngine::TArray<u64> SharedOwners;       // one owner per compatible mesh batch
        std::unordered_map<u64, RiderPose> Riders; // guest or fixture rider ID
        std::unordered_map<u64, u32> Boarded;      // queue entries projected since this tick
        OloEngine::TArray<LabelSlot> LabelCandidates;
        OloEngine::TArray<glm::vec4> PlacedLabelRects;
    };

    // The same CPU path is used by the headless contract tests. loadModels
    // controls only asset and GPU access, never the pose or simulation.
    void Present(OloEngine::Scene& scene, World& world, f64 displayed, bool loadModels);
    // The cable's chords (RopePath::Strands) by the piece they are drawn in,
    // Line::Cables of them.
    [[nodiscard]] OloEngine::TArray<OloEngine::TArray<OloEngine::InstanceData>> CablePieces(const Line& line);
    // The sign over a lift's valley station, readable at any distance: the lift by the
    // name its panel has, who waits and how long, or why it takes no riders. "!" first
    // when the wait is past what guests accept.
    [[nodiscard]] std::string StationSign(u64 record, const Line& line);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::LiftVisuals
