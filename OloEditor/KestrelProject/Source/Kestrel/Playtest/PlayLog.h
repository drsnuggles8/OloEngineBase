#pragma once

// What happened in a playtest, for whoever reads the log afterwards: one line for each thing the
// player did, for the first guest and the first ride, for each day with guests, and one a minute on
// how the resort and the frame rate stand. Lines start with "[Play]". It reads the world and changes
// nothing in it.

#include "Kestrel/Goals/KestrelGoalsComponent.h"

#include "OloEngine/Core/Base.h"

#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine
{
    class Scene;
    struct GameCommandRecord;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;

    class PlayLog
    {
      public:
        // Seconds of play between two lines on how things stand.
        static constexpr f64 kStatusSeconds = 60.0;

        PlayLog() = default;
        ~PlayLog();
        PlayLog(const PlayLog&) = delete;
        PlayLog& operator=(const PlayLog&) = delete;

        // A game starts, new or loaded. `how` says which, for the first line.
        void Start(const OloEngine::Scene& scene, std::string_view how);
        // The game is left; its scene may be gone. Nothing is written before Start or after this.
        void Stop();
        [[nodiscard]] bool IsRunning() const
        {
            return m_Running;
        }

        // A command of the player or of the game itself finished (GameCommandObserver).
        void Command(const OloEngine::Scene& scene, const OloEngine::GameCommandRecord& record);
        // Once a frame. `played`: the frame counts as play, not as time in a menu.
        void Frame(const OloEngine::Scene& scene, f32 frameMs, bool played);

      private:
        // A day's guests as last seen: the counts start again at midnight.
        struct Day
        {
            u64 Number = 0; // days since the start
            std::string Date;
            u64 Second = 0; // of the day, when it was last seen
            u64 Arrived = 0;
            u64 Declined = 0;
            u64 Rides = 0;
            u64 Runs = 0;
            u32 Peak = 0;
            u32 Satisfaction = 0;
            i64 Revenue = 0;
            u64 SeasonPasses = 0;
            i64 SeasonRevenue = 0;
            i64 Food = 0;
            i64 OtherIncome = 0;
            i64 Costs = 0;
            std::array<u64, 8> Left{};       // by Guests::Departure
            std::array<u64, 9> Complaints{}; // by Guests::Reason
        };

        [[nodiscard]] std::string NameOf(const OloEngine::Scene& scene, u64 record);
        void RememberNames(const OloEngine::Scene& scene);
        void WriteStatus(const OloEngine::Scene& scene);
        void WriteDay(const Day& day, bool over) const;
        void OnDayEnded(const OloEngine::Scene& scene, u64 midnight, u64 recoveredAtMidnight);
        void OnTick(const OloEngine::Scene& scene, const CalendarConfig& config, u64 start, u32 seconds);
        void ResetArrivalReasons();
        void Unregister();

        // A demolished thing has no name any more when its command is reported.
        std::map<u64, std::string> m_Names;
        u64 m_NamesRevision = ~0ull;
        u64 m_NamesGiven = ~0ull;
        Day m_Day;
        u64 m_DayEndHandle = 0;
        u64 m_TickHandle = 0;
        std::optional<u64> m_LastWrittenDay;
        std::optional<Goals::Step> m_GoalStep;
        u64 m_ArrivalReasonDay = ~0ull;
        u64 m_ArrivalReasonLastSecond = 0;
        std::array<u64, 4> m_ArrivalReasonKey{ ~0ull, ~0ull, ~0ull, ~0ull };
        std::string m_ArrivalReasonCurrent;
        std::vector<std::pair<std::string, u64>> m_ArrivalReasons;
        bool m_Running = false;
        bool m_HadGuests = false;
        bool m_HadRides = false;
        f64 m_Played = 0.0;
        f64 m_SinceStatus = 0.0;
        std::vector<f32> m_Frames; // since the last status line
    };

    // "1950-12-15 08:30", or "no clock".
    [[nodiscard]] std::string PlayDate(const OloEngine::Scene& scene);
} // namespace Kestrel
