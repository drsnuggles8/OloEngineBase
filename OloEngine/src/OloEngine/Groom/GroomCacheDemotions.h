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
    // NO THRASHING. A demotion is held for at least kMinHoldFrames, and is
    // released only one coat a frame, nearest first, when the cache has room
    // for that coat's strand bytes plus a sixteenth of the budget. While a
    // demoted coat's strand entry is still drawn (its cross-fade's outgoing
    // tier), its bytes count as already given back, so the overage they hold
    // for a few frames demotes nobody else.
    class GroomCacheDemotions
    {
      public:
        /// Frames a demotion holds before it may be released.
        static constexpr u64 kMinHoldFrames = 120;
        /// Frames a demoted coat may go undrawn before it is forgotten.
        static constexpr u64 kForgetFrames = 600;

        /// One strand-tier coat the frame drew, with the bytes its strand
        /// entry holds in the cache.
        struct Coat
        {
            i32 EntityID = -1;
            f32 PixelSize = 0.0f;
            u64 Bytes = 0;
            /// It has a card level and opted into representation LOD.
            bool Demotable = false;
        };

        /// What one Update did.
        struct Result
        {
            u32 Demoted = 0;         ///< coats demoted by this update
            u32 Released = 0;        ///< coats given their strand tier back
            u32 Undemotable = 0;     ///< strand-tier coats drawn that cannot be demoted
            u64 PendingBytes = 0;    ///< demoted coats' strand bytes still drawn this frame
            u64 UncoveredBytes = 0;  ///< overage no demotion could cover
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
        /// against `budgetBytes`, and the strand-tier coats drawn this frame.
        Result Update(u64 cacheBytes, u64 budgetBytes, std::span<const Coat> strandCoats, u64 tick)
        {
            Result result;
            std::erase_if(m_Demoted, [tick](const auto& item)
                          { return tick - item.second.SeenTick > kForgetFrames; });

            const u64 over = cacheBytes > budgetBytes ? cacheBytes - budgetBytes : 0u;
            if (over > 0u)
            {
                TArray<const Coat*> candidates;
                candidates.Reserve(static_cast<i32>(strandCoats.size()));
                for (const Coat& coat : strandCoats)
                {
                    if (IsDemoted(coat.EntityID))
                    {
                        result.PendingBytes += coat.Bytes;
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
                // Farthest first: the smallest on screen. Ties by entity, so the
                // choice does not depend on iteration order.
                std::sort(candidates.GetData(), candidates.GetData() + candidates.Num(), [](const Coat* a, const Coat* b)
                          { return a->PixelSize < b->PixelSize || (!(b->PixelSize < a->PixelSize) && a->EntityID < b->EntityID); });
                for (const Coat* coat : candidates)
                {
                    if (need == 0u)
                    {
                        break;
                    }
                    if (m_Demoted.contains(coat->EntityID))
                    {
                        continue; // a fading coat's two strand-tier draws
                    }
                    m_Demoted.emplace(coat->EntityID, State{ coat->Bytes, coat->PixelSize, tick, tick });
                    need -= std::min(need, std::max<u64>(coat->Bytes, 1u));
                    ++result.Demoted;
                }
                result.UncoveredBytes = need;
                return result;
            }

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
    };
} // namespace OloEngine
