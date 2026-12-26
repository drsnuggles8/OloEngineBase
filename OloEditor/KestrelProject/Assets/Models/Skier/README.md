# KESTREL skier

Open `Scenes/SkierPreview.olo` in the KESTREL project and press **Play** for the
25-second run. The centre skier rides the chair and makes parallel turns. The
Garnet skier in the left lane rides the T-bar and snowploughs. Slate in the
right lane demonstrates later-era carving. The three lanes queue through 3.2 s,
board and release by 9 s, descend to the crash at 17 s, and finish recovery at
21.2 s. Stop and Play restarts the fixture. The skier beside the lanes walks in
boots with the skis on the shoulder. Select that skier in the Animation panel to inspect
any of the original clips.
The exhibit switches its authored LODs at about 12 m and 30 m from the camera.

The playback scene and lift carriers use sampled fixture paths. In the reusable
rigs, `Skier.oloanimgraph` cross-fades activity states and blends signed steering
within snowplough, parallel and carving states. The native `SkierAnimation`
mapper turns a read-only guest sample into those graph parameters. A proxy
supplies the world transform separately. The production clips stay in place,
including on falls. The scripted fixture applies its displacement through the
scene's root-motion playback so each skier's render bounds follow its path.
Playback holds the end pose for crash and recovery inspection.
The shared preview samples also drive an engine test of the imported graph.

## Asset and import

- Loden is a roomy green anorak with ribbed cap. Garnet is a slimmer belted
  jacket with close-cut fuseau trousers. Slate is a broader-shouldered blue
  shell for the later-era demonstration.
- Each body has the same 22-joint hierarchy, inverse bind poses and material
  slots at all three LODs. Standing height is 1.784 m, with +Y up, +Z forwards,
  and the origin on snow between the skis. The ankle, binding and hand anchors
  are shared so switching silhouette preserves their equipment contact.
- Loden and Slate have 8,268 / 4,716 / 3,056 source triangles. Garnet has
  8,376 / 4,784 / 3,100. The coarse levels keep the boot, pole and ski
  silhouettes. The shared 128 × 128 colour swatch cooks as sRGB BC7 with mips
  under `SkierTwill.png.oloimport`. Other materials use PBR factors.
- Import the `.gltf` and `.oloanimgraph` files with the editor's asset import
  action. Keep the `.bin` buffers and `SkierTwill.png` beside the descriptors.
  The animated importer reads the glTF rigs and clips. The project cook packs
  registered meshes and the graph. Build Game stages the scene's glTF sources
  and their buffer and image dependencies alongside the pack for clip playback.
- `Skier.oloassetspec` puts the three bodies through the art pipeline's
  validator (#1930): scale, pivot, the Character budgets, the authored LOD
  chain's falling triangles and rising error, and the licence register. See
  [the pipeline guide](../../../../../../docs/guides/kestrel-art-pipeline.md).
  The artist check here measures authored triangle counts and checks authored
  skin and motion.
- **In the game (#1863):** the clips made here, on the bodies of [../People](../People/README.md)
  (#1748). The three bodies in this folder are no longer drawn there; the preview and the tests use them.
  The crowd renderer draws each LOD0 body with its own generated mid and far tiers. It plays one
  clip per person directly, without the blends of `Skier.oloanimgraph`. Which clip, and when:
  [guests.md](../../../docs/gameplay/guests.md#on-screen).

## Movement

The clips are generated, not drawn. A `Style` says where the pelvis, trunk, head,
boots, gloves and planted poles are, and `skier_pose` solves the 22 joints:

| file | what it holds |
|---|---|
| `skier_pose.py` | the rig, `Style`, the solver, curves |
| `skier_turns.py` | linked turns from ability and steepness |
| `skier_moves.py` | flat ground, speed, stopping, jumps, falls, getting up |
| `people_motion.py` | waiting, on foot, at work |
| `skier_motion.py` | the clip table (`CLIPS`), the lifts, the scripted preview |

Rules every clip keeps, and `test_skier.py` checks: soles, edges and pole points
stay on the snow (powder closes over the skis, somebody lying makes a dent); the
pole never turns against the fist, whose shaft is `POLE_SHAFT`; loops close; a clip
that leads into another ends in its pose. A pose that must be exact lies on an
eighth of its clip: the crowd's middle distance keeps nine samples of one.

**Linked turns.** `Turns<Ability>` and `Turns<Ability>Steep` hold two turns each. Phase
0 crosses the run towards the skier's left (+X), the first half turns towards the
right, the second back. The game holds the phase of the weave the skier is in. Each
was made for a line of its own length and width (`MANNERS`), as long as it has to be at the speed the
game sends that skier down at (`SPEEDS`): a bend pulls with a quarter (beginner) to three quarters (racer)
of a skier's weight, and they lean as far as that takes (`test_a_skier_leans_as_far_as_the_bend_pulls`).
Who changes a length or the game's speed changes the other as well. The game may make a line a tenth
longer and wider or shorter and narrower.

**What the game reads.** `Movement.json` (written by `build_skier.py`) has this set's bodies,
from which skill each ability turns, and the turns' lines. `Models/GuestMovement.json` lists
the sets. Another set is another folder with these fields:

| field | meaning |
|---|---|
| `name`, `fromYear`, `share` | the first year anybody moves like this, and how many do against the other sets |
| `bodies` | name and glTF of each, all with every clip |
| `clips` | the set's own name for a clip, where it differs from the game's (`ClipNames()` in `GuestMotion.cpp`). The rare falls play the common ones here until the clip store of #1928 is in: every clip costs each body graphics memory. Empty `STAND_INS` in `build_skier.py` to see them in the game |
| `fromSkill`, `steepGrade`, `turns` | the skill each of the four abilities begins at, the fall from which a run is steep, and length and width of the eight lines |
| `staff` | bodies like those, for who works in the resort: no guest wears one. Optional |
| `liftAttendant`, `patroller`, `skiInstructor` | in the first set only: which body does that work |

**Every change of clip needs a pose both have**, because the crowd blends nothing. A turning
clip is left and entered at `TURN_JOINT` (0.5), through `JoinGentle` or `JoinSteep`: at
their odd eighths they are `Turns<Ability>` there, at the even ones `Straight`, and at 0
`Snowplough`. The game plays one eighth, forwards or backwards.

| | gentle ground | steep ground |
|---|---|---|
| Beginner | plough turns, bent, arms wide, eyes on the tips | wide plough, sitting back, clinging to the hill |
| Intermediate | stem turns with a swing of the shoulders | wider stem, skis slipping sideways between turns |
| Good | parallel swings, down and up, the pole swung forward for each | deeper, more edge, skis further across |
| Expert | long, tall, leaning with the whole body | quick short swings straight down the hill |

A beginner stays upright between the two skis of the plough. Everybody else leans INTO the turn in one line from the skis to the head: the trunk
a little more upright than the legs, never past them to the outside. The poles point back and outward,
the baskets off the snow, and swing forward where the turn begins. They only brush the snow (`touch`): at
7 m/s one that stuck would be snatched away. `TurnsPowder`, slower, still plants. The yardstick is a film of
the Middlebury College ski team, about 1940 (Middlebury Special Collections, CC BY 4.0, on the Internet
Archive as `middfilms_clip_s6ff.late30searly40sskiteamsnowbowl`; frames 784 to 832). It was looked at,
nothing in it is copied.

**Turning sides:** a clip named `...Left` or `...Right` follows the graph's steering:
Right turns towards +X, the skier's own left.

**Two scenes in a clip.** `Wait`, `WaitCold`, `WaitTalk`, `Stand`, `Talk`, `SitTalk`,
`Eat` and `Instruct` have two halves that both begin and end in the same
pose (`Queue`, `Stand` or `Sit`), so the game can play one of them. `Attendant` has four,
a quarter each. In the talking
clips the first half speaks to the left, the second listens to the right: two
neighbours play one each. On foot, also stand them turned towards each other by
about 25 degrees.

**So that people stand differently.** `LINGER` in `people_motion.py` names the place in
such a half where it can stay: on one leg, leaning on both poles, the hands in the
pockets or behind the back, the arms folded. Going to and fro there costs no further
clip. `lingering()` gives the phase; `LiftBoarding::PassTheTime` does the same in the game.

| clip | begins | ends |
|---|---|---|
| `Shuffle` | `Queue` at 0, 0.5 and 1; two long sliding steps, 1.8 m a cycle (`SHUFFLE_LENGTH`, `kStride` in the game): one ski slides ahead in each half, and each pole stands in the snow for half a cycle, is lifted, and is set again | |
| `BoardBar`, `BoardChair` | `Queue`; 0.5 is ready for the carrier | `TBar`, `Chair` |
| `BoardBarRight`, `BoardRope` | the same, for who has the T-bar's stem on the right, and for the rope tow | `TBarRight`, `RopeTow` |
| `SetOff` | `Queue` | `Straight`; backwards to run out and stand |
| `SideStep` | `Queue`; one step of 0.55 m to the left (`SIDE_LENGTH`, `kSideStride` in the game), ski by ski; backwards to the right | `Queue` |
| `AtEase` | `Queue` at every sixth. Six ways to stand, a sixth of the clip each (`ways`): 0 to 0.34 of a sixth into it, 0.34 to 0.5 a small movement to hold somebody in, then back. Hold each person in one | |
| `GetOff` | one quarter for each of `LETS_GO`: the ride (`TBar`, `TBarRight`, `RopeTow`, `Chair`) | `Straight` half a quarter later; the second halves are not for use |
| `GlideOut` | `Straight`; slides on from a lift with loose knees and looks round | `Straight` |
| `Lie` | one quarter for each of `LIES`: as that fall ends; lifts the head, wipes the snow off | the same, at 0.98 of the quarter |
| `JoinGentle`, `JoinSteep` | see above: a pose at every eighth | |
| `Stop` | `Straight` | `Queue` turned by `-ACROSS` (1.25 rad) |
| `Hop` | `Straight` | `Straight`; the skis stay on the snow, 0.3 is the top of the bump |
| `Jump`, `JumpFar` | `Straight` | `Straight`; between the two phases in `AIR` the root is the skis, `flight_height()` of that time above the line to the landing: 0.28 m, and 0.60 m for good skiers. Higher ones belong to a later park |
| `Fall`, `FallForward`, `JumpBad` | `Straight` | `GetUp` |
| `FallBack` | `Snowplough` | `GetUp` at `SITS_AT` (0.24) |
| `GetUp` | lying | `Queue` |
| `RunsInto` | `Straight`; they touch at 0.24 | `GetUp` |
| `IsRunInto` | `Straight`, in the same second and half a metre ahead | `GetUpFront` |
| `FallSpin` | `Straight` | `GetUp` at `SITS_AT` |
| `FallOffLift` | `Queue`, or a lift's board clip at its end | `GetUp` at `SITS_AT` |
| `FallSlide`, `FallTumble` | `Straight` | `RestOnBack` |
| `RestOnBack` | on the back, and laughs | `GetUp` at `SITS_AT` |
| `FallLoseSki` | `Straight` | `StepBackIn` |
| `StepBackIn`, `GetUpFront` | beside the lost ski; face down | `Queue` |
| `ShakeOff` | `Queue` | `Queue` |
| `SitDown` | `Stand` | `Sit`; backwards to get up. The root stays at the feet |
| `OnSled` | on the back in a rescue sled, whose floor is the height 0; the skis and poles are strapped to its sides (`STOWED`); looks ahead once | the same |
| `StopSignal` | `Attendant` | `Attendant` |
| `Attendant` | four ways to pass the time between two carriers, a quarter each: along the queue, hands behind the back, pulling up a mitten, back to the wheel. Between them the weight goes from leg to leg. `ON_DUTY` is where each begins and ends: on one leg, a thumb in the waistcoat | |
| `AttendantHelp` | `Attendant`; helps somebody into a chair or to a tow's handle | `Attendant` |
| `AttendantBar` | `Attendant`; hands out a T-bar, see below | `Attendant` |

**A hand on something that moves.** `AttendantBar` goes with the end of a T-bar: `bar_end` says where that is,
second by second, in the attendant's own frame, and from `BAR_TAKEN` to `BAR_GIVEN` the fist is on it. Three
places have the same numbers: `bar_end`, `PlanValley` (where the attendant stands) and `BarInHand` in
`LiftBoarding.cpp`. The game holds the clip by the metres the bar has come, so the rope's speed does not matter,
and it steers the bar into the hand, which takes up what the snow and the wind change from station to station.
For another tool that is handed over, do the same: a function for its way, the hand on it, a test of both.

**Two side by side** stand and ride 0.56 m apart. Nobody's arm reaches past the middle (x 0.28), but for the hand
on the T-bar's stem, one above the other. `test_two_side_by_side_keep_their_arms_to_themselves` checks the clips, and
`KestrelLiftTool.NobodysArmsAreInANeighbours` the people in the queue and at the mark.

**Falling.** Each fall has a cause of its own. Who falls slides on, slower and slower, for the seconds in
`GuestCrowd.cpp` (`kFalls`, `kFastFalls`); the lost ski of `FallLoseSki` lies still in the snow where the slide is
1.9 s from 5 m/s. The yardstick for `FallTumble` and for lying is a soldier's fall in *Ski Safety* (US Army, 1942,
CC0, Internet Archive `gov.dod.dimoc.29754`, frames 12232 to 12353), looked at and not copied.

**Walking.** `step_on` in `people_motion.py` makes every walk: the carrying leg nearly straight, a long push
off behind the body, the knee bent as the leg swings through, the hips sinking and turning against the
shoulders, arms that swing further back than forward. `WALK_LENGTH` and `SKIS_LENGTH` are the metres
of two steps: play a clip at the speed of the person's own way, or the feet skate. The yardstick is a walk past the
camera in *Health: Your Posture* (Centron, 1953, public domain, Internet Archive `HealthYo1953`, frames
6640 to 6733), looked at and not copied. `Walk` has the skis on the shoulder, `WalkUnderArm` and
`WalkInHand` as their names say, both poles in the left hand. `StandWithSkis` waits with them on
the shoulder, and `PutOnSkis` begins with the skis on the
shoulder and ends as `Queue`; backwards it takes them off.

`TakeSkis` takes a pair down from the back of a coach that stands .62 m ahead: the skis lean there upright, from 1.15 m to 3.06 m
above the snow (`RACKED`). It begins as `Stand` and ends as `StandWithSkis`; backwards it puts them up. `OnFoot` and
`StandOnFoot` are `WalkShoes` and `Stand` for a body that has skis but none with it now: they are 6 m below the ground (`BURIED`).

Clips on foot (`WalkShoes`, `Stand`, `Talk`, `SitDown`, `Sit`, `SitTalk`, `Eat`, `PullRoller`,
`Shovel`) are for bodies without skis and poles. A tool can hang on a pole joint
along `POLE_SHAFT`: the shovel is on the left one.

**Later equipment.** `Carve*` is the later era's. A snowboard's sideways stance needs no
other rig: another function that returns a `Style` with both boots across, and a set of its own.

## Rebuild and check

Run from this directory with Python 3.10 or later. The source has no external
dependencies. Close the preview before exporting to the watched asset folder.

```powershell
python build_skier.py
python build_skier.py --check
python test_skier.py -v
```

Film a clip before judging it ([film_people.py](../../../Tools/ArtPipeline/film_people.py), Blender
on the processor, or with `--gpu=1` on the graphics card). Inspect the clip seams with `SkierPreviewEvidence.*` in the repository's engine
test executable and the `SkierAnimation.*` tests in Kestrel-Tests. The artist
checks include deliberately reversed steering and a position jump at the crash.

**Review a movement as the game uses it** with [Tools/AnimationReview](../../../Tools/AnimationReview/measure.py): it reads
the shipped clips, puts them where `GuestCrowd.cpp` and `LiftBoarding.cpp` would (`game.py` is a copy of those rules in Python: change it
with them) and measures feet, poles, joints, balance and speed against `limits.py`. No engine, no Blender, no graphics card.

```powershell
python measure.py turns "gets off"     # every movement whose name has one of the words
python measure.py --controls           # each measure on a good movement and on a broken one
python lean.py                         # the lean a turn needs and the lean it shows
python crowd.py                        # neighbours in one pose, skis across each other
python sheets.py <folder> "gets off"   # picture sheets; films.py makes the films
python played.py <people.csv>          # the same limits on people in the running game, as KestrelRunFilm.* filmed them
```

## Provenance

KESTREL original geometry, skin, equipment, pattern, texture and motion,
generated by the Python sources in this directory under the [project licence](../../../LICENSE).
This includes the preview-only chair and T-bar, the path and the snow lane setup.
No third-party source files or textures were incorporated.

The material, clothing cut and equipment shapes were informed by the
Palais Galliera record of the tailored fuseau, the Powerhouse collection's
wood ski with a Kandahar cable binding and the Olympic Museum's square-toe
leather boot. [Palais Galliera](https://palaisgalliera.paris.fr/sites/default/files/files/2025-02/Press%20kit%20Fashion%20on%20the%20Move%20%233.pdf#page=24),
[Powerhouse collection](https://collection.powerhouse.com.au/object/347270),
[Olympic Museum](https://olympic-museum-artefacts.zetcom.net/en/collection/item/149167/).
