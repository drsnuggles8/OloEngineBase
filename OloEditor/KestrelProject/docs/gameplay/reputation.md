# Reputation and the star rating

Status: technical contract of the native module (#1860). It applies [G-11](guests-and-networks.md#g-11)
(category reputations, an overall summary, the actual causes), [G-03](guests-and-networks.md#g-03) (guests do
not choose by a single score), [D-21](../VISION.md#d-21) (the snow is real) and
[U-05](../experience/UX.md#u-05). Every number is an [EXP-05](../OPEN_QUESTIONS.md) placeholder
(`Reputation::Tuning` and `Reputation::kRules` in `KestrelReputation.h`); nothing here is human-playtested.

**A resort is known for six things, each worked out from what its guests lived through. A category starts at
full marks and loses points to named causes and to nothing else, and the stars are the categories' weighted
average. So what drives the rating is the model itself, not a second guess at it. No guest decision reads it.**

Code: `Source/Kestrel/Reputation/` (`KestrelReputation.h` is the API) and `Assets/Scripts/Source/Reputation/`.

## Switching it on

**A player's new game has it** (owner, 2026-12-23): **New sandbox** in the launcher switches on the reputation and the ski patrol
(`World::OpenResort`). The First Descent lab (CP1) and the First Business labs (CP2) are fixed references, have neither, and play and look as before.
A loaded save keeps what its game had. A world has reputation when it has a `KestrelReputationComponent`. The other ways to give it one
are the same as for the [ski patrol](patrol.md#switching-it-on):

| how | for |
|---|---|
| the new-world parameter `"reputation": 1` (`World::NewWorld`) | a host that starts a world with parameters |
| `KestrelReputationComponent:` on an entity of a scene | every world of that scene. `KestrelStart.olo` is also the First Descent scene, so not there while that lab must stay as it is |
| `"reputation": 1` in a business lab's configuration | [the CP4 lab](../validation/headless-fixture.md#reputation-lab) |

Without it nothing is counted, the views have no rows, the HUD says `unavailable` and its rating readout is no button.

## From a day to the stars

**Counted.** Most counts are the guests' own [day report](guests.md#crashes-and-satisfaction). The rest reach
`Reputation::Inputs` when they happen. The guests' midnight closes the day (`Reputation::CloseDay`): after everything due
by then has happened, so a guest who gets home at that second is home, and before anything of the day is reset.

| category (weight) | cause | share of | points at 100 % |
|---|---|---|---|
| Snow (25 %) | bare ground, ice, cut-up snow, slush and wet snow under a run where the guest judges it | runs | 1000, 800, 250, 400 |
| Pistes (20 %) | runs harder than the guest wanted | runs | 1500 |
| | runs past their comfortable number | runs | 1000 |
| | left because nothing open suited them | guests | 1000 |
| | their pistes [closed long before the lifts](guests.md#a-piste-outside-its-hours) | guests | 150 |
| Lifts (20 %) | the queues at the lifts ([below](#how-long-the-queues-were)) | the average queue | 1000 |
| Food and shelter (15 %) | hunger, cold, exhaustion | guests | 1000, 700, 500 |
| Value (10 %) | the pass took over half their budget | guests | 1000 |
| Safety (10 %) | crashes (every fall once), injuries | guests | 5000, 40000 |
| | the injured waited for help ([below](#how-long-the-injured-waited)) | the average rescue | 300 |
| | brought home by staff, at midnight or before | guests | 10000 |

A run on ice counts against the snow only, although it also makes a guest complain about the run: the difficulty is
judged without the ice. **Bad weather costs nothing**: the resort did not make it. What the weather does to the snow,
and to guests without shelter, counts.

**Remembered.** Each new day with guests fades the older ones by a sixteenth, so half of what is remembered is from the
last 11 such days, and a busy day weighs more than a quiet one. A day without guests fades nothing: a closed season is
neither forgotten nor forgiven. The runs' memory moves only on a day with runs.

**Scored.** A cause's share times its points is what it takes from its category's 1000. Causes that would take more
than 1000 share it in proportion. A category without evidence (no run was ever begun) is left out of the average. The
rating is 0 to 1000, shown as 0 to 5 stars. The causes' costs add up to what the rating lacks, up to rounding.

**Rated** from 50 guests on. Until then the HUD says `not rated yet`. The last 200 rated days are kept: for the trend, and so that the [page at the
season's end](../validation/simulation-clock.md#the-seasons-end) knows what the rating was before the season.

All of it is integer arithmetic. It draws no random number.

A [ski school](ski-school.md) has no input of its own. What a lesson changes is the guest: it is ready for harder runs,
so fewer of its later runs count as too hard.

## How long the queues were

Nearly every guest waits too long once in a day, also at a good resort, so a head count of them says nothing. What counts is **how long the
day's average queue took**. These are first guesses (EXP-05):

| a queue of | costs |
|---|---|
| up to 5 minutes | nothing |
| 10 minutes | an eighth of the lifts' stars |
| 25 minutes | half |
| 45 minutes or more, or turned away from the queue | all |

Every queue a guest stands in counts once, when it boards or is turned away, in proportion between 5 and 45 minutes (`Tuning::kShortWaitSeconds`,
`kWorstWaitSeconds`), and the day's cost is their average. The guest's own `Queue` complaint, past 10 minutes, is about its mood and is not used here.

## How long the injured waited

The [ski patrol](patrol.md#response-time) keeps the one record of its response times, and the safety category reads it:
the day's average wait counts for all of the day's guests. Up to 10 minutes costs nothing. 40 minutes, when the mountain
rescue from the valley has to come, costs the most; in between it costs in proportion. A day on which nobody needed help costs
nothing, and so does every day of a resort without a patrol, which is judged on its crashes, injuries and strandings.

- **Whoever still waits at midnight has waited until then**, in the day that ends (`Patrol::DayEndingAt`): the
  patrol's own midnight comes after the guests'.
- **A crash counts once.** Guests who ski past somebody nobody has reached yet complain of a crash too
  ([guests](guests.md#crashes-and-satisfaction)); what they saw is the slow rescue, not another fall.
- **A guest who lies injured at midnight is an injury, not a stranding**, though staff bring it home with the others.

## No guest decision reads it

[Demand](economy.md#native-module-contract-1751) reads lifts, pistes, waits, prices, snow and weather. The code that
decides for guests includes `KestrelReputationInputs.h`, which has no rating in it. Three tests hold the rule:

- `KestrelReputation.NoGuestDecisionReadsTheRating` holds one resort at five stars and its copy at none for a fortnight
  and requires every other part of the [state digest](../validation/deterministic-core.md#the-state-digest) to be equal;
- `KestrelReputation.CountingItChangesNothingElse` compares a world with reputation and one without in the same way;
- `KestrelReputationBoundary.TheCodeThatDecidesForGuestsCannotSeeTheRating` pins the files that may include the rating.

## Views

| view | rows | columns |
|---|---|---|
| `Kestrel.Reputation` | one, or none without reputation | `Rated`, `Rating` (0 to 1000), `Change` against `ChangeDays` rated days ago (at most 7; 0 days: nothing to compare with), `GuestsRated`, `GuestsNeeded`, `GuestsToday`, `RunsToday`, `TodayKnown`, `TodayRating` |
| `Kestrel.ReputationCategories` | one a category | `Category`, `WeightPercent`, `Known`, `Score`, `Change`, `TodayKnown`, `TodayScore` |
| `Kestrel.ReputationCauses` | one a cause | `Cause`, `Category`, `OfRuns`, `SharePerMillion`, `RatingHundredths` (what it takes from the rating's 1000, in hundredths), `TodaySharePerMillion` |

The `Today` columns are the day's guests alone, so far. They move while guests ski; the rating moves at midnight. There
is no command: a reputation is earned.

## The rating panel

The **RATING** readout in the top bar is a button. It opens a panel with the stars (`1.9 / 5 stars`, beside a bar of five parts, one a star), how they moved, the six categories
with today's figures beside them, and the four causes that cost the most stars, each with its cost and what
helps, and with its share unless it is an average (the queues, the wait for help). A cause that takes less than a twentieth of a star says `<0.1`: several of them can take a tenth together. `NOTHING COSTS
STARS` means exactly that. The top bar and the panel word a star figure in one place (`ReputationText.Stars`). A cause that lies on the mountain is a button too: it lays the map that shows it over the terrain (icy runs the
**Quality** map, bare ground **Depth**, crowded runs and queues **Guests**, runs too hard **Runs**), and a second click takes it off again.
Before the resort is rated the list is today's trouble. Bars are always beside their number, never colour alone.

## Save and digest

The save block is format 2 (1, without the early closing of pistes, is still read): today's counts, the evidence, the guests rated and the day log. Another version, a truncated
block or a state this module could not have produced (a cause that touched more than everyone, a day log out of order, a
score past full marks) refuses the whole load ([D-6](time-and-history.md#d-6)). The digest section `Kestrel.Reputation`
covers the same fields. The `Economy` scenario of the [invariance suite](../validation/deterministic-core.md#command-traces-and-the-foundation-invariance-suite)
carries reputation across a midnight at every speed, frame budget and camera, from a save.

## Open and not built

- **Every weight, cost and memory length** is a first guess for the owner's balancing (EXP-05).
- **Reputation as a cause of anything**: investment opportunities ([A-11](empire-and-acquisitions.md#a-11)), resort
  stages and events use it in the full game, not in the slice.
- **A sound or a scene in the world when the stars change** ([D-22](../VISION.md#d-22)) belongs to the reaction round, #2170.
