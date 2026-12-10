#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel::Research
{
    // One technology the resort has researched: the TechNode's stable content ID,
    // the simulated second the research was paid for, and what it cost in ledger
    // minor units (the pinned ResearchCost at that moment).
    struct ResearchRecord
    {
        OloEngine::FString Node;
        u64 ResearchedAt = 0;
        i64 Paid = 0;
    };
} // namespace Kestrel::Research

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Research::ResearchRecord>
    {
        using Record = Kestrel::Research::ResearchRecord;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Node)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ResearchedAt)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Paid)>;
    };
} // namespace OloEngine

namespace Kestrel
{
    // The world's research (issue #1752): which technologies the resort has paid
    // for. One per scene, on the world entity (NewWorld creates it through
    // Research::Ensure). Everything is runtime state, saved with a save-game and
    // covered by the state digest; only the Kestrel.ResearchTechnology command
    // changes it. Which technologies are unlocked is derived from this list, the
    // pinned TechNode definitions and the calendar year (KestrelResearch.h).
    struct KestrelResearchComponent
    {
        // Every researched node, sorted by Node (byte order), each node once.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Research::ResearchRecord> Researched;

        // Changes with every change to Researched. Not saved and not part of the
        // state: it tells the view publisher whether to publish again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;

        // The publisher's bookkeeping: the Revision and calendar year the
        // Kestrel.Research and Kestrel.Unlocks views were last published from.
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;

        OLO_SERIALIZE(Skip)
        i32 PublishedYear = 0;
    };
} // namespace Kestrel
