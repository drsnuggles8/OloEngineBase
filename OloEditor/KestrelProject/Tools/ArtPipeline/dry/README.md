# A look at a part without Blender

`dry_run.py` runs a generator with stand-ins for Blender's modules and draws the part in seconds. It needs numpy and Pillow, no Blender, no graphics card and about
300 MB. Use it while a script is being written, and wherever Blender has to wait; the first real run then has few surprises.

```powershell
python dry_run.py <build_script.py> "<call that returns a Builder>" out.png "ex,ey,ez,tx,ty,tz,fov" ["..." more views]
```

`touching.py` turns a moving part through all its positions and reports where it goes through something: a hood, a bar, a door. Use it for everything that moves; pictures do not show it.

`clay.py` draws a car body straight from its field, with windows, gaps and wheels painted on, in 20 seconds: for proportions, before anything is cut. `dry_run.py` can
also build a whole car (2 minutes): `triangulation.py` stands in for Blender's. Both need scipy.

Magenta is a face seen from behind: a hole in the game. What the drawing cannot show, and an example, is at the top of the script. The pipeline:
[kestrel-art-pipeline.md](../../../../../docs/guides/kestrel-art-pipeline.md).
