#pragma once

#include "OloEngine/Core/Base.h"

namespace OloEngine
{
    // The entity ID the plants of a terrain write into a picture's entity-ID attachment (#2282).
    //
    // Plants are layers of the terrain's own entity and have none of their own, so a click on a tree
    // selects the terrain. With the terrain's plain ID in their pixels nothing could tell a tree from
    // the ground it stands on, and a decal that belongs to the ground painted the crowns. They write this
    // ID instead: -2 - id, which is its own inverse and leaves "nothing" (-1) as it is.
    //
    // Whoever turns a pixel back into an entity asks here first. In GLSL: JumpFlood_Init.glsl (the
    // selection outline) and include/DecalReceiverEntity.glsl.
    [[nodiscard]] constexpr i32 PlantEntityID(i32 terrainEntityID)
    {
        // Unsigned: -2 - INT_MAX does not fit an i32.
        return static_cast<i32>(0xFFFFFFFEu - static_cast<u32>(terrainEntityID));
    }

    static_assert(PlantEntityID(-1) == -1);
    static_assert(PlantEntityID(0) == -2 && PlantEntityID(PlantEntityID(1234567)) == 1234567);
} // namespace OloEngine
