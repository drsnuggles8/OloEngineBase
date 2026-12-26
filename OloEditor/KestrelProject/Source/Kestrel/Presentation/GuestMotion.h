#pragma once

// The sets of movements guests can have (issue #1748), read from the project's files:
// Models/GuestMovement.json names one Movement.json per set. A set is the bodies that
// move that way, the names of its clips and the lines its turns were made for, so a
// sideways stance for snowboarders is a folder beside Models/Skier and a line in that
// list. No code knows how many there are. What a clip is for (Clip) is fixed: each set
// brings its own clip for it. Presentation only: which set a guest has reaches no
// simulation state, save or digest.

#include "OloEngine/Core/Base.h"

#include <array>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::GuestMotion
{
    // What the crowd plays a clip for, in the order of ClipNames(). Values index a
    // table, not a model: each crowd owner resolves the names to its own clip indices.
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
        // Between riding straight and the turns of each ability (JoinPhase), and from
        // standing to gliding: the crowd renderer blends no two clips.
        JoinGentle,
        JoinSteep,
        SetOff,
        // Who has the T-bar's stem on the right hand, and the rope tow (#1748).
        TBarRight,
        BoardBarRight,
        RopeTow,
        BoardRope,
        // More ways down, each from riding straight (#1748).
        FallSlide,
        FallSpin,
        FallTumble,
        FallLoseSki,
        // Held by phase (skier_motion.py): six ways to stand, letting go of a lift, sliding on from it,
        // and lying in the snow after a fall.
        AtEase,
        GetOff,
        GlideOut,
        Lie,
        // Up again after a fall (LiesAs in GuestCrowd.cpp).
        GetUp,
        RestOnBack,
        StepBackIn,
        // Aside on skis, one ski after the other; backwards to the right.
        SideStep,
        // In front of a class: shows the plough, points at a pupil and waves them on (#1748). Both halves
        // begin and end as Queue.
        Instruct,
        // Whoever works at a lift, helping somebody onto it: held at a phase. Attendant is between two carriers.
        AttendantHelp,
        AttendantBar,
        // On the back on the rescue sled, skis and poles beside.
        OnSled,
        // In front of that sled, a handle in either hand.
        Sled,
        // On foot (people_motion.py): the skis on the shoulder, under the arm or in the hand, standing with them,
        // down from the coach, onto the boots; and with nothing in the hands.
        Walk,
        WalkUnderArm,
        WalkInHand,
        StandWithSkis,
        TakeSkis,
        PutOnSkis,
        OnFoot,
        Count
    };
    inline constexpr u32 kClipCount = static_cast<u32>(Clip::Count);

    // The clip names a set has unless its file says otherwise (Assets/Models/Skier/README.md).
    [[nodiscard]] std::span<const std::string_view> ClipNames();

    // First day, holiday skier, good, racer.
    inline constexpr u32 kAbilities = 4;

    // From this one on they ski parallel turns: leaned as far as their line needs, so that another line
    // takes another clip (Set::TurnsOf).
    inline constexpr u32 kParallelFrom = 2;

    // How somebody of an ability turns on such ground: the clip, and the line it was
    // made for. Two turns take Length metres of the run and swing Width metres to
    // either side.
    struct Turns
    {
        Clip Pose = Clip::TurnsBeginner;
        f32 Length = 14.0f;
        f32 Width = 2.8f;
        u32 Ability = 0;
        bool Steep = false;
    };

    // Every linked-turns clip is left and entered at this phase, where the skier crosses the run.
    inline constexpr f32 kTurnJoint = 0.5f;

    // Phases of the join clip of `turns`: its turning pose at kTurnJoint, riding
    // straight, and for a beginner the snowplough its fall begins in.
    [[nodiscard]] constexpr Clip JoinClip(const Turns& turns)
    {
        return turns.Steep ? Clip::JoinSteep : Clip::JoinGentle;
    }
    [[nodiscard]] constexpr f32 JoinTurning(const Turns& turns)
    {
        return static_cast<f32>(2 * turns.Ability + 1) / 8.0f;
    }
    [[nodiscard]] constexpr f32 JoinStraight(const Turns& turns)
    {
        return static_cast<f32>(2 * turns.Ability + 2) / 8.0f;
    }

    struct Set
    {
        std::string Name;
        f32 Share = 1.0f; // of the guests, against the other sets of the same year
        i32 FromYear = 0; // nobody moves like this before
        u32 FirstBody = 0;
        u32 Bodies = 0;
        std::array<std::string, kClipCount> Clips;
        std::array<u32, kAbilities> FromSkill{}; // the skill (0 to 1000) each ability begins at
        f32 SteepGrade = 0.26f;                  // a run that falls this much on average is steep, metres a metre
        std::array<Turns, 2 * kAbilities> Rows;  // gentle ground, then steep

        // The use whose clip this set plays for `use`: itself, unless the file names another
        // use's clip in its place. What belongs to the clip, its length say, is then that one's.
        [[nodiscard]] Clip PlayedFor(Clip use) const;

        // `skill` 0 to 1000 as in the guest's record; `grade` is the run's mean fall, metres a
        // metre; `room` is how far to either side they can swing. Good skiers and racers lean
        // for the line of their clip: where that does not fit they make the narrowest turns
        // those two have.
        [[nodiscard]] const Turns& TurnsOf(u32 skill, f32 grade, f32 room = std::numeric_limits<f32>::max()) const;
    };

    struct Body
    {
        std::string Name;
        std::string Model; // asset-relative
        u32 Set = 0;
    };

    // The crowd keeps an owner for each.
    inline constexpr u32 kMostBodies = 16;

    struct Library
    {
        std::vector<Set> Sets;
        std::vector<Body> Bodies; // of every set, in order: its guests' bodies, then its staff's
        // The bodies of those who work here, by their work.
        u32 LiftAttendant = 0;
        u32 Patroller = 0;
        u32 SkiInstructor = 0;

        // The body of the guest whose fixed random number is `hash`, in `year`. Nothing
        // if no set has begun yet.
        [[nodiscard]] std::optional<u32> BodyOf(u64 hash, i32 year) const;

        // Every body a guest can have: all but the staff's.
        [[nodiscard]] std::vector<u32> GuestBodies() const;
    };

    // The list of sets, asset-relative: also what the module packages.
    inline constexpr std::string_view kListPath = "Models/GuestMovement.json";

    // Reads the list and its sets under `assets`. Nothing, with the reason, if any part
    // of it cannot be used.
    [[nodiscard]] std::optional<Library> Load(const std::filesystem::path& assets, std::string& reason);

    // The open project's, read once. Empty, with one error in the log, if it cannot be
    // read: then no guest is drawn.
    [[nodiscard]] const Library& Active();
} // namespace Kestrel::GuestMotion
