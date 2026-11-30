#pragma once

// PipelineSkipLedger: the bookkeeping of the skip-while-compiling gate
// (issue #1651). Which mesh entities were held back in which physical frame,
// how long each run of skipped frames lasted, and the counters
// olo_perf_pipeline_readiness reports, so a mesh that pops in a few frames
// late is a number someone can read and never a silent omission.
//
// Pure: no renderer, no backend, no clock. The owner passes the physical
// frame's serial in, which is what lets PipelineSkipLedger.* pin the counting
// without a device.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/PipelineReadiness.h"

#include <algorithm>
#include <unordered_map>

namespace OloEngine
{
    class PipelineSkipLedger
    {
      public:
        // A run that has not been extended for this many frames is forgotten
        // (its totals stay in the counters), so a long session that skips a
        // few thousand different entities once each does not keep them all.
        static constexpr u64 kForgetAfterFrames = 600;

        // `entityID` was held back in physical frame `frameSerial`. Two views
        // of one frame skipping the same entity is one skipped frame.
        void RecordSkip(const i32 entityID, const u64 frameSerial)
        {
            Run& run = m_Runs[entityID];
            if (run.Frames != 0 && run.LastFrame == frameSerial)
            {
                return;
            }
            if (run.Frames != 0 && run.LastFrame + 1 == frameSerial)
            {
                ++run.Frames;
            }
            else
            {
                run.Frames = 1;
                ++m_MeshesSkipped;
            }
            run.LastFrame = frameSerial;
            ++m_MeshFramesSkipped;
            m_MaxFramesSkipped = std::max(m_MaxFramesSkipped, run.Frames);
            m_LastSkipFrame = frameSerial;
            // Once per frame at most: with more entities WAITING than the
            // threshold nothing is old enough to erase, and a scan per skip
            // would walk the whole table for every one of them, every frame.
            if (m_Runs.size() > kPruneAbove && m_LastPruneFrame != frameSerial)
            {
                m_LastPruneFrame = frameSerial;
                std::erase_if(m_Runs, [frameSerial](const auto& item)
                              { return frameSerial - item.second.LastFrame > kForgetAfterFrames; });
            }
        }

        // `currentFrameSerial` is the last physical frame submitted: an entity
        // counts as waiting now when it was skipped in that frame.
        [[nodiscard]] PipelineSkipStats GetStats(const u64 currentFrameSerial) const
        {
            PipelineSkipStats stats;
            stats.MeshFramesSkipped = m_MeshFramesSkipped;
            stats.MeshesSkipped = m_MeshesSkipped;
            stats.MaxFramesSkipped = m_MaxFramesSkipped;
            for (const auto& [entityID, run] : m_Runs)
            {
                if (run.LastFrame == currentFrameSerial)
                {
                    ++stats.MeshesWaitingNow;
                }
                stats.LongestWaits.Add({ entityID, run.Frames });
            }
            // Longest first; ties by entity so the list is stable.
            std::ranges::sort(stats.LongestWaits, [](const PipelineSkippedMesh& lhs, const PipelineSkippedMesh& rhs)
                              { return lhs.FramesSkipped != rhs.FramesSkipped ? lhs.FramesSkipped > rhs.FramesSkipped
                                                                              : lhs.EntityID < rhs.EntityID; });
            if (stats.LongestWaits.Num() > PipelineSkipStats::kMaxLongestWaitsReported)
            {
                stats.LongestWaits.SetNum(PipelineSkipStats::kMaxLongestWaitsReported);
            }
            return stats;
        }

        // The physical frame the last skip was recorded in (0: none since the
        // reset).
        [[nodiscard]] u64 GetLastSkipFrame() const
        {
            return m_LastSkipFrame;
        }

        void Reset()
        {
            m_Runs.clear();
            m_MeshFramesSkipped = 0;
            m_MeshesSkipped = 0;
            m_MaxFramesSkipped = 0;
            m_LastSkipFrame = 0;
            m_LastPruneFrame = 0;
        }

      private:
        struct Run
        {
            u64 LastFrame = 0;
            u32 Frames = 0;
        };
        static constexpr sizet kPruneAbove = 4096;

        std::unordered_map<i32, Run> m_Runs;
        u64 m_MeshFramesSkipped = 0;
        u64 m_MeshesSkipped = 0;
        u32 m_MaxFramesSkipped = 0;
        u64 m_LastSkipFrame = 0;
        u64 m_LastPruneFrame = 0; ///< The frame the table was last scanned for forgotten runs.
    };
} // namespace OloEngine
