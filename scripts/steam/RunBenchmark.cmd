@echo off
rem Double-click to run the benchmark. The window waits for a key at the end, so the report path
rem or the failure can be read. /nopause ends at once, for scripts.
setlocal EnableExtensions DisableDelayedExpansion
set "ERRORLEVEL="
set "KESTREL_PAUSE=1"
if /i "%~1"=="/nopause" set "KESTREL_PAUSE="
pushd "%~dp0" || goto nofolder
echo Checking Vulkan capability and running the start and busiest views on OpenGL.
echo The first launch may take several minutes while the shaders compile.
echo Leave the benchmark window at 1920x1080 until the tour ends.
start "" /wait ".\KESTREL.exe" --rhi=opengl --playtest-benchmark
if not "%ERRORLEVEL%"=="0" goto failed
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $match=Select-String -LiteralPath 'OloEngine.log' -Pattern '\[Playtest\] Wrote .+[\\/](benchmark-[a-f0-9]{16}\.json)' | Select-Object -Last 1; if (!$match) {exit 1}; $name=$match.Matches[0].Groups[1].Value; $file=Join-Path $env:LOCALAPPDATA ('KESTREL\PlaytestReports\'+$name); $report=Get-Content -Raw -LiteralPath $file | ConvertFrom-Json; if ($report.schemaVersion -ne 4 -or $report.startView.benchmarkScene -ne 'KestrelStart' -or $report.startView.frameCount -ne 300 -or $report.busiestView.benchmarkScene -ne 'KestrelStress' -or !$report.capability -or $report.busiestView.frameCount -ne 300 -or $report.resolution.width -ne 1920 -or $report.resolution.height -ne 1080) {exit 1}; Write-Host 'Report saved to' $file; try { Copy-Item -LiteralPath $file -Destination '.' -Force; Write-Host 'and copied next to RunBenchmark.cmd as' $name } catch { Write-Host 'It could not be copied next to RunBenchmark.cmd:' $_.Exception.Message }"
if not "%ERRORLEVEL%"=="0" goto failed
popd
if defined KESTREL_PAUSE pause
exit /b 0
:nofolder
echo The folder of RunBenchmark.cmd could not be opened.
goto end
:failed
echo Benchmark did not finish. Check OloEngine.log in this folder and available disk space.
popd
:end
if defined KESTREL_PAUSE pause
exit /b 1
