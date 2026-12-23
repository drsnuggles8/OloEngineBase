# Piste network model

KESTREL's native module owns the network used by the trail and lift tools, guest navigation and operational closures. The CP0 model implements the three representations in [AUD-04](guests-and-networks.md#aud-04). The CP1 lab will exercise construction and lift operation together.

## Authoring and identity

| Representation | ID and data |
|---|---|
| Physical corridor | A corridor between two consecutive junctions or stations is a sampled centreline. Each sample has world X/Z, height and full width in centimetres. The strip interpolates width between samples. |
| Directed graph | A corridor contributes one ski segment with the same ID. Lift station nodes can be connected by directed lift segments. Nodes and segments have separate ID namespaces. Lifts and corridors share the segment namespace. |
| Named piste | A separate ID and display name, an ordered, contiguous sequence of ski segment IDs, and three rating IDs for assessed, advertised and current difficulty. Several pistes can refer to the same segment. |

Assign IDs in the authoring or construction owner and keep them stable across edits and saves. Zero is reserved. The graph uses explicit joins: split a corridor at a branch or merge and give the matching ends the same node ID. Crossing two corridors at the same coordinates does not create a connection.

Capacity and occupancy are stored once per segment. The totals for a selection of named pistes count the union of their segments. A lift that carries guests in both directions registers one directed link per direction with distinct IDs. Both ends must have been registered as lift stations. Access nodes and lift stations may terminate a corridor without a dangling-end warning.

## Building a named trail

Use the [build tool](../../../../docs/guides/strategy-build-tools.md#trail-construction) or submit `Kestrel.BuildTrail` (#1742). `TrailCommand` in `Source/Kestrel/Network/KestrelTrailTool.h` carries a stable work handle, a stable advertised rating handle, name, two optional join IDs, X/Z and full width in centimetres for 2–16 points, quoted price, and the grade and clear the footprint relies on. For an edit, set `Edit` to the closed piste’s construction ID and submit its full replacement sketch. A piste opens without a test. Preview with `Construction::GetTrailPreview`. A refusal explains the change needed. The command checks the site, price and graph again at application.

Each span of this linear spline becomes a directed segment. Interior points are junctions. A free outer point is an access node. Snap either end to an existing point to reuse its ID, including a lift station. Split off at an interior junction and return to another to give a shortcut its own name, classification and price. No shared section is charged or counted twice. The construction owns its new nodes, segments and name. The network editor cannot overwrite them. Traffic and dependent routes must be removed before the corresponding construction can be undone.

The tool samples the pinned ground at most five metres apart, within the 128-sample limit per span. It selects the lowest rank whose gradient limit covers the steepest sampled interval in the advertised convention. The first current rating equals the assessment. The player can advertise a harder rating. An easier rating whose limit the profile exceeds gets a refusal with the assessment and measured gradient. The network checks widths, intersections and dangling junctions on the proposed graph before publication.

These are EXP-05 proposals. The preview uses a 12 m snapping radius, a 24 m initial width, a 4 m minimum or the rule's minimum if larger, 6 m/s travel and 50 square metres per skier at the narrower end. The sampling interval, override policy and regional thresholds are experimental too. Visibility, conditions, incidents and grooming are separate work. The sample project uses the European set. `KestrelTrails.RegionalRulesAssessTheSameThirtyPercentDescentDifferently` loads a second convention alongside it.

## Signs

The game puts up the slopes' signs by itself (#2186), derived from this network, the lifts, the buildings and the
ground whenever one of them changes. The player never has to place one. They are presentation: nothing in the
simulation reads them and the state digest does not cover them ([G-17](guests-and-networks.md#g-17)). `Source/Kestrel/Signs/SignLayout.cpp` holds the rules and
their distances.

| Sign | Where | What it says |
|---|---|---|
| Marker | both edges of a run, every 40 m from its start | the run's number, to be read from afar, and its name below, in the run's colour |
| Signpost, up to five boards | where a run starts, where runs meet or part, and at each lift station a run touches | every run that goes on from there; the nearest lift by skiing time over open runs (a closed lift only when no open one can be reached); food and parking within 250 m, once they have opened |
| Rope with a board | across a closed run, wherever somebody could enter it from open snow or from a lift: as near the entrance as there is room beside the open run | the run is closed |

- **Number.** A run's ID, which counts the runs in the order they were built. It stays the same when another run is
  removed. A laboratory network whose IDs are larger than 999 numbers its runs 1, 2, 3 instead.
- **Colour.** The advertised rating's colour, on the nearest of the three painted boards (blue, red, black).
- **Name.** As the player typed it, in the capitals of the painted boards. A long name is narrowed, then painted
  smaller, then on two lines, then shortened with an ellipsis. Forty letters fit. The painter knows every character of
  ASCII, all accented letters of the European Latin alphabets, Cyrillic and Greek; a letter of another script is a
  question mark. Lifts and buildings have the names
  their panels show.
- **Arrows.** A board points along its run. When that is within 30 degrees of the way people come, it leans to 30
  degrees so that they see its face and not its edge.
- **Places.** A sign stands on the ground, at most half a metre inside a run's edge (where the trees are cleared), and
  never in a lift's lane, in the queue below it or in a building. A post that finds no such place within 40 m is left out.
  Each picket of a rope stands upright on its own ground, and the rope between them follows the slope.
- **How many.** One picture holds the texts of about 50 runs, and there can be four. With more runs than that the last
  ones have signs without text, and the log says so.
- **The player's own places.** **Build → Pistes → Move or remove signs** picks a marker or signpost up, puts it down
  within 30 m, or takes it away; R puts all of them back. The tool submits `Kestrel.EditSign` (`SignEdits.h`). These
  choices are saved, since nothing else tells them. One holds while it is the same run and the game would put that sign
  in the same place, so a redrawn run, and a new one that gets an undone run's number, start with the game's places
  again. When something is built where the player put a sign, it stands in the game's place until that is gone.

## Commands and queries

Read the scene's network through `Kestrel::PisteNetwork::Find`. The result is a game-thread read view. Submit edits through the scene's native game command queue. The declarations and payloads are in `Source/Kestrel/Network/KestrelPisteNetwork.h`.

| Registered command | Purpose |
|---|---|
| `Kestrel.PisteNetwork.EditNode` | Register or change a junction, lift station or access node. Disconnect its edges before moving it or changing its kind. |
| `Kestrel.PisteNetwork.EditCorridor` | Add or replace one sampled corridor. The first and last samples must match its nodes. |
| `Kestrel.PisteNetwork.EditLift` | Add or replace a directed connection between two registered stations. The [lift tool](lift-tool.md#the-command)'s `Kestrel.BuildLift` adds a lift's two stations and its segment in one step (`AddLiftLine`), with the next free node and segment IDs, bound to its construction record. |
| `Kestrel.PisteNetwork.EditPiste` | Add or replace a named piste, including its ratings. |
| `Kestrel.PisteNetwork.Remove` | Remove a named piste, an unused segment or a disconnected node. |
| `Kestrel.PisteNetwork.SetTraffic` | Record occupancy on a segment. A capacity edit or removal must preserve occupants. |

Register nodes before submitting commands that depend on them, and process those registrations at a command point first. A segment edit updates the changed edge and its old and new endpoints' adjacency. Other edges retain their IDs and adjacency. A piste or traffic edit leaves the topology intact. The queue checks dependencies again at application time. A construction transaction can use the same commands and outcomes in dependency order. Native trail tool payloads allow up to 128 samples per corridor, 256 segments per named piste 127 bytes per display name and 128 bytes per rating ID. Sample a longer corridor as multiple joined segments. The save block supports up to 1,048,576 records per kind within the engine component size limit. Neither format sets a population cap.

`AvailabilityProvider` supplies the operational snapshot for a segment or node. Return `Open`, `Closed`, or `TestRun` and an inclusive last operating second. Ordinary navigation uses open segments and open endpoints throughout each traversal. A safe node must also still be open. Without a provider, only unbound elements are open. Synthetic or pre-operation callers can use unbound elements. Operations supply closures at the physical-segment level so a shared segment has one availability answer. Use one snapshot for the duration of a query. To include construction, set a node or link's `ConstructionObject` to its construction record ID and build a `MakeAvailabilitySnapshot` from the scene. Bindings are explicit because node, segment and construction IDs use separate namespaces. An edit refuses a binding to a record that is not present on the site, a lift segment bound to a record that is not lift-kind, and a ski corridor bound to one that is not trail-kind; a node may follow a record of any [kind](construction-transactions.md#records) (#1990). A red, missing or demolished object closes its bound elements. Yellow marks a test run. Green accepts ordinary guests unless its construction closure flags or the operation window close it. Omitting the binding leaves the element under operational control. Rebuild the snapshot when the graph, construction lifecycle or operating windows change and reuse it across queries. The network saves the binding. Construction owns and saves its lifecycle.

`FindArrival` answers the earliest arrival on the directed graph and `FindPath` also returns its ordered segment IDs. Travel costs are positive simulated seconds supplied by the authoring or operations model. Equal-cost choices are deterministic. For last-lift checks give the safe destination and return deadline to `FindPath`, or call `FindStranded` with occupied nodes to share a reverse latest-departure search across the area. A node with no ordinary return route by the deadline is reported stranded. Patrol, warnings, fees and guest skill policy belong to their consuming systems.

## Geometry, ratings and saves

Use `SampleHeight` with an authoritative CPU `TerrainData` field, its world-space rectangle and its height scale to record samples at edit time. Surface geometry and route queries need no camera, stream tile or render LOD. Re-evaluate the profile by command after a terrain edit.

`PreviewCorridor` checks a proposed corridor against the graph. `ValidatePiste` checks the existing segments against the named piste's assessed rule and the larger of the content and supplied width thresholds. Results identify a reason, segment, sample and, where applicable, the other segment or disconnected node. The checks cover width at each sample, absolute gradient between consecutive samples, ribbon overlaps outside the join apron (the sum of the two widths at the join), and directed dangling junctions. The caller chooses dense enough samples to capture terrain changes. Validation reports support construction preview policies. The run-difficulty map overlay shows each named piste's assessed and advertised ratings and these reasons ([game UI](../../../../docs/guides/kestrel-game-ui.md#build-menu-and-map-overlays)). It passes no width of its own, so until the rules carry `MinimumWidthCm` it reports the width as not checked rather than every run as invalid.

Rating IDs resolve through the loaded [PisteRule content](../validation/content-definitions.md#pisterule). All three ratings use the same convention identifier. Content can add regional conventions. The shipped European placeholder maxima are blue 25%, red 40% and black 100%. The rules can carry `MinimumWidthCm`. The shipped rules omit it, so their default of zero delegates the threshold to the caller. Previewing requires a positive effective width. Width and gradient remain EXP-05 tunables. Advertised rating, baseline assessment and current conditions can change through piste edits. The eventual visibility and snow/weather assessment policies supply their ratings independently.

The module registers a save-game block (version 2) and the [piste network digest section](../validation/deterministic-core.md#the-state-digest). Saves store node, corridor, lift, piste and occupancy records. A successful load rebuilds adjacency, and a save with no network block has no network. Scene YAML can carry an empty component marker. The authoritative network is in the save-game.

For correctness and scale fixtures, see the [headless fixture guide](../validation/headless-fixture.md#piste-network-workload).
