# KESTREL people, 1950 to about 1965

Bodies, clothes and heads for everyone in the resort (#1748), on the skier's 22-joint rig and with its clips. The game
draws them: [Movement.json](../Skier/README.md) names the bodies guests wear and, apart from those, the ones of the staff.

| Body | Who | Triangles, LOD 0 / 1 / 2 | Colours |
|---|---|---:|---|
| `Loden` | man, gabardine anorak over a roll-neck, wool cap, goggles | 8,978 / 4,313 / 1,892 | Loden, Rust, Sand, Gentian, Claret, Ivory |
| `Garnet` | woman, belted jacket of milled wool, short waved hair under a knitted band | 8,988 / 4,482 / 1,940 | Garnet, Marine, Moss, Camel, Ink, Sky |
| `Fjord` | woman, hand-knitted patterned sweater, printed headscarf, two plaits | 8,809 / 4,362 / 1,920 | Fjord, Pine, Berry, Smoke, Amber, Night |
| `Harrow` | older man, tweed jacket, knickerbockers, knee socks, felt hat | 8,422 / 4,087 / 1,846 | Harrow, Heath, Slate, Peat, Oat |
| `Comet` | man of the 1960s, zipped racing jacket, stretch trousers, plain cap, goggles | 8,725 / 4,117 / 1,830 | Comet, Scarlet, Lemon, Mint, Coal, Snow |
| `Alpine` | woman of the 1960s, quilted jacket, stretch trousers, wide knitted band, hair in a bun | 8,982 / 4,399 / 1,910 | Alpine, Glacier, Tangerine, Fir, Violet, Chalk |
| `Attendant` | staff, at the lifts: older man, ochre wool waistcoat over a ribbed navy jumper, soft peaked cap, moustache, ticket bag | 8,981 / 4,355 / 1,886 | Attendant |
| `Patroller` | staff, the ski patrol: man, belted ochre jacket with a navy yoke, goggles on the cap, a rucksack with a blanket and a coil of rope | 8,972 / 4,427 / 1,978 | Patroller |
| `Instructor` | staff, the ski schools: woman, short ochre jacket with navy hoops, brown hair in a knot under a knitted band, a whistle | 8,889 / 4,455 / 1,903 | Instructor |
| `Groomer` | staff, the crew that grooms the pistes, on foot: older man, long ochre work jacket with leather shoulders, cap with sheepskin ear flaps, tools at the belt | 8,828 / 3,919 / 1,773 | Groomer |

A colour is a descriptor of its own, `<Body><Colour>LOD<k>.gltf`, over the same buffer and relief maps; the first has no
colour in its name.

## Built for a crowd

The crowd renderer draws each material once per body and per level, makes its middle level from LOD 0, and turns each
material into up to eight boxes far away. So:

- **Four materials**, against ten on the stand-ins: `Outfit`, `Head`, `Gear`, `Hair`. The gear sheet holds boots, socks, gloves,
  goggles, skis and poles, and several bodies share one: `SkierGear*.png` (brown boots, leather mittens; Loden, Garnet),
  `SkierGearWool*.png` (black boots, knitted mittens; Fjord, Harrow) and `SkierGearSixties*.png` (piped boots, leather gloves with
  fingers; Comet, Alpine). A further kit costs 1 MiB, however many people wear it.
- **`Hair` holds only the cut-out strips** that soften the edges of the hair. The crowd casts no shadow for a cut-out material, so the
  head and the closed volume of the hair stay in `Head`, opaque. All bodies share one 256-pixel sheet of grey strands (`HairStrands*.png`)
  and give it their hair colour as the material's base colour factor. LOD 2 has no strips.
- **Folds, weave and faces are in the maps.** Sleeves and trouser legs share their place on the sheet left and right,
  which gives the outfit about 350 texels a metre on one 512-pixel sheet. A body loads 3.25 MiB of maps, 1.25 MiB of them shared.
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
5. `kestrel_people_hair.py`: strips of strands over the closed hair, one function per way of wearing it, and the sheet they share.
6. `kestrel_people_body.finished`: the last touch at export (#2292). It makes the head about 6 % larger than a real one and brings a man's
   arms 1.6 cm closer to the body on each side, because in winter clothes real proportions read as a small head on wide shoulders. It moves
   space, not parts, so hats, hair, straps and collars keep their fit; hands stay on their poles and the joints do not move.
7. `kestrel_people_outfits.py`: one recipe per guest's outfit, with its colours; `kestrel_people_staff.py`: the same for who works here.

**Staff are known from afar by their clothes:** ochre wool over navy, which no guest wears, and the tool of their work. They are mountain
people at work: nothing on them may look like a uniform of the 1930s and 1940s, so no high peaked cap, no rows of brass buttons, no badge.
The patroller has no cross either: blanket and rope say who comes.

**The groomer crew goes on foot**, so `Groomer` has neither skis nor poles, and only the clips for people on foot suit it. The rig's boots stand
on a ski: whoever places this body puts it 2.25 cm lower. The roller and the shovel of those clips are not part of the body, because they change with the
clip. The game shows nobody of the crew yet.

**A knitted cap** (`kestrel_people_wear.knit_cap`) reaches almost to the brows and over the tops of the ears, and stands about as high above
its edge as the face is long below it. Measured on photographs; closer to the skull it is a bathing cap. Its light mesh is laid by hand in
even rings (`Part.drawn`), because a reduced one shows corners against the snow. What it hides of the head is left out.

**On foot with skis.** Every guest can take the skis off: `Walk` carries them on the shoulder, `WalkInHand` in the hand, `WalkUnderArm`
under the arm, and `PutOnSkis` steps into them. Owner, 25 December 2026: mostly on the shoulder, the other two mixed in.
`TakeSkis` takes them down from a coach, `OnFoot` and `StandOnFoot` hide them. `<Body>OnFootLOD0` to `LOD2` are for whoever never has any with them,
indoors for example: the same body without skis and poles. [../Props/SkiPair](../Props/SkiPair/README.md) has the skis and poles by
themselves. The game does not use either yet: its people on foot are the usual bodies in clips that carry or hide the skis. `build_on_foot.py` makes both from the finished bodies in two seconds, without Blender; run it after `build_people.py`.

`test_people.py` checks the exported files. Beyond what it checks, nine things go wrong easily, so look at them after a change:

- **Cloth between limbs.** Where the body faces itself, `kestrel_people_cloth._between` keeps the garment's two sides
  apart. Without it trousers and sleeves grow webs at crotch and armpit.
- **Texture borders.** `Part.seams` lets folds run out toward a cut edge. Without it the light jumps along the armhole.
- **Heads.** The head moves as one piece onto the rig. Its joint sits at the ears, so chin and jaw lie between neck and head joint;
  squeezed with the neck, every face turns into a child's. Compare with real sizes: a head is 22 to 23 cm high, the eyes sit at half
  of that, the body is about 7.5 heads tall.
- **Women on a man's joints.** The rig's shoulder joints fit a man. A woman's arms therefore lie 3 cm inside them in the bind pose
  (`Person.build`). The joints stay; an arm raised straight up would show it.
- **Women's faces.** `JAW` and `EASE` in the recipes are a man's jaw and look (`GRIN` a young man's). Women use `GRACE` and `WARMTH`: widest at the
  cheekbones, a small chin, a slim neck.
- **What hangs from under a scarf or a cap.** It needs a gap to come out of. At the sides a scarf fits the neck, and a plait there pierces the
  cloth; the plaits come out below its tip at the nape, and as far as the cloth covers them they move with the head alone.
- **Where limbs part.** Cloth must follow an arm or a thigh little by little (`kestrel_people_wear.easy`), or it shows black teeth behind a
  raised elbow and a step in the hem behind.
- **Hidden scraps of a head.** Pockets behind the corners of the mouth and the lining of the lids unroll to most of the head's sheet, and the
  face turns blurred. `kestrel_people_wear.head` leaves them out; look at `<Body>HeadColor.png` when a face loses its sharpness.
- **Lips.** A light mesh cannot keep two open edges shut, so `closed_lips` sews them together. It stops with an error when
  it does not find exactly one edge. For men that edge comes from one face for all (`SHUT`): found on each face anew, another smile puts the
  inner lip on the outside.

The gear and strand sheets are made once for everybody. `shared_sheets.json` records the code each was made from
([kestrel_people_sheets.py](../../../Tools/ArtPipeline/kestrel_people_sheets.py)); `build_people.py` makes a sheet again when that code has
changed, and the test fails on a stale one.

`preview_people.py` renders any body in any clip.

**Fixed for every body:** joint names, positions and inverse bind poses of `skier_motion.JOINTS`. The pole's shaft runs
through the pole joint along `kestrel_people_body.SHAFT` in the bind pose, and the clips turn hand and pole together.
