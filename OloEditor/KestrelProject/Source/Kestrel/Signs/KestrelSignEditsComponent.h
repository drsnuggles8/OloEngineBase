#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel::Signs
{
    // What the player did with one sign the game had put up (#2186). Home is where the game
    // puts it and Object the construction it belongs to: the edit holds only while both stay
    // the same, so a new run that gets an old run's ID, or a run that was redrawn, starts
    // with the game's own places again.
    // World centimetres.
    struct Edit
    {
        u64 Sign = 0; // Marker::Id or Signpost::Id
        u64 Object = 0;
        i32 HomeX = 0;
        i32 HomeZ = 0;
        i32 X = 0;
        i32 Z = 0;
        bool Removed = false;
    };
} // namespace Kestrel::Signs

namespace Kestrel
{
    // The player's moved and removed signs, on the world entity once there is one. Saved,
    // because nothing else tells them. Presentation: no rule of the simulation reads them,
    // so they are not in the state digest.
    struct KestrelSignEditsComponent
    {
        // Ascending by Sign.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Signs::Edit> Edits;
        // Changes with every edit and load; not saved.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
    };
} // namespace Kestrel
