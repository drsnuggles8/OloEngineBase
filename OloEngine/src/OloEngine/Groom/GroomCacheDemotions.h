#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace OloEngine
{
    // THE STRAND CACHE ENFORCES ITS BUDGET BY DEMOTION (#1660).
    //
    // The owner's decision (2026-10-28): the strand cache keeps its 1 GiB
    // budget. When the coats a frame draws still need more than that, the
    // FARTHEST strand-tier coats are drawn on the next tier (cards) instead of
    // the cache overrunning, and every demotion is counted and logged. Before
    // this, the pass said "every groom is still drawn" and stayed over.
    //
    // The tier is decided by the producer (Scene), before the coat is deformed,
    // because the drawn roots follow the tier's curves; so the pass decides
    // WHICH coats give way, from the bytes it measured, and Scene asks
    // IsDemoted when it picks the tier a frame later. The demoted coat's
    // strand entry then goes unused and the cache's own eviction frees it.
    // One decision per physical frame: `tick` counts frames, not passes.
    //
    // ONLY FOR AN OVERAGE THAT STAYS. At a camera cut the cache passes its
    // budget for a few frames while coats hand over: a cross-fade draws both
    // tiers (#1612), and the coats in view arrive while the last camera's are
    // still drawn. Measured on the acceptance scene, those frames ran up to
    // ~470 MiB over and the cache settled at 930-990 MiB inside the budget
    // within a second. Demoting for them put the camera that wanted strands
    // on cards for seconds, and added hand-overs. So a fading tier's bytes
    // count as already leaving, and a demotion needs the rest of the overage
    // to hold for kSustainFrames; a transient one is reported as such.
    //
    // A COAT IS CHARGED WHAT IT FREES AND RELEASED AT WHAT IT COSTS. Demoting
    // it frees its own entries and its share of the rest streams it draws with
    // herd mates; bringing it back costs its own entries again, plus each of
    // its streams that nobody else is drawing any more. A stream it draws
    // through two entries is counted once.
    //
    // NO THRASHING. A demotion is held for at least kMinHoldFrames, and is
    // released only one coat a frame, nearest first, when the cache has room
    // for what its return costs plus a sixteenth of the budget.
    class GroomCacheDemotions
    {
      public:
        /// Frames an overage not covered by fading tiers must hold before the
        /// farthest coats are demoted for it.
        static constexpr u64 kSustainFrames = 30;
        /// Frames a demotion holds before it may be released.
        static constexpr u64 kMinHoldFrames = 120;
        /// Frames a demoted coat may go undrawn before it is forgotten.
        static constexpr u64 kForgetFrames = 600;

        /// One coat's draw of one cache entry this frame. The entry and the
        /// rest stream it draws are each a RESOURCE: a stable key (0: none, or
        /// not shareable), its whole size, and this coat's share of it.
        struct Coat
        {
            i32 EntityID = -1;
            f32 PixelSize = 0.0f;
            /// Its share of the entry's own bytes (herd mates of an unbound
            /// groom share one entry): what freeing it gives back of the entry.
            u64 Bytes = 0;
            /// Drawn on the strand tier.
            bool StrandTier = false;
            /// Drawn as a cross-fade's outgoing tier: it leaves when the fade
            /// ends, whatever the budget does.
            bool Fading = false;
            /// It has a card level and opted into representation LOD.
            bool Demotable = false;
            /// The entry's own bytes, whole (0: Bytes), and its key.
            u64 OwnBytes = 0;
            u64 EntryKey = 0;
            /// The rest stream it draws (key 0: none), whole, and this coat's share.
            u64 StreamKey = 0;
            u64 StreamBytes = 0;
            u64 StreamShare = 0;
            /// The physical frame it was drawn in, and the decision count
            /// (`tick` of the last Update) when it was drawn.
            u64 Frame = 0;
            u64 Step = 0;
        };

        /// What one Update did.
        struct Result
        {
            u32 Demoted = 0;        ///< coats demoted by this update
            u32 Released = 0;       ///< coats given their strand tier back
            u32 Undemotable = 0;    ///< strand-tier coats drawn that cannot be demoted
            u32 Unobeyed = 0;       ///< demotions dropped: the coat still draws strands as its own tier
            u64 PendingBytes = 0;   ///< fading tiers' bytes still drawn
            u64 TransientBytes = 0; ///< overage this frame that demoted nobody (pending, or not yet sustained)
            u64 UncoveredBytes = 0; ///< sustained overage no demotion could cover
        };

        [[nodiscard]] bool IsDemoted(i32 entityID) const noexcept
        {
            return entityID >= 0 && m_Demoted.contains(entityID);
        }
        [[nodiscard]] u32 Count() const noexcept
        {
            return static_cast<u32>(m_Demoted.size());
        }
        void Clear() noexcept
        {
            m_Demoted.clear();
            m_OverSinceTick = 0;
        }

        /// One frame's decision, after the cache's own eviction: `cacheBytes`
        /// against `budgetBytes`, and the coats' draws. `tick` counts frames
        /// and is never zero; `physicalFrame` names the frame the decision is
        /// made in, as Coat::Frame does (0: `tick`).
        Result Update(u64 cacheBytes, u64 budgetBytes, std::span<const Coat> drawn, u64 tick, u64 physicalFrame = 0)
        {
            Result result;
            const u64 decidedFrame = physicalFrame != 0u ? physicalFrame : tick;

            // Who draws each shared resource this frame: a demoted coat's
            // return is charged only the resources nobody ELSE still draws.
            Holders holders;
            for (const Coat& coat : drawn)
            {
                if (coat.EntryKey != 0u)
                {
                    holders[coat.EntryKey].insert(coat.EntityID);
                }
                if (coat.StreamKey != 0u)
                {
                    holders[StreamResource(coat.StreamKey)].insert(coat.EntityID);
                }
            }

            // A demoted coat drawn this frame (its cards) is seen, at its size.
            // One still drawing strands as its own tier after the frame its
            // demotion was decided in was not demoted by its producer
            // (representation LOD switched off, say): dropped and counted, never
            // left holding the budget's accounting. A later view of the
            // deciding frame took that frame's earlier decision, and is not;
            // a host whose frame index never advances is caught by the step.
            for (const Coat& coat : drawn)
            {
                const auto it = coat.EntityID >= 0 ? m_Demoted.find(coat.EntityID) : m_Demoted.end();
                if (it == m_Demoted.end())
                {
                    continue;
                }
                const bool laterFrame = coat.Frame != it->second.DecidedFrame || coat.Step > it->second.SinceTick;
                if (coat.StrandTier && !coat.Fading && laterFrame)
                {
                    m_Demoted.erase(it);
                    ++result.Unobeyed;
                    continue;
                }
                it->second.PixelSize = coat.Fading ? it->second.PixelSize : coat.PixelSize;
                it->second.SeenTick = tick;
            }
            std::erase_if(m_Demoted, [tick](const auto& item)
                          { return tick - item.second.SeenTick > kForgetFrames; });

            const u64 over = cacheBytes > budgetBytes ? cacheBytes - budgetBytes : 0u;
            if (over == 0u)
            {
                m_OverSinceTick = 0;
                Release(cacheBytes, budgetBytes, tick, holders, result);
                return result;
            }

            // Each candidate COAT, all its strand-tier entries together, each
            // resource charged once: a coat drawing 40 MiB and 200 MiB is
            // demoted whole, and a stream it draws through two entries counts
            // once -- here and in the fading bytes alike.
            struct Candidate
            {
                i32 EntityID = -1;
                f32 PixelSize = 0.0f;
                u64 Bytes = 0;
                State Return;
            };
            std::unordered_map<i32, Candidate> byCoat;
            std::unordered_set<i32> undemotable;
            std::unordered_map<i32, std::unordered_set<u64>> fadingCharged;
            for (const Coat& coat : drawn)
            {
                if (coat.Fading)
                {
                    std::unordered_set<u64>& charged = fadingCharged[coat.EntityID];
                    if (coat.EntryKey == 0u || charged.insert(coat.EntryKey).second)
                    {
                        result.PendingBytes += coat.Bytes;
                    }
                    if (coat.StreamKey != 0u && charged.insert(StreamResource(coat.StreamKey)).second)
                    {
                        result.PendingBytes += coat.StreamShare;
                    }
                }
                else if (coat.StrandTier && coat.Demotable && coat.EntityID >= 0 && !IsDemoted(coat.EntityID))
                {
                    Candidate& candidate = byCoat[coat.EntityID];
                    candidate.EntityID = coat.EntityID;
                    candidate.PixelSize = std::max(candidate.PixelSize, coat.PixelSize);
                    if (candidate.Return.Charge(coat.EntryKey, std::max(coat.OwnBytes, coat.Bytes)))
                    {
                        candidate.Bytes += coat.Bytes;
                    }
                    if (coat.StreamKey != 0u &&
                        candidate.Return.Charge(StreamResource(coat.StreamKey), coat.StreamBytes))
                    {
                        candidate.Bytes += coat.StreamShare;
                    }
                }
                else if (coat.StrandTier && coat.EntityID >= 0 && !IsDemoted(coat.EntityID))
                {
                    undemotable.insert(coat.EntityID); // a coat, however many entries it draws
                }
            }
            result.Undemotable = static_cast<u32>(undemotable.size());
            u64 need = over - std::min(over, result.PendingBytes);
            m_OverSinceTick = need == 0u ? 0u : (m_OverSinceTick == 0u ? tick : m_OverSinceTick);
            if (need == 0u || tick - m_OverSinceTick + 1u < kSustainFrames)
            {
                result.TransientBytes = over;
                return result;
            }

            // Farthest first: the smallest on screen. Ties by entity, so the
            // choice does not depend on iteration order.
            TArray<Candidate*> candidates;
            candidates.Reserve(static_cast<i32>(byCoat.size()));
            for (auto& [id, candidate] : byCoat)
            {
                candidates.Add(&candidate);
            }
            std::sort(candidates.GetData(), candidates.GetData() + candidates.Num(),
                      [](const Candidate* a, const Candidate* b)
                      {
                          return a->PixelSize < b->PixelSize ||
                                 (!(b->PixelSize < a->PixelSize) && a->EntityID < b->EntityID);
                      });
            for (Candidate* candidate : candidates)
            {
                if (need == 0u)
                {
                    break;
                }
                State state = std::move(candidate->Return);
                state.PixelSize = candidate->PixelSize;
                state.SinceTick = tick;
                state.SeenTick = tick;
                state.DecidedFrame = decidedFrame;
                m_Demoted.emplace(candidate->EntityID, std::move(state));
                need -= std::min(need, std::max<u64>(candidate->Bytes, 1u));
                ++result.Demoted;
            }
            result.UncoveredBytes = need;
            // The demotions take effect next frame; the overage restarts its
            // count from there rather than demoting again every frame. An
            // overage nothing could cover keeps its count, so it stays
            // reported (and its warning stays said once) frame after frame.
            if (result.Demoted > 0u)
            {
                m_OverSinceTick = 0;
            }
            return result;
        }

      private:
        using Holders = std::unordered_map<u64, std::unordered_set<i32>>;

        /// Entries and streams share one key space: a stream's key is set apart.
        [[nodiscard]] static constexpr u64 StreamResource(u64 streamKey) noexcept
        {
            return streamKey ^ 0x5157'0000'0000'0001ull;
        }

        struct ResourceCharge
        {
            u64 Key = 0;
            u64 Bytes = 0;
        };
        struct State
        {
            /// What bringing it back costs: each resource it draws, whole,
            /// unless another coat is still drawing it (a key of 0 always costs).
            TArray<ResourceCharge> Charges;
            f32 PixelSize = 0.0f;
            u64 SinceTick = 0;
            u64 SeenTick = 0;
            u64 DecidedFrame = 0;

            /// False when the resource is already charged.
            bool Charge(u64 key, u64 bytes)
            {
                if (key != 0u)
                {
                    for (const ResourceCharge& charge : Charges)
                    {
                        if (charge.Key == key)
                        {
                            return false;
                        }
                    }
                }
                Charges.Add({ key, bytes });
                return true;
            }
            [[nodiscard]] u64 ReturnBytes(i32 self, const Holders& holders) const
            {
                u64 bytes = 0;
                for (const ResourceCharge& charge : Charges)
                {
                    bool heldByOthers = false;
                    if (charge.Key != 0u)
                    {
                        if (const auto it = holders.find(charge.Key); it != holders.end())
                        {
                            for (const i32 holder : it->second)
                            {
                                heldByOthers = heldByOthers || holder != self;
                            }
                        }
                    }
                    bytes += heldByOthers ? 0u : charge.Bytes;
                }
                return bytes;
            }
        };

        // Within budget: give the nearest demoted coat drawn this frame its
        // strand tier back, once it has held long enough and fits with room.
        void Release(u64 cacheBytes, u64 budgetBytes, u64 tick, const Holders& holders, Result& result)
        {
            auto best = m_Demoted.end();
            for (auto it = m_Demoted.begin(); it != m_Demoted.end(); ++it)
            {
                const State& state = it->second;
                if (state.SeenTick != tick || tick - state.SinceTick < kMinHoldFrames)
                {
                    continue;
                }
                if (best == m_Demoted.end() || state.PixelSize > best->second.PixelSize ||
                    (!(state.PixelSize < best->second.PixelSize) && it->first < best->first))
                {
                    best = it;
                }
            }
            if (best != m_Demoted.end() &&
                cacheBytes + best->second.ReturnBytes(best->first, holders) + budgetBytes / 16u <= budgetBytes)
            {
                m_Demoted.erase(best);
                ++result.Released;
            }
        }

        std::unordered_map<i32, State> m_Demoted;
        /// The first frame of the current uncovered overage; 0 when there is none.
        u64 m_OverSinceTick = 0;
    };
} // namespace OloEngine
