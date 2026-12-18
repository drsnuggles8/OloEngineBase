UIData | Windows offline check

Extract the whole ZIP to a writable directory. Open Windows PowerShell in
the directory containing UIData.exe. No installation or network is needed.

.\UIData.exe --verify-package
powershell -NoProfile -File .\Run.ps1 -Height 1080
powershell -NoProfile -File .\Run.ps1 -Height 1440

Check three changing clocks, three 200-route tables, line and bar histories
and route lists. Scroll over the table body. Click a heading twice to reverse
the sort. Click a route, hover the bottom row and check the tooltip stays in
the window. Close the window normally to finish. Use -Backend vulkan for
Vulkan. OpenGL is the default.

For each height run both arms on an otherwise idle PC. Keep the window in
front for at least 60 seconds, with the pointer over a route. Do not resize.
The off arm shows only the scene background. Close normally after each arm.

powershell -NoProfile -File .\Run.ps1 -Height 1080 -Mode off
powershell -NoProfile -File .\Run.ps1 -Height 1080 -Mode on
powershell -NoProfile -File .\Run.ps1 -Height 1440 -Mode off
powershell -NoProfile -File .\Run.ps1 -Height 1440 -Mode on

Keep the Results folder, the CPU and GPU model, driver and Windows version.
Each subfolder contains the runtime log. Timed runs also contain samples.csv
and summary.txt with the first 300 frames at the requested size discarded.
CPU combines layout, bindings, input, navigation and draw submission. GPU is
the whole UICompositePass including the scene blit. Compare to the separate
off control. Missing GPU samples are omitted, never replaced with zeros.
The CPU and GPU columns have separate frame IDs. Only matching IDs identify
the GPU time for a CPU refresh. The off control has no refresh frames.
A missing resolution or timestamp means that part of the test is inconclusive.
