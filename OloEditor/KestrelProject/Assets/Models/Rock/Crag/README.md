# Crag

The reference rock face of the [environment quality standard](../../../../docs/content/environment-quality-standard.md) (#2166),
after a crag near St. Johann im Pongau. All parts share one set of sheets.

| Mesh | What it is | Width x height above ground | Triangles |
|---|---|---|---:|
| `CragWall` | the face | 28 x 10.6 m | 13,999 |
| `CragButtress` | a lower piece to continue it or stand alone | 15 x 7.5 m | 6,999 |
| `CragOutcrop` | rock breaking through a meadow | 8 x 3 m | 2,999 |
| `CragBlocks` | blocks that fell off | 7 x 0.9 m | 2,599 |

The front looks along +Z. The origin is at the ground in the middle of the face. A crag is open behind and below:
**set its back into a slope**. It reaches 2.3 m below the ground, enough for uneven slopes.

## How it is built

1. `python Tools/ArtPipeline/build_ground.py Crag` makes the sheets from a scan of a real cliff ([NOTICE](NOTICE.txt)): evened
   out, regraded to the grey of the photograph with darker streaks where water runs, and with the broad relief taken out of the normal map because the mesh has it.
2. `blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_crag.py` stacks jointed blocks along the
   bedding, fuses them, adds the scan's measured relief and reduces the result. UVs are projected along the nearest axis at
   315 pixels per metre, so nothing is stretched.

One 4096 pair of sheets costs about 45 MiB on the graphics card for all rock in the game. At 2048 (158 pixels per metre) it would
be 11 MiB: a setting for low presets.
