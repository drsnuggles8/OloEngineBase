#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <span>
#include <unordered_map>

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
    // NO THRASHING. A demotion is held for at least kMinHoldFrames, and is
    // released only one coat a frame, nearest first, when the cache has room
    // for that coat's strand bytes plus a sixteenth of the budget. While a
    // demoted coat's strand entry is still drawn (its cross-fade's outgoing
    // tier), its bytes count as already given back, so the overage they hold
    // for a few frames demotes nobody else.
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

        /// One cache entry the frame drew, with the bytes freeing it would give
        /// back: its own, and its share of a rest stream it draws with others.
        struct Coat
        {
            i32 EntityID = -1;
            f32 PixelSize = 0.0f;
            u64 Bytes = 0;
            /// Drawn on the strand tier.
            bool StrandTier = false;
            /// Drawn ONLY as a cross-fade's outgoing tier: its bytes leave when
            /// the fade ends, whatever the budget does.
            bool Fading = false;
            /// It has a card level and opted into representation LOD.
            bool Demotable = false;
        };

        /// What one Update did.
        struct Result
        {
            u32 Demoted = 0;        ///< coats demoted by this update
            u32 Released = 0;       ///< coats given their strand tier back
            u32 Undemotable = 0;    ///< strand-tier coats drawn that cannot be demoted
            u64 PendingBytes = 0;   ///< fading tiers' and demoted coats' bytes still drawn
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

        /// A demoted coat drawn this frame (on cards), at `pixelSize`.
        void Seen(i32 entityID, f32 pixelSize, u64 tick)
        {
            if (const auto it = m_Demoted.find(entityID); it != m_Demoted.end())
            {
                it->second.PixelSize = pixelSize;
                it->second.SeenTick = tick;
            }
        }

        /// One frame's decision, after the cache's own eviction: `cacheBytes`
        /// against `budgetBytes`, and the entries drawn this frame. `tick`
        /// counts frames and is never zero.
        Result Update(u64 cacheBytes, u64 budgetBytes, std::span<const Coat> drawn, u64 tick)
        {
            Result result;
            std::erase_if(m_Demoted, [tick](const auto& item)
                          { return tick - item.second.SeenTick > kForgetFrames; });

            const u64 over = cacheBytes > budgetBytes ? cacheBytes - budgetBytes : 0u;
            if (over > 0u)
            {
                TArray<const Coat*> candidates;
                candidates.Reserve(static_cast<i32>(drawn.size()));
                for (const Coat& coat : drawn)
                {
                    if (coat.Fading || (coat.StrandTier && IsDemoted(coat.EntityID)))
                    {
                        result.PendingBytes += coat.Bytes;
                    }
                    else if (!coat.StrandTier)
                    {
                        continue;
                    }
                    else if (coat.Demotable && coat.EntityID >= 0)
                    {
                        candidates.Add(&coat);
                    }
                    else
                    {
                        ++result.Undemotable;
                    }
                }
                u64 need = over - std::min(over, result.PendingBytes);
                if (need == 0u)
                {
                    m_OverSinceTick = 0;
                    result.TransientBytes = over;
                    return result;
                }
                if (m_OverSinceTick == 0u)
                {
                    m_OverSinceTick = tick;
                }
                if (tick - m_OverSinceTick + 1u < kSustainFrames)
                {
                    result.TransientBytes = over;
                    return result;
                }
                // Farthest first: the smallest on screen. Ties by entity, so the
                // choice does not depend on iteration order.
                std::sort(candidates.GetData(), candidates.GetData() + candidates.Num(),
                          [](const Coat* a, const Coat* b)
                          {
                              return a->PixelSize < b->PixelSize ||
                                     (!(b->PixelSize < a->PixelSize) && a->EntityID < b->EntityID);
                          });
                for (const Coat* coat : candidates)
                {
                    if (need == 0u)
                    {
                        break;
                    }
                    if (m_Demoted.contains(coat->EntityID))
                    {
                        continue; // one coat's two strand-tier entries
                    }
                    m_Demoted.emplace(coat->EntityID, State{ coat->Bytes, coat->PixelSize, tick, tick });
                    need -= std::min(need, std::max<u64>(coat->Bytes, 1u));
                    ++result.Demoted;
                }
                result.UncoveredBytes = need;
                // The demotions take effect next frame; the overage restarts its
                // count from there rather than demoting again every frame.
                m_OverSinceTick = 0;
                return result;
            }
            m_OverSinceTick = 0;

            // Within budget: give the nearest demoted coat drawn this frame its
            // strand tier back, once it has held long enough and fits with room.
            const State* best = nullptr;
            i32 bestId = -1;
            for (const auto& [id, state] : m_Demoted)
            {
                if (state.SeenTick != tick || tick - state.SinceTick < kMinHoldFrames)
                {
                    continue;
                }
                if (best == nullptr || state.PixelSize > best->PixelSize ||
                    (!(state.PixelSize < best->PixelSize) && id < bestId))
                {
                    best = &state;
                    bestId = id;
                }
            }
            if (best != nullptr && cacheBytes + best->StrandBytes + budgetBytes / 16u <= budgetBytes)
            {
                m_Demoted.erase(bestId);
                ++result.Released;
            }
            return result;
        }

      private:
        struct State
        {
            u64 StrandBytes = 0;
            f32 PixelSize = 0.0f;
            u64 SinceTick = 0;
            u64 SeenTick = 0;
        };
        std::unordered_map<i32, State> m_Demoted;
        /// The first frame of the current uncovered overage; 0 when there is none.
        u64 m_OverSinceTick = 0;
    };
} // namespace OloEngine
