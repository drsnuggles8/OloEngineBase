# Time-of-day sky: keyframe bakes and the blend between them

How a `ProceduralSkyComponent` driven by a `TimeOfDayComponent` follows a moving clock without
lighting steps (issue #1993). The code is `Scene::LoadAndRenderSkybox`,
`Renderer/TimeOfDaySky.{h,cpp}` and `Atmosphere/SkyKeyframeSchedule.{h,cpp}`.

## What the frame shows

- **The sky the camera sees** is the `AtmosphereSky` shader rendered into the sky's cubemap at the
  clock's own time, every frame the clock moves. That is six faces at the component's
  `CubemapResolution`, so the sun, moon and stars move continuously and never show twice.
- **The ambient light** (the irradiance and prefilter maps) needs a convolution that costs
  milliseconds. It is baked at **keyframes**, and the frame shows a GPU blend of the two keyframes
  around the clock (`IBLPrecompute::BlendCubemaps`, `CubemapBlend.glsl`, every face and every
  roughness level). Between keyframes the ambient light is linear in time; across a keyframe it is
  continuous.
- **On a keyframe** (the first frame, a paused clock that has not moved since) the keyframe's own
  bake is shown unchanged.

## Fog at night

A fog colour (the weather presets' `FogColor`, a scene's `FogSettings::Color`) is authored as a
daylight colour. `TimeOfDaySystem::Apply` sets the renderer's fog light level from
`Ephemeris::FogLightFactor`: 1 while the sun is up, falling through twilight on the sky's own
`NightBlend` curve to `kFogNightLevel` (0.06), plus up to `kFogMoonlitLevel` (0.12) under a full
moon high in the sky. The fog upload multiplies the colour by it, so a snowfall at night is dark
rather than daylight grey. A scene without an enabled clock keeps its authored fog colour.

## When it bakes

`SkyKeyframeSchedule` keeps one keyframe at or behind the clock and one ahead of it. When the clock
passes the later one, it becomes the earlier and a new one is baked a **span** further on.

- The span is the component's `RebakeQuantumGameMinutes` (the least game time between bakes),
  widened so that bakes come at most once per `kMinRealSecondsBetweenBakes` (0.25 s) of real time
  at the clock's measured rate, and at least four frames apart. A faster clock blends across more
  game time; it does not bake more often.
- The rate is measured from frames that move the clock at most three game hours, once per physical
  frame (further views of the frame reuse its result). A clock faster than that, three game hours a
  frame or more, has no measured rate and restarts, so it bakes every frame: such a clock strobes
  through whole days anyway. KESTREL's fastest presentation, speed 5's tempo, is six game hours a
  real second.
- While the clock runs forward, the keyframe after the later one is **prepared ahead**, one stage
  per frame: the sky, then the irradiance, then the prefilter map. When the clock passes the later
  keyframe the schedule adopts the prepared one, so the frame that needs a new keyframe bakes
  nothing. A whole bake is about 5 ms of GPU work; split, no frame carries more than its largest
  stage (the prefilter, about 3.5 ms).
- A clock that steps just outside the bracket extends it: forward past the later keyframe (above),
  or back past the earlier one, which then becomes the later and a new earlier one is baked a span
  back. A clock more than a span outside the bracket restarts the pair with one bake at the clock,
  shown unblended: an editor scrub, a load, a year wrap. So does an edit to a still clock (a still
  clock that moves more than a span in one frame), and so do a change to any other bake input (sky
  parameters, exposure, latitude, north offset, moon phase, cloud tint, resolution) and the
  inspector's **Force Rebake**.
- A copy of the component (Play mode, an undo snapshot) starts with no keyframes and bakes its own:
  the blend writes its textures in place, so two scenes never share them.

| clock | span | bakes per real second |
|---|---|---|
| paused | none after the first | 0 |
| 60x (KESTREL speed 1), quantum 10 min | 10 game minutes | 0.1 |
| 3600x (speed 4) | 15 game minutes | 4 |
| 21600x (speed 5) | 1.5 game hours | 4 |

## Cost

Per frame while the clock moves: one six-face sky render at `CubemapResolution` plus its mip
chain, and the blend of the 32x32 irradiance map and the five 128x128-and-down prefilter levels.
Per keyframe: the sky render, the irradiance and the prefilter convolutions, on three frames (above);
the BRDF table is integrated once and shared. The figures measured for #1993 are in its pull
request.

## Verifying it

- `SkyKeyframeScheduleTest` pins the schedule on the CPU: the clock stays between its keyframes,
  bakes respect the real-time floor at speeds 1, 4 and 5, and a keyframe change does not jump.
- `ProceduralSkyBakeTest.BlendCubemapsWritesTheMixOfItsSourcesOnEveryFaceAndLevel` and
  `ProceduralSkyBakeTest.TimeOfDaySkyShowsAKeyframeAsItIsAndBlendsBetweenTwo` pin the GPU blend on
  both backends.
- `AllPaths/TimeOfDaySkyEvidence.*` runs dusk at 3600x on every rendering path, writes
  `TimeOfDaySky_<Backend>_<Path>_<hhmm>.png` and asserts no frame's change dwarfs the mean.
- Smoothness over time is judged by eye from a live frame sequence; a per-frame colour-change
  metric supports that review and never replaces it.
