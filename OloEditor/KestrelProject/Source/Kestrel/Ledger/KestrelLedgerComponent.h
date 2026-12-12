#pragma once

#include "Kestrel/Ledger/KestrelLedgerTypes.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    // The resort ledger (issue #1844): the one authoritative record of every money
    // movement in every resort of the world, as double-entry books. One per scene,
    // on its own entity (Ledger::Ensure creates it); the first one by entity id is
    // the ledger when a scene somehow holds two.
    //
    // Everything here is runtime state: nothing is authored in a scene file, all
    // of it is saved with a save-game. Only the rules in KestrelLedger.h change
    // it, and they are module code: C# reads the Kestrel.Ledger* state views and
    // asks for money to move through module commands, never by writing here.
    struct KestrelLedgerComponent
    {
        // Every open book, sorted by key.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Ledger::BookRecord> Books;

        // Every month a book had a posting in, sorted by book key, then month.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Ledger::MonthRecord> Months;

        // The fixed-asset register of every book, sorted by book key, then asset id.
        // A retired asset leaves it.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Ledger::FixedAssetRecord> Assets;

        OLO_SERIALIZE(Skip)
        u32 FinancialYearStartMonth = Ledger::Tunables::kFinancialYearStartMonth;

        // The next fixed-asset id AllocateAssetId hands out: above every asset id
        // the ledger has ever registered, retired ones included, so an id is never
        // reused within a world. Saved and digested.
        OLO_SERIALIZE(Skip)
        u64 NextAssetId = 1;

        // Postings accepted so far, across every book. Shown in the inspector so
        // Play is observable.
        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        u64 PostingCount = 0;

        // Changes with every change to the books, posting or not. Not saved and not
        // part of the state: it tells the view publisher whether to publish again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;

        // The Revision the Kestrel.Ledger* views were last published from, or
        // Ledger::kNeverPublished, and the process-unique serial of that publish.
        // Bookkeeping of the publisher (Kestrel.LedgerView), nothing else: the
        // views are current for this ledger only while the store's
        // Kestrel.LedgerPublish view still holds that serial, so a ledger another
        // ledger or another scene published over is published again.
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = Ledger::kNeverPublished;

        OLO_SERIALIZE(Skip)
        u64 PublishedSerial = 0;
    };
} // namespace Kestrel
