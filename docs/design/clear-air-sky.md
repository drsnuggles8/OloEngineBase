# A day sky computed from the air

Design note for #2190, written on #2173 before any engine code. Everything here was tried in previews without the engine:
[clear_air.py](../../tools/kestrel-terrain/clear_air.py) is the model, `preview_form.py --light today|settings|air` draws the same
mountain with the engine's present sky, with its best settings and with this one.

## Why

`AtmosphereSky.glsl` draws Preetham's day sky and squeezes its brightness with `1 - exp(-exposure * Y)`. `Ephemeris` gives the sun a strength and a
colour of its own. The two know nothing of each other. A white surface that faces the sun gets this much light from the sun for each part
from the sky (KESTREL's start scene, 2026-12-23):

| Sun's height | Today | Best settings | This model | Real clear day |
|---|---:|---:|---:|---|
| 12° | 0.7 | 2.6 | 10 | |
| 27° | 0.9 | 3.6 | 9 | |
| 50° | 1.0 | 4.3 | 8 | 7 to 10 |

The real values: open shade is [three stops](https://en.wikipedia.org/wiki/Sunny_16_rule) darker than sunlight, and at the Jungfraujoch
[11 %](https://link.springer.com/article/10.1007/BF00864899) of a clear day's radiation comes from the sky. Besides, Preetham's sky has no deep blue and is pink at the horizon at
noon, at every turbidity.

## The model

Light is scattered once along the line of sight by air and haze, and dimmed by air, haze and ozone. What is scattered more often is one
even glow for each height of the sun (Hillaire 2020, *A Scalable and Production Ready Sky and Atmosphere Rendering Technique*).

| Constant | Value |
|---|---|
| Earth, top of the air | 6360 km, 6460 km |
| Air: scattering per km at sea level, thins to a third in | 0.005802, 0.013558, 0.0331; 8 km; phase 3/16π (1 + cos²) |
| Haze: scattering, everything lost, per km and unit of haze | 0.003996, 0.00444; 1.2 km; Cornette-Shanks phase, g = 0.8 |
| Ozone: lost per km | 0.00065, 0.001881, 0.000085; a triangle from 10 to 40 km with its peak at 25 km |
| Sun above the air | strength 1, colour 0.88, 1.01, 1.12: a camera set to 5500 K |

Inputs: the sun's direction, **haze** (25 on a clear alpine winter day, an optical depth of 0.04 at 1500 m; 8 is exceptionally clean, 35 still clear), the
**brightness of the ground** (0.6 with snow) and the **height above the sea** (1.5 km).

## What is computed when

| What | Where | How often |
|---|---|---|
| Sunlight that arrives at the ground | processor, `sunlight` | each frame: one short sum |
| The even glow for the sun's height | processor, `even_glow`: 64 directions, 20 steps each | once for each haze and ground brightness: a table of 24 sun heights |
| The sky | fragment stage of the cube-map bake, 24 steps for each pixel | see below |

- **The sky cube map is painted in every frame while the clock runs** (`TimeOfDaySky::RenderLiveSky`), 6 × 128² pixels for KESTREL. Only the ambient maps wait for
  keyframes. Either the 24 steps are cheap enough there, or painting has to wait until the sun has moved visibly. Nothing is measured yet.
- `sunlight_closed` spares the shader a loop within the loop. It differs from the sum by at most 0.02 below 12 km and by up to 0.19 inside the ozone layer, where hardly
  anything scatters. On the finished sky, with 24 steps, that is 2 % with the sun at 15° or more, and 6.6 % at 5°.
- Steps grow with the square of the way, so that the thick air near the eye gets the short ones.
- In 32-bit floats a height taken from a distance to the earth's middle is good to half a metre. Take `r² - ground²` as `h (2 ground + h)`.

## Who reads it

| Reader today | Now | With this sky |
|---|---|---|
| The directional light, `TimeOfDaySystem::Apply` | `SunColorForElevation`, `SunIntensityFactor`, `SunIntensityMax` | the sunlight that arrives, times one strength for sun and sky together |
| Sky box, reflections, ambient maps, path tracer | the cube map | the same map. Below the horizon it holds the lit ground, not the horizon's colour again |
| Clouds, `cloudState.SunColor` and `AmbientColor` (`Scene.cpp`) | the directional light; a fixed blue by the sun's height | the same light; the sky's mean light |
| Fog, `FogColor` of the weather | one authored colour, dimmed at night | the sky four degrees up, **at the same angle to the sun as the line of sight**. One colour all round leaves far mountains brighter than the sky behind them opposite a low sun; one taken only by compass direction puts a bright mist over near slopes |
| Night, `NightBlend` from +2° to -10° | cross-fade to stars and moon | unchanged. This model was not tried with a sun below the horizon |
| Weather, `SunDimming`, turbidity | dims the sun alone | haze from the weather; clouds dim sun and sky each by its own share |

One strength `K` stands before sun and sky. The previews used `K × exposure = 4.4` with the ACES curve, so at #2166's exposure of 0.75 `K` is 5.9: the sun
then has the strength 4.3 at 27°, and white level ground gets 0.15 from the sky, not 0.47. **Everything that glows by itself, and every authored exposure, was tuned
against the brighter sky.**

## The right-hand picture

`round-3-light/1_today_settings_clear_air.jpg` on the owner's machine, 1600 × 900, nine samples a pixel: haze 25, ground 0.6, height 1.5 km, exposure 4.4, ACES, gamma
2.2, sun at azimuth 182° and 30° high. For a low sun the exposure rises by up to 1.8 times (smoothly from 25° down to 5°), as an automatic exposure would do. Distant
haze: `FogSettings` of `KestrelStart.olo` on #2173. Snow 0.90, 0.915, 0.935.

## Not solved

- Opposite a low sun the lowest strip of sky is greyer than in photographs.
- No clouds, no mountain shade in the haze: air in the shade of a ridge glows as if it were lit.
- The even glow is computed for one height only, 1.5 km. Nobody checked it high above the clouds.
- Reference pictures that will change: every one with a time-of-day or procedural sky, first those of `AtmosphereVisualEvidenceTest` and `ProceduralSkyVisualTest`.
