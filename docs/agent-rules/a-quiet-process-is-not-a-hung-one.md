# A quiet process is not a hung one (#2028, #1871)

Before you report a hang, prove that the process makes no progress. Two "Vulkan stalls" were filed on
silence alone, and neither had anything to do with Vulkan.

1. **Sample the main thread at least twice, seconds apart, and read the CPU time between the samples.**
   One stack only says what the process was doing at that moment. Different frames, or CPU time that
   grows, mean it works. End an `lldb --batch -p <pid>` command list with `-o "process detach"`: the
   process in #2028 was gone after its first sample, so there never was a second one.
2. **Check that the stack fits the last line in the log.** If it does not, doubt the log first. The
   last line shows where the buffer was last written, not where the process is.
3. **A redirected stdout is block-buffered.** The C runtime holds it back until 4096 bytes are there.
   `OloEngine-Tests` turns that off in `main`; any other tool needs an explicit flush after each
   progress line. The signs are a log that grows in blocks of 4096 bytes and a line cut in the middle
   by a line from another writer.
4. **An editor that answers MCP reads but renders no frames is minimized, not hung.** Look at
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
run could "stall".

**#1871.** `olo_benchmark_capture` was silent for 844 s and 607 s. Its frame wait has a 120 s deadline,
and it waited once in the current camera and twice in each remaining one: 120 + 3 x 240 = 840 s and
120 + 2 x 240 = 600 s. No frame came, while marshalled reads still answered, which is what a minimized
window does. One log also shows the window resized to the size it already had, and GLFW reports that
only after a 0 x 0 size in between. The capture now stops after 2 s and says so.
