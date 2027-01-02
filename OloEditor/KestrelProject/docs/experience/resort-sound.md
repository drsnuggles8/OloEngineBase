# Resort sound: what is heard, why, and where the sounds come from

Status: technical contract of the native module (#1756). The mapping and every number here are
tunables, not decisions; none has been judged by a person yet
([what the owner should listen to](#what-a-person-must-judge)). It serves
[U-18](art-direction.md#u-18) and keeps [G-17](../gameplay/guests-and-networks.md#g-17): sound is
presentation and changes no simulation state, digest or save.

The code is `Source/Kestrel/Presentation/ResortSound.*` on the engine's
[ambient sound beds](../../../../docs/guides/ambient-sound.md). The layers and their gains are
`Assets/Audio/ResortSound.yaml`.

## The ten beds

| bed | driven by | louder when |
|---|---|---|
| Wind | the weather at the camera's altitude | the wind rises, the camera is high above the ground |
| Gusts | the gust speed there | gusts pass 7 m/s |
| Snowfall, Rain | the scene's blended precipitation, the same numbers the picture uses | it falls harder |
| Crowd | people in each lift queue and at each junction | more of them, nearer |
| Skis | skiers on each run, spread along it | more of them, nearer |
| LiftMotor | each lift's bottom station, by its electrical power | the lift turns |
| LiftSheaves | points along each line | the lift turns |
| LiftClatter | both stations of a chairlift, by chairs per second; rope tows and T-bars have none | the lift turns |
| Groomer | the runs the crews pack this night: open, not left natural, with snow a crew can pack, one vehicle per crew, in the eight hours before the lifts open | from rollers on; crews on foot are not heard |

Rules that hold for all of them:

- **Voices.** Ten beds are at most ten of the engine's 32 voices, with any number of guests. Guests
  are counted per lift, junction and run, never played one by one.
- **Distance.** The camera is the ear. Close to a station the machinery and murmur are full; from the
  massif they are under the wind. Nothing is switched by zoom level: it is one physical fall-off.
- **Reaction.** From the frame a lift's state changes, at every simulation speed, its motor comes on or
  cuts out within a tenth of a second. The rope follows in real time (about one and two seconds): the
  sheaves and chairs run up or down with it, and so does the pitch.
- **Pause.** While the clock or the game is paused, nothing is heard: the snow stands in the air, and so
  does its sound. Interface sounds are not beds and are not affected.
- **Skipping time.** Every picture of an advance is another day, with its own rain, gusts and people. None of
  it is heard: the beds fade within a second, stay silent over the gaps between two days of one advance, and
  the day it ends on comes up over three seconds.
- **Speed.** A faster clock changes how fast the levels move, never the pitch.

## Joining single responses (#2170)

A response is a single sound at a place: play it as an engine `AudioSource` or audio event at its world
position. It needs no change here. The beds stay below its priority and leave at least 22 voices, and
the camera is the engine's listener, so its direction is right. Where a response belongs to a bed
(a motor starting), the bed already does it; add only what the bed cannot say (a horn, a gate).

## Where the sounds come from

Every shipped clip is synthesised by `Tools/SoundPipeline/build_sounds.py` from seeded noise and
oscillators. They are KESTREL's own work, registered file by file in `Assets/Credits/Credits.yaml`
([licence register](../../../../docs/guides/kestrel-art-pipeline.md#the-licence-register)). No
recording is used, nothing was downloaded and nothing was bought.

Synthesis serves wind, rain, snow and motors well. It is weakest for the crowd, skis and chair
clatter, where recordings would help most. To replace a clip, change its `Clip:` line and register the
new file. Build Game ships the clips that the file names and no others, and the playtest check looks for
exactly those.

Candidates, read on 2026-12-22. **None is approved, bought or downloaded.** Before using one, read its
licence itself; the notes give what its public page said.

| source | what it offers | price | licence as stated | note |
|---|---|---|---|---|
| [Sonniss GDC 2026 bundle](https://gdc.sonniss.com/) | general library, 347+ files, 7.47 GB; ski content not confirmed | free | "royalty-free and commercially usable", no attribution, any number of projects; not to be resold as sound effects | needs a new entry in the register's allowlist; read the [full licence](https://sonniss.com/gdc-bundle-license/) first |
| [Freesound 50001](https://freesound.org/s/50001), BoilingSand | a chairlift nearing its top station (Vail, 2005), 1:10, 44.1 kHz 24-bit stereo | free | Attribution 3.0 | the allowlist has CC BY 4.0, not 3.0; the author must be credited; a modern lift |
| [A Sound Effect](https://www.asoundeffect.com/) | a search listed a ski and ski-resort bundle from the French Alps | $30 in that listing, not confirmed on the product page | site FAQ: royalty-free, no attribution | product page could not be read; check contents, price and licence |
| [Artlist](https://artlist.io/sfx/track/ski-ambience---ski-lift-engine/135324) | "Ski lift engine" and "Ski lift chatter" by InfrawaveSound | subscription, price not read | not read (the site refused the request) | a subscription licence must cover a shipped game after it ends |
| Own recordings | a 1950s single chair, T-bar or rope tow, a real lift queue, skis on groomed snow | travel and a recorder | KESTREL's own | the only source for the period machinery; people in a queue must not be recognisable |

## What a person must judge

No person has heard any of this. `ResortSoundTest` checks the levels, the voice count and the smoothness;
these questions are left. The test renders the files to `OloEditor/assets/tests/visual/` without playing them:

| file | the question |
|---|---|
| `KestrelResortSound_Zoom.wav` | Does zooming in feel like arriving, without a jump or a pulse? |
| `KestrelResortSound_LiftStopsAndStarts.wav` | Is the lift stopping and starting believable, and quick enough? |
| `KestrelResortSound_BusyStorm.wav` | Is the busiest moment full without being tiring? |
| the clips in `Assets/Audio/Beds/` | Which ones sound artificial? Start with Crowd, Skis and LiftClatter. |

Two choices to confirm in play: silence while paused, and the camera (rather than
the point it looks at) as the ear.
