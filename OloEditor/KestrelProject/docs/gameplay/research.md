# Research and the 1950s tech tree: statuses, command, views and save

Status: technical contract of the native module (#1752), implemented 2026-12-10. It applies
[P-11](progression-and-research.md#p-11) as year-gated unlocks: each technology has its own
year, and there are no eras ([D-37](time-and-history.md#d-37), #2340), [AUD-09](progression-and-research.md#aud-09) (research
unlocks capabilities, never basic usability), [T-06](time-and-history.md#t-06) (historical availability
mixed with player research) and [P-04](progression-and-research.md#p-04) (interconnected branches). The
tree's years and costs, and research paid from cash rather than from research points, are **defaults
under EXP-08** ([open questions](../OPEN_QUESTIONS.md)), not decisions; nothing here is human-validated.

**Research is one command that pays once from the resort's cash and unlocks a technology for good.**
Which technologies exist, when they become available and what they cost is content; what they unlock is
named by the content that needs them. Code: `Source/Kestrel/Research/` (`KestrelResearch.h` is the API).

## The tree is content

Every technology is a `TechNode` definition ([content definitions](../validation/content-definitions.md#technode)),
in `Assets/Content/TechTree.olocontent`: a `Year`, a `ResearchCost` in whole currency units and
optional `Prerequisites`. A `Building` or `LiftType` names the technologies it needs in `RequiresTech`.
Adding a node, moving its year or making a building need it is a data edit; a running world keeps the
content it pinned at its start ([D-1](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990)).

**`Year` names the winter a technology comes with: it is there from 1 November of the year before.** A node of 1952
comes on 1 November 1951, before the season, so the player can build with it for that winter (owner decision,
2027-01-01, [D-37](time-and-history.md#d-37)). `kArrivalMonth` and `kArrivalDay` in `KestrelResearch.h` are the only
place that holds the day; the page and the message read it from the view. A new game begins on 1 November 1950 with the
nodes of 1950 only, as before: the tree has none of 1951, so the first winter is unchanged.

The slice tree, with placeholder costs:

| Branch | Nodes (year, cost) | Unlocks |
|---|---|---|
| Lifts | Rope tows (1950, free) → T-bar lifts (1950, 5,000) → Single chairlifts (1955, 15,000) → Double chairlifts (1958, 25,000) | the lift type of the same name |
| Grooming | Boot packing (1950, free) → Snow rollers (1952, 3,000) → Machine grooming (1962, 20,000) | one boot crew, faster and steeper passes, depots from rollers onward ([#1738](snowpack.md#night-shifts-and-snow-guns)) |
| Snowmaking | Snow guns (1963, 30,000), after Snow rollers | reservoirs and snow guns |
| Services | Ski school (1950, 1,500); Mountain first aid (1950, 800) | the Ski school and First-aid hut buildings. The hut has no effect in the simulation yet, so neither it nor its technology is shown (`Offered: false` in the content) |

## Statuses

A node's status follows from the world's researched list, its pinned content and the date (the
clock's, never a wall clock). In this order:

| Status | When |
|---|---|
| `Unlocked` | researched; or `ResearchCost` 0, its day has come and every prerequisite is unlocked (known to every resort) |
| `NeedsYear` | its 1 November has not come, whatever the prerequisites |
| `NeedsPrerequisite` | a prerequisite is not unlocked |
| `Available` | everything else: it can be researched now, if the resort can pay |

A definition with `RequiresTech` is **available** when every node it names is unlocked. Construction
refuses a building that is not, with the missing node and why ("Needs research: Ski school has not been
researched yet."). The [lift tool](lift-tool.md) offers only the lift types research has made available, and construction refuses the others the same way.

## The command

`Kestrel.ResearchTechnology`, payload `{ ContentRef Node; i64 QuotedCost }` (16 bytes). It is a module
command: journalled, replayed and refused like every other (#1849). Refusals, checked at submission and
again when applied, each change nothing:

- the node is not a `TechNode` of this world's content;
- `QuotedCost` is not the pinned `ResearchCost` (in minor units): the player is never charged an amount
  they were not shown;
- it is already unlocked ("already researched", or "already known" for a free node);
- `NeedsYear` ("Double chairlifts becomes available on 1 November 1957.") or `NeedsPrerequisite`
  ("Single chairlifts needs T-bar lifts researched first.");
- the previous month's close is pending (as for construction);
- the book's cash is less than the cost.

Applied, it posts the cost to the resort's book (the construction book) with `RecordExpense(Research)`:
Dr `Research`, Cr `Cash`, in the current month ([ledger](ledger.md)). Research is an operating expense,
not capex: nothing is depreciated and nothing is refunded. Then the node joins the researched list with
the simulated second and the amount paid.

## State views

| View | Rows | Columns |
|---|---|---|
| `Kestrel.Research` | one per `TechNode`, ID ascending | `NodeKey` u64 (the node's `ContentRef`), `Status` u32, `FirstDay` i32 (the first day it can be had in this world, as 19511101), `Cost` i64 (minor units), `ResearchedAt` u64 (simulated second of the research; 0 also when not researched, so read `Status`), `MissingPrerequisite` u64 (first prerequisite not unlocked, else 0) |
| `Kestrel.Unlocks` | one per definition of a type with `RequiresTech`, ID ascending | `DefinitionKey` u64, `Available` u32 (1 or 0), `MissingTech` u64 (first required node not unlocked, else 0) |

The publisher republishes when the researched list changes and on each 1 November. C# reads them through
`ResearchView` and `ResearchAvailability` (`Assets/Scripts/Source/Research/`); the build tools offer only
available buildings and pick up an unlock on the next frame. `ResearchAvailability` has the shape of the
build menu's `IBuildAvailability` (#1754): `Revision` and `LockedReason(definitionId)`.

## Save and digest

`KestrelResearchComponent` lives on the world entity; `NewWorld` creates it empty. Its save block is
format 1: `u32` version, `u32` count, then per record the node ID string, `u64` ResearchedAt and `i64`
Paid. Another version, a truncated or oversized count, an unsorted list, a negative amount or a node ID
outside `kestrel.tech.*` refuses the whole load with an error naming the reason. Saves keep refusing other
versions until release ([D-6](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990)).
The digest's `Kestrel.Research` section (version 12, [deterministic core](../validation/deterministic-core.md))
writes the same three fields per record; a world without the component digests as an empty list.

## The panel

The HUD's **Research** button opens the page (#2288, sketch 9 of 2026-12-25, approved as a starting point): a row for
each `Branch` of the content, the years from left to right with the year now as a red line, and each technology where it
can first be had. Under its name stands `known`, its price, `from 1 Nov 1957` or `needs Snow rollers`; lines lead from what it
needs to itself. Below, the chosen one: its `About`, what can then be built, the button with its price, and what is left
of the funds after that or how much is missing. The page starts with the first technology the player can research.
Under the funds it says what comes next: "Next, from 1 November 1954: Single chairlifts."

On 1 November a message names what is new, "New for winter 1951/52: Snow rollers", and a click on it opens the page. There is
none when nothing is new. After an advance over several years there is one for each winter that brought something.

Where the years have no room side by side (large text), the technologies of a row follow each other under its name.
`ResearchPanel.MostNodes` and `MostRows` are what the scene has widgets for; `ResearchChecks.BeforeResearch` fails when the content outgrows
them. Opening the page closes the other panels, and the reverse.

## Open and not built

- **Research points**: the slice pays research from cash. Points from staff or operating experience
  ([P-05](progression-and-research.md#p-05), EXP-08) wait for staff (#1750) and the owner's pacing call.
- **Pacing and costs**: every year and cost above is a placeholder for the owner's balancing pass.
- **Manufacturer partnerships and early adoption** ([P-06](progression-and-research.md#p-06)).
- **The years after 1963.** The mid-2027 version covers 1950 to 2027 ([D-37](time-and-history.md#d-37)); the tree's last node is of
  1963. What comes later, with a source for every year, and a start in a later year are #2340.
