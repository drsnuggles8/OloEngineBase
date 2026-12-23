#include "OloEnginePCH.h"

#include "Kestrel/Presentation/LiftBoarding.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>

namespace Kestrel::LiftBoarding
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kTwoPi = 2.0f * std::numbers::pi_v<f32>;

        // ── Look only: nothing here reaches the simulation (EXP-05) ──
        // One file of people: a ski's length less what slips beside the next one's tails.
        constexpr f32 kFileSpacing = 1.6f;
        constexpr f32 kFileWidth = 0.95f;
        constexpr u32 kFiles = 4;
        // The queue widens from the head's files to four between these places.
        constexpr f32 kWidenFrom = 2.0f;
        constexpr f32 kWidenTo = 10.0f;
        constexpr f32 kUntidyAcross = 0.24f;
        constexpr f32 kUntidyAlong = 0.24f;
        constexpr f32 kUntidyYaw = 0.35f;
        constexpr f32 kCornerRadius = 0.6f;
        // The row moves up over kShuffleSeconds, each place a moment after the one ahead.
        constexpr f32 kShuffleSeconds = 1.2f;
        constexpr f32 kWavePerPlace = 0.12f;
        constexpr f32 kWaveMost = 2.6f;  // no more: ForgottenAfterSeconds
        constexpr f32 kWalkSpeed = 1.1f; // metres a second, on skis among others
        constexpr f32 kStride = 0.55f;   // metres a Shuffle cycle covers
        // Before the carrier passes the wheel: at the place beside the mark, stepping
        // onto it, on it, and ready.
        constexpr f32 kBesideBefore = 3.6f;
        constexpr f32 kStepInFrom = 2.6f;
        constexpr f32 kStepInTo = 1.4f;
        constexpr f32 kReadyAt = 0.2f;
        // The second of two leaves a moment after the first.
        constexpr f32 kSecondLater = 0.7f;
        constexpr f32 kAbreast = 0.3f;
        constexpr f32 kBesideSpread = 0.45f;
        constexpr f32 kLastSteps = 1.2f;
        // Fidgets: half a waiting clip, which may linger, then nothing for a moment.
        constexpr f32 kClipSeconds = 6.0f;
        constexpr f32 kFidgetSeconds = 0.5f * kClipSeconds;
        constexpr f32 kFidgetEvery = 7.0f;
        constexpr f32 kFidgetMore = 9.0f;
        constexpr f32 kFidgetPause = 1.5f;
        constexpr f32 kOwnWay = 0.6f; // how often it is the person's own way to stand
        constexpr f32 kTalkEvery = 26.0f;
        // Two talk once they have stood side by side for this long: the queue shows somebody
        // who joined up to a tick (60 s) late, and the first talk must not cut a scene short.
        constexpr f32 kTalkAfter = 80.0f;
        // The attendant's hand is on the carrier for this long around the take.
        constexpr f32 kHelpBefore = 1.4f;
        constexpr f32 kHelpSeconds = 3.0f;
        constexpr f32 kBarDownMetres = 1.6f;
        // People waiting by a station stand in this ring, or in the narrower one by a plain junction.
        constexpr f32 kRingInner = 5.0f;
        constexpr f32 kRingOuter = 13.0f;
        constexpr f32 kJunctionInner = 2.0f;
        constexpr f32 kJunctionOuter = 6.0f;
        constexpr u32 kPlaceTries = 12;

        [[nodiscard]] u64 Mix(u64 value)
        {
            value += 0x9E3779B97F4A7C15ull;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        [[nodiscard]] Waypoint Snow(f32 x, f32 z)
        {
            return { { x, 0.0f, z }, 0.0f };
        }

        [[nodiscard]] Waypoint Built(f32 x, f32 y, f32 z)
        {
            return { { x, y, z }, 1.0f };
        }

        // On the polyline itself, corners sharp.
        [[nodiscard]] Waypoint OnLine(const Way& way, f32 distance)
        {
            if (way.Count == 0)
                return {};
            distance = std::clamp(distance, 0.0f, way.Length());
            u32 next = 1;
            while (next + 1 < way.Count && way.Along[next] < distance)
                ++next;
            if (way.Count == 1)
                return way.Points[0];
            const f32 span = way.Along[next] - way.Along[next - 1];
            const f32 f = span > 0.0f ? (distance - way.Along[next - 1]) / span : 0.0f;
            return { glm::mix(way.Points[next - 1].At, way.Points[next].At, f), glm::mix(way.Points[next - 1].Floor, way.Points[next].Floor, f) };
        }

        [[nodiscard]] f32 WaveDelay(u32 behind)
        {
            return std::min(kWaveMost, kWavePerPlace * static_cast<f32>(behind));
        }

        // A seat somebody was offered and did not take.
        struct Miss
        {
            f64 First = -1.0; // the pass of the first carrier that offered one; negative: none did
            u32 Slot = 0;
            [[nodiscard]] bool Same(const Miss& other) const
            {
                return Slot == other.Slot && std::abs(First - other.First) < 1.0e-6;
            }
        };

        // The seat the queue's front was first offered before `now`, if it still waits
        // because it missed one. The simulation does not record it, but what it does
        // record allows only one answer nearly always: walk back from the credit of now,
        // seat by seat, over the carriers whose riders are still on the line. Each seat
        // was either taken by the next rider or missed by whoever was then in front, and
        // the credit stays in [0, 100). Taken for granted: a rider already on the line
        // had no empty seats before it. On a line too short to decide it, `before`, the
        // departures as last shown, does.
        [[nodiscard]] Miss MissedByFront(const Lifts::Lift& lift, const Lifts::Machine& machine, bool disruption, u64 now, u32 rideSeconds,
                                         u64 tickSeconds, std::span<const Departure> before)
        {
            if (!disruption || lift.QueueLength() == 0 || tickSeconds == 0)
                return {};
            const Lifts::Rider& front = lift.Queue[static_cast<i32>(lift.QueueHead)];
            const auto shareOf = [&](const Lifts::Rider& rider)
            { return machine.LoadingPercent[static_cast<u32>(rider.Level)]; };
            if (lift.LoadCredit < shareOf(front))
                return {}; // the last seat offered was taken

            struct State
            {
                u32 Credit = 0;
                u32 Share = 0;     // of whoever is in front
                bool Front = true; // which is the queue's front still
                Miss Offer;
                // Whether the front was in the queue when its first tick loaded: only the
                // second that tick began in leaves it open.
                enum class Came : u8
                {
                    Open,
                    Before,
                    After
                } When = Came::Open;
                i32 Left = 0;           // riders of this carrier yet to be seated
                bool OnlyEmpty = false; // no seat of this carrier was offered so far
            };
            constexpr u32 kCarriers = 64;
            const u64 interval = machine.IntervalMs;
            const u64 phase = lift.CarrierPhaseMs % machine.IntervalMs;
            TArray<State> states;
            states.Add({ lift.LoadCredit, shareOf(front), true, {}, State::Came::Open, 0, false });
            i32 last = lift.Line.Num() - 1;
            u32 seen = 0;
            for (; seen < kCarriers; ++seen)
            {
                const u64 age = phase + seen * interval;
                if (age > now * 1'000)
                    break;
                const u64 arrives = (now * 1'000 - age) / 1'000 + rideSeconds;
                // Its riders are off the line, or a line that changed holds them up.
                if (arrives <= now || (last >= static_cast<i32>(lift.LineHead) && lift.Line[last].Since > arrives))
                    break;
                i32 first = last;
                while (first >= static_cast<i32>(lift.LineHead) && lift.Line[first].Since == arrives)
                    --first;
                // A tick loads who was in the queue when it began. A guest who joins in its
                // first second comes after that, with the same Since.
                const u64 begun = (age / (tickSeconds * 1'000) + 1) * tickSeconds;
                const bool surely = front.Since + begun < now;
                const bool perhaps = front.Since + begun <= now;
                const f64 pass = static_cast<f64>(now) - static_cast<f64>(age) * 0.001;
                TArray<State> open(states);
                for (State& state : open)
                {
                    state.Left = last - first;
                    state.OnlyEmpty = true;
                }
                for (u32 slot = machine.CarrierCapacity; slot-- > 0;)
                {
                    TArray<State> earlier;
                    for (const State& state : open)
                    {
                        if (state.Front && !surely && state.When != State::Came::Before && state.OnlyEmpty)
                        {
                            State empty = state;
                            empty.When = State::Came::After;
                            earlier.Add(empty);
                        }
                        if ((!state.Front || (perhaps && state.When != State::Came::After)) && state.Credit >= state.Share)
                        {
                            State missed = state;
                            missed.Credit -= state.Share;
                            missed.OnlyEmpty = false;
                            if (state.Front)
                            {
                                missed.Offer = { pass, slot };
                                missed.When = State::Came::Before;
                            }
                            earlier.Add(missed);
                        }
                        if (state.Left > 0)
                        {
                            const u32 share = shareOf(lift.Line[first + state.Left]);
                            if (state.Credit < share)
                                earlier.Add({ state.Credit + 100 - share, share, false, state.Offer, state.When, state.Left - 1, false });
                        }
                    }
                    open = std::move(earlier);
                }
                TArray<State> kept;
                for (const State& state : open)
                {
                    const bool known = std::ranges::any_of(kept, [&](const State& other)
                                                           { return state.Credit == other.Credit && state.Share == other.Share && state.Front == other.Front && state.When == other.When && state.Offer.Same(other.Offer); });
                    if (state.Left == 0 && !known)
                        kept.Add(state);
                }
                if (kept.IsEmpty())
                    break;
                states = std::move(kept);
                last = first;
                if (std::ranges::all_of(states, [&](const State& state)
                                        { return !state.Front && state.Offer.Same(states[0].Offer); }))
                {
                    ++seen;
                    break;
                }
            }
            if (seen == 0)
                return {};
            Miss shown;
            for (const Departure& departure : before)
            {
                if (departure.Rider == front.Id && departure.First <= static_cast<f64>(now) - static_cast<f64>(phase) * 0.001 + 1.0e-6)
                    shown = { departure.First, departure.Slot };
            }
            const auto agrees = std::ranges::find_if(states, [&](const State& state)
                                                     { return state.Offer.Same(shown); });
            return agrees == states.end() ? states[0].Offer : agrees->Offer;
        }

        // How the queue widens at its `ahead`-th place: 0 the head's files, 1 all four.
        [[nodiscard]] f32 Widened(f32 ahead)
        {
            return Ease((ahead - kWidenFrom) / (kWidenTo - kWidenFrom));
        }
    } // namespace

    f32 Ease(f32 x)
    {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }

    f32 MixAngle(f32 from, f32 to, f32 weight)
    {
        return from + std::remainder(to - from, kTwoPi) * weight;
    }

    f32 Unit(u64 id, u64 salt)
    {
        return static_cast<f32>(Mix(id ^ (salt * 0xD6E8FEB86659FD93ull)) >> 40) / static_cast<f32>(1ull << 24);
    }

    glm::vec3 TowedOver(f32 slope, const glm::vec3& forward, f32 up, f32 left)
    {
        constexpr f32 uprightMetres = 4.0f;
        const f32 tilted = slope * Ease(std::min(up, left) / uprightMetres);
        return glm::normalize(glm::vec3(-forward.x * tilted, 1.0f, -forward.z * tilted));
    }

    Kind KindOf(const Lifts::Machine& machine)
    {
        return machine.Aerial ? Kind::Chair : machine.CarrierCapacity > 1 ? Kind::TBar
                                                                          : Kind::RopeTow;
    }

    void Way::Add(const Waypoint& point)
    {
        OLO_CORE_ASSERT(Count < Points.size(), "A way has at most eight points");
        if (Count >= Points.size())
            return;
        Along[Count] = Count ? Along[Count - 1] + glm::distance(Points[Count - 1].At, point.At) : 0.0f;
        Points[Count++] = point;
    }

    Stance Way::At(f32 distance) const
    {
        const f32 length = Length();
        distance = std::clamp(distance, 0.0f, length);
        // Between the points this far to either side; none left at the ends.
        const f32 reach = std::min({ kCornerRadius, distance, length - distance });
        const Waypoint back = OnLine(*this, distance - reach);
        const Waypoint front = OnLine(*this, distance + reach);
        Stance out;
        out.At = 0.5f * (back.At + front.At);
        out.Floor = 0.5f * (back.Floor + front.Floor);
        const f32 step = std::max(reach, 0.05f);
        const glm::vec3 heading = OnLine(*this, distance + step).At - OnLine(*this, distance - step).At;
        if (glm::length(glm::vec2(heading.x, heading.z)) > 1e-4f)
            out.Yaw = std::atan2(heading.x, heading.z);
        return out;
    }

    Valley PlanValley(const Lifts::Machine& machine, f32 halfGauge)
    {
        Valley plan;
        plan.Type = KindOf(machine);
        plan.Seats = std::max(machine.CarrierCapacity, 1u);
        plan.RopeSpeed = std::max(static_cast<f32>(machine.RopeSpeedMm) * 0.001f, 0.1f);
        plan.HalfGauge = halfGauge;
        plan.HeadSpread = plan.Seats > 1 ? 0.35f : 0.0f;
        const f32 g = halfGauge;
        switch (plan.Type)
        {
            case Kind::TBar:
                // Past the hut's door step, between the wheel and the portal's leg.
                plan.CarrierForward = 0.12f;
                plan.TakeSeconds = 1.2f;
                plan.Mark = { g, 0.0f, g + 0.8f };
                plan.Queue.Add(Snow(g + 0.25f, -1.2f));
                plan.Queue.Add(Snow(g + 0.60f, -2.4f));
                plan.Queue.Add(Snow(g + 1.10f, -3.6f));
                plan.Queue.Add(Snow(g + 2.10f, -6.5f));
                plan.Queue.Add(Snow(g + 2.10f, -400.0f));
                plan.Path.Add(Snow(g + 0.25f, -1.2f));
                plan.Path.Add(Snow(g + 0.20f, 0.6f));
                plan.Path.Add(Snow(g + 0.85f, g + 0.6f));
                plan.Attendant = { g - 0.95f, 0.0f, g + 0.4f };
                plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                plan.Footprint = { -3.2f, -5.4f, 3.2f, 3.8f };
                break;
            case Kind::RopeTow:
                // Between the wheel and the planks.
                plan.CarrierForward = -0.26f;
                plan.TakeSeconds = 1.0f;
                plan.Mark = { g, 0.0f, 2.2f };
                plan.Queue.Add(Snow(g + 0.42f, -1.4f));
                plan.Queue.Add(Snow(g + 0.60f, -3.2f));
                plan.Queue.Add(Snow(g + 1.90f, -6.5f));
                plan.Queue.Add(Snow(g + 1.90f, -400.0f));
                plan.Path.Add(Snow(g + 0.42f, -1.4f));
                plan.Path.Add(Snow(g + 0.42f, 1.2f));
                plan.Path.Add(Snow(g + 1.05f, 2.6f));
                plan.Attendant = { g - 0.75f, 0.0f, 2.5f };
                plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                plan.Footprint = { -2.4f, -3.9f, 1.9f, 1.7f };
                break;
            case Kind::Chair:
                plan.CarrierForward = -0.42f;
                plan.TakeSeconds = 0.8f;
                if (plan.Seats > 1)
                {
                    // In at the side door, up the steps to the deck, out through the open front.
                    plan.Mark = { g, 1.06f, 2.3f };
                    plan.MarkFloor = 1.0f;
                    plan.Queue.Add(Snow(4.9f, 0.4f));
                    plan.Queue.Add(Snow(5.3f, -1.6f));
                    plan.Queue.Add(Snow(6.4f, -5.0f));
                    plan.Queue.Add(Snow(6.4f, -400.0f));
                    plan.Path.Add(Snow(4.9f, 0.4f));
                    plan.Path.Add(Snow(4.2f, 0.73f));
                    plan.Path.Add(Built(3.4f, 0.46f, 0.73f));
                    plan.Path.Add(Built(2.6f, 0.46f, 0.80f));
                    plan.Path.Add(Built(2.6f, 1.06f, 1.50f));
                    plan.Path.Add(Built(2.75f, 1.06f, 2.10f));
                    plan.Attendant = { 1.25f, 1.06f, 3.0f };
                    plan.AttendantFloor = 1.0f;
                    plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                    plan.Footprint = { -3.8f, -3.8f, 4.3f, 3.8f };
                }
                else
                {
                    // Round to the front edge and up its two steps.
                    plan.Mark = { g, 0.62f, 2.5f };
                    plan.MarkFloor = 1.0f;
                    plan.Queue.Add(Snow(3.3f, 5.0f));
                    plan.Queue.Add(Snow(3.6f, 2.0f));
                    plan.Queue.Add(Snow(4.4f, -3.0f));
                    plan.Queue.Add(Snow(4.4f, -400.0f));
                    plan.Path.Add(Snow(3.3f, 5.0f));
                    plan.Path.Add(Snow(1.9f, 5.2f));
                    plan.Path.Add(Built(1.75f, 0.62f, 4.1f));
                    plan.Path.Add(Built(1.85f, 0.62f, 2.7f));
                    plan.Attendant = { 0.45f, 0.62f, 3.3f };
                    plan.AttendantFloor = 1.0f;
                    plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                    plan.Footprint = { -6.4f, -2.9f, 2.4f, 4.9f };
                }
                break;
        }
        return plan;
    }

    f32 QueueDistance(const Valley& plan, f32 ahead)
    {
        // Metres a place takes: a file's spacing over the files side by side,
        // summed from the head. x^3 - x^4/2 is the integral of Ease.
        const f32 head = kFileSpacing / static_cast<f32>(std::clamp(plan.Seats, 1u, 2u));
        constexpr f32 tail = kFileSpacing / static_cast<f32>(kFiles);
        constexpr f32 span = kWidenTo - kWidenFrom;
        ahead = std::max(ahead, 0.0f);
        const f32 x = std::clamp((ahead - kWidenFrom) / span, 0.0f, 1.0f);
        const f32 widened = span * (x * x * x - 0.5f * x * x * x * x) + std::max(ahead - kWidenTo, 0.0f);
        return head * ahead + (tail - head) * widened;
    }

    Stance QueuePlace(const Valley& plan, u64 ordinal, f32 ahead, glm::vec2 look)
    {
        // Neighbours in the order stand in different files, and a file keeps its
        // side where four become two.
        constexpr std::array<f32, kFiles> kOrder{ -1.5f, 0.5f, -0.5f, 1.5f };
        const f32 widened = Widened(ahead);
        const f32 file = kFileWidth * kOrder[ordinal % kFiles];
        const f32 atHead = ordinal % 2 == 0 ? -plan.HeadSpread : plan.HeadSpread;
        // Nobody is untidy at the very front: it is where the way in begins.
        const f32 untidy = std::clamp(0.5f * ahead, 0.0f, 1.0f);
        const f32 across = glm::mix(atHead, file, widened) + untidy * kUntidyAcross * (look.x - 0.5f);
        const f32 distance = QueueDistance(plan, ahead) + untidy * kUntidyAlong * (look.y - 0.5f);
        Stance middle = plan.Queue.At(distance);
        // A queue longer than its way goes straight on: nobody stands in another at its end.
        if (const f32 beyond = distance - plan.Queue.Length(); beyond > 0.0f && plan.Queue.Count > 1)
        {
            const glm::vec3 along = plan.Queue.Points[plan.Queue.Count - 1].At - plan.Queue.Points[plan.Queue.Count - 2].At;
            middle.At += beyond * glm::normalize(along);
        }
        Stance out = middle;
        out.Yaw = middle.Yaw + std::numbers::pi_v<f32>; // the way runs backwards
        out.At.x += across * std::cos(out.Yaw);
        out.At.z -= across * std::sin(out.Yaw);
        out.Yaw = std::remainder(out.Yaw + untidy * kUntidyYaw * (0.5f * (look.x + look.y) - 0.5f), kTwoPi);
        return out;
    }

    f32 SeatAcross(Kind kind, u32 seats, u32 seat)
    {
        if (kind == Kind::RopeTow)
            return 0.29f;
        return seats > 1 ? (seat == 0 ? -0.28f : 0.28f) : 0.0f;
    }

    f32 LeadSeconds(const Valley& plan, u32 slot)
    {
        // One more place's length than the way itself: the second of two starts there.
        const f32 walk = (plan.Path.Length() + 1.0f) / kWalkSpeed;
        return kBesideBefore + walk - (slot ? kSecondLater : 0.0f);
    }

    f32 ForgottenAfterSeconds()
    {
        return kWaveMost + kShuffleSeconds + kFidgetSeconds;
    }

    TArray<Departure> Forecast(const Lifts::Lift& lift, const Lifts::Machine& machine, const Valley& plan, bool disruption,
                               u64 now, u32 rideSeconds, f64 time, f64 horizon, std::span<const Joiner> joining, u64 tickSeconds,
                               std::span<const Departure> before)
    {
        TArray<Departure> out;
        const u32 queued = lift.QueueLength();
        const u32 waiting = queued + static_cast<u32>(joining.size());
        if (waiting == 0 || machine.IntervalMs == 0 || machine.CarrierCapacity == 0)
            return out;
        const u32 phase = lift.CarrierPhaseMs % machine.IntervalMs;
        const u32 seats = machine.CarrierCapacity;
        u32 credit = lift.LoadCredit;
        u32 index = 0;
        // The front rider may have missed a seat before now: then it already waits by
        // the mark.
        const Miss missed = MissedByFront(lift, machine, disruption, now, rideSeconds, tickSeconds, before);
        f64 offered = missed.First;
        u32 offeredSlot = missed.Slot;
        for (u64 ms = machine.IntervalMs - phase;; ms += machine.IntervalMs)
        {
            const f64 pass = static_cast<f64>(now) + static_cast<f64>(ms) * 0.001;
            // Somebody already offered a seat is followed to the seat it gets.
            if (offered < 0.0 && pass - LeadSeconds(plan, 0) > time + horizon)
                break;
            u32 boarded = 0;
            for (u32 slot = 0; slot < seats && index < waiting; ++slot)
            {
                Lifts::Rider front;
                if (index < queued)
                    front = lift.Queue[static_cast<i32>(lift.QueueHead + index)];
                else
                {
                    const Joiner& joiner = joining[index - queued];
                    // A carrier at the very end of a tick still belongs to it.
                    if (ms <= (joiner.From - now) * 1'000)
                        break;
                    front = { joiner.Id, joiner.Since, joiner.Level };
                }
                if (offered < 0.0)
                {
                    offered = pass;
                    offeredSlot = slot;
                }
                const u32 share = disruption ? machine.LoadingPercent[static_cast<u32>(front.Level)] : 100u;
                credit += share;
                if (credit < 100)
                {
                    // A share of 0 would never board anybody.
                    if (share == 0)
                        return out;
                    continue;
                }
                credit -= 100;
                out.Add({ front.Id, offered, pass, offered - LeadSeconds(plan, offeredSlot), boarded, offeredSlot });
                offered = -1.0;
                ++boarded;
                ++index;
            }
            if (index >= waiting)
                break;
        }
        return out;
    }

    f32 Ahead(std::span<const Departure> departures, u32 index, f64 time)
    {
        f32 ahead = static_cast<f32>(index);
        const u32 count = std::min(index, static_cast<u32>(departures.size()));
        for (u32 k = 0; k < count; ++k)
        {
            const f64 since = time - departures[k].Leave - WaveDelay(index - k);
            if (since <= 0.0)
                continue;
            ahead -= since >= kShuffleSeconds ? 1.0f : Ease(static_cast<f32>(since) / kShuffleSeconds);
        }
        return std::max(ahead, 0.0f);
    }

    f64 StandsUntil(std::span<const Departure> departures, u32 index, f64 from)
    {
        f64 until = index < departures.size() ? departures[index].Leave : std::numeric_limits<f64>::max();
        const u32 count = std::min(index, static_cast<u32>(departures.size()));
        for (u32 k = 0; k < count; ++k)
        {
            const f64 start = departures[k].Leave + WaveDelay(index - k);
            if (start + kShuffleSeconds > from)
                until = std::min(until, std::max(start, from));
        }
        return until;
    }

    namespace
    {
        // The short scenes of the waiting clips, a half of one each, and how often
        // each is played (they add up to 1). Between the two Linger phases a
        // scene can go to and fro for as long as one likes: so one leans on its
        // poles while the next stands on one leg (LINGER in people_motion.py).
        struct Pastime
        {
            Pose Look = Pose::Wait;
            f32 From = 0.0f;
            f32 Often = 0.0f;
            f32 LingerFrom = 0.0f;
            f32 LingerTo = 0.0f;

            // Seconds for once there and back.
            [[nodiscard]] f64 Turn() const
            {
                return 2.0 * static_cast<f64>(LingerTo - LingerFrom) * kClipSeconds;
            }
        };
        constexpr std::array<Pastime, 4> kPastimes{ {
            { Pose::Wait, 0.0f, 0.34f, 0.24f, 0.31f },
            { Pose::Wait, 0.5f, 0.30f, 0.60f, 0.69f },
            { Pose::WaitCold, 0.0f, 0.19f },
            { Pose::WaitCold, 0.5f, 0.17f },
        } };
        // Two neighbours play one half each.
        constexpr Pastime kTells{ Pose::WaitTalk, 0.0f };
        constexpr Pastime kListens{ Pose::WaitTalk, 0.5f };

        // What a person is at, or was last at, when it began, and how often it goes to and fro.
        struct Episode
        {
            f64 Start = 0.0;
            Pastime What;
            u32 Turns = 0;

            [[nodiscard]] f64 End() const
            {
                return Start + kFidgetSeconds + Turns * What.Turn();
            }
        };

        [[nodiscard]] Episode EpisodeAt(u64 person, f64 time)
        {
            const f64 every = kFidgetEvery + kFidgetMore * Unit(person, 23);
            const f64 cycle = std::floor(time / every + Unit(person, 24));
            const u64 turn = person ^ static_cast<u64>(static_cast<i64>(cycle));
            Episode out{ (cycle - Unit(person, 24)) * every, kPastimes.back() };
            // Everybody has a way to stand that they mostly come back to.
            f32 pick = Unit(turn, 26) < kOwnWay ? Unit(person, 27) : Unit(turn, 25);
            for (const Pastime& pastime : kPastimes)
            {
                if (pick < pastime.Often)
                {
                    out.What = pastime;
                    break;
                }
                pick -= pastime.Often;
            }
            // Over before the next one begins.
            if (const f64 once = out.What.Turn(); once > 0.0)
                out.Turns = static_cast<u32>((every - kFidgetPause - kFidgetSeconds) * (0.5 + 0.5 * Unit(turn, 28)) / once);
            return out;
        }

        void Play(const Episode& episode, f64 time, Moment& out)
        {
            const Pastime& what = episode.What;
            const f64 wide = 0.5 * what.Turn() / kClipSeconds;
            const f64 at = (time - episode.Start) / kClipSeconds;
            const f64 inside = at - static_cast<f64>(what.LingerFrom - what.From);
            out.Look = what.Look;
            out.Into = time - episode.Start;
            if (episode.Turns == 0 || inside <= 0.0)
                out.Share = what.From + static_cast<f32>(at);
            else if (inside >= (2 * episode.Turns + 1) * wide)
                out.Share = what.From + static_cast<f32>(at - 2 * episode.Turns * wide);
            else
            {
                const f64 turn = std::fmod(inside, 2.0 * wide);
                out.Share = what.LingerFrom + static_cast<f32>(turn <= wide ? turn : 2.0 * wide - turn);
            }
        }

        // Of a row of four the two in the inner files talk: they stand closest side by side.
        // The later one has the other on its left hand (QueuePlace), and tells.
        [[nodiscard]] bool Tells(u64 ordinal)
        {
            return ordinal % kFiles == 2;
        }

        // The talk in this cycle of the pair's own clock, whether or not the row will let
        // them have it. Both work out the same one.
        [[nodiscard]] std::optional<Episode> TalkIn(u64 ordinal, f64 together, i64 cycle)
        {
            if (!LaterOfTwo(ordinal))
                return std::nullopt;
            const Episode talk{ (static_cast<f64>(cycle) + Unit(ordinal / kFiles, 29)) * kTalkEvery, Tells(ordinal) ? kTells : kListens };
            return talk.Start < together + kTalkAfter ? std::nullopt : std::optional(talk);
        }
    } // namespace

    std::optional<u64> LaterOfTwo(u64 ordinal)
    {
        if (Tells(ordinal))
            return ordinal;
        return ordinal % kFiles == 1 ? std::optional(ordinal + 1) : std::nullopt;
    }

    void PassTheTime(u64 person, f64 seconds, Moment& out, f64 from, f64 until)
    {
        if (const Episode episode = EpisodeAt(person, seconds); episode.Start >= from && episode.End() <= until && seconds >= episode.Start && seconds < episode.End())
            Play(episode, seconds, out);
    }

    Moment Waiting(const Valley& plan, std::span<const Departure> departures, u32 index, u64 ordinal, u64 rider, f64 time, const Row& row)
    {
        Moment out;
        const glm::vec2 look{ Unit(rider, 21), Unit(rider, 22) };
        const Departure* own = index < departures.size() ? &departures[index] : nullptr;
        if (!own || time < own->Leave)
        {
            const f32 ahead = Ahead(departures, index, time);
            out.Place = QueuePlace(plan, ordinal, ahead, look);
            const f32 step = ahead - std::floor(ahead);
            if (step > 1e-4f && step < 1.0f - 1e-4f)
            {
                out.Look = Pose::Shuffle;
                out.Share = 1.0f - step; // forward as the places ahead empty
                return out;
            }
            // While the row stands still it talks to its neighbour or does something of its own.
            // This is worked out anew each frame and must come out the same while it lasts, so
            // no scene lingers here: `departures` knows only 5 s ahead, and it forgets a rider
            // who has boarded, with the move of the row that rider caused (ForgottenAfterSeconds).
            if (!row.Foreseen)
                return out;
            Episode scene = EpisodeAt(rider, time);
            scene.Turns = 0;
            bool free = true;
            const auto cycle = static_cast<i64>(std::floor(time / kTalkEvery));
            for (const i64 each : { cycle - 1, cycle, cycle + 1 })
            {
                const auto talk = TalkIn(ordinal, row.Together, each);
                if (!talk)
                    continue;
                if (time < talk->Start || time >= talk->End())
                {
                    // No scene runs into a talk, had or not: that is known too late.
                    free = free && (talk->End() <= scene.Start || talk->Start >= scene.End());
                    continue;
                }
                if (Tells(ordinal) && index == 0)
                    return out; // the other one has boarded
                const u32 first = Tells(ordinal) ? index - 1 : index;
                // Near the head one of them has the other behind it.
                const bool abreast = Widened(Ahead(departures, first, talk->Start)) >= 0.5f;
                if (abreast && std::min(StandsUntil(departures, first, talk->Start), StandsUntil(departures, first + 1, talk->Start)) >= talk->End())
                    Play(*talk, time, out);
                return out;
            }
            if (free && time < scene.End() && StandsUntil(departures, index, scene.Start) >= scene.End())
                Play(scene, time, out);
            return out;
        }

        // From its place to the one beside the mark.
        const f32 left = Ahead(departures, index, own->Leave);
        const Stance from = QueuePlace(plan, ordinal, left, look);
        const f32 across = SeatAcross(plan.Type, plan.Seats, own->Seat);
        // Two abreast all the way, each on the side its file in the queue has, and
        // one a little ahead of the other beside the mark. By its number, not its
        // seat: one who missed a seat is still there when the next in line comes,
        // and neighbours in the order never share a place.
        const f32 side = plan.Seats > 1 ? (ordinal % 2 == 0 ? -1.0f : 1.0f) : 0.0f;
        const f64 arrive = own->First - kBesideBefore + (own->Slot ? kSecondLater : 0.0f);
        const f64 stepIn = own->Pass - kStepInFrom;
        const auto abreast = [&](Stance at, f32 weight)
        {
            const f32 aside = side * kAbreast * weight;
            at.At.x += aside * std::cos(at.Yaw);
            at.At.z -= aside * std::sin(at.Yaw);
            return at;
        };
        const glm::vec3 ahead(0.0f, 0.0f, -side * kBesideSpread);
        if (time < arrive)
        {
            Way way;
            way.Add({ from.At, from.Floor });
            for (u32 i = 0; i < plan.Path.Count; ++i)
                way.Add(plan.Path.Points[i]);
            const f32 length = way.Length();
            const f32 share = Ease(static_cast<f32>((time - own->Leave) / (arrive - own->Leave)));
            const f32 gone = share * length;
            out.Place = abreast(way.At(gone), Ease(gone));
            out.Place.At += ahead * Ease((gone - length + kLastSteps) / kLastSteps);
            // Turn out of the row at the start and to the line at the end.
            out.Place.Yaw = MixAngle(from.Yaw, out.Place.Yaw, Ease(gone / 0.6f));
            out.Place.Yaw = MixAngle(out.Place.Yaw, 0.0f, Ease((gone - length + 0.7f) / 0.7f));
            // Whole strides, and the first goes on from the shuffle it was in.
            const f32 begun = 1.0f - (left - std::floor(left));
            const f32 strides = std::ceil(begun + length / kStride);
            const f32 phase = glm::mix(begun, strides, share);
            out.Look = Pose::Shuffle;
            out.Share = phase - std::floor(phase);
            return out;
        }
        const Stance end = abreast(plan.Path.At(plan.Path.Length()), 1.0f);
        const glm::vec3 beside = end.At + ahead;
        const f32 besideFloor = end.Floor;
        const f32 step = static_cast<f32>((time - stepIn) / (kStepInFrom - kStepInTo));
        const f32 share = Ease(step);
        out.Place.At = glm::mix(beside, plan.Mark + glm::vec3(across, 0.0f, 0.0f), share);
        out.Place.Floor = glm::mix(besideFloor, plan.MarkFloor, share);
        if (step > 0.0f && step < 1.0f)
        {
            out.Look = Pose::Shuffle;
            out.Share = share;
        }
        else if (step >= 1.0f)
        {
            const Moment ready = Taking(plan, own->Seat, time - own->Pass, -1.0e6f);
            out.Look = ready.Look;
            out.Share = ready.Share;
        }
        return out;
    }

    Moment Taking(const Valley& plan, u32 seat, f64 since, f32 carried)
    {
        Moment out;
        const f32 reach = plan.TakeReach();
        // The carrier comes up from behind at the rope's speed. The rider starts
        // one reach before it arrives and has its speed when they meet, one
        // reach past the mark: the gap closes without a step in place or speed.
        const f32 s = std::clamp((carried - (plan.Mark.z - reach)) / (2.0f * reach), 0.0f, 1.0f);
        out.Place.At = plan.Mark + glm::vec3(SeatAcross(plan.Type, plan.Seats, seat), 0.0f, reach * s * s);
        out.Place.Floor = plan.MarkFloor;
        out.Carried = s;
        out.Look = plan.Type == Kind::Chair ? Pose::BoardChair : Pose::BoardBar;
        out.Share = s > 0.0f ? 0.5f + 0.5f * s : 0.5f * std::clamp(static_cast<f32>((since + kStepInTo) / (kStepInTo - kReadyAt)), 0.0f, 1.0f);
        return out;
    }

    f32 AttendantShare(const Valley& plan, f64 since, f64 until, f64 time)
    {
        // The rider and the carrier meet this long after it passed the wheel; the
        // hand goes up a little before.
        const f64 meet = (plan.Mark.z - plan.CarrierForward) / plan.RopeSpeed;
        const f64 up = meet - kHelpBefore;
        for (const f64 passed : { since, -until })
        {
            const f64 help = (passed - up) / kHelpSeconds;
            if (help > 0.0 && help < 1.0)
                return 0.5f + 0.5f * static_cast<f32>(help);
        }
        // Otherwise a look round, begun only where it can be finished: right
        // after helping, or by the clock while nobody comes.
        const f64 rested = since - up - kHelpSeconds;
        const f64 left = until + up;
        const auto look = [&](f64 begun) -> f32
        {
            const bool fits = begun >= 0.0 && begun < kFidgetSeconds && left + begun >= kFidgetSeconds;
            return fits ? 0.5f * static_cast<f32>(begun / kFidgetSeconds) : 0.0f;
        };
        if (rested < kFidgetSeconds)
            return look(rested);
        const f64 begun = std::fmod(time, static_cast<f64>(kFidgetEvery));
        return rested - begun >= kFidgetSeconds ? look(begun) : 0.0f;
    }

    f32 BarDrawn(f32 along)
    {
        return Ease(along / kBarDownMetres);
    }

    Summit PlanSummit(const Lifts::Machine& machine, f32 halfGauge)
    {
        Summit plan;
        plan.Type = KindOf(machine);
        plan.RopeSpeed = std::max(static_cast<f32>(machine.RopeSpeedMm) * 0.001f, 0.1f);
        plan.HalfGauge = halfGauge;
        const f32 g = halfGauge;
        switch (plan.Type)
        {
            case Kind::TBar:
                // Under the notice, then out between the portals.
                plan.Release = -1.2f;
                plan.Path.Add(Snow(g, plan.Release));
                plan.Path.Add(Snow(g, 0.2f));
                plan.Path.Add(Snow(g + 1.1f, 0.85f));
                plan.Path.Add(Snow(g + 3.2f, 1.1f));
                plan.Footprint = { -3.2f, -3.4f, 3.2f, 4.5f };
                break;
            case Kind::RopeTow:
                // Past the notice, out before the cord that stops the engine.
                plan.Release = -3.2f;
                plan.Path.Add(Snow(g + 0.29f, plan.Release));
                plan.Path.Add(Snow(g + 0.29f, -2.2f));
                plan.Path.Add(Snow(g + 1.0f, -1.55f));
                plan.Path.Add(Snow(g + 3.0f, -1.3f));
                plan.Footprint = { -1.8f, -2.8f, 2.4f, 4.1f };
                break;
            case Kind::Chair:
                if (machine.CarrierCapacity > 1)
                {
                    plan.Release = -2.6f;
                    plan.Path.Add(Built(g, 1.06f, plan.Release));
                    plan.Path.Add(Built(g + 0.2f, 1.06f, -2.2f));
                    plan.Path.Add(Built(3.4f, 1.06f, -2.08f));
                    plan.Path.Add(Snow(5.95f, -2.08f));
                    plan.Path.Add(Snow(7.4f, -2.0f));
                    plan.Footprint = { -3.8f, -3.6f, 6.0f, 5.0f };
                }
                else
                {
                    plan.Release = -3.5f;
                    plan.Path.Add(Built(g, 0.62f, plan.Release));
                    plan.Path.Add(Built(g + 0.2f, 0.62f, -3.2f));
                    plan.Path.Add(Built(2.55f, 0.62f, -3.12f));
                    plan.Path.Add(Snow(4.7f, -3.12f));
                    plan.Path.Add(Snow(6.2f, -3.1f));
                    plan.Footprint = { -1.3f, -4.4f, 5.0f, 3.8f };
                }
                break;
        }
        plan.Clear = plan.Path.Points[plan.Path.Count - 1].At;
        return plan;
    }

    Moment Leaving(const Summit& plan, u32 seats, u32 seat, f64 since)
    {
        Moment out;
        const f32 stop = plan.ExitSeconds();
        const f32 t = std::clamp(static_cast<f32>(since), 0.0f, stop);
        const f32 gone = plan.RopeSpeed * t - 0.5f * plan.RopeSpeed * t * t / std::max(stop, 0.01f);
        out.Place = plan.Path.At(gone);
        // The way starts on the rope's own line, where the rope tow's rider already stands beside it.
        const f32 apart = plan.Type == Kind::RopeTow ? 0.0f : SeatAcross(plan.Type, seats, seat);
        // It leaves the line facing along it.
        const f32 heading = out.Place.Yaw * Ease(gone / 0.6f);
        out.Place.At.x += apart * std::cos(heading);
        out.Place.At.z -= apart * std::sin(heading);
        out.Place.Yaw = heading;
        out.Look = plan.Type == Kind::Chair ? Pose::BoardChair : Pose::BoardBar;
        out.Share = 1.0f - std::clamp(static_cast<f32>(since) / kLeaveSeconds, 0.0f, 1.0f);
        if (since >= kLeaveSeconds)
            out.Look = Pose::Stand;
        return out;
    }

    Stance ClearPlace(const Summit& plan, u32 seats, u32 seat)
    {
        return Leaving(plan, seats, seat, plan.ExitSeconds()).Place;
    }

    Way WayToQueue(const Valley& plan, glm::vec2 from, glm::vec2 to)
    {
        const glm::vec4& built = plan.Footprint;
        const glm::vec2 place = to;
        constexpr f32 clear = 0.3f;   // nobody brushes the wall
        constexpr f32 corner = 1.0f;  // and corners are taken this wide
        constexpr f32 inFront = 8.0f; // metres of detour that are better than crossing the line
        const auto blocked = [&](glm::vec2 a, glm::vec2 b)
        {
            f32 enter = 0.0f, leave = 1.0f;
            for (i32 axis = 0; axis < 2; ++axis)
            {
                const f32 low = built[axis] - clear, high = built[axis + 2] + clear;
                const f32 way = b[axis] - a[axis];
                if (std::abs(way) < 1e-6f)
                {
                    if (a[axis] <= low || a[axis] >= high)
                        return false;
                    continue;
                }
                const f32 one = (low - a[axis]) / way, other = (high - a[axis]) / way;
                enter = std::max(enter, std::min(one, other));
                leave = std::min(leave, std::max(one, other));
            }
            return enter < leave;
        };
        const auto within = [&](glm::vec2 at)
        { return at.x > built.x - clear && at.y > built.y - clear && at.x < built.z + clear && at.y < built.w + clear; };
        for (f32 back = 0.0f; within(to) && back < 20.0f; back += 0.25f)
        {
            const auto gate = plan.Queue.At(back).At;
            if (!within({ gate.x, gate.z }))
                to = { gate.x, gate.z };
        }
        // Clockwise from behind on the left; the last two are in front.
        const std::array<glm::vec2, 4> corners{ glm::vec2(built.x - corner, built.y - corner), glm::vec2(built.z + corner, built.y - corner),
                                                glm::vec2(built.z + corner, built.w + corner), glm::vec2(built.x - corner, built.w + corner) };
        const auto price = [&](sizet at)
        { return at < 2 ? 0.0f : inFront; };
        f32 best = std::numeric_limits<f32>::max();
        std::array<sizet, 2> chosen{ 4, 4 };
        if (blocked(from, to))
        {
            for (sizet one = 0; one < 4; ++one)
            {
                if (blocked(from, corners[one]))
                    continue;
                if (const f32 length = glm::distance(from, corners[one]) + glm::distance(corners[one], to) + price(one); !blocked(corners[one], to) && length < best)
                {
                    best = length;
                    chosen = { one, 4 };
                }
                for (const sizet two : { (one + 1) % 4, (one + 3) % 4 })
                {
                    const f32 length = glm::distance(from, corners[one]) + glm::distance(corners[one], corners[two]) + glm::distance(corners[two], to) + price(one) + price(two);
                    if (!blocked(corners[two], to) && length < best)
                    {
                        best = length;
                        chosen = { one, two };
                    }
                }
            }
        }
        Way way;
        way.Add(Snow(from.x, from.y));
        for (const sizet at : chosen)
        {
            if (at < corners.size())
                way.Add(Snow(corners[at].x, corners[at].y));
        }
        way.Add(Snow(to.x, to.y));
        if (glm::distance(place, to) > 0.0f)
            way.Add(Snow(place.x, place.y));
        return way;
    }

    bool Area::Contains(glm::vec2 world) const
    {
        const glm::vec2 offset = world - Origin;
        const f32 z = glm::dot(offset, Forward);
        const f32 x = glm::dot(offset, glm::vec2(Forward.y, -Forward.x));
        return x > Bounds.x && z > Bounds.y && x < Bounds.z && z < Bounds.w;
    }

    void AddAreas(const Valley& plan, glm::vec2 origin, glm::vec2 forward, TArray<Area>& areas)
    {
        constexpr f32 room = 0.8f;
        const f32 g = plan.HalfGauge;
        areas.Add({ origin, forward, { plan.Footprint.x - room, plan.Footprint.y - room, plan.Footprint.z + room, plan.Footprint.w + room } });
        // The queue's four files along its way, and the line going up.
        f32 low = plan.Queue.Points[0].At.x;
        f32 high = low;
        for (u32 i = 1; i < plan.Queue.Count; ++i)
        {
            low = std::min(low, plan.Queue.Points[i].At.x);
            high = std::max(high, plan.Queue.Points[i].At.x);
        }
        constexpr f32 half = 1.5f * kFileWidth + 0.5f;
        areas.Add({ origin, forward, { low - half, -400.0f, high + half, plan.Queue.Points[0].At.z + room } });
        areas.Add({ origin, forward, { -g - 1.0f, 0.0f, g + 1.6f, 40.0f } });
    }

    void AddAreas(const Summit& plan, glm::vec2 origin, glm::vec2 forward, TArray<Area>& areas)
    {
        constexpr f32 room = 0.8f;
        const f32 g = plan.HalfGauge;
        areas.Add({ origin, forward, { plan.Footprint.x - room, plan.Footprint.y - room, plan.Footprint.z + room, plan.Footprint.w + room } });
        areas.Add({ origin, forward, { -g - 1.0f, -40.0f, g + 1.0f, 0.0f } });
        // Where the next riders come out.
        areas.Add({ origin, forward, { plan.Clear.x - 1.3f, plan.Clear.z - 1.3f, plan.Clear.x + 1.3f, plan.Clear.z + 1.3f } });
    }

    Place PlaceBeside(u64 guest, glm::vec2 node, std::span<const Area> areas)
    {
        const f32 inner = areas.empty() ? kJunctionInner : kRingInner;
        const f32 outer = areas.empty() ? kJunctionOuter : kRingOuter;
        Place out;
        for (u32 attempt = 0; attempt < kPlaceTries; ++attempt)
        {
            const f32 angle = kTwoPi * Unit(guest, 1 + 32ull * attempt);
            const f32 radius = glm::mix(inner, outer, Unit(guest, 2 + 32ull * attempt));
            out.Offset = { std::sin(angle) * radius, std::cos(angle) * radius };
            out.Yaw = std::remainder(angle + std::numbers::pi_v<f32> + 1.2f * (Unit(guest, 3) - 0.5f), kTwoPi);
            const bool taken = std::ranges::any_of(areas, [&](const Area& area)
                                                   { return area.Contains(node + out.Offset); });
            if (!taken)
                break;
        }
        return out;
    }
} // namespace Kestrel::LiftBoarding
