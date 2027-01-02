# Save and resume: the versioned KESTREL save

Status: implemented by [#1755](https://github.com/drsnuggles8/OloEngineBase/issues/1755), the CP3 basic save, on the engine's save-game system ([native-game-module.md](../../../../docs/guides/native-game-module.md#save-version)). This is a technical contract, not a design decision. Full-resort saves (integrated snowpack, terrain and forest deltas, 20 000+ guests), the size and time budgets, and save migrations belong to [#1862](https://github.com/drsnuggles8/OloEngineBase/issues/1862). Nothing here is human-playtested.

**A save holds every authoritative system the module registers, under one KESTREL save version. A save of a version the build does not read is refused before anything is restored, its file is backed up, and the player is told why ([AUD-27](../gameplay/time-and-history.md#aud-27), narrowed by [D-6](../gameplay/time-and-history.md#d-6): no migrations until release).**

## What a save holds

Each system saves its component in its own block, and each block also refuses a version but its own:

| System | Component | Block version | Contract |
|---|---|---|---|
| Calendar, speed and pacing | `KestrelClockComponent` | 3 | [simulation clock](simulation-clock.md) |
| RNG domains and reseed lineage | `KestrelSimulationComponent` | 2 | [deterministic core](deterministic-core.md#saving-loading-and-reseeding) |
| Probes (CP0 workload) | `KestrelProbeComponent` | 2 | [deterministic core](deterministic-core.md) |
| Ledger | `KestrelLedgerComponent` | 4 | [ledger](../gameplay/ledger.md) |
| Construction records | `KestrelConstructionComponent` | 8 | [construction transactions](../gameplay/construction-transactions.md#state-saves-and-the-digest) |
| Economy, demand, loans and distress | `KestrelEconomyComponent` | 2 | [economy](../gameplay/economy.md#native-module-contract-1751) |
| Research and unlocks | `KestrelResearchComponent` | 1 | [research](../gameplay/research.md) |
| Reputation and star rating, when switched on | `KestrelReputationComponent` | 1 | [reputation](../gameplay/reputation.md) |
| Names the player gave, not in the digest | `KestrelNamesComponent` | 1 | [names](../../../../docs/guides/kestrel-game-ui.md#names) |
| Piste network | `KestrelPisteNetworkComponent` | 2 | [piste network](../gameplay/piste-network.md) |
| Lifts | `KestrelLiftsComponent` | 2 | [lifts](../gameplay/lifts.md) |
| Guests | `KestrelGuestsComponent` | 3 | [guests](../gameplay/guests.md) |
| Ski patrol: crew, open calls, sweeps and response times, when switched on | `KestrelPatrolComponent` | 1 | [ski patrol](../gameplay/patrol.md#save-and-digest) |
| Ski school: lesson price, instructors, today's pupils | `KestrelSkiSchoolComponent` | 1 | [ski school](../gameplay/ski-school.md#save-and-digest) |
| Snow, refinement, fluxes, grooming orders and stored water | `KestrelSnowpackComponent` | 4 | [snowpack](../gameplay/snowpack.md) |
| Weather | `KestrelWeatherComponent` | 2 | [weather](climate-weather.md) |
| Geographic reference | `KestrelGeoReferenceComponent` | none of its own | — |

The world's content IDs and fingerprint travel in the engine's `GameContent` block: a save whose content is not available is refused ([content definitions](content-definitions.md)). The integrated CP3 save is verified in [#1867](https://github.com/drsnuggles8/OloEngineBase/issues/1867).

## The KESTREL save version

`Kestrel::kSaveVersion` (`KestrelModule.h`, now 29) is the version of all those blocks together. A PR changing, adding or removing blocks normally bumps it once. The owner requested a second bump in [the #1737 history review](https://github.com/drsnuggles8/OloEngineBase/pull/2029#discussion_r4903585161) so the earlier snowpack prototype is refused. The table in `KestrelSaveResume.EveryBlockVersionChangeBumpsTheKestrelSaveVersion` pins every block's version and fails until the bump is made.

| KESTREL save version | Change |
|---|---|
| 1 | Original versioned save (#1755), including lifts (#1743) |
| 2 | Construction block 5 and ledger block 4 (#1990) |
| 3 | Guest block 1 (#1745) |
| 4 | Snowpack block 1 (#1737 prototype) |
| 5 | Snowpack block 2 adds sector wind history and drainage (#1737) |
| 6 | Guest block 2 adds needs, breaks, incidents, daily satisfaction and food revenue (#1746) |
| 7 | Construction block 6 stores a lift's engineered supports (#1741) |
| 8 | Construction block 7 keeps named trail designs, widths, joins and network identities through undo and redo (#1742) |
| 9 | Economy block 1 adds pass pricing, daily demand, loans and sandbox distress (#1751) |
| 10 | Lift block 2 stores the operator limit, fractional wages and unposted payroll (#1750) |
| 11 | Construction block 8 excludes the test state for pistes (#2068) |
| 12 | Snowpack block 3 adds snow service orders, water and shift reports (#1738) |
| 13 | Economy block 2 adds the map's market size, the day pass price today's visitors were asked and the business day log (#1866) |
| 14 | Signs block 1 holds the signs the player moved or removed (#2186). Lift block 3 keeps the seat the front of a queue was offered and missed (#2191) |
| 15 | Reputation block 1 (#1860); ski patrol block 1 and a guest's injury states (#1857); ski school block 1 and a saved guest in a lesson (#1859) |
| 16 | Construction block 9 stores the level ground under buildings and lift stations: a list of terrain deltas and the ground sources of each record, the ground cleared of trees at lift stations, and the resolution of the pinned terrain (#2157) |
| 17 | Snowpack block 4 adds each run's snow at its thinnest place, whether that keeps it closed and the estimate of its opening (#2169) |
| 19 | Goals block 1 stores how far a new game's goals are and whether the list is folded up (#2285). Saves from before the slower speeds, which hold the old rates, are refused with it (#2283). No build wrote 18 |
| 20 | Guest block 3 adds each guest's way in and out and the runs of the coaches (#2209) |
| 21 | Guest block 4 adds why a guest stands about and its breaks because of a queue. Economy block 3 adds word of mouth (#2293). |
| 22 | Guest block 5 adds who sits on a terrace, who found every place full, and which restaurants and huts were full today (#2318) |
| 23 | Lift block 4 adds a lift's speed in the wind and when each rider on its line got on (#1864) |
| 25 | Names block 1 holds the names the player gave lifts, pistes and buildings, and the steps undo and redo take (#2286). A world without it has the game's own names. 24 belongs to another branch |
| 26 | Guest block 6 adds a guest's strength (#2358) |
| 27 | Construction block 10 adds a hut's extension; guest block 7 each kitchen's meals and how often guests came to each stop (#2318) |
| 29 | Piste network block 3 begins with the opening hours of the pistes that have their own; guests 8 and reputation 2 count who left because they closed early (#2294). 28 belongs to another branch. Saves 27 and 28 still load for now: their pistes follow the lifts |

The save records the module's name and save version twice:
- **in the file header,** with a hash of the content the world is pinned to: so the load list marks an incompatible save, with the reason, without reading its payload, and a save about to overwrite such a file keeps a copy;
- **at the head of the payload:** with the state digest of the world as saved ([deterministic core](deterministic-core.md#the-state-digest)).

## Which file a save goes to

Implemented by [#2163](https://github.com/drsnuggles8/OloEngineBase/issues/2163) (`ResortSaves.h`), without a change to the save format.

- **Every new game gets a resort ID** (`resort-4`), numbered after every resort in the `Saves` folder, when it saves for the first time. Until [#2208](https://github.com/drsnuggles8/OloEngineBase/issues/2208) the IDs were `sandbox-4` and `lab-5`, in one row of numbers: those resorts keep their files, load as before and are shown as *Resort 4* and *Resort 5*. A marker file in `Saves/Reserved` reserves it then, so two games running from one folder never start the same resort. A save that fails gives the number back. When no marker can be made, nothing is saved and the player is told: another game could have the same number. The ID is in the file names, and **Continue** and **Load** keep it.
- **F5 makes a quick save.** It rotates over the three files of its own resort, `quicksave_<id>_0` to `_2`: an empty one first, then the oldest, never the newest. Another resort's saves are never replaced.
- **The game autosaves** ([#2164](https://github.com/drsnuggles8/OloEngineBase/issues/2164)) to three files of its own resort, `autosave_<id>_0` to `_2`, with the same rotation; it never replaces a quick save, a named save or another resort's file. An autosave is due every 10 minutes on a game (*Settings*: Off, 5, 10 or 20), paused or not, and is written only when the world changed since its last save: something built, changed or paid in a pause is saved, an untouched pause is not, and the count starts again (`KestrelPausedAutosave.*`). The main menu and the benchmark do not count, and an F5 starts the count again. Leaving the game, by *Return to main menu*, *Quit* or the window's close button, also autosaves when the world changed since its last save (its clock moved or a command was applied). Not in the benchmark or the scripted checks. The notice says *Autosaving...* and *Autosaved.*; a failed autosave says *Autosave failed.* with the reason, and on leaving keeps the game open once, as any failed save does. An autosave only reads the world, so the state digest stays the same (`KestrelSaveResume.AnAutosaveLeavesTheWorldAsAnUnsavedTwinRunsOn`). A write that cannot finish leaves every earlier file as it was (`QuickSaveSlot.AnAutoSaveThatCannotBeWrittenLeavesEveryEarlierOneLoadable`).
- **Save in the pause menu makes a named save**, `save_<id>_<n>`. Their number is not limited. The name is text in the save's metadata and never a file name. A name the resort already uses replaces that save only after the player says yes, and only while the file is still the save the question showed; nothing else overwrites or deletes a named save.
- **The resort has the name the player typed under New game**, or *Resort 4*. The name, the simulated date and what is built are the save's display name (`Falkenalm: 14 January 1956, 10:42, 3 lifts`, then a named save's own name), and the time played is its `PlaytimeSeconds`. Both are header data: a list reads them without loading the world, and they change no save version and no digest. The time in the pause menu and in the benchmark does not count, and one frame adds at most a second.
- **A save from before the IDs** (`quicksave_0`) is listed under *Earlier saves* and loads as before. The game continued from it gets a new ID, so the old file is not replaced.
- **The Load page** lists the resorts, the resort saved last first, with name, date, lifts and time played. Two resorts with the same name stay two. A resort opens the list of its saves, the newest first. Each row shows the kind or the name, the local date and time, the simulated date and the number of lifts. The time shown is when the save was made: after the computer's clock was set back, the stamp in a quick save, which keeps them in order, is later than that, and the file's own time is shown. **Delete** asks first, and deletes nothing when the file is no longer the save that was shown. A save is recognised by its file time and the checksum in its header together.
- **Every save shows its result on screen**: *Saved ...*, or *Not saved* with the reason. Quitting or closing the window waits for a save being written, also one asked for the moment before and also while minimized. A save that still needs an answer, such as a name already used, keeps the game open until the question was on screen for 30 frames. If a save failed, the game stays open with the reason on screen, and closes when asked again after the reason was on screen for two seconds. Time under the open feedback form does not count.

Known limits:
- Two games that both continue the same resort share its three quick saves and its three autosaves: each replaces the oldest, whichever game made it.
- With two games running from one folder, the other game can replace a save in the moment between the check that a deleted, loaded or replaced save is still the listed one and the deletion, load or replacement.
- Two saves written within the resolution of the file system's times (2 seconds on FAT and exFAT) under different resorts can be listed in either order. Within one resort the quick saves' own times always increase.

## Loading

1. **Another module, another KESTREL save version or another engine save format is refused** before anything is restored. The world in play is left exactly as it was.
2. **The restored state must reproduce the saved digest.** It is checked on the staged world, before it replaces the one in play. A mismatch is refused, and the log shows both digests.
3. **A refused save is copied** to `Saves/Incompatible/<slot>-<checksum>.olosave`. The copy is made once per distinct file, and before any later save could overwrite the slot. A save into a slot whose file this build cannot load copies that file first.
4. **The player sees why**, for example: *This save was made by another version of Kestrel (save version 5. This build loads 9). It was not loaded. A copy is kept at Saves/Incompatible/quicksave_0-1a2b3c4d.olosave.* The playtest launcher's save list shows the same reason beside each save it cannot load.
5. **A load asked for from a script, a dialogue action or a physics callback** is checked in full at once (a refusal reaches the script with its message) and restored at the end of the tick ([runtime-scene-switching.md](../../../../docs/agent-rules/runtime-scene-switching.md), #2001).

## Tests

- `KestrelSaveResume.AMidRunSaveFileReloadsAndRunsOnToTheUnsavedRunsDigests`: the run is saved mid-way to a file, loaded into a fresh world and run on. It reaches the unsaved run's digest at every checkpoint of a trace recorded from the instant of the save ([command traces](deterministic-core.md#command-traces-and-the-foundation-invariance-suite)).
- `KestrelSaveResume.ASaveOfAnotherSaveVersionIsRefusedBackedUpAndLeavesTheWorldAlone`: covers the refusal, the unchanged digest, the byte-identical single backup and the message.
- `KestrelSaveResume.EveryBlockVersionChangeBumpsTheKestrelSaveVersion`: the pinned block table.
- `QuickSaveSlot.*` (engine), `KestrelResortSaves.*` and `KestrelNamedSave.*`: the slot rule across a restart, resort IDs, and the pause menu's named saves with the replace question, odd names and a folder that cannot be written.
- Each system's own save test, and every replay test that starts from a save: they now pass the version and digest checks on load.
