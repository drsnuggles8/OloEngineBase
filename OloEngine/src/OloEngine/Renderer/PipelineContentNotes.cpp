#include "OloEnginePCH.h"
#include "OloEngine/Renderer/PipelineContentNotes.h"

#include "OloEngine/Renderer/RenderCommand.h"

#include <mutex>
#include <shared_mutex>
#include <unordered_set>

namespace OloEngine::PipelineContentNotes
{
    namespace
    {
        struct Triple
        {
            u64 Shader = 0; ///< RHI::HashKey of the shader's handle (index + generation).
            u32 Lanes = 0;
            u32 Patch = 0;

            [[nodiscard]] auto operator==(const Triple&) const -> bool = default;
        };

        struct TripleHash
        {
            [[nodiscard]] sizet operator()(const Triple& triple) const noexcept
            {
                u64 hash = triple.Shader * 0x9E3779B97F4A7C15ull;
                hash ^= (static_cast<u64>(triple.Lanes) << 32u) | triple.Patch;
                hash *= 0xBF58476D1CE4E5B9ull;
                return static_cast<sizet>(hash ^ (hash >> 31u));
            }
        };

        struct Shared
        {
            std::shared_mutex Mutex;
            std::unordered_set<Triple, TripleHash> Known;
            u64 Epoch = 0; ///< The backend epoch `Known` belongs to.
        };

        [[nodiscard]] Shared& GetShared()
        {
            static auto* s_Shared = new Shared(); // deliberately leaked: worker threads may outlive static teardown
            return *s_Shared;
        }

        // The calling thread's previous note. Consecutive draws overwhelmingly
        // share a shader, so this is the whole cost in the steady state.
        struct LastNote
        {
            Triple Value;
            u64 Epoch = 0;
        };
        thread_local LastNote t_Last;
    } // namespace

    void Note(const DrawContentLane lanes, const RHI::ResourceHandle shader, const u32 patchControlPoints)
    {
        const u64 epoch = RenderCommand::GetPipelineContentEpoch();
        if (epoch == 0 || lanes == DrawContentLane::None || !shader.IsValid())
        {
            return;
        }
        const Triple triple{ RHI::HashKey(shader), std::to_underlying(lanes), patchControlPoints };
        if (t_Last.Epoch == epoch && t_Last.Value == triple)
        {
            return;
        }

        Shared& shared = GetShared();
        {
            const std::shared_lock lock(shared.Mutex);
            if (shared.Epoch == epoch && shared.Known.contains(triple))
            {
                t_Last = { triple, epoch };
                return;
            }
        }
        bool isNew = false;
        {
            const std::unique_lock lock(shared.Mutex);
            if (shared.Epoch != epoch)
            {
                // The backend forgot what it was told (a new device, a cold
                // restart in a test): everything is news again.
                shared.Known.clear();
                shared.Epoch = epoch;
            }
            isNew = shared.Known.insert(triple).second;
        }
        t_Last = { triple, epoch };
        if (isNew)
        {
            // Outside the lock: the backend takes its own, and requests the
            // shader's pipelines on this thread.
            RenderCommand::NoteContentShader(lanes, shader, patchControlPoints);
        }
    }

    u64 GetNotedCount()
    {
        Shared& shared = GetShared();
        const std::shared_lock lock(shared.Mutex);
        return shared.Epoch == RenderCommand::GetPipelineContentEpoch() ? shared.Known.size() : 0u;
    }
} // namespace OloEngine::PipelineContentNotes
