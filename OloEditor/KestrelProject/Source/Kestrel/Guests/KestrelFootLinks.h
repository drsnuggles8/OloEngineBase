#pragma once

// Short ways guests go on foot, skis on the shoulder (playtest of 1 January 2027): from one lift's station
// to the next one beside it, from the end of a piste to a lift that starts a few metres on, from the top of
// a lift to a piste that begins beside it, or from the start of one piste to that of the next. Without them two things that stand next to each other are
// connected only where the player's drawing happened to meet.
//
// The ways follow from where things stand and from the ground alone. How deep the snow on them is changes by the hour
// (IsTooDeep).
//
// Every number is an EXP-05 placeholder tunable. The contract is in
// OloEditor/KestrelProject/docs/gameplay/guests.md, "On foot between lifts and pistes".

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <span>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::PisteNetwork
{
    class Network;
}

namespace Kestrel::Guests
{
    namespace Tuning
    {
        // How far guests walk, metres in a straight line: on the mountain, and between two valley stations.
        inline constexpr f64 kFootMetres = 60.0;
        inline constexpr f64 kFootMetresInValley = 250.0;
        // No steeper than people walk to a lift (Arrival), with a metre for the station's own pad.
        inline constexpr f64 kFootSlope = 0.3;
        inline constexpr f64 kFootStep = 1.0;
        // The ground and its snow are looked at once for each such piece of the way, metres.
        inline constexpr f64 kFootPiece = 10.0;
        // 4 km an hour and a minute more for every ten metres climbed, as on the way to the lifts (Arrival),
        // and the skis off and on again.
        inline constexpr f64 kFootSecondsPerMetre = 0.9;
        inline constexpr f64 kFootSecondsPerMetreUp = 6.0;
        inline constexpr f64 kFootSkisSeconds = 40.0;
        // So near, they keep the skis on and step across with their poles.
        inline constexpr f64 kShuffleMetres = 25.0;
        inline constexpr f64 kShuffleSecondsPerMetre = 1.5;
        inline constexpr f64 kShuffleSeconds = 5.0;
        // Who chooses a way would rather ski so much longer than carry the skis, seconds.
        inline constexpr u32 kFootReluctance = 10 * 60;
        // Nobody wades through more loose snow than this, metres: about to the knee.
        inline constexpr f32 kFootLooseSnow = 0.45f;
    } // namespace Tuning

    struct FootLink
    {
        u64 From = 0; // network nodes
        u64 To = 0;
        u32 Seconds = 0;
        bool OnSkis = false;  // only a few steps
        bool Cleared = false; // in the valley, where the ways are kept clear
        f32 X = 0.0f;         // its middle, absolute metres
        f32 Z = 0.0f;
        f32 HalfX = 0.0f; // from there to its end
        f32 HalfZ = 0.0f;
    };

    // Every way on foot of the network, by From and then To. Whether what stands at its ends is open is the
    // caller's to ask. `onGround`: whether the ground between them could be read; if not, some may be too steep.
    [[nodiscard]] OloEngine::TArray<FootLink> FootLinksOf(const OloEngine::Scene& scene, const PisteNetwork::Network& network, bool* onGround = nullptr);

    // Those of them that begin at a node. And, in the order of ByTo, those that end at one.
    [[nodiscard]] std::span<const FootLink> LinksFrom(const OloEngine::TArray<FootLink>& links, u64 node);
    [[nodiscard]] OloEngine::TArray<FootLink> ByTo(OloEngine::TArray<FootLink> links);
    [[nodiscard]] std::span<const FootLink> LinksTo(const OloEngine::TArray<FootLink>& byTo, u64 node);

    // Whether the loose snow anywhere on it is too deep to walk through now.
    [[nodiscard]] bool IsTooDeep(const OloEngine::Scene& scene, const FootLink& link);
} // namespace Kestrel::Guests
