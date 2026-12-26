#pragma once

// What people do before the clock's next ticks (issue #2182). The simulation moves
// in ticks of a minute. From speed 2 on a minute passes in two seconds or less; at the
// watch speed it takes a minute and at speed 1 six seconds (Clock::LooksAhead), and people who are done with a run or a ride
// would stand about until its end. So the presentation runs the coming ticks ahead,
// on a copy of the world's simulation state that it throws away, and notes each
// guest's record at every second it acts. The simulation does exactly the same when
// the clock gets there, unless a command changes it: then the ticks are run again
// from the same instant, with the command in them, and what the player ordered
// shows at once.
//
// Presentation only (G-17): the world is read and never written. #1928 decides how
// the faster speeds look ahead or behind.

#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Presentation/LiftBoarding.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <span>
#include <unordered_map>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::LookAhead
{
    // How a guest came to where it now sets off or queues.
    enum class Came : u8
    {
        Unknown, // before anyone looked (a loaded save): GuestCrowd's rule decides
        Run,     // skiing: it goes on without stopping
        Lift,    // off a lift, at its top
        Other,   // from a lesson, turned away by a lift, or just arrived
        Stood,   // from its own place at the node, where it stood about (#2293)
        Walked,  // on foot to its own place by the station (#2209) or back from a hut, in the picture all the way
    };

    // The trail tool lays runs a metre long, before a station and after it, and the clock gives each a
    // whole second: nobody is seen to ski one. Whoever came off a lift stands at the end of its way out
    // until such a run is over, and whoever is to queue stands where the last real run ended.
    inline constexpr u64 kBriefSeconds = 2;

    // The runs a guest came by, as far as the picture needs them. 0: none, or not known.
    struct Trail
    {
        u64 Run = 0;     // the one just before
        u64 OffLift = 0; // when a lift handed it back, if there were only brief runs since
        u64 Rest = 0;    // the real run it stops at the end of, if only brief ones follow before a lift or a door
    };

    struct Act
    {
        u64 At = 0;
        Came From = Came::Unknown;
        Guests::Guest After; // the guest's record from At until its next act
        Trail By;
    };

    struct State
    {
        // Known acts of [From, Until), by guest and then by time. Empty when From == Until.
        u64 From = 0;
        u64 Until = 0;
        OloEngine::TArray<Act> Acts;
        // Coaches of runs in flight or entering within the look-ahead window.
        OloEngine::TArray<Guests::CoachRun> Coaches;
        // Who joins which lift's queue, in the order they join.
        std::unordered_map<u64, OloEngine::TArray<LiftBoarding::Joiner>> Joining;

        // How the guests came who acted before From: the act each did last.
        struct Arrival
        {
            u64 Since = 0;
            Came From = Came::Unknown;
            Trail By;
        };
        std::unordered_map<u64, Arrival> Arrivals;

        // What the ticks were run from. Anything else, and they are run again.
        struct Key
        {
            u64 Now = ~0ull;
            u64 DeliveredAtNow = 0;
            u64 Commands = 0;
            u64 Epoch = 0;
            u64 Guests = 0;
            u64 Lifts = 0;
            bool Valley = false; // its ground can be read a moment after a load
            [[nodiscard]] bool operator==(const Key&) const = default;
        };
        Key Seen;
        u32 Runs = 0; // how often, for tests

        [[nodiscard]] std::span<const Act> Known() const
        {
            return { Acts.GetData(), static_cast<sizet>(Acts.Num()) };
        }
        // Nothing known: what the numbered speeds show.
        void Clear();
    };

    // Two ticks: a guest near the end of a run is on its way to what it does next,
    // which can lie past the next tick.
    inline constexpr u64 kTicks = 2;

    // Brings `state` up to the scene's instant. Runs the ticks only when that
    // instant, or the world at it, is not the one last looked at.
    void Refresh(OloEngine::Scene& scene, State& state);
} // namespace Kestrel::LookAhead
