#pragma once

#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    struct KestrelPisteNetworkComponent
    {
        OLO_SERIALIZE(Skip)
        PisteNetwork::Network State;

        // The pistes with opening hours of their own, by construction record (#2294). Beside State, which
        // a built piste replaces as a whole.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<PisteHours::Row> Hours{};

        // Changes with every edit and load of State and Hours. Not saved and not part of
        // the state: it tells readers such as the lift view (#1743) to look again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
    };
} // namespace Kestrel
