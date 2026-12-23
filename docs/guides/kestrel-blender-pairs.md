# KESTREL models beside Blender: the pairs, and why the game looked worse

The game must show a model as well as Blender does (#2215). One command takes the same model, camera, lens, ground and sun
in both, puts the pictures side by side and measures the difference. Change the light, the shadows or a material shader only
with these numbers before and after, for all pairs; never tune one model or one picture by eye.

```powershell
python OloEditor/KestrelProject/Tools/ArtPipeline/pairs.py --backend=vulkan                # all pairs, about an hour, most of it Blender
python OloEditor/KestrelProject/Tools/ArtPipeline/pairs.py --only=Gasthof_Door,12_clear    # a selection by parts of a name
python OloEditor/KestrelProject/Tools/ArtPipeline/pairs.py game measure --compare=<numbers.json>   # after a change; Blender's half stays
python OloEditor/KestrelProject/Tools/ArtPipeline/pairs.py judges                          # unlabelled pairs, answers in a file apart
```

It needs a tree built with `-DOLO_GAME_PROJECT=KestrelProject` (`Kestrel-Tests`), Blender 5.3, numpy and Pillow, and for the step `game`
[the graphics card](../process/task-loop.md#2c-claim-the-gpu-box-before-you-measure-on-it). It opens no window. Everything goes to
the git-ignored `OloEditor/assets/tests/visual/pairs/`.

| Part | What it does |
|---|---|
| `Tools/ArtPipeline/pairs.json` | the subjects, their cameras, the hours and the skies |
| `KestrelPairs.InTheStartValley` | takes the game's half on the village plot, one subject at a time, and writes beside the pictures the camera, the sun and the ground heights it really had |
| `pairs_stage.py` | renders the same in Blender from that file, and says for every pixel which material it shows, whether the sun reaches it, how far away its shade comes from and which way it faces |
| `pairs.py` | runs both, measures, draws the boards |

`OLO_KESTREL_PAIRS_PATH` and `OLO_KESTREL_PAIRS_PRESET` (`--path`, `--preset`) replace the render path and the preset.
A subject whose model is not in the tree is named in the output and left out.

## The numbers

All shares are of light, not of the pixel's value. Both pictures are measured with the masks from Blender's side.

| Number | Meaning |
|---|---|
| Snow in the shade | its light against the snow in the sun. The acceptance is a gap of at most 10 points |
| Small shadows | surfaces whose sun is blocked by something closer than 1 m (lamps, skis, signs, window bars), against the same material in the sun. 100 means that there is no shadow |
| Undersides | what faces the ground, against the snow in the sun |
| White | the pixel value of snow in the sun |
| Colour error | CIEDE2000 for each material in the sun and out of it: 1 is just visible, 5 plain, 20 another colour |
| Lined up | how well the outlines agree. Below 0.35 the two cameras do not show the same, and no other number counts |

**What Blender is here.** The reference is the stage the owner judged the models on: Blender's computed clear sky at strength 0.12 and a
sun of 6.0. It is softer than nature. A surface that faces the sun gets this many times the light the sky gives level ground:

| Blender stage | Blender's own sky with its own sun | Measured in the Alps | The game until December 2026 | Light settings A (#2166) |
|---:|---:|---:|---:|---:|
| 5.1 | 14 | 7 to 10 | 0.9 | 5.4 |

## Why the game looked worse, largest first

Measured on 2026-12-23 for 7 March 1960, 11:00, Vulkan, Forward, preset High. The light was computed on the processor from both
sides' formulas and checked against a real frame: open snow and snow in the shade agree within 6 %.

| | Cause | Size | What became of it |
|---|---|---|---|
| 1 | The sun was too weak against the sky | snow in the shade 59 % of the light in the sun, in Blender 25 %; on the screen 85 and 45 | light settings A (#2166): 24 % computed. The computed sky (#2190) gives the real ratio |
| 2 | Small things threw no shadow | the first cascade reached 93 m, a texel was 6 cm, and 8 texels of depth plus 10 cm of offset let 0.6 m of light through | first cascade of 25 m that grows with the camera's height, offset in texels: 5 cm |
| 3 | Tone curve and exposure | a curve without a white (Reinhard) showed sunlit snow at 150 164 186 where Blender shows 213 216 220. ACES at the right white still shows snow in the shade at 89 136 183 instead of 125 159 195, and leaves a colour error of 5.7 on ten materials in the same light | `TonemapOperator::AgX`, the curve the models are judged under, fitted to Blender's own output (0.2); metered exposure (#2166) at twice the level, because this curve reaches the same white later |
| 4 | Whites were blue | of the light on the snow, two thirds came from the sky, which has 2.6 times as much blue as red; in Blender one quarter | follows from 1 |
| 5 | Occluded places were too dark | the inside of the white lamp shade had a quarter of its light. The map's and the screen pass's occlusion were multiplied, and what hides the sky counted as black | the lower of the two counts, and light surfaces throw light back |
| 6 | Trim sheets were dull in the shade | flat painted boards, signs and steel said that they see 75 to 90 % of the sky | every strip's open surface is 1 |
| 7 | Little light came from the ground | below the horizon the sky repeats its horizon; after settings A that is 0.4 of the light on the snow, in Blender 0.9 | open: the computed sky (#2190) shows the lit ground there |

Blender ignores occlusion maps and the engine does not, so causes 5 and 6 can never be seen in a render.

## What decides a shadow's size

`DirectionalLightComponent::m_FirstCascadeDistance` is how far the finest cascade reaches for a viewer on the ground. Its texel is
about `reach × 2.6 / 4096` metres. For a camera above the terrain the reach grows to 1.6 times its height, in steps of √2, and the
other three follow by one factor up to `m_MaxShadowDistance` ([CascadeLayout.h](../../OloEngine/src/OloEngine/Renderer/Shadow/CascadeLayout.h)).

| Camera | Before: reach and texel of the four cascades | Now |
|---|---|---|
| at the door | 93, 204, 456, 1800 m: 6, 13, 29, 116 cm | 25, 104, 433, 1800 m: 1.6, 7, 28, 116 cm |
| 67 m above the ground | the same | 141, 330, 771, 1800 m: 9, 21, 49, 116 cm |

Bias a cascade with `m_ShadowNormalBiasTexels` (2.5) and a depth bias near 1. Flat ground shades itself when the offset is smaller than
the filter, which reaches 2 texels; a depth bias alone needs 8 texels under a 15 degree sun, and metres that suit the far cascades
erase every small shadow in the near one.
