# Time-of-day sky: when it is painted, and the ambient light between keyframes

How the computed sky ([clear-air-sky.md](clear-air-sky.md)) follows a moving clock, the weather and
the viewer's height without lighting steps, and without work in frames that change nothing (issues
#1993, #2190). The code is `Scene::LoadAndRenderSkybox`, `Renderer/TimeOfDaySky.{h,cpp}`,
`Atmosphere/SkyRepaint.{h,cpp}` and `Atmosphere/SkyKeyframeSchedule.{h,cpp}`.

## The picture

The camera, reflections and the path tracer see the sky's cube map. It is painted again only when the
sky of now differs from it by a step an eye can just notice (`SkyDifference`):

- 1.5 % of the light from any of eleven probe directions, whatever changed it: the hour, the weather
  or the height. That moves a middle grey of an 8-bit picture by one level;
- an eighth of its drawn radius for the sun's or the moon's disc, 0.25° at most, because the glow round
  the sun and the moon's halo move with it, also when the disc is hidden or below the horizon;
- 0.034° for the stars at night.

What is not in the picture is not followed: a sun without strength or behind a closed cover, a moon by
day (less than a fiftieth of the brightest light).

`SkyPaintPlan` then paints into a second cube map, over as many frames as the sky takes to move that
step, six at most, and shows it when it is whole. One step is all that ever changes at once. A clock
that moves the sky a step or more in one frame gets all six faces in every frame.

| clock | faces painted per frame at 60 frames a second |
|---|---|
| paused, or a scene without a clock | 0 |
| 60x (KESTREL speed 1) | about 0.1 by day, 1 while the sun sets, 0.7 at night; it was 6 |
| 3600x and faster (speeds 4 and 5) | 6, as before |

## The ambient light

The irradiance and prefilter maps need a convolution that costs milliseconds. They are baked at
**keyframes** and the frame shows a GPU blend of the two around the clock
(`IBLPrecompute::BlendCubemaps`, `CubemapBlend.glsl`, every face and every roughness level). The
blend is drawn again when it has moved by a step (`SkyFadeSteps`). The sun, the moon and the stars
count in that too: the even light of a night stands still while the moon crosses a reflection.

`SkyKeyframeSchedule` keeps one keyframe at or behind the clock and one ahead of it. When the clock
passes the later one, it becomes the earlier and a new one is baked a **span** further on.

- The span is the component's `RebakeQuantumGameMinutes` (the least game time between bakes),
  widened so that bakes come at most once per `kMinRealSecondsBetweenBakes` (0.25 s) of real time
  at the clock's measured rate, and at least four frames apart. A faster clock blends across more
  game time; it does not bake more often.
- The rate is measured from frames that move the clock at most three game hours, once per physical
  frame (further views of the frame reuse its result). A clock faster than that has no measured rate
  and restarts, so it bakes every frame: such a clock strobes through whole days anyway. KESTREL's
  fastest presentation, speed 5's tempo, is six game hours a real second.
- While the clock runs forward, the keyframe after the later one is **prepared ahead**, one stage
  per frame: the sky, then the irradiance, then the prefilter map. When the clock passes the later
  keyframe the schedule adopts the prepared one, so the frame that needs a new keyframe bakes
  nothing. A whole bake is about 5 ms of GPU work; split, no frame carries more than its largest
  stage (the prefilter, about 3.5 ms).
- **Weather and height** have no clock to foretell them. When they have moved the light a step
  from the keyframe it is heading for, a keyframe for the new weather is prepared the same way, and
  what is shown fades to it over `kDriftSeconds` (0.3 s) of real time, also with the clock standing.
- A clock that steps just outside the bracket extends it, forward or back. A clock more than a span
  outside **restarts** the pair with one bake at the clock, shown unblended: an editor scrub, a load,
  a year wrap. So does an edit to a still clock, a change to an authored input (sky, clock fields,
  resolution), another weather altogether in one frame, and the inspector's **Force Rebake**.
- A copy of the component (Play mode, an undo snapshot) starts with no keyframes and bakes its own:
  the blend writes its textures in place, so two scenes never share them.

A `ProceduralSkyComponent` without a clock goes through the same presenter: one keyframe, restarted
when an authored input changes.

| clock | span | bakes per real second |
|---|---|---|
| paused | none after the first | 0 |
| 60x (KESTREL speed 1), quantum 10 min | 10 game minutes | 0.1 |
| 3600x (speed 4) | 15 game minutes | 4 |
| 21600x (speed 5) | 1.5 game hours | 4 |

## Memory

Two pictures and two pairs of ambient maps, made when a sky first moves: 9 MB at 128 texels a face
(KESTREL), 21 MB at 256. A sky that stands still keeps only its bake.

## Verifying it

- `SkyRepaintTest` runs a clock at each speed on the CPU: nothing painted while it stands, a fraction
  of the faces at speed 1, no picture more than three steps behind, no change of more than two.
- `SkyKeyframeScheduleTest` pins the schedule: the clock stays between its keyframes, bakes respect
  the real-time floor at speeds 1, 4 and 5, a keyframe change does not jump, a weather fade ends.
- `ProceduralSkyBakeTest` pins the same on both backends with the real presenter: the blend, a
  picture painted face by face, no draw without a change, a weather change with the clock standing
  and running.
- `AllPaths/TimeOfDaySkyEvidence.*` runs dusk at 3600x on every rendering path, writes
  `TimeOfDaySky_<Backend>_<Path>_<hhmm>.png` and asserts no frame's change dwarfs the mean.
- Smoothness over time is judged by eye from a live frame sequence; a per-frame colour-change
  metric supports that review and never replaces it.
