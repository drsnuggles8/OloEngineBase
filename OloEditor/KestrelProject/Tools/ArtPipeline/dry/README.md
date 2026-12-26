# A look at a part without Blender

`dry_run.py` runs a generator with stand-ins for Blender's modules and draws the part in seconds. It needs numpy and Pillow, no Blender, no graphics card and about
300 MB. Use it while a script is being written, and wherever Blender has to wait; the first real run then has few surprises.

```powershell
python dry_run.py <build_script.py> "<call that returns a Builder>" out.png "ex,ey,ez,tx,ty,tz,fov" ["..." more views]
```

Magenta is a face seen from behind: a hole in the game. What the drawing cannot show, and an example, is at the top of the script. The pipeline:
[kestrel-art-pipeline.md](../../../../../docs/guides/kestrel-art-pipeline.md).
