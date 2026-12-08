#pragma once

#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    struct KestrelPisteNetworkComponent
    {
        OLO_SERIALIZE(Skip)
        PisteNetwork::Network State;
    };
} // namespace Kestrel
