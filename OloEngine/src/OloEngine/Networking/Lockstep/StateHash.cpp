#include "OloEnginePCH.h"
#include "StateHash.h"

#include "OloEngine/Core/Hash.h"

namespace OloEngine
{
    // Standard CRC-32 (IEEE 802.3), through the engine's one implementation.
    // This file used to carry its own copy of the lookup table, with 91 of its
    // 256 entries wrong: the hash was still deterministic, so peers agreed, but it
    // was not CRC-32 and lost CRC-32's guarantee of detecting every burst error up
    // to 32 bits in a snapshot.
    u32 StateHash::Compute(const u8* data, u32 size)
    {
        if (!data || size == 0)
        {
            return 0;
        }
        return Hash::CRC32(data, size);
    }

    u32 StateHash::Compute(const std::vector<u8>& data)
    {
        return Compute(data.data(), static_cast<u32>(data.size()));
    }
} // namespace OloEngine
