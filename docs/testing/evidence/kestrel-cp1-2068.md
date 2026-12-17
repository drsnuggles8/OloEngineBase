# First Descent construction checks (#2068)

Use a joined tow and return piste to check the Runs overlay. An empty valley exercises the legend alone.

## Reproduction

The 2026-12-17 runs used Windows, an RTX 4090, Release with KestrelProject and C#,
and a 1920×1080 client or Play viewport. Compare `fa10479733` with `d0305ed306`. The final Play run used
the `f4a294008e` editor with the rebuilt C# from `d0305ed306`. Only scripts changed between those commits.
The baseline executable inherited its configured `-dirty` build label. Its sources
were checked out clean at the baseline commit for the build and cook.

1. Open KestrelStart in Play, or run the extracted CP1 package. Start the First Descent
   lab with F6 in the empty valley. Check the paused clock at 08:25 and test staffing.
2. Start a piste with T. Click (1090,309), (1100,438), (1100,500), (1105,580),
   (1100,670) and (1100,670) again. Check point six, then cancel.
3. At the initial camera, press L and click (903,864) then (913,249). Leave the tool.
   Use T and click (913,249), (1005,241), (1015,871), (903,864) and Enter.
   Check the blue assessment and both station joins. The bends point slightly away
   from the tow. A nearly perpendicular bend can fail the station clearance check.
4. On the fixed build, click the lower station and choose Test. Check the countdown while paused.
   Run the clock past 60 simulated seconds, pause again and check the pass notice.
   Open return piste #2 from the lift, open the lift and dismiss the panel.
5. Toggle Runs without moving the camera. Repeat closer after two wheel steps.
   Check the actual return strip against the legend. Inspect the panel and hover
   name separately so they do not obscure the measurement.

For Play, set the path with `olo_renderer_settings_set` and check its response,
the backend line and live screenshot frame IDs. For the runtime, verify the ZIP
with `scripts/steam/Test-KestrelPlaytest.ps1 -FirstDescent` on each API first.
To drive repeatable input behind other windows, set the extracted test copy's
`StartScene` to `Scenes/KestrelStart.olo`. For Forward+ and Deferred add
`RenderingPath: ForwardPlus` or `RenderingPath: Deferred` to that copy of KestrelStart.
Check the loaded pack, C# startup, RHI and scene path in the log. Keep the ZIP intact.

## Measurements

Count pixels in x = 140–1239 and y = 270–851 where any RGB channel changes by
more than 10 of 255. Each pair is the number changed by enabling Runs and the number
changed between two consecutive captures with Runs off. Compare each pose with its
own control. Camera drift moved the baseline Vulkan Play close view left.
Coverage includes the outline, so it cannot establish that the rating colour is legible.

For the colour check, use the start view. In x = 930–1129, keep columns with
at least 180 changed pixels in y = 360–719. Use the middle of the longest
continuous group (round down). Sample ten columns there, from five pixels to
the left through four to the right, over the same rows. The last column gives
the median blue channel minus red in the Runs-on image. This tracks the colour
inside the strip even when its centre shifts a few pixels.

| Host | API | Path | Start before | Start after | Closer before | Closer after | Blue minus red |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| Play | OpenGL | Forward | 31,809 / 7 | 21,809 / 966 | 48,973 / 4 | 33,387 / 5 | 5 → 82 |
| Play | OpenGL | Forward+ | 33,060 / 5 | 23,239 / 1,481 | 49,050 / 10 | 33,405 / 17 | 5 → 82 |
| Play | OpenGL | Deferred | 31,689 / 3 | 23,160 / 1,430 | 49,237 / 8 | 33,397 / 0 | 5 → 81 |
| Play | Vulkan | Forward | 32,422 / 31 | 20,951 / 18 | 42,436 / 7 | 33,154 / 14 | 6 → 82 |
| Play | Vulkan | Forward+ | 33,778 / 33 | 20,918 / 17 | 42,460 / 30 | 33,165 / 728 | 6 → 82 |
| Play | Vulkan | Deferred | 33,562 / 20 | 20,904 / 8 | 42,385 / 0 | 33,155 / 0 | 6 → 82 |
| ZIP | OpenGL | Forward | 31,801 / 38 | 23,291 / 6 | 49,695 / 0 | 33,402 / 2 | 5 → 82 |
| ZIP | OpenGL | Forward+ | 31,341 / 37 | 21,110 / 1,513 | 50,286 / 0 | 33,299 / 2 | 6 → 82 |
| ZIP | OpenGL | Deferred | 34,548 / 1,091 | 22,873 / 14 | 53,010 / 4 | 33,285 / 1 | 6 → 82 |
| ZIP | Vulkan | Forward | 30,020 / 1,422 | 21,819 / 14 | 46,995 / 4 | 33,573 / 5 | 7 → 83 |
| ZIP | Vulkan | Forward+ | 30,422 / 1,469 | 23,129 / 1,443 | 47,427 / 3 | 33,390 / 1 | 7 → 82 |
| ZIP | Vulkan | Deferred | 32,246 / 1,466 | 21,912 / 9 | 48,554 / 3 | 33,756 / 5 | 6 → 83 |

## What the frames showed

The blue return had a dark interior and a faint blue edge on the baseline. In the
fixed build the interior was blue across all twelve cells. Fewer pixels changed
because the broad outline was gone. The closer view still showed steps along the
edge. The median channel difference measures colour only.

In Forward Play on both APIs, clicking Test deducted 10 and showed 60 simulated
seconds remaining. The completion notice appeared after the test. The lift panel
opened the connected return without a second test. Closing the piste allowed an
edit from four points to five. The edit cost 780 and Demolish cost 25. Escape
dismissed Build before opening Pause, and Resume returned to the HUD. The
packaged runs also exited through Quit. These are technical checks. The owner's
unaided replay is still due.

In both Deferred Play sessions, the return stayed visible with 4× MSAA, spatial
Quality (1280×720 into 1920×1080), and native 1600×900, tested separately.
The logs for the measured runs had zero errors and zero VUIDs. Vulkan warned
that a mid-frame readback could use the previous frame. Repeated controls and
live frame IDs are important here.

## Capture references

These names are relative to the local `build-cached/` directory. Generated PNGs,
logs and the ZIP stay out of Git.

- Play uses `editor-2068/{before,final}/{opengl,vulkan}/` with `forward.log`,
  `<path>-calls.jsonl` and `<path>-<pose>-<state>.png`. Paths are `forward`,
  `forwardplus` and `deferred`. Poses are `start` and `close`. States are
  `off`, `noise` (repeat off) and `on`.
- Runtime uses `runs/{before,final}-<api>-<path>-<run>/` with `run.log` and
  `<pose>-<state>.png`. Path names are `Forward`, `ForwardPlus` and `Deferred`.
  Use run `d` before and `matrix` after, except for Vulkan Deferred after.
  There the first clock kept running and the close frame lost the overlay.
  Use `retry` for the overlay and `edit` for the separate edit and demolition.
- In the final Play folders compare `forward-testing.png`, `forward-passed.png`,
  `forward-hover.png`, `forward-point6.png` and `forward-removed.png`.
  The earlier `editor-2068/after/opengl/forward-testing.png` reported a stopped test while the
  timer was live. Checking the native timer before announcing the result fixed it.
- Repeating a screen coordinate sometimes produced a slope refusal instead of
  coincident terrain points. To force an exact duplicate, build the lift and
  trace the return via (1005,241), (1011,550) and (1015,871), then click the
  bottom station twice. The HUD marked point six and offered Shift-click or
  Delete. See `point6.png` in runtime run `station`, or `matrix` for OpenGL
  Forward and `retry` for Vulkan Deferred.
