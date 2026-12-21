#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <span>

// =============================================================================
// The depth programs a cached cascade's static layer was drawn with (#2091).
//
// A Shader keeps its identity across a hot reload (Shader::GetReloadRevision),
// so a layer drawn before a successful reload holds depth the NEW program may
// not produce, and nothing else the cache compares (textures, matrix, casters)
// changes. ShadowRenderPass reports every program that draws into a static
// layer each frame; a program seen before whose revision has moved since is a
// rebuild of every cached cascade.
//
//   * A failed reload keeps the previous program and its revision: no rebuild.
//   * A program absent this frame (its family cast nothing) keeps its record,
//     so a reload while it is away is still caught when it returns.
//   * A program never seen before drew none of the cached depth: no rebuild.
//     (A caster family joining a static layer is the caster bookkeeping's job.)
// =============================================================================

namespace OloEngine::CascadeShadowCache
{
    // One program: `Program` identifies the shader object (its address; 0 =
    // absent this frame), `Revision` is its Shader::GetReloadRevision().
    struct ProgramRevision
    {
        u64 Program = 0;
        u64 Revision = 0;
    };

    class StaticProgramRevisions
    {
      public:
        // Records this frame's programs. Returns true when one of them was
        // seen before with another revision: the static layers drawn with the
        // old program must be redrawn.
        [[nodiscard]] bool Observe(std::span<const ProgramRevision> programs)
        {
            bool reloaded = false;
            for (const ProgramRevision& program : programs)
            {
                if (program.Program == 0u)
                    continue;
                ProgramRevision* const known = m_Known.FindByPredicate([&](const ProgramRevision& entry)
                                                                       { return entry.Program == program.Program; });
                if (known == nullptr)
                {
                    m_Known.Add(program);
                    continue;
                }
                if (known->Revision != program.Revision)
                {
                    known->Revision = program.Revision;
                    reloaded = true;
                }
            }
            return reloaded;
        }

        void Clear()
        {
            m_Known.Reset();
        }

        [[nodiscard]] i32 Num() const
        {
            return m_Known.Num();
        }

      private:
        TArray<ProgramRevision> m_Known;
    };
} // namespace OloEngine::CascadeShadowCache
