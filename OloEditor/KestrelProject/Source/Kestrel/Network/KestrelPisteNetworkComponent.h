#pragma once

#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    struct KestrelPisteNetworkComponent
    {
        OLO_SERIALIZE(Skip)
        PisteNetwork::Network State;

        // Changes with every edit and load of State. Not saved and not part of
        // the state: it tells readers such as the lift view (#1743) to look again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
    };
} // namespace Kestrel
