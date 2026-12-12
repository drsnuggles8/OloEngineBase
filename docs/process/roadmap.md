# KESTREL slice roadmap

The order in which the open issues of the *KESTREL: vertical slice* milestone are worked, from now
to the slice. It has no dates: the order follows from each issue's dependencies and from the
checkpoints, not from a calendar. The goal and its critical path are in [north-star.md](north-star.md);
this page only orders the work toward it.

Each issue's `blocked_by` in its score block is the source of truth for what waits on what. This page
explains the order those edges produce and the choices they leave open. The orchestrator refreshes
it when the order changes (a stage or checkpoint completes, the queue changes, or the owner reorders),
not after every merge: closed issues are dropped then.

## Filling a free worktree slot

1. A newly unblocked item on the path to the next checkpoint goes first.
2. Otherwise, take the next item in the standing queue:
   1. #1930: the production-art pipeline pilot (ropeway, hut, skier). It measures what one asset costs
      to make, which sizes the asset work after the slice.
   2. #1757: the performance gate's busiest-view benchmark. The engine readiness review wants it
      first, and it gates #1758, #1928 and #1747.
   3. #1929: the runtime UI data layer. It gates CP2 and #1861.
   4. #1737: the snowpack simulation. It gates #1736, #1738, #1739 and #1858.

## Stage 1: foundations being finished

- #1755 basic save and resume (with #2001 and #1979).
- #1990 a generic construction record for buildings, lifts, trails, grading and clearing. It unblocks
  the lift and trail tools.
- #1745 guests choosing runs and lifts. It unblocks #1746, #1751, #1756, #1863 and #2015.
- #1733 the full mountain at strategy-camera distance, with the horizon beyond the 10 km box. It
  unblocks #1734.

## Stage 2: CP1 First Descent (#1865)

Build, test-run and open a lift and a piste on the mountain, and watch guests use them.

- #1741 lift building tool and #1742 trail authoring tool, in parallel once #1990 lands.
- #1744 1950s lifts on screen, after #1741.
- #1863 guests on screen, after #1745. The rest of #1748 (the skier's stand-in swap) rides with it.
- #1753 needs only the owner's check on the GTX 1660 PC.

## Stage 3: CP2 First Business (#1866)

The resort earns and spends money and keeps its guests.

- #1746 guest needs and the satisfaction score, after #1745.
- #1751 economy: pass prices, demand, running costs, loans, after #1745.
- #1750 staff core: lift operators, wages and coverage.
- #1929 the runtime UI data layer.

## Stage 4: CP3 First Fun Prototype (#1867) and the first external playtest (#1868)

The congestion loop is fun enough to put in front of testers.

- #1861 guest flow overlay and lift queue panel, after #1929.
- #1859 basic ski school and #1860 reputation and the star rating, after #1746.
- #1750's follow-ups: #1857 ski patrol, #1856 maintenance crews, then #1864 wind holds and breakdowns.
- #2015 lift falls and stops, after #1745.
- #1759 a packaged build with a main menu and settings.
- The external playtest also needs the owner's steps: #1851 the Steam Playtest app and #1847 the
  feedback host, then #1853 protected publishing and #1854 opt-in telemetry.

## Stage 5: world depth, in parallel tracks

These run beside stages 2 to 4 whenever a slot is free, in this order within each track:

- **Snow:** #1737 snowpack → #1736 seasonal look, #1738 grooming and snowmaking, #1739 avalanche
  risk → #1858 visible avalanche incidents.
- **Mountain:** #1734 distant forest, after #1733 → #1855 grading and clearing on the full mountain
  (also after #1742) → #1862 full-resort saves.
- **Sound:** #1756, after #1745.
- **Art:** #1930's part 2, the slice's 1950s lift and building set. After it, a new issue for the
  full game's asset catalogue and production strategy, sized from the pilot's measured cost per
  asset.

## Stage 6: scale and performance

- #1758 graphics presets and #1928 the crowd renderer at slice scale, after #1757.
- #1747 the 20,000-guest simulation within budget at every speed, after #1745, #1746 and #1757.
- #1869 the slice's final performance gate: 1080p60 at the 95th percentile on a GTX 1660 with
  20,000 simulated skiers. It depends on nearly every item above and closes the slice.

## Risks to the order

- The 20,000-guest scale (#1745, #1747) and the terrain budget (#1733) have the lowest confidence. A
  miss there reorders stage 6 ahead of stage 5.
- Besides stage 4's code items, the external playtest waits on the owner's Steam and feedback-hosting
  steps, which no worker can take.
