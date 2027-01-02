# The day sky computed from the air

How the engine lights a day (issue #2190): one calculation gives the sun's strength and colour, the
sky, the ambient light, the reflections, the fog and the clouds' light. The code is
`Atmosphere/ClearAir.{h,cpp}`, `Renderer/AtmosphereSky.{h,cpp}` and `AtmosphereSky.glsl`. When the
sky is painted again is in [time-of-day-sky.md](time-of-day-sky.md).

## What to set

| Field | Meaning |
|---|---|
| `TimeOfDayComponent::m_SunIntensityMax` ("Sun Strength") | The sun's light above the air, in the units of a directional light's intensity. About four fifths of it arrive at noon. **Strength times exposure = 4.4** shows snow in the sun white under the ACES curve, twice that (8.5 in KESTREL) under AgX. |
| `ProceduralSkyComponent::m_SunStrength` | The same for a scene without a clock. The directional light stays as authored there, so give the sky that light's intensity divided by what the air lets through: 0.8 for a high sun in clear air, 0.5 for one at 25 to 35°. |
| `m_Turbidity` | Haze. 1 = none, 2.2 = a clear winter day in the Alps, 2.5 = a clear day, 6 = hazy, 10 = thick. |
| `m_GroundBrightness` | The share of its light the land around throws back: 0.2 meadow and forest, 0.6 and more under snow. |
| `m_AltitudeMetres` | The height above the sea of the world's `y = 0`. Under a clock the camera's own height is added. |
| `WeatherPreset::Haze` | Multiplies the haze (the part of the turbidity above 1). |
| `WeatherPreset::SunDimming` | The share of the sun the clouds keep from the ground. The same share of the blue sky goes behind them, and the light they let through comes from the whole sky. It is no brightness slider: a closed cover needs 0.8 (thin) to 0.97 (storm), or a sun and blue sky show through it. |

There is no separate brightness for the sky. With the sun in the frame the numbers follow from the
air: on a clear alpine day the sun gives a surface that faces it 7 to 10 times what the sky sheds on
open level ground, as measured outdoors. The facing surface itself looks into the glow round the sun
and gets more from the sky, so its own ratio is lower:

| Sun at 31° (43°), clear air | Over the sky on level ground | Over the sky on the surface facing the sun | With the light of snowy land too |
|---|---|---|---|
| 1500 m | 8.9 (8.1) | 6.2 (6.5) | 4.3 (4.8) |
| 2300 m | 11.8 (10.9) | 8.6 (8.8) | 5.3 (5.9) |

`FogSettings::Color` and the weather presets' `FogColor` are used only in a scene that has neither a
clock nor a `ProceduralSkyComponent`. Otherwise the fog takes the sky's colour.
How much of a place the fog covers stays with `FogSettings` and the preset: `AirShare` covers blue sooner than red, and
`LowSunDensity` thickens it while the sun is low.

## The model

Air and haze scatter the sunlight once along the line of sight; air, haze and ozone dim it. What is
scattered more often is one even glow for each height of the sun (Hillaire, *A Scalable and
Production Ready Sky and Atmosphere Rendering Technique*, EGSR 2020).

| Constant | Value |
|---|---|
| Earth, top of the air | 6360 km, 6460 km |
| Air: scattering per km at sea level, thins to a third in | 0.005802, 0.013558, 0.0331; 8 km; phase 3/16π (1 + cos²) |
| Haze of 1: scattering, everything lost, per km | 0.003996, 0.00444; 1.2 km; Cornette-Shanks phase, g = 0.8 |
| Ozone: lost per km | 0.00065, 0.001881, 0.000085; a triangle from 10 to 40 km with its peak at 25 km |
| Sun above the air | strength 1, colour 0.88, 1.01, 1.12: a camera set to 5500 K |

`HazeFromTurbidity` turns the authored number into a haze: turbidity 2.5 is a haze of 30.5, an
optical depth of 0.16 at the sea and 0.05 at 1500 m.

## The tables

Adding the light up along the ray for every texel would make the painting dearer than the sky it
replaced. Instead `MixSkyTable` hands out a table for the sun of the moment, 48 rows by height over
the horizon and 6 columns by the angle to the sun's compass direction. It holds the light **without**
the phase functions, so it is smooth enough to be that small; `SkyRadiance` and the shader multiply
them in.

A table is mixed from **slices**, one for each step of haze (13), height (16) and sun height (43).
A slice is computed once, on the worker threads, and kept (256 at most). Everything between two steps
is a mix, so the light changes continuously with sun, weather and height, and the same inputs give
the same sky on every machine. The table travels in the uniform block (14 KB), so both backends and
the processor read the same numbers.

How far it is from the same light added up along the ray in 200 steps, as a share of the light:
half of all directions within 0.5 % by day and 1 % at dusk, 95 % within 1 % and 5 %. The largest
differences are in the strip at the horizon with the sun below 3°.

Cost, estimated from operation counts and **not yet measured**: a slice about 1 ms of processor time
divided over the workers; a mix of eight slices about 10 µs; a texel twelve table reads and one power,
less than the Perez formula it replaces.

## Who reads it

| Reader | What it takes |
|---|---|
| Directional light (`TimeOfDaySystem::Apply`) | `ClearAir::Sunlight` times the strength, less the clouds' share |
| Sky box, reflections, ambient light, path tracer, baked light | the cube map `AtmosphereSky.glsl` paints; below the horizon it shows the lit ground, which fades in over 3° so that no line shows where a scene's own ground ends |
| Fog (`FogCommon.glsl`, `fogColorToward`) | the sky 4° up at the same angle to the sun as the line of sight, 16 steps in the fog block. A mountain far away ends in the colour of the sky behind it. The froxel path shadows its own glow round the sun (`EnableScattering`), so it gets the sky's light from aside |
| Clouds (`CloudscapeRenderState`) | the directional light, and the sky's radiance averaged over all directions, by day and by night. Seen from below, a closed deck takes the closed cover's own light (`AtmosphereSky::ClosedCover`), the same that lights the ground |

The directional light, the clouds and the fog share one sun: the light the clock drives
(`TimeOfDaySystem::FindClockLight`). In a scene without a directional light the clouds get only the
sky's light, and the froxel fog glows where the sky's sun stands. The authored glow in that fog goes
with the share of its light the sun has left at the ground (`AtmosphereSky::SunShare`), with a clock
and without one.

Closed clouds let 35 % of the light through, a quarter when they are wet (what Kasten and Czeplak 1980
measured on the mean overcast day), three times as bright overhead as at the horizon (the CIE
overcast sky). That is over dark land. Over snow the light goes to and fro between the ground and the
clouds' underside, which returns three fifths of it: with a ground of 0.6 the day is half as bright
again and the horizon has half the light of the sky overhead instead of a third. Fog and falling snow
under a closed cover take the mean of clouds and land, not the strip of sky behind them.

### The soft shade under a closed sky

Under closed clouds only this light reaches the ground, so only what hides the sky shades it (#2359).
`Renderer3D::GetOvercast().w` says how closed the sky is, 0 below a cover of 0.2 and 1 from 0.8; `xyz` is the way to its
brightest part (`TimeOfDaySystem::Apply` sets both every frame). Everything below is multiplied by it: a sunny day is
drawn as if none of it existed. `Renderer3D::SetClosedSkyShade(0)` switches it off for a comparison.
A scene has to ask for it, in code: `Scene::SetClosedSkyShade(true)`, as KESTREL does. Without that `GetOvercast().w` is 0.

| What | Where |
|---|---|
| Houses, masts and people take their part of the sky from the ground round them, as boxes integrated in closed form | `Scene::SetAmbientOccluders`, `AmbientOccluder.h`, drawn by `SphereProxyAORenderPass`. A game hands them over each frame; the 256 largest in the picture count, and the last 64 of those fade by their place in that order, so one more in a crowd changes little. A `Key` of its own (`AmbientOccluder::Key`) keeps the order of people who look alike while the camera moves. What shades is worked out from the boxes, not from the depth buffer, which only says where the shaded ground is: the shade is smooth and stays when the camera moves. It falls on what lies flat only, and is deeper than the share of sky (`OLO_SPA_BOX_DEPTH`), because the tone curve is flat where snow is |
| Trees, and everything nobody handed over | `GTAO.comp`'s wide steps, 9 m (`GTAOWideRadius`, quality tiers High and Ultra; Medium uses SSAO, which has none, and 6 m if GTAO is chosen there), again on what lies flat only, and the forest's own shade on its ground (`oloTerrainApplyStandShade`) |
| The shape of a snow slope | `oloTerrainOvercastShape`: a closed sky is brightest round the sun behind it, which the baked irradiance leaves out. Level snow keeps its light. Most of the shade goes by how 20 m of a slope turn away from the 160 m round them, so a slope shows its rolls and hollows whichever way it faces |
| Snow does not wash the shade out | the light that bounces back into it is that of dark trees and walls, not of snow (`oloBounceAlbedoOnSnow`, for the ground and for snow lying on a mesh), and a little blue |
| Snow that is part of a model, as the bank along a wall | takes the same rules as the ground where it is white, lies flat and sees little of the sky (`oloClosedSkyOnSnow`), so snow on a roof keeps its light. A model does not know the ridges round the valley: `oloMaterialAOOnSnow` adds their share |
| The sun's faint shadow ends inside a house's shade | `oloSunShadowOnSnow`: what comes through the clouds of the sun comes from the whole sky, and the house has already taken its part of that. With both, the shadow's edge would be a hard one between two shades. In the open the faint shadow stays |

GTAO and the boxes both see the foot of a wall, so the darker of the two holds; they are not multiplied.
The ridges round the valley are another matter: they hide another part of the sky, so on snow their share
(the terrain's own AO) is multiplied with that (`oloAmbientVisibilityOnSnow`).

## Evening and night

The light falls by a factor of several thousand between a sun at 10° and the first stars, and the
night's own level is authored far above a real one's so that it can be played in.
`Ephemeris::EyeAdaptation` raises sun, sky, fog and clouds together by the 0.4th power of what was
lost: 1.4 at 12°, 2.3 at 5°, 4.7 at the horizon. The parts keep their proportions, and the evening
darkens steadily to the night's level. A scene without a clock has no adaptation.

Stars, moon and the cross-fade between +2° and −10° (`Ephemeris::NightBlend`) are as they were.

The sun's and the moon's discs are drawn at least two texels in radius. A texel is painted with the
light at its centre, so a smaller disc would pulse as it crosses the grid: one of three quarters of a
texel loses more than half of its light between four texels, one of two varies by 4 %. The brightness
falls with the area, so a wider disc sheds no more light. A crisp sun or moon therefore needs a finer
picture (`m_CubemapResolution`): at 128 texels a face the disc is 3.6° across, at 512 0.9°.

## Not solved

- Opposite a low sun the lowest strip of sky is greyer than in photographs.
- Air in the shade of a mountain glows as if it were lit.
- The haze has one height profile. A sea of fog in a valley is the fog's, not the sky's.

## Verifying it

- `ClearAirTest` pins the light: sun against sky, the colours of noon and evening, the table against
  the sum along the ray, no jump while sun, haze or height move.
- `AtmosphereSkyMathTest` pins the picture as a function, the clouds' share and the fog's light.
- `ProceduralSkyBakeTest.TheShaderPaintsWhatTheProcessorComputes` compares every texel on both
  backends with the processor.
- `AllPaths/ClearAirSkyEvidence.*` writes `ClearAirSky_<Backend>_<Path>_<hour or weather>.png` and
  measures the ratio of sunlit to shaded snow in the finished frame. It also checks that a closed
  cloud deck is as bright as the light it sends down. A deck that outshines its light makes the
  automatic exposure close, and the snow under it turns grey.
