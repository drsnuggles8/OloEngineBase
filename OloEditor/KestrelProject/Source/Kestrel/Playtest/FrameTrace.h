#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

// One CSV row for each displayed frame (#2281): what the game's clock did, what the frame cost on
// the processor and on the graphics card, and what it was spent on. A session's report has only the
// distribution of its frame times; this says which frames were slow and what they did.
//
// Off unless the playtest client is started with --playtest-frame-trace=<file>.
// --playtest-speed-tour=<seconds> plays the comparison by itself: the newest save, or a new game
// where there is none, at every speed state below for that long, from two distances, on the day it
// finds and on a day with snowfall; then it quits. A Dist build has no scopes to write.
namespace Kestrel
{
    struct KestrelClockComponent;

    // "watch", "paused from watch", "60 a second", "paused from 60 a second", "advance": the rate, as
    // the speeds' numbers have changed what they mean. A pause carries the speed it was entered
    // from: the picture goes on showing that one's.
    [[nodiscard]] std::string SpeedState(const KestrelClockComponent& clock);

    // Compact, CSV-safe summary of the cached shadow cascades for one frame: "off", or
    // "<rebuilt>/<cached> rest=<n> reuse=<n> hold=<n> tx_rest=<n>[ why=c1:<reason>|...]".
    [[nodiscard]] std::string FormatShadowCache(const OloEngine::CascadeShadowCache::Stats& stats);

    class FrameTrace
    {
      public:
        // False, with the reason in the log, when the file cannot be written.
        [[nodiscard]] bool Open(const std::filesystem::path& file);
        // The frame that ended took `frameMs` milliseconds. Between two frames only: it reads the
        // profiler's finished frame.
        void Write(OloEngine::Scene& scene, f32 frameMs);

      private:
        std::ofstream m_File;
        u64 m_Frame = 0;
        f64 m_Seconds = 0.0;
    };

    // The most one frame counts as play, in milliseconds: a longer one is a load, a minimized game or a
    // computer that slept.
    inline constexpr f32 kLongestPlayedMs = 1000.0f;
    // What a frame of `frameMs` counts as play; 0 for a time that is none.
    [[nodiscard]] f32 PlayedMs(f32 frameMs);

    // Seconds in which the game was slow throughout, not a single long frame.
    class SlowSeconds
    {
      public:
        // Slower than this on average over a second is slow: under 30 frames a second.
        static constexpr f32 kSlowMs = 1000.0f / 30.0f;
        // A second of fewer frames than this is a hitch or a load.
        static constexpr u32 kFewestFrames = 4;

        // Whether the second this frame completes was slow; nothing while it goes on.
        [[nodiscard]] std::optional<bool> Add(f32 frameMs);

      private:
        f32 m_Ms = 0.0f;
        u32 m_Frames = 0;
    };

    // A stretch of slow seconds, and what the game did in it (#2281): the owner should not have to
    // remember which tool was open when it said 15.
    struct SlowStretch
    {
        f64 At = 0.0; // seconds of play before it
        f64 Seconds = 0.0;
        u32 Frames = 0;
        // Those that were asked for their steps and scopes: the slow ones, and in a stretch all of them.
        u32 Asked = 0;
        // Slow seconds at each SpeedState, and with each tool, panel and overlay open (WhatIsOpen):
        // a long stretch goes through several.
        std::map<std::string, f64> States;
        std::map<std::string, f64> Doings;
        f32 Steps = 0.0f; // simulation steps, and what they took, over all frames asked
        f32 StepsMs = 0.0f;
        f32 GpuMs = 0.0f; // of all frames that have it
        u32 GpuFrames = 0;
        f32 CameraDistance = 0.0f;
        f32 Snowfall = 0.0f;
        f32 FogDensity = 0.0f;
        u32 Guests = 0;
        u32 ShadowCacheFrames = 0; // frames asked where the cascade cache was active
        u32 ShadowCacheRebuilt = 0;
        u32 ShadowCacheCascades = 0;
        std::map<std::string, u32> ShadowRebuildReasons;
        std::map<std::string, f32> Scopes; // processor milliseconds by scope, over all frames asked

        [[nodiscard]] std::string Text() const;
    };

    // The open tool, panels and overlay, as the build mode's script names them; empty where there is none.
    // Asked for, never told: scripts have getters only (KestrelBoundaryTest).
    [[nodiscard]] std::string WhatIsOpen();

    // Finds them while the game runs: each is one line in the log and one entry in the session report, which has room for the longest.
    class SlowFrames
    {
      public:
        // The feedback service takes a report of at most 64 KiB, and a stretch can need 1 KiB. The
        // log has every stretch.
        static constexpr sizet kMost = 40;

        // Between two frames, like FrameTrace::Write.
        void Add(OloEngine::Scene& scene, f32 frameMs);
        // The two halves of Add that need no scene. A slow frame, or any in a stretch, went by at this
        // SpeedState with this open (WhatIsOpen).
        void Saw(f32 frameMs, const std::string& state, const std::string& open);
        void SawShadowCache(const OloEngine::CascadeShadowCache::Stats& stats);
        // The frame ended. True when it completes a slow second: that is part of the stretch now.
        [[nodiscard]] bool Ended(f32 frameMs);
        // Ends a stretch that is still going on, and forgets the second that is: the next frame is another game's.
        void Close();
        // A finished stretch: into the log, and among the longest if it is one.
        void Keep(SlowStretch stretch);
        // The longest kMost, in the order they came.
        [[nodiscard]] std::span<const SlowStretch> Longest() const
        {
            return m_Longest;
        }
        // All of them.
        [[nodiscard]] u32 Count() const
        {
            return m_Count;
        }
        [[nodiscard]] f64 Seconds() const
        {
            return m_SlowSeconds;
        }

      private:
        SlowSeconds m_Seconds;
        SlowStretch m_Second;              // the second that goes on
        std::optional<SlowStretch> m_Slow; // the stretch that goes on
        std::vector<SlowStretch> m_Longest;
        u32 m_Count = 0;
        f64 m_SlowSeconds = 0.0;
        f64 m_Played = 0.0;
    };

    // Goes through the speed states on its own.
    class SpeedTour
    {
      public:
        // What one leg shows, in this order. A state comes round twice, so a drift over the run
        // (heat, another program) does not read as a difference between two states. The speeds are
        // the watch speed and those of kRates the clock offers.
        struct Leg
        {
            u32 Speed = 0; // the clock's number for it; 0: a pause of the one before
            bool Far = false;
            bool Snowfall = false;
        };
        [[nodiscard]] static std::vector<Leg> Plan(const KestrelClockComponent& clock);

        explicit SpeedTour(f32 secondsPerLeg);
        // Once a frame, before the running game's update. True when the tour is over.
        [[nodiscard]] bool Frame(OloEngine::Scene& scene, f32 frameSeconds);

      private:
        // Simulated seconds a real second.
        static constexpr std::array<u64, 2> kRates{ 10, 60 };
        // A winter without a snowfall in this many days is reported, not searched on.
        static constexpr u32 kMostDays = 90;
        // How much further away the second view is.
        static constexpr f32 kFarther = 4.0f;

        [[nodiscard]] bool Fail(const char* why);
        [[nodiscard]] bool Begin(OloEngine::Scene& scene);

        std::vector<Leg> m_Plan;
        f32 m_SecondsPerLeg = 0.0f;
        f32 m_InLeg = 0.0f;
        sizet m_Leg = 0;
        u32 m_Days = 0;
        bool m_Started = false;
        bool m_Far = false;
    };
} // namespace Kestrel
