# Handover: a piste levels itself sideways (sample first)

Delete this file before the pull request. Branch `feature/kestrel-piste-levelling`, from 8656c82b6b. Merge master into it first: #2441 and #2442 changed the same construction code.

## Where it stands
- Nothing in the game levels a piste yet. The branch holds only a test that builds the sample for the owner: `OloEditor/KestrelProject/Source/Tests/KestrelPisteBenchVisualEvidenceTest.cpp`.
- It lays one 12 m piste, 155 m long and falling 12 %, across an even slope of about 45 % at (4240, 2950) to (4200, 3100), and takes the same pictures of it three times: as it is, levelled on today's height field (9.8 m between heights), levelled on a field four times finer (2.4 m). Each from three places, bare and with snow: 18 pictures.
- It builds (2 January, 06:59). It ran on 2 January at 08:52 on Vulkan and passed. The OpenGL pictures are not taken.

## Result
`levelling-samples.jpg` beside this file (delete it too before the pull request).

| | slope left across the piste | largest cut and fill | ground moved | at 4 a cubic metre |
|---|---|---|---|---|
| as it is | 44 % on average, 48 % at most | | | |
| today's ground | 13 %, 17 % at most | 3.0 m, the limit | 12,400 m3 | about 50,000 |
| finer ground | 10 %, 10 % at most | 2.9 m | 5,000 m3 | about 20,000 |

- Today's ground comes out as a broad, soft shelf; better than the plan below expected, but it needs 2.5 times the digging.
- The finer ground gives a clear shelf of the piste's own width with visible banks.
- The two boulders on the finer ground come from its rock placement, not from the levelling.
- The volume is measured at the field's posts. The 155 m piste itself costs about 300.
- The snow is undisturbed snow, not a groomed piste, and no trees were cut beside the strip.

## To run it
1. Make the finer field (it is not in git, 13 MB):

```python
# python make_fine.py <copy of OloEditor/KestrelProject/Assets/Terrain/SliceValley>
import sys, numpy as np
from PIL import Image
Image.MAX_IMAGE_PIXELS = None
p = sys.argv[1] + '/SliceValley_Height.png'
h = np.array(Image.open(p)).astype(np.float64)
i = np.arange(4097) / 4; a = np.minimum(i.astype(int), 1023); f = i - a
t = h[a] * (1 - f)[:, None] + h[a + 1] * f[:, None]
t = t[:, a] * (1 - f) + t[:, a + 1] * f
Image.fromarray(np.round(t).astype(np.uint16)).save(p)
```

   It adds heights between the real ones, so the mountain itself keeps its shape.
2. `OLO_KESTREL_BENCH=vulkan`, `OLO_KESTREL_BENCH_FINE=<that copy>/SliceValley.terrain.json`, then `Kestrel-Tests --gtest_filter=KestrelPisteBenchVisualEvidence.*` from the repo root. It prints cut, fill, cubic metres and the slope left across the piste.
3. The pictures land in `OloEditor/assets/tests/visual/piste_bench/`. The owner chooses the way; nothing further is built before that.

## What to know
- The whole valley at 2.4 m is only for the sample. In the game the finer field would exist only where pistes and stations are (way 2 below); its cost in memory and drawing has not been measured.
- On today's field the levelled strip is made 7 m wider on each side, so that every height a piste cell uses is level. That is why it comes out broad.


# Plan: a piste levels itself sideways (second step, not started)

Decided by the owner on 1 January 2027: building a piste across a steep slope also levels it sideways, for extra money.

## What the player sees
- The piste tool shows one more row: "Levelling: 12,400 of the price". Where the ground is flat enough there is none.
- The preview draws the two edges of the levelled ground and the foot of the banks.
- If a place needs too much digging, the piste can still be built: that stretch stays as it is, and the tool says where. Nothing is refused that can be built today.

## Cut and fill
- Across the piste the ground may keep a slope of up to 10 % (first value). Only what is steeper is turned towards level, about the centre line, so that what is cut on the uphill side fills the downhill side.
- Along the piste nothing changes: the centre line keeps its height. So the grade and the colour stay what they are in the first step.
- At most 3 m of cut and fill at the edge (first value, to follow whatever the lift stations use).

| ground | width | cut at the edge, 10 % left | moved per metre, banks of 45 degrees |
|---|---|---|---|
| 35 % | 12 m | 1.5 m | about 14 m3 |
| 45 % | 12 m | 2.1 m | about 23 m3 |
| 45 % | 20 m | 3.5 m | about 64 m3 |
| 60 % | 12 m | 3.0 m | about 45 m3 |

Worked out on an even slope: depth = width x (slope - 10 %) / 2, volume = width x depth / 2, widened by the banks. These are not measurements in the game.

## The one real difficulty: the height field
The ground of the real mountain has one height every 9.8 m. A piste 12 m wide is hardly more than one cell, so a clean bench cannot be drawn with it: the levelled strip would come out 20 to 30 m wide, with more digging and blunt edges. Two ways:
1. Use the ground as it is, with wide strips. Small work, looks coarse, works badly for narrow pistes and for two legs of a zigzag close together.
2. A finer height field (about 2.5 m) only where pistes and stations are. Looks right and would also help lift stations. Larger work: drawing, collisions, snow, saves.

First step of the work: build one bench each way on 45 % ground and put both pictures before the owner. My proposal is way 2 if the first picture is as coarse as I expect.

## Price
- Same rule as for stations and buildings: `UnitCost` of the grading work for each cubic metre moved, now 4. The volume is measured on the surface at 1 m steps, not at the field's posts.
- Real figures: I found none for ski runs. General earthworks in Austria that stay on the site are quoted at roughly 8 to 18 euros a cubic metre, and more on a slope or in rock (contractors' price pages, seen only in a search summary). Look for a real project report before setting the number.
- Warning: at 4 a cubic metre, a 12 m piste on 45 % ground costs about 90 a metre for levelling, against 2 a metre for the piste itself. A piste of 1 km would cost 90,000. Either the price per metre of piste work is lower than for a station, or the player can switch levelling off. To be asked.

## Edges
- Banks up to 45 degrees, uphill and downhill, ending where they meet the mountain. They carry snow and grass like the ground beside them; the rock look starts by itself where a bank is steep.
- At a junction, a station or a building the strip runs out over 20 m to the height that is there.
- In the bend of a zigzag the strip turns with the piste. Where two legs are too close for their banks, the levelling fades out.

## Undo and demolition
- The moved ground belongs to the piste's record, as with a building. Undo gives the money and the ground back.
- Demolishing returns the ground unless a neighbour stands on it. Then it stays, by the rule from the first step (`Site::Kept`).
- Editing a piste returns the old ground and levels the new line in one step, and charges the difference.

## Neighbours
- Lifts: no tower, station or surface track may lose its ground. The strip fades out beside them. Rope clearance is checked on the new ground.
- Other pistes that cross or join are measured again in the same step, which exists already. If one would change colour, the tool says so before the click.
- Buildings are never moved.
- Trees: the banks clear their ground too, and the price counts it.

## Snow
- Snow depth on the strip stays what it was, and the new ground decides sun and wind from then on.
- The grooming and the snow a piste needs to open are not touched. Real resorts also level pistes so that they need less snow. That could be a later gain for the player.

## What is ready for it
- The grade is read from a list of points along the line (`ReadGrade`), not from the terrain. Levelled ground changes the heights in that list and no rule.
- The price of a piste can take earthworks as a separate part, as buildings and lifts have.
- A record can hold several pieces of moved ground, and saves keep them.

## Order of work
1. One bench each way, with pictures. The owner chooses.
2. Cut, fill, price and preview. Tests on 35, 45 and 60 % ground.
3. Undo, edit, demolition, neighbours, saves.
4. Banks, trees, snow. Pictures in daylight, Vulkan and OpenGL.

## Questions for the owner, when it starts
- Is levelling always on, or a switch in the piste tool?
- May it cost many times the piste itself?

## The owner's decision, 2 January, 09:46
- Finer ground (way 2), only where pistes and stations are, if its cost in frame time and memory is small. Measure that first.
- A switch per piste, with the price shown before building. Not always on.
- The price per cubic metre is set later, with the balancing.
