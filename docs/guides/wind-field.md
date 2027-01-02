# The wind field

A scene has one wind. Everything that is drawn swaying in it evaluates the same formula, from the
same settings, on the same clock, so a gust reaches the trees, the snow and the lift chairs together
([#2094](https://github.com/drsnuggles8/OloEngineBase/issues/2094)).

## Reading it

| You have | Read |
|---|---|
| Game or presentation code that sways something drawn | `Scene::GetWindField()`, then `VelocityAt(position)` |
| Physics or any simulation | `WindSystem::GetWindAtPoint(scene.GetWindSettings(), position, scene.GetSimulationTime())` |
| A foliage shader stage | `foliageDeform` (`FoliageWind.glsl`); C++ fills its lanes with `ApplyFoliageWind` |
| A compute or draw shader that binds the wind block | `windAt(position)` (`WindSampling.glsl`), after `WindSystem::PrepareTurbulence()` |

Do not write the gust formula again, and do not pass another clock to something drawn. Before #2094
the trees ran on the scene's animation clock, the snow on a clock of the renderer's and KESTREL's
chairs on game time, so one gust was three.

`WindField` (`Wind/WindField.h`) is the C++ formula and `include/WindField.glsl` its twin:

    velocity = Direction * Speed * max(1 + GustStrength * sin(2 pi * GustFrequency * Time - 0.05 * distance downwind), 0)

- A gust is a front that travels **downwind**, one every 126 m. `WindField::FrequencyForFrontSpeed`
  gives the frequency at which it travels at a wanted speed.
- A gust peaks at `Speed * (1 + GustStrength)` (`PeakSpeed()`). A strength above 1 makes lulls between
  gusts. It never reverses the wind.
- Positions are scene world positions. A caller with absolute ones sets `Origin` to
  `Scene::RebasedToAbsolute(vec3(0))`.
- The clock is the scene's animation clock. It stops while the scene is paused or its weather is
  (`Scene::SetWeatherPaused`), and does not follow a game's own speed. The wind is still published
  then, at the instant it stopped, so what leans in it goes on leaning and nothing has a velocity.

## One snapshot a frame

`Scene::BeginDisplayedFrame` steps the clock and publishes the wind once, at the start of every
`OnUpdate*` that draws. That has to be before the simulation, not in the render: GPU emitters
simulate, a game module's frame presentation runs and ray-traced foliage copies the wind before the
render graph executes. While the wind was published in the graph's prologue, those three read the
last frame's, and on the first frame none.

The settings have two copies. Scripts, the weather and a loaded save edit the scene's; the editor's
panel edits the renderer's (`Renderer3D::GetWindSettings()`). At the start of a frame a scene copy
whose values have changed replaces the renderer's; until then an edit in the panel stands, also
against a script that sets the same values again. Everything drawn takes the result, and
`Scene::GetWindField()` returns that same snapshot. An edit made during a frame shows in the next
one, for every reader. The panel never changes the scene's copy, which physics reads.

Physics keeps the deterministic simulation clock, because its result must not depend on the frame
rate. A sail or a cloth flag can therefore be at another point of the gust than the tree beside it.

## The turbulence volume

GPU particles add turbulence: curl noise in a volume centred on the camera as the frame begins (`Wind_Generate.comp`,
`WindSettings::GridWorldSize` wide, 64 or 128 voxels per axis). The sustained wind and its gusts are
not in it, so they do not change with the grid or the camera.

The volume is generated on demand. `WindSystem::Update` only publishes the frame's snapshot; the first
`WindSystem::PrepareTurbulence()` after it dispatches the compute, and later calls in the frame do
nothing. `GPUParticleSystem::Simulate` calls it for a wind-driven system. A frame without one spends
no GPU time on wind. `WindSystem::GetTurbulenceGenerations()` counts the dispatches. The pass timings
list one as `WindTurbulence` when precipitation made it; a GPU emitter simulates before the frame's
timers open, so a volume it made is not in the list.

`PrecipitationSettings::WindDriftLimit` caps what the wind adds to a flake
(`wind * limit / (limit + |wind|)`, 0 = no cap), so snow can drift gently on a day whose gusts bend
the trees. It applies to the whole wind, gust and turbulence included.

`PrecipitationSettings::FallsDownTheScreen` is for a camera that looks down and moves fast. Each
particle's drift towards or away from the camera is held so that it goes down the picture at every
tilt, and particles go along with a camera that pans, zooms or tilts
([PrecipitationView.h](../../OloEngine/src/OloEngine/Precipitation/PrecipitationView.h)). Turning to
the side still sweeps them across.

`PrecipitationSettings::SnowFallSpeed` sets how fast snow and sleet fall (0 = gravity and drag, about 6 m/s),
with the same number of flakes in the air. `MotionStreaks` draws each particle as the way it came in
the last frame, so at 30 frames a second the eye can follow a flake that jumps farther than its neighbours are away.

Positions do not show which way particles go in the picture. Until January 2027 Vulkan drew every particle
upside down, because the particle camera block did not go through `RHI::AdjustProjectionForBackend`: snow rose
while every test that read positions passed. `KestrelSnowfallVisualEvidence.AParticleIsDrawnWhereItIsAndFallsDownThePicture`
looks for a particle in the picture itself, on Vulkan and OpenGL. It is the guard to run after a change here.

Three settings make heavy snow look like a storm without more particles
([PrecipitationVeil.h](../../OloEngine/src/OloEngine/Precipitation/PrecipitationVeil.h)). They grow with the intensity.
`StormFlakeSize` makes the near flakes larger and the far ones half as much, from an intensity of 0.5. The other two
start at 0.25: at 0.5 there is half of the near sheet and little of the rest. `StormVeil` hangs two
sheets of blurred falling snow 30 and 55 m before the camera; a storm's flakes are blurred along the way they are blown.
`StormHaze` starts above 0.5 and closes in with the distance at any height: little up to a few hundred metres, and the far
mountains are almost gone. It is thicker in banks that cross the land with the wind, at 8 to 25 m/s. The fog pass draws the last two at half resolution, so they need the scene's fog. A sheet
moves as a flake in the middle of the picture would, held and carried the same way, so it never climbs either.
Everything stands while the weather is paused.

## Where the trees stop

A plant stops evaluating the wind where its largest sway covers less than half a pixel. The distance
is derived per layer and frame (`ComputeFoliageWindReach`) from the wind that blows, the layer's
`WindStrength` and `WindStiffness`, the zoom and the render resolution. The sway fades out over the
last quarter of that distance. The previous position of a plant fades from the previous frame's eye
and reach, or a camera that moves or zooms would lose the plant's way back to rest from its velocity.
The distance is measured from the main eye in the shadow passes too, so a plant
and its shadow stop together. An orthographic view has no such distance. Interaction bending is not
affected.

Ray-traced vegetation does not use the reach: its snapshots already refresh by their own error bound
([VegetationPolicy](../design/vulkan-rt-vegetation.md)).

## Tests

- `WindFieldTest.cpp`: gusts travel downwind, never reverse, and read the same in both coordinate frames.
- `WindFrameOrderTest.cpp`: a frame's presentation, foliage and particles take one wind of that
  frame, an edit of either settings copy reaches all of them, and an emitter and the snow share
  one volume.
- `PrecipitationVeilTest.cpp`: how much of a storm each strength has, and that its sheets go down the picture at every
  tilt, frame rate and camera movement and stand in a pause.
- `WeatherPauseTest.cpp`: the published wind and `Scene::GetWindField()` stand while the weather is
  paused, by the scene's pause and by a game's, and go on without a jump.
- `FoliageWindShaderTest.cpp`: the GLSL and C++ formulas agree, the volume is made only for its
  readers, a 64-voxel grid holds the same turbulence as a 128-voxel one, a plant past the reach
  keeps its rest position and normal, and each frame's fade comes from that frame's view.
- `FoliageWindContractTest.cpp`: the half-pixel bound and the displacement bound.
- `FoliageWindEvidenceTest.cpp`: the sway in every raster path, a card that leans as far as the
  mesh it replaces, and velocity that stops with the
  scene, on OpenGL and in the `--olo-rhi=vulkan` process.
- `KestrelWindFilmTest.cpp` (opt-in, `OLO_WIND_FILM`): a windy day in KESTREL's start valley as a film.
