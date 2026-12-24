# A cascade keeps the mountain that stands beyond its depth range

**Rule.** Never let a directional cascade drop terrain only because it stands too far toward the
light. A caster outside the cascade on any other side casts nothing into it; one in front of its
near plane does. So terrain in a cascade is culled without the near plane
(`ShadowRenderPass::ShouldCullCascadeTerrain`), its depth stage presses it onto the near plane
(`include/TerrainDepthTess_EvaluationStage.glsl`), and a change to it redraws the cached cascades it
reaches, wherever its box is (`m_CsmTerrainInvalidations`).

Applies to: `ShadowRenderPass.*`, `ShadowMap::ComputeCSMCascades`, `CascadeShadowCache.*`,
`TerrainDepthTess_EvaluationStage.glsl`.

## What happened (#2204)

A cascade's depth range starts 200 m before the ground it covers (`zPadding`). That holds every tree
and building. In KESTREL's valley the ridge that hides a winter sun stands up to 6.6 km away. It was
culled on the CPU and clipped on the GPU, so the valley behind it was lit, and only bumps within
those 200 m still cast. The owner saw dark, angular blotches on the snow. The blotches were the only
part of the picture that was right: all of that ground lies in shade.

From the height map alone, over the daylight hours of four winter days at three places near the
first lift, the nearest blocker of a shaded, sun-facing point stands

| further away than | share of the points |
|---|---|
| 200 m | 50 % |
| 500 m | 30 % |
| 1000 m | 25 % |
| 2000 m | 13 % |

## Why not a longer depth range

PCSS measures its penumbra in the cascade's normalised depth, so a range that grows with the terrain
and shrinks with the sun's height would harden every soft shadow and change it through the day.
Pressing keeps the range. The pressed depth is wrong, but still nearer the light than any receiver,
which is all a comparison asks.

Only terrain is pressed. A tree 24 m tall casts 200 m only under a sun below 7 degrees. A tall mesh
that must cast further needs the same three changes in its own path. The virtual shadow map draws
4 km either side of its centre and presses nothing.

## Finding it

- **Ask what the frame would look like if the shadow map were perfect.** March the light through the
  height map on the CPU and compare. Here that showed fully shaded ground, so the bright part was the
  fault, not the dark one.
- **Two plausible causes were wrong first.** The 10 m triangles changed the shadows' outline by under
  0.5 % against a smooth surface, and the soft-shadow filter's bias covered its kernel.

## Evidence

- `Frustum.ABoxInFrontOfTheNearPlaneIsVisibleFromAnyDistance`: the culling rule.
- `TerrainShadowFromAcrossTheValley.ARidgeAKilometreAwayShadesTheWholeValleyFloor`: a flat floor
  behind a ridge 1.2 km away is evenly dark on every path. The ridge arrives late, so a cached
  cascade that misses the change fails it too.
- `KestrelClearPictureVisualEvidence` (`OLO_KESTREL_CLEAR_PICTURE_PART=blotches`): the owner's place
  through a day, and each suspect switched off in turn.
