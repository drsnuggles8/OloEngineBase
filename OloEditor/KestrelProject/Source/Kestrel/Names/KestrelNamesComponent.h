#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel::Names
{
    // The name the player gave a construction record (#2286).
    struct Given
    {
        u64 Record = 0; // Construction::Record::Id, which is never used twice
        OloEngine::FString Name;
    };

    // One renaming, for undo and redo. An empty name is the one the game gives.
    struct Change
    {
        u64 Record = 0;
        OloEngine::FString Before;
        OloEngine::FString After;
        // When it was done, or taken back: KestrelNamesComponent::Steps then.
        u64 At = 0;
    };

    // When the construction site last built, took back or built again one of its records.
    struct SiteStamp
    {
        u64 Record = 0;
        u64 At = 0;
    };
} // namespace Kestrel::Names

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Names::Given>
    {
        using Row = Kestrel::Names::Given;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::Record)> && TIsTriviallyRelocatable_V<decltype(Row::Name)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Names::Change>
    {
        using Row = Kestrel::Names::Change;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::Record)> && TIsTriviallyRelocatable_V<decltype(Row::Before)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::After)> && TIsTriviallyRelocatable_V<decltype(Row::At)>;
    };
} // namespace OloEngine

namespace Kestrel
{
    // The names the player gave lifts, pistes and buildings, on the world entity once there
    // is one. Saved, because nothing else tells them. Presentation: no rule of the
    // simulation reads them, so they are not in the state digest.
    struct KestrelNamesComponent
    {
        // Ascending by Record.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Names::Given> Given;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Names::Change> Undo;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Names::Change> Redo;
        // Counts the steps of both histories, the names' and the construction site's, since the
        // first renaming: it tells which holds the newer one. A record without a stamp is older.
        OLO_SERIALIZE(Skip)
        u64 Steps = 0;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Names::SiteStamp> Site;
        // Changes with every renaming and load; not saved.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
    };
} // namespace Kestrel
