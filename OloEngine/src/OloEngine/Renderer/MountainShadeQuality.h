#pragma once

#include "OloEngine/Core/Base.h"

namespace OloEngine
{
    // How finely the shade between mountains is worked out (issue #2173,
    // MountainShadeMap.h). A pixel pays the same at both levels; memory and the work for
    // each step of the sun do not.
    enum class MountainShadeQuality : u8
    {
        Off,
        Low, // 512 texels a side: 20 m in a 10 km field, 6 MiB
        High // 1024 texels a side: 10 m, 24 MiB
    };
} // namespace OloEngine
