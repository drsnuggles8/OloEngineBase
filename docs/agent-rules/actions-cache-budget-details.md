# The Actions cache store is a fixed budget, and every key must fit in it

> The rules from this guide, without the stories: [actions-cache-budget.md](actions-cache-budget.md).

Issue [#1073](https://github.com/drsnuggles8/OloEngineBase/issues/1073).

**Rules, first:**

1. **A cache key that ends in `-<run_id>` is append-only.** It never replaces the entry
   it supersedes. Something has to delete the predecessor, and a janitor that runs once
   a day cannot do it between two saves thirty minutes apart. Use
   [`.github/actions/save-cache-pruned`](../../.github/actions/save-cache-pruned/action.yml),
   which asks the API whether the save actually landed and, only if it did not, deletes
   this ref's older entries under the same prefix and retries.
2. **Never save a large cache on a `pull_request` run.** The entry is scoped to
   `refs/pull/N/merge`, is readable by that one PR, and is charged to the whole
   repository for as long as the PR stays open.
3. **A key that embeds a content hash needs the hash stripped when you group entries for
   pruning.** Otherwise every dependency bump starts a new group whose single member is
   immortal — and so is the entry it superseded. **And the strip has to be tested against
   a real key, not against the example in the comment beside it.** #1205 added a
   `-<ImageVersion>` runner-image stamp to the vcpkg keys and a strip to match, written
   against a two-part example (`20260828.587`); a real `ImageVersion` has three parts
   (`20260907.229.1`), so the strip never fired, the hash strip behind it never fired
   either, and 1083 MiB sat stranded across two lineages until it was measured on
   2026-09-13. The check is one line — run the workflow's own `sed` over the live key
   list and count the groups.
4. **Before redesigning a cache, add up what the fleet already stores.** The cap was
   ~9537 MiB until 2026-09-09 and is **25 GB** now (see *The cap moved* below); the
   binding number today is `cache-prune.yml`'s 20000 MiB working ceiling, not the cap. If
   the steady set does not leave room for the largest single snapshot, no key design
   will help.
5. **The store exists to speed up GITHUB-HOSTED jobs on a PULL REQUEST. Nothing else has
   a claim on it.** Everything else either has a better cache or has no one waiting:
   a self-hosted job caches on local disk, which has no save step to refuse, no ref
   scoping and no cap; a nightly is not on anyone's critical path. Spending the cap on
   those is spending it on latency nobody experiences — and it is how the Windows ASan
   job came to have no compiler cache at all while 3741 MiB sat in entries returning
   0.00 % (see *A cache can be worth removing*). Work out which jobs are hosted **and**
   PR-triggered before allocating anything; that list is much shorter than the workflow
   list.
6. **Set the cap ABOVE the object set, and measure the object set with `du`.** A cap a
   little under what a build produces does not cost you a little. `SCCACHE_CACHE_SIZE:
   900M` against object sets measured at 945 / 994 / 1084 MiB returned **93.88 / 69.89 / 30.62 %**
   hit rates on identical source, and the arm that was 20 % over the cap was the one
   that built for **36.7 minutes**; clearing all three took them to **99.94 %** and
   1.4-1.7 min. sccache evicts LRU while a build reads its objects in a broadly stable
   order, so a set that does not fit evicts entries this run is about to need, each miss
   writes an object and evicts another, and the shortfall compounds. Measure the set
   with `du -sm "$SCCACHE_DIR"` at a deliberately oversized probe cap — `--show-stats`
   **rounds**, and printed "Cache size 1 GiB" for the 1084 MiB arm, a range that covers
   1024 to 2047 MiB and therefore cannot pick a cap. Then set the cap from the store's
   worst case, not from the set. Both halves, measured, with the arithmetic:
   [sccache-cap-vs-object-set.md](sccache-cap-vs-object-set.md).

7. **A cache is only as warm as its producer's cadence, and only a default-branch run
   is a producer.** The snapshot decays with **source drift**, not with the clock, so
   size the cadence against the merge rate — ~12 a day here. One nightly was not
   enough: restoring the 04:39 nightly at 12:46 gave **46.76 %** hits and a
   **123.8 min** build, restoring a 12:46 warm at 18:10 gave **99.88 %** and
   **19.6 min** (#1084, same job, same afternoon). Warming spends runner time, not
   cap — *Warming costs runner time, not cap*, below.
8. **Judge a warm by WHICH translation units hit, not by the hit rate.** 99.88 %
   (2 misses of 1668) built in 19.6 min; 98.49 % (25 misses of 1661) took 30.3, because
   the `OloEditor/src/MCP/Mcp*.cpp` objects are ~5.4 min and run serialized at the end.
   `sccache --show-stats` cannot answer that;
   [`scripts/Report-NinjaBuildTail.ps1`](../../scripts/Report-NinjaBuildTail.ps1) reads
   it out of `.ninja_log` on every `Windows / build` run.

---

## What happened

`sccache --show-stats` on the Windows build, every run, for weeks:

```
Compile requests    1630
Cache hits             0
Cache misses        1630
Cache hits rate     0.00 %
Average compiler   24.690 s
```

1630 requests × 24.69 s is **11 h 10 m of compiler time**, against a measured build step
of **2 h 31 m** — the difference is Ninja's parallelism, about 4.4× on a 4-vCPU runner.
Both numbers matter: the wall clock is what a PR waits for, and the compiler time is what
a working cache would have removed almost all of. Every step was green.

The cause was not a hash input, not `SCCACHE_CACHE_SIZE`, not `/Zi` vs `/Z7`. **The cache
entry did not exist.** A full listing of the repository's cache store contained no
`sccache-windows-2025-release-*` at all — not a stale one, not a small one, none. The
restore step said so plainly and nobody was reading it:

```
Cache not found for input keys: sccache-windows-2025-release-33993528874-1,
                                sccache-windows-2025-release-
```

and three and a half hours later, at the save:

```
##[warning]Cache reservation failed: You have reached your configured budget,
           your cache is now read only to prevent additional charges.
Failed to save: Unable to reserve cache with key sccache-windows-2025-release-…,
                another job may be creating this cache.
```

The same pair appeared on the **nightly master run**, which is this workflow's only
fleet-wide cache producer. The warmer could not write. So the restore had nothing to
find, so every compile missed, so the build took four hours, indefinitely and stably.

## Why the existing defences did not hold

[ci-cache-that-looks-alive.md §3b](ci-cache-that-looks-alive.md) had already found the
read-only budget, a year of runs earlier, and written the rule down. `cache-prune.yml`
had already been built to keep the store under the cap. Both were in place. The store
filled anyway, for three reasons that the earlier work did not reach.

### The budget refuses saves, the cap evicts

What a full store does depends on which limit it hit, and neither outcome fails a step:

| limit | outcome | seen |
|---|---|---|
| the Actions budget, or the old default 10 GB cap | the **whole store goes read-only**; every save is refused until something is deleted | measured at ~9537 MiB before 2026-09-09; the "configured budget" warning quoted below |
| the configured 25 GB cap (since 2026-09-09) | saves still land; GitHub evicts in last-access order, **hours later**, master's entries included | 2026-11-01/03, [ci-lfs-bandwidth-details.md](ci-lfs-bandwidth-details.md#why-the-master-entry-disappeared) |

Neither outcome is self-correcting. A refused save is reported by `actions/cache/save` as a
`warning` and **exits zero**, so the step's own status cannot tell you; an eviction takes
whichever entry was read least recently, which on a busy PR evening is master's.

The read-only case was the original bug. `ci-cache-that-looks-alive.md` §4 said GitHub
"was already evicting" LRU; at the time it was not, and that misreading made an over-full
store sound self-correcting.

The old default cap was 10 GB **decimal**, and that is measured rather than read off the docs: saves
were being refused with the store at 9,713,535,876 bytes = 9264 MiB. Had the cap been
10 GiB (10737 MiB) there was 1.4 GiB free and the 706 MiB vcpkg save in the very same run
would have landed. It did not. The wall is ~9537 MiB.

### The cap moved: 25 GB from 2026-09-09

The 10 GB cap is no longer the constraint. It is [configurable since
2025-11-20](https://github.blog/changelog/2025-11-20-github-actions-cache-size-can-now-exceed-10-gb-per-repository/)
for a repository with a payment method on file — **not** a plan upgrade, which is what
the changelog's "requires a valid Pro, Team, or Enterprise account" reads like and the
reference docs contradict ("only available to users with a payment method on file who
opt in by configuring cache settings"). Set at Settings → Actions → General → Cache
settings; user-owned repos go to 10 TB. Billing is hourly **peak** above 10 GiB at
$0.07/GiB-month, so the ceiling itself is free — this repo's measured peak bills about
$0.04/month.

This repo: **25 GB**, with an Actions budget, from 2026-09-09.

Two things that do NOT follow from the raise:

* **The read-only failure above is still real, through the budget.** The warning this
  file quotes says "you have reached your **configured budget**": that is the budget
  path, which goes read-only. Crossing the configured cap evicts instead (table above).
  A budget of $0 against a raised cap reproduces the original bug exactly, which is why
  the budget is set rather than merely the cap.
* **`cache-prune.yml`'s working ceiling had to move with it**, and did not at first — for
  a few hours the raise was inert, because six sweeps a day went on enforcing the old
  limit. It is 20000 MiB as of 2026-09-09. See the note on it below.

### The janitor could not collect the biggest orphan

`cache-prune.yml` kept the newest entry per `(ref, prefix)`, where the prefix was the key
minus its trailing run id. It said of the leftovers:

> A prefix that has genuinely gone away (a renamed key) therefore leaves one orphan
> behind; one entry per dead prefix is a rounding error against the cap

The vcpkg key is `vcpkg-<os>-<triplet>-<64 hex manifest hash>-<run_id>-<attempt>`. Strip
only the run id and **every `vcpkg.json` bump is a brand-new prefix**, so the bump orphans
a ~2 GB entry permanently. The largest single item in the store was 1988 MiB of a
superseded manifest hash, created three days earlier and never read once — its
`last_accessed_at` had not moved off its creation time, because the current-hash entry
matched first. Not a rounding error: 21 % of the cap, alone.

The prefix now strips a trailing content hash as well as the run id, so a hash bump
supersedes instead of orphaning. That is correct for every key of this shape here,
because a restore reaches at most one entry of a lineage anyway — `ffmpeg-…` restores by
exact key, and `vcpkg-…` falls back to the bare `vcpkg-<os>-<triplet>-` prefix, which
GitHub answers with the newest match. A **30-day `last_accessed_at` age-out** catches
what remains: a genuinely renamed prefix leaves an orphan that matches nothing, so its
read timestamp never moves again, while a live entry keeps being read.

Thirty days, not fourteen, and the difference is the whole safety of the rule. The read
cadence is **not** daily for every prefix: `Linux-vulkan-prebuilt-sdk-true-1.4.321.0` was
created 2026-08-19 and last read 2026-09-02 — a fortnight with no read in it — and went
unread for four days after that while the Sanitizers nightly ran every one of them. An
age-out shorter than a prefix's real read interval deletes live caches. Nothing is lost
by waiting: the orphans this catches are permanent, and the recurring leak is handled by
the hash strip, not by this.

### Six open PRs do not fit in a 10 GB store

Both Windows and the Linux sanitizer jobs saved their sccache dir on `pull_request` runs.
That entry is visible to one pull request. Six concurrent PRs — a routine day here — is
up to 12 GB of PR-private Windows sccache against a 9.5 GiB wall. The PR runs were
buying a marginal delta over the master snapshot they already restore, and paying for it
by holding the store read-only, which stopped the nightly from writing the snapshot every
branch actually restores from. **The PR runs were funding the mechanism that kept them
cold.** They now restore and never save.

The one PR-ref save left, a PR that changes the vcpkg manifest, must check the store has room
first. `save-vcpkg-cache` skips a save off master that would take the store past the working
ceiling, and takes its own entry back if a parallel save crossed it (#1682). Without that check,
on 2026-11-02 the renovate baseline bump #1673 banked 19481 MiB of PR-private vcpkg entries in
one evening, the store crossed the 25 GB cap, and GitHub evicted almost every master entry, the
LFS objects among them. Four jobs then pulled ~1 GB each from a 10 GiB monthly LFS quota. The
full timeline is in [ci-lfs-bandwidth-details.md](ci-lfs-bandwidth-details.md#why-the-master-entry-disappeared).

## 2026-12-23: what one week of measurements changed

Measured for #2213; [ci-times-2213.md](../analysis/ci-times-2213.md) has the run times. The table
in the next section is from September; this one replaces its totals.

| Entry | 2026-12-23 | Expected after #2213 | Most it can be |
|---|---:|---:|---:|
| `vcpkg-Windows-x64-windows-static-md` | 4452 | 820 | 1640, two manifests |
| `vcpkg-Linux-x64-linux` | 1678 | 330 | 660, two manifests |
| `sccache-windows-2025-release` | 3431 | 3431 | 3712, its budget |
| `sccache-asan-windows-2025` | 1497 | 1500 | 1900, its budget |
| `sccache-{asan-lsan,ubsan,tsan}-linux` | 3876 | 4400 | about 5540, an estimate: three budgets of 2400 on disk at the 0.77 these entries compressed to |
| `kestrel-sccache-windows-2025-release` | none | 409, measured 2026-12-25 | 800, its budget |
| `codeql-trap` | 1294, two of them | 650 | 1300 |
| LFS, Vulkan SDKs, shader toolchain, FFmpeg, `cflite-vcpkg` | 1392 | 1392 | 1392 |
| **sum, MiB** | **17620** | **12932** | **16944** |
| a second Windows toolchain during an image roll, with its KESTREL entry | deleted | 3840 | 4512 |
| **sum during a roll** | | **16772** | **21456** |

The budgets limit the size on disk, and nothing enforces the 0.77. Without any compression the three
Linux sanitizer entries could take 7200 MiB, and the sums would be 18604 and 23116.

The last figure of the table is over the 20000 MiB ceiling, which is why `cache-prune.yml` keeps the second
toolchain only when it fits and says so when it does not. It weighs the main entry first, then the
KESTREL one.

**The vcpkg entries never forgot anything.** A manifest or image change restores the previous
archives, builds the changed ports and saves all of it. One generation is ~720 MiB on Windows and
327 on Linux; the entries held about six and five. The sweep could not see it, because each entry
was the newest of its lineage. The trim deletes an archive when the run installed the same
package under another ABI hash. Of a package the run did not install, because only another job
configures it, it keeps the newest archive and deletes the older ones. It deletes nothing when it
cannot read the installed set. `scripts/vcpkg_archive_trim.py` is part of the
cache key: an exact match is never saved again, so a change to the script would otherwise wait for
the next manifest bump.

**An image roll needs two Windows entries for a few days.** On 2026-12-16 the sweep deleted the
older toolchain's snapshot two hours after its last read, GitHub kept handing out the older image
until the evening, and two builds of 214 and 277 minutes ran from nothing. The room for the second
entry comes from the vcpkg trim. No limit was raised.

**The KESTREL objects are a separate small entry** because the main snapshot is saved before that
configuration builds. Moving the one save behind both builds would have put it half an hour closer
to the job limit on exactly the runs that are cold, and a run that never saves leaves the next one
cold too.

Its budget was 400 MiB until 2026-12-26, for ~110 objects at an estimated 1.5 MiB. They take 2.25 MiB,
and 63 new source files between two master runs on 24 December took the set from 254 to 397 MiB. From the next
morning every master run left out 4 to 11 objects. A pull request compiles those again: at the
24.5 s average of run 51859962171 that is 1.6 to 4.5 minutes of compiler time, up to about a minute on the
runner's four cores. The cost would have grown with every new file, so the budget is now 800 MiB. The
store held 11819 MiB of its 20000 that day.

## The arithmetic, so the next person does not have to re-derive it

Re-measured 2026-09-13 (#1084), after #1170, #1205, #1207, #1208, #1209 and #1204.
The 2026-09-09 figures are kept in each row so the movement is visible. Sizes are the
**compressed tarball**, which is what
counts against the cap — not `SCCACHE_CACHE_SIZE`, which bounds the local directory
before compression:

| Entry | Size |
|---|---|
| `sccache-asan-lsan-linux-llvm-23.1.0` / `-ubsan-` / `-tsan-` | **1114 + 1191 + 1091 = 3396 MiB measured** 2026-09-13 (3440 MiB on 2026-09-09; the lineage is re-banked by the nightly, so this is drift within one cap, not a change). Untouched by #1207/#1208, which changed how the *tests* are scheduled, not what is compiled. **Rule 5 applies to this row and is worth re-reading: these three entries serve the NIGHTLY and fork PRs only.** Same-repo PR sanitizers route to the box and its local ccache, which #1209 raised to 120G and shared across runner slots — local disk, no save step, no cap, nothing on this table. 3396 MiB of a 20000 MiB ceiling is the price of the nightly's build half. First measured 2026-09-09, the first full-size banking at the **1300M** cap #1118 raised them to (from 900M, which measured under all three object sets — `du` put those at 945 / 994 / 1084 MiB and returned 93.88 / 69.89 / 30.62 % hit rates). They land at 86–91 % of the cap, as rule 6 predicts. The 2231 MiB this row carried on 2026-09-08 was the 900M-era set and is not comparable. Both halves of the cap decision: [sccache-cap-vs-object-set.md](sccache-cap-vs-object-set.md). Removed entirely 2026-09-06 by #1082 at 0.00 % (see *A cache can be worth removing*), re-added by #1095 once the compiler underneath the key stopped rolling. |
| `vcpkg-Windows-x64-windows-static-md` | **1448 + 756 = 2204 MiB measured** 2026-09-13, **two live entries**, under #1205's new key shape — up from **706 MiB** on 2026-09-09 (692 on 2026-09-06), and the doubling is **not measured**: #1205 started a fresh lineage keyed on the runner image as well as the manifest, and a fresh lineage is normally *smaller* (see the ASan Windows row). State it as an observation, not a cause. The **second entry, 756 MiB in the pre-#1205 spelling, was stranded** — the prefix strip meant to collapse the two did not fire; see rule 3 and the fix below. Counted here because it is charged to the cap like any other entry. |
| `vcpkg-Linux-x64-linux` | **327 + 327 = 654 MiB measured** 2026-09-13 — the per-entry size is unchanged from 2026-09-09, but there are **two live entries**, for the same reason as the Windows row: #1205's image stamp started a new lineage and the predecessor was stranded. |
| `Linux-vulkan-prebuilt-sdk-true-1.4.357.0` | **314 MiB measured** 2026-09-13. The 2026-09-09 row said "no 1.4.357.0 Linux entry exists" and listed `-1.4.321.0` at 291 MiB; the weekly `video-ffmpeg.yml` linux arm has since banked the stamped one and the old one aged out. One entry, not two. **The weekly no longer creates it (#1711):** that linux arm now goes through `setup-linux-build` with `vulkan-sdk: 'false'`. The entry is not retired, though: every `setup-linux-build` caller that keeps the default `vulkan-sdk: 'true'` (`steam-stub`, `vulkan-off`, `build-memory`, the first three `asan.yml` Linux jobs) still runs `setup-vulkan` whenever it lands on a hosted runner. |
| `Windows-vulkan-prebuilt-sdk-true-1.4.357.0` | **256 MiB measured** 2026-09-13 — **one entry now.** The `-1.4.321.0` sibling reached its 30-day age-out and is gone, which is the slow path this row was written to warn about. It cost 229 MiB for about five weeks. The 2026-09-09 state was **256 + 229 MiB — one dependency, two live entries.** This is the version-in-the-key case rule 6's bullet list warns about: `cache-prune.yml` strips a trailing *hex* hash, and `1.4.321.0` is not hex, so the bump superseded nothing and the old entry sits until the 30-day age-out collects it (created 2026-07-07, last read 2026-09-08). 485 MiB for one SDK is the measured price of that key shape. |
| `ffmpeg-Windows-097d85ba…` | **4 MiB, and live** — measured 2026-09-13 restoring on a PR run (`Cache restored from key: ffmpeg-Windows-097d85ba…`, run 34757709174). #1141's fix is confirmed working fleet-wide, and the dead `-n7.1-637be53f…` lineage described next has aged out. Previously: `ffmpeg-Windows-n7.1-637be53f…`, **4 MiB, and dead.** Its hash no longer matches any workflow, so nothing will ever restore it; the age-out collects it. The FFmpeg cache had in fact **never been saved on any run** — the path cached was not the path CMake installs into, so every save exited zero on a `Path Validation Error` (#1141). The working lineage that replaces it is keyed `ffmpeg-<os>-<hash of build-ffmpeg.sh + cmake/ffmpeg.cmake>` and banks ~19 MB uncompressed. |
| `olo-shader-toolchain-Linux-X64-v2026.3-vulkan-sdk-1.4.357.0-v1` | **10 MiB measured** 2026-09-13. New since the last revision of this table (#1139). Carries no run id and no hash, so `cache-prune.yml` leaves it alone by design — it is superseded by editing the `-v1` suffix, the same shape as the Vulkan SDK rows, with the same caveat that a bump strands the predecessor for thirty days. At 10 MiB that is not worth engineering around. |
| `cflite-vcpkg-X64-<manifest hash>` | **165 MiB measured** 2026-12-05 (`cflite-vcpkg-X64-ad7afa35…`, 172571548 bytes, banked by a `workflow_dispatch` of `fuzz.yml` on the #1917 branch, so branch-scoped and collected by `cache-prune.yml` once the branch is gone). New with #1917: the vcpkg binary cache of the ClusterFuzzLite Linux build, saved through `save-cache-pruned` by the nightly `clusterfuzzlite-batch` job only when its restore did not match the manifest's lineage, and restored read-only by `clusterfuzzlite-pr.yml`. It holds the ASan build's ports; a PR's UBSan job rebuilds the UBSan-instrumented Assimp itself. One entry per manifest hash, and the hash prefix is stripped by `cache-prune.yml`'s content-hash rule. |
| **measured subtotal** | **3442 MiB** (4 + 10 + 256 + 314 + 654 + 2204), measured 2026-09-13. Was **1813 MiB** (4 + 229 + 256 + 291 + 327 + 706) on 2026-09-09. Of the +1629, **+1083 is the two stranded vcpkg predecessors** that the prefix-strip fix collects and **+742 is the unexplained vcpkg-Windows growth**; the SDK rows went *down* 227 MiB as the 1.4.321.0 Windows entry aged out. |
| `sccache-windows-2025-release-vk1.4.357.0` | **2046 MiB measured** 2026-09-13, under #1170's stamped spelling, re-banked by every merge. **The "expect it to measure under 2044 MiB at first" prediction below did not hold**, and the reason is worth keeping: `sccache-asan-windows-2025` shrank on rename because its old entry had accumulated across many source generations, whereas this one was *already* at its 2 G cap and evicting, so a fresh lineage refilled to the same cap within a run or two. A rename shrinks a lineage only if the old one was an accumulation; a capped one comes straight back. It is still **at the cap and evicting**, and its cap is still the one open cap question on this table. Previously **2044 MiB** — measured 2026-09-08 and again 2026-09-09 under the key's old, unstamped spelling. At its 2 G cap and evicting. Warm PR runs return 94.77 / 95.01 / 98.49 %, so the cap is not currently costing much, but it has no headroom left either. **#1084 put the Vulkan SDK version in the key**, mirroring what #1118 did to the ASan sibling and for the same reason: sccache hashes the preprocessed output, so a key without the stamp restores a pre-bump entry cleanly and misses on every TU that reaches a Vulkan header. Two consequences for this table. The rename starts a **fresh lineage**, so the first stamped entry holds one build's objects rather than an accumulation — expect it to measure *under* 2044 MiB at first, as `sccache-asan-windows-2025` did (1230 → 667 MiB), and do not read that drop as a saving. And the unstamped predecessor is collected by `cache-prune.yml`'s `-vk<version>` strip, which groups both spellings together, rather than being stranded for thirty days. |
| `sccache-asan-windows-2025-vk1.4.357.0` | **1492 MiB measured** 2026-09-13, against its 1500M cap — so this lineage has now also reached its cap, 825 MiB above the 667 MiB it held four days earlier. The 2026-09-09 reading was a *fresh* lineage's first banking, not its steady size, and reading a fresh lineage as a steady one is the mistake this row was written to prevent — it just made it in the other direction. **A lineage's size is only settled once it stops growing between measurements.** Previously **667 MiB measured** 2026-09-09 — down from **1230 MiB** on 2026-09-08, and that drop was the useful part. #1118 renamed the key to carry the SDK version, which started a **fresh lineage**: this entry holds one build's objects, where the old one had accumulated objects from many source generations in a single dir. **So an object set measured off a long-lived entry overstates what one build needs** — the `du -sm` 1241 MiB that rule 6's arithmetic used for this job was such a measurement. Its 1500M cap now has ~830 MiB spare. |
| **steady set** | **10376 MiB measured** 2026-09-13 by summing `size_in_bytes` over the API listing, **13 entries** — and the rows above reconcile: 3396 (Linux trio) + 3442 (subtotal) + 2046 + 1492 = **10376**. (`active_caches_size_in_bytes` reports 10 887 216 896 B = 10382 MiB; the floored per-row figures differ by rounding.) Against `cache-prune.yml`'s **20000 MiB** working ceiling that is **9624 MiB of headroom**. Two of the 13 entries — 1083 MiB — were stranded predecessors that the sweep could not group; the prefix-strip fix in this round collects them, taking the steady set to ~9293 MiB. **The set grew 7968 → 10376 MiB in four days** while nothing was deliberately added: two sccache lineages reached their caps (+825 and +2 MiB over their 09-09 readings) and #1205's re-key doubled vcpkg-Windows and stranded two predecessors. That is the shape to expect — a store grows by lineages filling and by key renames, not only by someone adding a cache. Previously **7968 MiB measured** 2026-09-09, 11 entries (the floored rows then summed to 7964). Against a ~9537 MiB wall and `cache-prune.yml`'s 8800 MiB working ceiling that is **832 MiB of headroom to the ceiling** — down from 1738 MiB on 2026-09-08, because #1118's 1300M cap cost the sanitizer trio ~1200 MiB and the Vulkan SDK bump stranded another 229. **Against the 25 GB cap set the same day it is ~17 GB** (see *The cap moved*): the measurement stands, the "nothing sizeable can be added" conclusion it carried does not. What binds is `cache-prune.yml`'s working ceiling, **20000 MiB**, leaving this set **12032 MiB** of room. That headroom, not any object set, is what a cap has to be sized against — see [sccache-cap-vs-object-set.md](sccache-cap-vs-object-set.md). |

`SCCACHE_CACHE_SIZE` bounds the local directory **before** compression, so it is not the
entry size — but do not read that as "the entry will be much smaller". Every sccache entry
here that **reached** its cap landed at **82–91 % of it**: 2 G → 1825 MiB, 1500M →
1231–1258 MiB. sccache already stores each object compressed, so the tarball has almost
nothing left to squeeze. **Treat the cap as the bill for any cache that fills it.**

The corollary, which the ASan Windows job demonstrates: a cache that does **not** reach its
cap costs what it actually holds, and the only way to know which case you are in is to
measure the directory. Its cap was set to 3 G deliberately so the first successful run
would report an *uncapped* footprint — 656 MiB — instead of being clipped to whatever had
been reserved. Set the provisional cap high, measure, then set it for real. And measure it
with `du`, not `--show-stats`: if the sccache server has exited, the client silently starts
a fresh one and reports its zeros (#1082).

That is why `cache-prune.yml` now **fails** when
the post-sweep store is over its working ceiling: everything it deletes is provably superseded or
unread, so if what remains is still that close to the wall, the fleet has outgrown the
cap and a human has to shrink something. Raising the ceiling to silence the alarm
re-creates this bug.

**That ceiling is the binding constraint, so it tracks the cap.** It was 8800 MiB against
a ~9537 MiB wall; the cap became 25 GB on 2026-09-09 and the constant is **20000 MiB**
since the same day. Moving it to follow a cap that really moved is not the mistake the paragraph
above warns about — that mistake is raising it *under a fixed cap* to quiet an alarm that
is telling the truth.

**Size the margin off the largest single entry, not off a percentage.** That is what the
old number got wrong: 8800 against 9537 left 737 MiB, which is less than
`sccache-windows-2025-release` alone (2044 MiB), so one save landing after a sweep could
clear the wall before the next sweep looked. 20000 against ~23841 leaves 3841 MiB, ~1.9x
that entry. A margin smaller than what can arrive inside one sweep interval is not a
margin.

**And a budget can bind before the cap does.** The read-only failure quoted above says
"you have reached your configured **budget**"; storage over 10 GiB bills hourly, so a
budget set too low goes read-only with the cap nowhere in sight. If the budget is ever
the tighter of the two, the ceiling has to be derived from it instead.

## A cache can be worth removing, and this one was worth 3741 MiB

Measured 2026-09-06 while looking for room for a fourth large Windows entry (#1082).
The three Linux sanitizer sccache entries were **3741 MiB — 55 % of the steady set** —
and on the nightly, the only runs that read them, all three reported:

```
Compile requests   1558      Cache hits          0
Cache misses       1558      Cache hits rate     0.00 %
Cache read errors     0      Cache write errors  0
```

The restore was healthy. `Cache restored from key: sccache-ubsan-linux-32225872289`,
1232 MB at 180 MB/s. It restored perfectly and hit nothing, three jobs out of three.

**The compiler was rolling underneath the key.** sccache hashes the compiler binary into
every cache key, and the hosted arm builds with apt.llvm.org's *snapshot* clang-23:

```
nightly 09-04   Ubuntu clang 23.1.1 (++20260901122056+5340f7cc8814)
nightly 09-05   Ubuntu clang 23.1.1 (++20260903063729+47bafb752202)
```

so every entry died at the next apt refresh — while still restoring, still downloading
1.2 GB, and still holding quota. This is the same failure `Windows.yml`'s header
documents for `windows-latest` image rolls (§ *the key carries the runner IMAGE*),
reproduced on Linux by an unpinned rolling compiler. **A pinned image is only half the
rule: pin whatever the key is hashed over, and on Linux that is the compiler package.**

Two things made it invisible. The hit rate was printed on every run and nobody read it —
which `ci-cache-that-looks-alive.md` already warns about. And almost nothing read the
entries at all: `OLO_LINUX_SELF_HOSTED` is true, so a same-repo PR routes these jobs to
the box, where they use local-disk ccache and skip every sccache step. Only the nightly
(a `schedule` run forces hosted) and fork PRs ever touched the store, and neither is on
the per-PR critical path.

So the store was spending 55 % of its steady set on jobs nobody waits for, for a measured
zero, while the Windows ASan job that *is* on the critical path had no cache at all for
want of room. The entries were removed and deleted.

**What was given up, stated honestly:** at 1558 compilations × 6.283 s average, a
*working* cache there would remove most of ~2 h 43 m of compiler time per job. That value
is real and currently unreachable, because the key cannot be stable while the compiler is
a rolling snapshot. Recovering it means pinning the hosted clang — the self-hosted box
already pins `/opt/llvm-23.1.0` by absolute path — or keying the entry on the clang build
id. That is issue [#1095](https://github.com/drsnuggles8/OloEngineBase/issues/1095).
Re-adding the restore/save without doing one of those reproduces the 0.00 %.

**#1095 did the first one, and the entries are back.** `setup-linux-build` now installs
the official LLVM 23.1.0 release tarball at `/opt/llvm-23.1.0` on the hosted arm — the
same build, at the same path, as the self-hosted box — so the compiler the key is hashed
over holds still, and the version is in the cache key so a bump is a reviewable commit
rather than a silent 0 % run. Two things came back smaller than they went out: the cap is
900M rather than 1500M, because rule 5 says these jobs have no claim on the cap and a
2400 MiB share leaves the fleet 2.7 GiB of headroom rather than 1.4; and the save is
gated on `github.event_name != 'pull_request'`, so **hosted non-PR runs write** — in
practice the nightly, plus a `workflow_dispatch` when someone is measuring a cold/warm
A/B on a branch, which is deliberately kept open because that is how #1073's fix was
verified and how this one has to be. It is *not* nightly-only, and the difference
matters when you are counting who can fill the store. **The
acceptance is the "Cache hits rate" line on the second nightly after it lands, not a
green check** — this section is what happens when that distinction is not made.

**The rule:** before adding a cache, check what the existing ones actually return. A
0 %-hit entry is not neutral; it costs quota, download time, and the room a working cache
needed. Read `created_at`, `last_accessed_at` **and the hit rate** — the first two only
tell you the entry is being written and read, not that it is worth anything.

## Warming costs runner time, not cap

#1084 added a build-only `push: master` run to `Windows.yml` (`build`) and `asan.yml`
(`asan-windows`). It is worth being precise about which budget that spends, because the
instinct is to check it against the cap and the cap is not what it touches.

**Entries: unchanged.** Every key here ends in `-<run_id>-<attempt>` and is saved through
`save-cache-pruned`, which deletes this ref's superseded entries under the same lineage
prefix on a **confirmed save** — not only on a refused one. So the store holds one entry
per (lineage, ref) whether that lineage is written once a day or fifteen times. Warming
raises the **save rate**, and the save rate was never the thing the cap counted.

**Runner time: one hosted `windows-2025` job per workflow per warm**, plus `asan.yml`'s
seconds-long `detect-changes`. The shards, the test tree, the shader pack and the three
self-hosted Linux sanitizer jobs are all gated off on `github.event_name != 'push'`. The
Linux jobs are excluded on their own merits, not for tidiness: they cache on the box's
local disk, so a warm would bank nothing, and their queue is already the largest single
term in the per-PR wait (p90 128 min, max 304).

**And the burst is bounded by concurrency, not by hope.** `cancel-in-progress` is false
for a push, and a concurrency group holds at most one PENDING run — a third merge cancels
the second's pending run and takes its place. So a burst of twelve merges collapses to
"the warm in flight, plus the newest commit", and the run in flight is never the one
cancelled, so nothing starves. The `push` and `schedule` lanes are kept in **separate**
groups (`github.event_name` is part of the group) precisely so this cannot reach the
nightly: sharing a group would let the next merge cancel a pending full test run.

## Who actually has a claim on the cap

Measured 2026-09-06 by reading every workflow's triggers and `runs-on`. Rule 5 above only
means something once this table exists, and it is much shorter than the 17 workflow files
suggest:

| Job | Runner | Runs on a PR when | Cache it justifies |
|---|---|---|---|
| `Windows.yml / build` | windows-2025 | every native change | `sccache-windows-2025-release`, `vcpkg-Windows`, `Windows-vulkan-prebuilt-sdk`, `ffmpeg-Windows` |
| `asan.yml / asan-windows` | windows-2025 | every native change | `sccache-asan-windows-2025` (#1082); shares the vcpkg and Vulkan entries above |
| `vulkan-software.yml / lavapipe` | windows-2025 | only its own file, `VulkanCapabilities.*`, the scene filter, the coverage script and the cache-identity actions, plus nightly | **none of its own** (#1705): restores the `Windows.yml / build` sccache and FFmpeg entries read-only, configured by the same `windows-ninja-configure` action, and saves only vcpkg |
| `dist-archive.yml / archive` | windows-2025 | only 4 paths (`CMakeLists.txt`, two `cmake/*.cmake`, its own file) | vcpkg only. A full Dist build with **no compiler cache**, and that is correct — a job that runs on a few percent of PRs should not hold ~2 GiB. |
| `steam-stub.yml / single-valve-tu` | ubuntu-24.04 | only Steam-seam changes | none; it compiles one TU |
| `clusterfuzzlite-pr.yml / fuzz` (ASan, UBSan) | ubuntu-24.04 | only fuzzed-parser, harness and fuzz-build changes (#1917) | `cflite-vcpkg-*`, **restore only**; the nightly `fuzz.yml / clusterfuzzlite-batch` is its producer |
| `pre-commit`, `detect-changes`, `cancel-merged-pr-runs` | ubuntu-latest | every PR | none; seconds |

Rule 5 says the store exists for hosted jobs on a pull request, and the two `windows-2025`
rows are the only ones that qualify. The **producers** of what those rows restore have a
claim by extension and are not on this table because they never run on a PR: the nightly
cron, and since #1084 the build-only `push: master` warm in the same two workflows. A
producer that is throttled to protect the cap simply moves the cost onto every PR that
restores what it did not write.

The two `windows-2025` rows are conditional as of #1076: `Windows.yml` and `asan.yml` carry the
routing to send them to a self-hosted runner behind `vars.OLO_WINDOWS_SELF_HOSTED`, and every
Windows sccache step is gated on `runner.environment == 'github-hosted'`. The variable is unset and
no Windows runner is registered, so today they are hosted and the entries above are real. **If that
switch is ever flipped, `sccache-windows-2025-release` (1825 MiB) and `sccache-asan-windows-2025`
(~660 MiB) leave the store on the PR path, and this table has to be redone** — see
[ADR 0019](../adr/0019-windows-ci-self-hosted-routing-lands-switched-off.md).

Everything else that runs on a PR is **self-hosted by default** — `asan.yml`'s ASan + LSan Linux
job, `vulkan-off.yml`, `steam-stub.yml / stub-build` — and caches on the box's local disk. Each of
those falls back to a hosted runner on a fork PR or when `OLO_LINUX_SELF_HOSTED` is off, and a
hosted fallback DOES restore from this store, so the entries below are the same ones.
**`asan.yml`'s UBSan and TSan Linux jobs left that list in
[#1219](https://github.com/drsnuggles8/OloEngineBase/issues/1219)** and now default to hosted;
setting their `OLO_LINUX_<ARM>_SELF_HOSTED` rollback variable puts them back. They add nothing to this table: their `Save sccache storage` step is gated
`github.event_name != 'pull_request'`, so a PR run restores the nightly's entry and writes none
of its own. That gate is what keeps a routing change out of the cache budget, and it is the
first thing to re-check if either arm is ever given a PR-ref save.
Note the trap: a self-hosted runner still talks to the **remote** Actions cache service, so
an `actions/cache` step there spends the shared cap exactly like a hosted one does. Being
self-hosted does not make a cache free; using local disk does.

And everything else in the fleet — `SonarCloud`, `cross-vendor`, `fuzz`, `video-ffmpeg`,
`gpu-*`, `flaky-repro-281`, `release` — is `schedule` or `workflow_dispatch` only. It has no
claim of its own; `fuzz`'s batch job is the producer of the `cflite-vcpkg-*` entry the
`clusterfuzzlite-pr.yml` row restores. `Linux-vulkan-prebuilt-sdk` (314 MiB) is not one of them any more: #1711 moved
`video-ffmpeg.yml`'s linux arm onto `setup-linux-build` without the LunarG SDK, and the entry is
now banked by the hosted arms of the `setup-linux-build` callers that keep the SDK (see its row
above).

## Adding a cache to this repo

- Add its steady size to the table above and check the total still clears the wall.
- Save through `save-cache-pruned`, with `prefix` set to the key minus its
  `-<run_id>-<attempt>` tail, and grant the job `actions: write`.
- Gate the save on `github.event_name != 'pull_request'` unless the entry is small
  (a few MiB) or genuinely PR-specific. "PR-specific" means the run produced something the
  default-branch snapshot does not already hold — **not** merely that a PR ran. vcpkg is
  the worked example: a PR that does not touch `vcpkg.json` restores master's snapshot and
  would re-bank a byte-identical copy, so `setup-vcpkg` now emits an empty `cache-key`
  when the restore already matched the hash-specific prefix. Measured on PR #1075 before
  the fix: eight entries on one PR ref in two hours (two per push — Windows.yml and
  asan.yml each save one), ~3.0 GiB of a ~9.3 GiB store, every one a copy of what master
  already had. Count `saves per push × open PRs`, not `saves per PR`.
- **A `workflow_dispatch` run on a `feature/*` branch banks its caches against that
  branch's ref**, and those entries outlive the branch. `cache-prune.yml` now deletes
  entries whose branch is gone, mirroring the closed-PR rule — but if you dispatch a
  heavy workflow on a branch to measure something, expect ~1.7 GiB of branch-scoped
  entries to exist until it sweeps.
- If the key embeds a content hash, confirm `cache-prune.yml`'s prefix regex strips it
  (`-[0-9a-f]{32,}$`). A key whose varying part is **not** hex — the Vulkan SDK entries end
  in a version, `…-prebuilt-sdk-true-1.4.321.0` — is not stripped, so a version bump
  orphans the old entry and only the 30-day age-out collects it. Acceptable at 229 MiB;
  it would not be at 2 GiB. Size the key shape to the entry.
- **Check the read cadence before relying on the age-out** (see the 30-day note above).
- **A workflow that is finished is a cache that is still charged.** The nightly
  `flaky-repro-281` hunt held 886 MiB for an investigation closed months earlier; its
  schedule is gone. Retire the schedule when you retire the question.

## The other half of #1073

The sccache entry did not exist because the store was read-only. The **vcpkg** entries did
exist, in quantity, and had never once been read — a separate fault entirely: the restore
and the save spelled the same directory two different ways, and `actions/cache` hashes the
path string into each entry's version. See
[cache-entry-version-is-the-path-string.md](cache-entry-version-is-the-path-string.md).
Do not assume one cause explains every cold cache in a repo; check each prefix's
`created_at` (is anything written?) and `created_at == last_accessed_at` (is anything
read?) separately.

## 2026-10-11 MSVC Release capacity

Size Release from unique objects requested by a complete build, then account for
concurrent saves and key rotations before choosing its cap. #1584's no-save hosted
probe [38177455638](https://github.com/drsnuggles8/OloEngineBase/actions/runs/38177455638)
measured **2070 current objects / 2,818,896,940 bytes (2688.31 MiB)**, all resident at
completion. The previous 2G cap caused LRU eviction before reuse; the older 4.55 GB
union included obsolete source keys and overstated current needs. Release now budgets its
snapshot at **3200M**, leaving **511.69 MiB (19.03%)** for growth. Since #1971 the hosted run
compiles at 8G and `scripts/sccache_snapshot_prune.py` cuts the directory back to the entries the
build used, within a snapshot budget, before the save.

**2026-12-07 (#1971): the object set reached that budget.** Branch dispatch
[47903514936](https://github.com/drsnuggles8/OloEngineBase/actions/runs/47903514936), the first run
of the prune, used **2245 entries / 3,355,754,784 bytes (3200.30 MiB)**, 311 KB over 3200M, and
dropped one entry with a warning. The old cap had shown this as eviction, not as a size. The
budget is now **3712 MiB (3,892,314,112 bytes)**: the measured set plus the same 511.69 MiB
reserve. The live store held 16.41 GB on master that day with one Release snapshot at
3,352,162,448 bytes, so the steady set rises by about 0.54 GB to ~16.95 GB (~16,160 MiB) after
the next save, under the 20000 MiB ceiling. The overlap scenarios in the table below were taken
at 3200M; at today's larger other entries the three-snapshot stress case no longer fits under
25 GB with or without this raise, which is why confirmed-save pruning keeps one Release entry
per ref. See the
[matched controls](windows-sccache-warm-reuse.md) for the root-cause evidence.

The live REST storage-limit endpoint confirmed **25 GB**. The cache listing contained
12 entries / **10,596,655,761 bytes**: the legacy Release snapshot cost **2,146,601,232
bytes**, and everything else cost **8,450,054,529 bytes**. Budget the new snapshot at
its full cap, not an assumed archive-compression discount:

As measured on 2026-10-11 at 3200M; superseded by the 2026-12-07 note above, under which the
three-snapshot rows no longer fit:

| Selected overlap scenario | Conservative bytes | Limit remaining |
|---|---:|---:|
| Other entries + one full new Release snapshot | 11,805,497,729 | 13,194,502,271 |
| Other entries + three full new snapshots + legacy 2G snapshot | 20,662,985,361 | 4,337,014,639 |
| Above + Windows vcpkg, Vulkan SDK, Windows ASan and Linux vcpkg rotations | 24,326,580,474 | 673,419,526 |

Three snapshots allow the old entry plus simultaneous push/nightly saves before
confirmed-save pruning. The additional legacy identity can survive until the janitor
groups it with the fingerprinted lineage. Rotation allowances use the current entry
sizes: Windows vcpkg **1,482,075,738**, Windows Vulkan **268,769,601**, Windows ASan
**1,568,935,714**, Linux vcpkg **343,814,060** bytes. This stress case retains **642.22
MiB** under the limit. This is not a bound for simultaneous replacement of the whole
fleet: also overlapping all three Linux sanitizer snapshots adds **3,863,327,875
bytes**, making this scenario **28,189,908,349 bytes**, over the limit. Do not schedule
extra branch producers or deliberately rotate all lineages together on the strength
of this table. The diagnostic 8G probe cannot save, and PRs still cannot save compiler
snapshots. Confirmed-save pruning and the janitor remain necessary; remeasure peak
occupancy if producer concurrency or save cadence changes.

Keep the **20000 MiB** working ceiling: it leaves **3841.86 MiB** below 25 GB, exceeding
the largest single capped entry (3712 MiB since #1971). No quota increase, cache purge or ASan
cap change is part of this fix. These are dated measurements, not a permanent budget: remeasure
the complete object set and listing after graph, image or dependency changes. The
current MSVC cache has no separate preprocessor entries in the native control; if
compiler/direct-mode behavior changes, budget the full archived directory as well
as the requested object set. Actual
matched master/following-PR recovery remains required; capacity arithmetic is not that
acceptance evidence.

## See also

- [sccache-cap-vs-object-set.md](sccache-cap-vs-object-set.md) — how to pick a
  `SCCACHE_CACHE_SIZE`, and what a cap 20 % under its object set actually costs.
- [ci-cache-that-looks-alive.md](ci-cache-that-looks-alive.md) — the same store, one
  layer up: four ways a cache restores, logs a hit, and rebuilds everything anyway.
  Read §3b first; this file is what happened when only §3b's *rule* was written down and
  not its arithmetic.
- [vcpkg-dependency-management.md](vcpkg-dependency-management.md) — where the manifest
  hash in the vcpkg cache key comes from.
- [docs/ops/self-hosted-gpu-runner.md](../ops/self-hosted-gpu-runner.md) — the structural
  escape: a cache on local disk has no save step to refuse, no ref scoping and no cap.
