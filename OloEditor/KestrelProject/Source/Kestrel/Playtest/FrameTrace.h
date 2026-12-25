#pragma once

#include "OloEngine/Core/Base.h"

#include <array>
#include <filesystem>
#include <fstream>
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
