# A quiet process is not a hung one (#2028, #1871)

Before you report a hang, prove that the process makes no progress. Two "Vulkan stalls" were filed on
silence alone. One was a slow run behind a full output buffer; for the other, no Vulkan fault was ever
shown.

1. **Look for progress before you attach a debugger.** Progress is a frame index, a finished row or a
   work counter that moves between two looks. CPU time measured twice, seconds apart, is weaker: standing
   still means blocked or waiting, growing means only busy, which a hung loop is too. One stack only says
   what the process was doing at that moment, and it is the last thing you get: `lldb --batch -p <pid>`
   ended the process on Windows both times it was used for #2028, with `process detach` as its last
   command too.
2. **Check that the stack fits the last line in the log.** If it does not, doubt the log first. The
   last line shows where the buffer was last written, not where the process is.
3. **A redirected stdout is block-buffered.** The C runtime holds it back until 4096 bytes are there.
   `OloEngine-Tests` turns that off in `main`; any other tool needs an explicit flush after each
   progress line. The signs are a log that grows in blocks of 4096 bytes and a line cut in the middle
   by a line from another writer.
4. **An editor that answers MCP reads but renders no frames is probably minimized.** Look at
   `iconified` in the `liveness` block of `olo_perf_snapshot`, or for `Application: window minimised`
   in the log.
5. **Compare the silence with the timeouts and the known run times.** A silence that is a whole number
   of a tool's own deadlines is that tool waiting.

## What happened

**#2028.** The KESTREL art cost tool printed its 19th row, then nothing for 13 minutes. One stack
showed the main thread recording a virtual-geometry shadow cascade, although the last printed arm had
no virtual meshes. That was filed as a driver stall over stale virtual-geometry work. A row and its
pass line are about 218 bytes, so 19 rows fill one 4096-byte buffer. The process had moved on to the
`Virtual200` arms, about 530 s each, where that cascade is the expected work. The next rows would have
appeared after about 38. The watchdog added afterwards printed a flushed line per pose, so no later
run could "stall". Rerun with the old buffering, `AutoLod200,Virtual200` was silent for 390 s after the
same last log line, used CPU time throughout and then finished with all 12 rows. With the buffer off,
the longest silence was 62 s, one pose. The transition the issue blamed, `Virtual50` then `AutoLod200`,
ran four more times with no silence over 21 s, and was clean in the report's own two retries.
`VirtualGeometryTeardown.DestroyedVirtualMeshesLeaveNoShadowWork` checks the state itself: one frame
after the virtual entities are destroyed the registry holds no submission and no frame instance, and
`VirtualGeometryShadow::PrepareViews`, the only gate to the cascade in that stack, refuses.

**#1871 (explained, not proven).** `olo_benchmark_capture` was silent for 844 s and 607 s. Its frame
wait has a 120 s deadline, and it waited once in the current camera and twice in each remaining one:
120 + 3 x 240 = 840 s and 120 + 2 x 240 = 600 s. The waits timed out while marshalled reads still
answered, which is what a minimized window does. One log also shows the window resized to the size it
already had, and GLFW reports that only after a 0 x 0 size in between. Nobody recorded the window state
or a thread dump during a stall, so the other reported attempts could have another cause. A wait that
times out now logs the frame index, the time since the last frame and whether the window is minimized.
`McpBenchmarkCaptureParkedTest` parks a headless host like a minimized editor: 480 s and a result
written before the fix, about 4 s and an error after it.
