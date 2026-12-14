#pragma once

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Core/Ref.h"

namespace OloEngine
{
    class MeshSource;

    // The mesh source of an engine primitive, shared by every entity that names
    // the same kind (issue #1191); null for MeshPrimitive::None. A scene file
    // and a save-game restore both rebuild a primitive mesh through this.
    [[nodiscard]] Ref<MeshSource> SharedPrimitiveSource(MeshPrimitive primitive);
} // namespace OloEngine
