# KESTREL people, 1950 to about 1965

Bodies, clothes and heads for everyone in the resort (#1748), on the skier's 22-joint rig and with its clips. **Not in
the game yet:** the crowd still draws the three stand-ins in [../Skier](../Skier/README.md) until the owner has approved
these pictures and their cost has been measured.

| Body | Who | Triangles, LOD 0 / 1 / 2 | Colours |
|---|---|---:|---|
| `Loden` | man, gabardine anorak over a roll-neck, wool cap, goggles | 8,938 / 4,242 / 1,823 | Loden, Rust, Sand, Gentian, Claret, Ivory |

A colour is a descriptor of its own, `<Body><Colour>LOD<k>.gltf`, over the same buffer and relief maps; the first has no
colour in its name.

## Built for a crowd

The crowd renderer draws each material once per body and per level, makes its middle level from LOD 0, and turns each
material into up to eight boxes far away. So:

- **Three materials**, against ten on the stand-ins: `Outfit`, `Head`, `Gear`. `SkierGear*.png` (boots, mittens, socks,
  goggles, skis, poles) is one sheet for every body.
- **Folds, weave and faces are in the maps.** Sleeves and trouser legs share their place on the sheet left and right,
  which gives the outfit 350 texels a metre on one 512-pixel sheet. A body loads 3 MiB of maps, 1 MiB of them shared.
- LOD 1 and 2 are authored for whoever draws a single figure. The crowd does not read them yet.

## How a body is made

`build_people.py` (Blender, headless; its docstring has the command) runs these steps, each a module in
[Tools/ArtPipeline](../../../Tools/ArtPipeline):

1. `kestrel_people_body.py`: a woman or a man from MakeHuman's CC0 data ([NOTICE.txt](NOTICE.txt)), fitted to the rig's
   joints, fists closed round the poles. A `Person` sets sex, age, build, face, skin and hair. All later clothes up to
   2026 use these bodies.
2. `kestrel_people_wear.py`, `kestrel_people_cloth.py`: a garment is cut on the nearly straight body and falls in
   Blender's cloth solver while the body bends into a skier's stance. The exact inverse of the skinning takes it back
   to the bind pose, so the folds are right in the poses people are seen in.
3. `kestrel_people_bake.py`: triangle reduction, unwrapping, packing, and baking on the processor.
4. `kestrel_people_paint.py`: cloth, knitting, leather and skin, texel by texel, in metres.
5. `kestrel_people_outfits.py`: one recipe per outfit, with its colours.

`preview_people.py` renders any body in any clip.

**Fixed for every body:** joint names, positions and inverse bind poses of `skier_motion.JOINTS`. The pole's shaft runs
through the pole joint along `kestrel_people_body.SHAFT` in the bind pose, and the clips turn hand and pole together.
