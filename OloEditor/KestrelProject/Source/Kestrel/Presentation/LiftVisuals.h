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

    // Whether a lift asks for the player's eye, the most pressing last. A lift that needs nothing
    // shows no symbol; its name, queue and state are in its panel and under the pointer.
    enum class Attention : u8
    {
        None,
        Closed, // by the player, for the day, the weather or safety
        Queue,  // the wait is past what guests accept
        Fault   // it cannot run until something is put right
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
        // Of the last tick, as in the lift's Kestrel.Lifts row; 0 unless the lift serves its queue.
        u32 WaitSeconds = 0;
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
        OloEngine::TArray<DeckContact> Contacts;   // one per unloading pass, shared by both seats
        std::unordered_map<u64, Boarding> Delayed; // only when FIFO order obscures a projected pass
        OloEngine::TArray<f64> Arcs;
        OloEngine::TArray<f32> Ground;       // under the rope going up
        OloEngine::TArray<f32> ReturnGround; // under the rope coming back
        OloEngine::TArray<u64> Owners;
        u64 Moving = 0;
        i32 FirstCarrier = 0;
        std::array<u64, 2> Drawn{}; // a T-bar's cable and its T, at the same slots as Moving
        u64 Signals = 0;
        i32 FirstSignal = 0;
        u64 Symbol = 0; // over the valley station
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
        OloEngine::TArray<u64> SharedOwners;       // one owner per compatible mesh batch
        std::unordered_map<u64, RiderPose> Riders; // guest or fixture rider ID
        std::unordered_map<u64, u32> Boarded;      // queue entries projected since this tick
        OloEngine::TArray<SymbolSlot> SymbolCandidates;
        OloEngine::TArray<SymbolSlot> PlacedSymbols; // on screen this frame
    };

    // The same CPU path is used by the headless contract tests. loadModels
    // controls only asset and GPU access, never the pose or simulation.
    void Present(OloEngine::Scene& scene, World& world, f64 displayed, bool loadModels);
    [[nodiscard]] Attention AttentionOf(const Line& line);
    // The construction record of the lift whose symbol is drawn at a pixel of the view, or 0.
    [[nodiscard]] u64 SymbolAt(const World& world, glm::vec2 pixel);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::LiftVisuals
