#pragma once

#include "OloEngine/Core/Ref.h"

namespace OloEngine
{
    class TimeOfDaySky;

    // Holds a ProceduralSkyComponent's TimeOfDaySky (issue #1993). Copying a
    // component (Scene::Copy into Play, an editor undo snapshot) gives the copy
    // an empty holder: the state owns textures the frame writes in place, so
    // two scenes must never share it. The copy restarts with one bake.
    class TimeOfDaySkyHolder
    {
      public:
        TimeOfDaySkyHolder();
        TimeOfDaySkyHolder(const TimeOfDaySkyHolder& other);
        TimeOfDaySkyHolder(TimeOfDaySkyHolder&& other) noexcept;
        TimeOfDaySkyHolder& operator=(const TimeOfDaySkyHolder& other);
        TimeOfDaySkyHolder& operator=(TimeOfDaySkyHolder&& other) noexcept;
        ~TimeOfDaySkyHolder();

        // The state, created on first use.
        [[nodiscard]] TimeOfDaySky& Get();
        // The state if it exists.
        [[nodiscard]] const TimeOfDaySky* Find() const;
        void Release();

      private:
        Ref<TimeOfDaySky> m_State;
    };
} // namespace OloEngine
