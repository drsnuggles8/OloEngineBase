#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <cmath>

namespace OloEngine::GroomCoatShadow
{
    // THE PER-FRAME COAT-VOLUME REBUILD BUDGET (#1594).
    //
    // A camera cut can move dozens of coats across a coat-LOD step in one
    // frame, and every one of them used to rebuild its volume in that frame:
    // ~44 coats at 40-50 ms each was the acceptance scene's 1-2 s cut hitch.
    // This caps the bakes a frame makes. A coat over the cap keeps drawing the
    // volume it already holds (its rebuild is deferred, and counted) and is
    // served on a later frame.
    //
    // NO STARVATION. A deferred coat waits in a queue ordered by the frame it
    // was first deferred. At the start of each frame the oldest PerFrame
    // waiters are RESERVED: only they, and newcomers while the frame still has
    // budget left after every unserved reservation, may rebuild. A newcomer
    // always ranks behind every waiter, so a coat that keeps being deferred
    // only moves forward and is served within ceil(position / PerFrame)
    // frames of being drawn. A waiter that stops asking (no longer drawn, or
    // its rebuild no longer needed) leaves the queue at the next frame. The
    // reservation is decided before the frame knows who will ask, so on the
    // frame a camera cuts away from waiting coats their reservations go unused
    // and the coats now in view wait one frame more; deciding inline, frame by
    // frame, cannot know the frame's requests in advance.
    //
    // A FORCED bake (Force) is one the caller must not defer -- a moving
    // coat's drift rebake, which a deferral would turn into a shadow sliding
    // off the coat. It always runs, is counted, and spends the budget like any
    // other, so on a frame of moving coats fewer other rebuilds run; only
    // forced bakes take a frame past PerFrame.
    //
    // Keys are the caller's, one per COAT, so a coat keeps its place in the
    // queue when what it needs changes while it waits (another LOD step).
    //
    // THE COST CAP (#1818). PerFrame caps the NUMBER of bakes; it cannot tell
    // a fox's 3 ms bake from a 1.7 M-segment head of hair's 115 ms one, and a
    // forced drift rebake of that head was one full bake per frame, uncapped.
    // So the frame also has a CPU time budget. Every bake that runs is charged
    // its measured time (Spend), and a drift rebake asks RequestDriftRebake
    // with its coat's last measured cost first: one that would take the frame
    // past the budget waits -- its shadow lags, within the stale bound -- and
    // is counted. Past the stale bound it bakes whatever it costs, and that is
    // counted too. Nothing is queued for a drift wait: the coat asks again next
    // frame with a larger drift.
    class CoatRebuildBudget
    {
      public:
        /// Passes of one frame id, at most, before a new frame is started
        /// anyway: a host that never advances the frame id must not freeze the
        /// budget, and no frame draws grooms through this many views.
        static constexpr u64 kMaxPassesPerFrame = 8;

        /// Bakes allowed per frame; 0 is no limit.
        void SetPerFrame(u32 perFrame) noexcept
        {
            m_PerFrame = perFrame;
        }
        [[nodiscard]] u32 PerFrame() const noexcept
        {
            return m_PerFrame;
        }

        /// CPU time the frame's bakes may take before a drift rebake waits,
        /// in microseconds; 0 is no cost cap.
        void SetCostBudgetMicroseconds(u64 budget) noexcept
        {
            m_CostBudget = budget;
        }
        [[nodiscard]] u64 CostBudgetMicroseconds() const noexcept
        {
            return m_CostBudget;
        }

        /// What a drift rebake does this frame (RequestDriftRebake).
        enum class DriftRebake : u8
        {
            Bake,           ///< it fits what the frame has left: bake, forced past the count
            BakeOverBudget, ///< past the stale bound: bake whatever it costs, counted
            BakeSettled,    ///< still, lagging: bake once whatever it costs, counted
            Wait,           ///< too costly and within the stale bound: draw the volume held, counted
        };

        /// A rebake due on drift for the coat `key`, priced at
        /// `costMicroseconds` (its coat's last measured bake; 0 when it has
        /// none yet, which is let through: its first bake is what prices it),
        /// whose volume lags its pose by `driftVoxels`. Within
        /// `staleDriftVoxels` a bake that does not fit waits; past it (or at a
        /// NaN drift) it runs over budget. A bake that runs is forced past the
        /// count (Force); the caller charges its time with Spend.
        ///
        /// `settled`: the coat has stopped moving while it waits (its drift did
        /// not grow since an earlier frame). Its drift will then never reach
        /// the stale bound, and a coat whose one bake costs more than the whole
        /// budget -- the head's hair -- would draw its lagging volume for good:
        /// measured live, a still head held 0.68 voxels of lag with the budget
        /// unused. So a settled coat bakes once, whatever it costs, counted
        /// apart (SettledThisFrame): one bake per stop, never one per frame.
        [[nodiscard]] DriftRebake RequestDriftRebake(u64 key, u64 costMicroseconds, f32 driftVoxels,
                                                     f32 staleDriftVoxels, bool settled = false)
        {
            if (m_CostBudget == 0u || costMicroseconds == 0u || m_Spent + costMicroseconds <= m_CostBudget)
            {
                Force(key);
                return DriftRebake::Bake;
            }
            if (!(driftVoxels <= staleDriftVoxels))
            {
                Force(key);
                ++m_ForcedOverCost;
                m_OverCostKeys.Add(key);
                return DriftRebake::BakeOverBudget;
            }
            // One settle bake a frame: coats that stopped together (a herd
            // halting, a paused animation) settle on successive frames rather
            // than all in one.
            if (settled && m_Settled == 0u)
            {
                Force(key);
                ++m_Settled;
                m_SettledKeys.Add(key);
                return DriftRebake::BakeSettled;
            }
            // Out of the count queue, as Force takes it: while its drift is due
            // the coat asks only here, never through Request, so a queue place
            // is useless to it -- and kept, BeginFrame reserved it again every
            // frame and the reservation refused a queued coat for as long as
            // the drift wait lasted.
            Withdraw(key);
            ++m_DriftDeferred;
            m_MaxCarriedDrift = std::max(m_MaxCarriedDrift, driftVoxels);
            return DriftRebake::Wait;
        }

        /// A settle bake granted this frame that did not bake (nothing to
        /// bake, or the bake failed): it is not counted as a settle, and its
        /// grant goes back to the frame, as Refund's does.
        void SettleDidNotBake(u64 key)
        {
            if (const i32 settledKey = m_SettledKeys.Find(key); settledKey != INDEX_NONE)
            {
                m_SettledKeys.RemoveAtSwap(settledKey);
                m_Settled -= m_Settled > 0u ? 1u : 0u;
                m_Granted -= m_Granted > 0u ? 1u : 0u;
                m_Forced -= m_Forced > 0u ? 1u : 0u;
            }
        }

        /// Charges a bake that ran to the frame, by its measured time.
        void Spend(u64 microseconds) noexcept
        {
            m_Spent += microseconds;
        }

        /// Starts the frame `frameId` names, from the pass tick `passTick`
        /// that is running it. Every pass of one frame id -- one per view --
        /// spends the same budget; kMaxPassesPerFrame passes of an unchanged id
        /// start the next frame anyway. True when this call started a frame,
        /// so a per-pass report can count the frame's deferrals once.
        bool BeginFrame(u64 frameId, u64 passTick)
        {
            if (m_Started && frameId == m_FrameId && passTick - m_FrameStartTick < kMaxPassesPerFrame)
            {
                return false;
            }
            m_Started = true;
            m_FrameId = frameId;
            m_FrameStartTick = passTick;
            ++m_Frame;

            // A waiter that did not ask last frame no longer needs its rebuild.
            // The queue stays oldest first: a waiter is appended at the frame it
            // was first deferred and removals keep the order.
            m_Waiting.RemoveAll([](const Waiter& waiter)
                                { return !waiter.Requested; });
            m_UnservedReservations = 0;
            for (i32 i = 0; i < m_Waiting.Num(); ++i)
            {
                Waiter& waiter = m_Waiting[i];
                waiter.Requested = false;
                waiter.Reserved = m_PerFrame != 0u && static_cast<u32>(i) < m_PerFrame;
                m_UnservedReservations += waiter.Reserved ? 1u : 0u;
            }
            m_Granted = 0;
            m_Deferred = 0;
            m_Forced = 0;
            m_Spent = 0;
            m_DriftDeferred = 0;
            m_ForcedOverCost = 0;
            m_OverCostKeys.Reset();
            m_Settled = 0;
            m_SettledKeys.Reset();
            m_MaxCarriedDrift = 0.0f;
            return true;
        }

        /// A bake that must run this frame (see the class comment): granted
        /// whatever the budget says, counted, and spending it.
        void Force(u64 key)
        {
            Withdraw(key);
            ++m_Granted;
            ++m_Forced;
        }

        /// The coat `key` no longer needs a bake of its own (it took a shared
        /// one): it leaves the queue, and its reservation, if it held one, goes
        /// back to the frame's other requests.
        void Withdraw(u64 key)
        {
            const i32 index = IndexOf(key);
            if (index != INDEX_NONE)
            {
                m_UnservedReservations -= m_Waiting[index].Reserved ? 1u : 0u;
                m_Waiting.RemoveAt(index);
            }
        }

        /// A coat needs a bake this frame. True: bake now, and it is counted
        /// against the budget. False: deferred, counted, and queued.
        [[nodiscard]] bool Request(u64 key)
        {
            const i32 index = IndexOf(key);
            const bool reserved = index != INDEX_NONE && m_Waiting[index].Reserved;
            if (m_PerFrame == 0u || reserved || m_Granted + m_UnservedReservations < m_PerFrame)
            {
                Withdraw(key);
                ++m_Granted;
                return true;
            }
            ++m_Deferred;
            if (index != INDEX_NONE)
            {
                m_Waiting[index].Requested = true;
            }
            else
            {
                m_Waiting.Add({ key, m_Frame, true, false });
            }
            return false;
        }

        /// A bake granted this frame (by Request or Force) that will not run
        /// after all -- the resident-volume budget held it back. The grant goes
        /// back to the frame, and the coat rejoins the queue BEHIND the coats
        /// already waiting: ahead of every newcomer, but a coat the resident
        /// budget keeps refusing never takes the head's reservation frame after
        /// frame and starves the coats behind it (put back at the front, with
        /// one bake a frame, it held the only reservation for good).
        void Refund(u64 key, bool forced)
        {
            if (m_Granted > 0u)
            {
                --m_Granted;
            }
            if (forced && m_Forced > 0u)
            {
                --m_Forced;
            }
            // A bake forced past the stale bound over budget that does not run
            // did not go over the budget either.
            if (const i32 overCost = m_OverCostKeys.Find(key); overCost != INDEX_NONE)
            {
                m_OverCostKeys.RemoveAtSwap(overCost);
                m_ForcedOverCost -= m_ForcedOverCost > 0u ? 1u : 0u;
            }
            if (const i32 settledKey = m_SettledKeys.Find(key); settledKey != INDEX_NONE)
            {
                m_SettledKeys.RemoveAtSwap(settledKey);
                m_Settled -= m_Settled > 0u ? 1u : 0u;
            }
            if (IndexOf(key) != INDEX_NONE)
            {
                return;
            }
            m_Waiting.Add(Waiter{ key, m_Frame, true, false });
        }

        /// Bakes granted (forced ones included), forced, and requests
        /// deferred, since BeginFrame.
        [[nodiscard]] u32 GrantedThisFrame() const noexcept
        {
            return m_Granted;
        }
        [[nodiscard]] u32 ForcedThisFrame() const noexcept
        {
            return m_Forced;
        }
        [[nodiscard]] u32 DeferredThisFrame() const noexcept
        {
            return m_Deferred;
        }
        /// The cost cap's tallies since BeginFrame: bake time charged, drift
        /// rebakes that waited, drift rebakes forced past the stale bound
        /// over budget, and the largest drift a waiting coat carried.
        [[nodiscard]] u64 SpentMicroseconds() const noexcept
        {
            return m_Spent;
        }
        [[nodiscard]] u32 DriftDeferredThisFrame() const noexcept
        {
            return m_DriftDeferred;
        }
        [[nodiscard]] u32 ForcedOverCostThisFrame() const noexcept
        {
            return m_ForcedOverCost;
        }
        /// Settle bakes (DriftRebake::BakeSettled) since BeginFrame.
        [[nodiscard]] u32 SettledThisFrame() const noexcept
        {
            return m_Settled;
        }
        [[nodiscard]] f32 MaxCarriedDriftVoxels() const noexcept
        {
            return m_MaxCarriedDrift;
        }
        /// Bakes still queued, and how many frames the oldest has waited.
        [[nodiscard]] u32 Waiting() const noexcept
        {
            return static_cast<u32>(m_Waiting.Num());
        }
        /// The physical frames this budget has started: the clock a coat's
        /// settle count (CoatSettleTracker) runs on.
        [[nodiscard]] u64 Frame() const noexcept
        {
            return m_Frame;
        }
        [[nodiscard]] u32 OldestWaitFrames() const noexcept
        {
            return m_Waiting.IsEmpty() ? 0u : static_cast<u32>(m_Frame - m_Waiting[0].Since);
        }

        /// Forgets every waiter, as when the coats it held are released.
        void Clear() noexcept
        {
            m_Waiting.Empty();
            m_UnservedReservations = 0;
        }

      private:
        struct Waiter
        {
            u64 Key = 0;
            u64 Since = 0;
            bool Requested = false;
            bool Reserved = false;
        };

        [[nodiscard]] i32 IndexOf(u64 key) const
        {
            return m_Waiting.IndexOfByPredicate([key](const Waiter& waiter)
                                                { return waiter.Key == key; });
        }

        TArray<Waiter> m_Waiting;
        u32 m_PerFrame = 0;
        u32 m_Granted = 0;
        u32 m_Deferred = 0;
        u32 m_Forced = 0;
        u32 m_UnservedReservations = 0;
        u64 m_CostBudget = 0;
        u64 m_Spent = 0;
        u32 m_DriftDeferred = 0;
        u32 m_ForcedOverCost = 0;
        /// The frame's over-budget bakes, so a Refund can take one back.
        TArray<u64> m_OverCostKeys;
        u32 m_Settled = 0;
        TArray<u64> m_SettledKeys;
        f32 m_MaxCarriedDrift = 0.0f;
        u64 m_Frame = 0;
        u64 m_FrameId = 0;
        u64 m_FrameStartTick = 0;
        bool m_Started = false;
    };

    // WHEN A WAITING DRIFT REBAKE SETTLES (#1818).
    //
    // A coat whose one bake costs more than the frame's whole bake budget is
    // never affordable, and once it stops moving its lag never reaches the
    // stale bound either: measured live, a still head held 0.68 voxels of lag
    // for good with the budget unused. So a waiting coat whose lag has set no
    // new high (by more than kGrowthVoxels) for kFrames frames -- still, or
    // swaying in place -- settles with ONE bake, whatever it costs.
    //
    // ONE PER STOP. After a settle bake a coat swaying in place may not settle
    // again -- it keeps the lag of its own sway, under the stale bound, rather
    // than paying an over-budget bake every few frames -- until it has made an
    // ordinary bake (it fit the budget, or it passed the stale bound), or
    // until it STOPS: its lag within kGrowthVoxels of where it was kFrames
    // frames ago, every frame since. A sway changes its lag every frame; a coat
    // that moved again and stopped within the stale bound holds it, and is
    // exact again once still.
    // The count restarts when the coat skipped a frame (not drawn, or not
    // waiting) and when its settle bake was refused or failed, so it never
    // carries a count across frames it was not watched.
    struct CoatSettleTracker
    {
        static constexpr f32 kGrowthVoxels = 0.01f;
        static constexpr u64 kFrames = 8;

        f32 High = -1.0f;   ///< the waiting lag's highest, -1 when not counting
        u64 HighFrame = 0;  ///< the frame that high was set
        f32 Anchor = -1.0f; ///< the lag at StillFrame
        u64 StillFrame = 0; ///< the frame its lag last moved away from Anchor
        u64 SeenFrame = 0;  ///< the last frame it waited
        bool Spent = false; ///< it settled since its last ordinary bake

        /// A drift rebake due at `frame` with `driftVoxels` of lag, that may
        /// wait. True when it should settle now.
        [[nodiscard]] bool Observe(f32 driftVoxels, u64 frame) noexcept
        {
            const bool continuous = High >= 0.0f && (frame == SeenFrame || frame == SeenFrame + 1u);
            if (!continuous || driftVoxels > High + kGrowthVoxels)
            {
                High = driftVoxels;
                HighFrame = frame;
            }
            // Anchored, not frame to frame: a lag creeping up 0.005 voxel a
            // frame is a slow walk, not a stop.
            if (!continuous || std::abs(driftVoxels - Anchor) > kGrowthVoxels)
            {
                StillFrame = frame;
                Anchor = driftVoxels;
            }
            SeenFrame = frame;
            const bool stopped = frame >= StillFrame + kFrames;
            return (!Spent && frame >= HighFrame + kFrames) || stopped;
        }
        /// The coat is not waiting on drift this frame.
        void Reset() noexcept
        {
            High = -1.0f;
        }
        /// A settle granted at `frame` did not bake: count again from here.
        void Restart(u64 frame) noexcept
        {
            HighFrame = frame;
            StillFrame = frame;
        }
        /// A pose bake ran; `settle` says it was a settle bake.
        void OnBake(bool settle) noexcept
        {
            High = -1.0f;
            Spent = settle;
        }
    };
} // namespace OloEngine::GroomCoatShadow
