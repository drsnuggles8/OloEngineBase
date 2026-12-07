# Windows compiler-cache health: incidents and measurements

Companion to [windows-sccache-warm-reuse.md](windows-sccache-warm-reuse.md), which holds the rules.

## #1678: a correct cache read as near-zero-warm

The push run for #1678's merge ([41709157021](https://github.com/drsnuggles8/OloEngineBase/actions/runs/41709157021))
built successfully and then failed the health gate: 106 hits for 2126 requests (4.99%),
just under the 5% floor. The restored snapshot came from the #1677 merge run 20 seconds earlier,
with the same toolchain and dependency lineage. The cache was fine. #1678 had added Tracy section
macros to `Debug/Instrumentor.h`, which almost every translation unit includes, so almost every
object had new inputs and had to miss. #1673's vcpkg baseline bump had failed the same gate the
same way (96/2119, 4.53%); keying the lineage on the dependency set fixed that one instance, not
the class.

A raw hit rate cannot tell those cases from a broken cache, because both look like "almost
nothing hit". What separates them is whether the objects that missed had changed inputs. The
object manifest records exactly that. Rebuilding the manifest on a local tree with the
pre-#1678 `Instrumentor.h` predicts 33 of 1725 objects reusable and names
`oloengine/src/oloengine/debug/instrumentor.h` as the one changed input, which is the measured
CI result.

The coverage check came from review of the same change: a manifest that records no objects
(a ninja deps format or launcher command shape the builder no longer reads) also predicts 0
reusable objects, and without the check it would have passed as `inputs-changed`.

## Attributing hits to the unchanged objects

sccache reports hits in aggregate, so the gate cannot see which objects hit. Review of #1679 found
two ways the gate credited hits to the unchanged objects that other compiles may have taken. A
compile the manifest does not predict (an unpredictable command, or one it did not record) may be
a hit. So may a changed object: sccache keys an MSVC object on its preprocessed source, so an edit
to a header comment or an inactive `#if` branch changes the manifest hash but not the key, and a
changed object can also match an entry older than the producer. The lower bound therefore
subtracts every compile that is not an unchanged object.

That bound makes a healthy cache ambiguous after a wide change. Every unchanged object hits and
every changed one misses, but once more than a third of the covered objects changed, the bound
drops under 50%. Failing those builds would repeat #1678's false red on every PR that edits a
widely included header, and the statistics cannot separate them from a cache whose changed
objects hit while its unchanged ones missed. That mix needs the cache to hold the changed
objects' keys while losing the unchanged ones', which eviction does not produce, so the band
passes as `inputs-changed` and says reuse could not be measured. When compiles the manifest
does not predict are what blocks the verdict, the manifest step is incomplete, and the gate
fails as `unavailable`.

## #1971: a full cap evicted restored objects mid-build

Master run 47794447577 (the merge of #1961, which edited `Threading/Mutex.h`) failed the gate
with 34 hits for the 104 objects whose inputs were unchanged; PR #1953's run 47774534635 failed
with 678 for 1447. Both builds compiled. The cache sat at 3,354,850,422 of 3,355,443,200 bytes,
and its producer had saved at the same cap. A build that changes 2141 of 2245 objects writes
about a whole object set (~2.9 GB at #1584's 1.3 MiB per object) into a directory already holding
the restored ~3.2 GB, so LRU eviction ran through the build and removed restored objects before
the build reached them. The producer itself served only 843 of its 1428 unchanged objects. #1584's
2G regression had the same mechanism one size smaller.

The cap was doing two jobs: bounding the directory during the build and bounding the snapshot
the store keeps. They now have separate numbers. The run cap is 8G (the probe dispatches' cap,
which held a restored snapshot plus a full build). Before the save, the prune deletes every entry
whose mtime predates a mark written before the build. Checked locally with sccache 0.15.0 and two
objects: after both entries' mtimes were set to 2020, a hit on one moved its mtime to now and
left the other at 2020. The snapshot then holds the entries the producer used, as many as fit the
budget, the most recently used first; over budget the prune warns.

The first prune on CI (branch dispatch 47903514936: `healthy-warm`, 2242/2245 hits) measured that
set: 2245 entries / 3,355,754,784 bytes, 311 KB over 3200M, so it dropped one entry and warned. The
budget moved to 3712 MiB, the set plus #1584's 511.69 MiB reserve; the store arithmetic is in
[actions-cache-budget-details.md](actions-cache-budget-details.md#2026-10-11-msvc-release-capacity).

The gate change is separate. Even with no eviction, a pool of 104 unchanged objects is under 5%
of the tree, and a `reuse-shortfall` fails the build job, which skips every Windows test shard.
The minimum pool rose from 100 to 300 (about 13% of the 2245-object tree). PR #1953's 1447-object
pool stays judged, and its 46.9% stays red: that was the eviction above, which the gate exists to
report.

The FSR2 `*_permutations.h` headers at the top of the failure's "changed input files" list were
not the cause. `FidelityFX_SC.exe` orders its deduplicated SPIR-V blobs, and the index table into
them, by thread completion; `-num-threads=1` writes identical bytes on every generation, and the
eight passes still run in parallel as separate ninja edges. `cmake/fsr2.cmake` passes it under
Ninja or a compiler launcher, the trees where a cache reads these headers; a plain Visual Studio
tree keeps upstream's thread pool, so its permutation headers still differ between generations.
