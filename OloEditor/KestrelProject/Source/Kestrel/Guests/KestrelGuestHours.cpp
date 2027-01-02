#include "OloEnginePCH.h"

#include "Kestrel/Guests/KestrelGuestHours.h"

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Time/KestrelCalendar.h"

#include <algorithm>
#include <functional>
#include <queue>
#include <utility>
#include <vector>

namespace Kestrel::Guests
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kHardest = 3; // the highest rank a piste can have

        // The quickest way from `node` to a place from which an open way still leads home, over closed
        // pistes up to `hardest`, and its first step.
        const RoutingSegment* FirstStep(const RoutingCache& cache, u32 tier, u32 hardest, u32 home, u32 node, u64 at, u64 close)
        {
            const auto nodes = cache.NodeIds.Num();
            std::vector<u64> reached(static_cast<sizet>(nodes), ~0ull);
            std::vector<const RoutingSegment*> first(static_cast<sizet>(nodes), nullptr);
            using Entry = std::pair<u64, u32>;
            std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
            reached[node] = 0;
            open.emplace(0, node);
            while (!open.empty())
            {
                const auto [seconds, here] = open.top();
                open.pop();
                if (seconds != reached[here])
                    continue;
                if (here != node && GetsHome(cache, tier, home, here, at + seconds, close, 0))
                    return first[here];
                const auto take = [&](const RoutingSegment& segment)
                {
                    if (segment.From != here || (segment.Ski && segment.Rank > hardest))
                        return;
                    const u64 next = seconds + segment.Travel;
                    if (next >= reached[segment.To])
                        return;
                    reached[segment.To] = next;
                    first[segment.To] = here == node ? &segment : first[here];
                    open.emplace(next, segment.To);
                };
                for (u32 i = cache.OutStart[static_cast<i32>(here)]; i < cache.OutStart[static_cast<i32>(here) + 1]; ++i)
                    take(cache.Segments[static_cast<i32>(cache.OutSegments[static_cast<i32>(i)])]);
                for (const RoutingSegment& segment : cache.AfterHours)
                    take(segment);
            }
            return nullptr;
        }
    } // namespace

    const RoutingSegment* StepAfterHours(const RoutingCache& cache, u32 tier, u32 home, u32 node, u64 at, u64 close)
    {
        if (cache.AfterHours.IsEmpty() || GetsHome(cache, tier, home, node, at, close, 0))
            return nullptr;
        if (const auto* step = FirstStep(cache, tier, tier, home, node, at, close))
            return step;
        // Too hard for it, but there is nothing else: better slowly down than a night up there.
        return FirstStep(cache, tier, kHardest, home, node, at, close);
    }

    std::optional<u32> SecondsToNextPiste(const RoutingCache& cache, u32 tier, u64 at)
    {
        const auto second = static_cast<u32>(at % kSecondsPerDay);
        std::optional<u32> next;
        for (const RoutingSegment& segment : cache.AfterHours)
        {
            if (segment.Rank > tier || segment.Opens == PisteHours::kNever || segment.Opens <= second || segment.Opens - second > kWaitForPisteSeconds)
                continue;
            next = std::min(next.value_or(~0u), segment.Opens - second);
        }
        return next;
    }

    bool IsLateForPistes(const RoutingCache& cache, u32 tier, u64 at)
    {
        const auto second = static_cast<u32>(at % kSecondsPerDay);
        for (const RoutingSegment& segment : cache.Segments)
        {
            if (segment.Ski && segment.Rank <= tier && segment.Closes != PisteHours::kNever && second + kLateForPisteSeconds >= segment.Closes)
                return true;
        }
        for (const RoutingSegment& segment : cache.AfterHours)
        {
            if (segment.Rank <= tier && segment.Opens == PisteHours::kNever)
                return true;
        }
        return false;
    }

    bool ClosesEarly(const RoutingCache& cache, u32 tier, u64 at, u64 end)
    {
        if (cache.Lifts.IsEmpty() || !IsLateForPistes(cache, tier, at))
            return false;
        const u64 today = at - at % kSecondsPerDay;
        u64 last = at;
        for (const RoutingSegment& segment : cache.Segments)
        {
            // Only what a ride takes it to: a run from the village to the lifts is no day's skiing.
            if (!segment.Ski || segment.Rank > tier || std::ranges::none_of(cache.Lifts, [&](const RoutingLift& lift)
                                                                            { return lift.Top == segment.From; }))
                continue;
            if (segment.Closes == PisteHours::kNever)
                return false; // one that follows the lifts is open to it
            last = std::max(last, today + segment.Closes);
        }
        return last + kEarlySeconds <= end;
    }

    u64 EndOfSkiing(const Scene& scene, u64 at, u64 close)
    {
        const auto light = PisteHours::DaylightOf(scene, at);
        return light ? std::min(close, at - at % kSecondsPerDay + u64{ light->Until } * 60) : close;
    }
} // namespace Kestrel::Guests
