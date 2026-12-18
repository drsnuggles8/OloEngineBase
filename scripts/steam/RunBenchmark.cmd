@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "ERRORLEVEL="
pushd "%~dp0" || exit /b 1
echo Checking Vulkan capability and running the start and busiest views on OpenGL.
echo The first launch may take several minutes while the shaders compile.
echo Leave the benchmark window at 1920x1080 until the tour ends.
start "" /wait ".\KESTREL.exe" --rhi=opengl --playtest-benchmark
if not "%ERRORLEVEL%"=="0" goto failed
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $match=Select-String -LiteralPath 'OloEngine.log' -Pattern '\[Playtest\] Wrote .+[\\/](benchmark-[a-f0-9]{16}\.json)' | Select-Object -Last 1; if (!$match) {exit 1}; $file=Join-Path $env:LOCALAPPDATA ('KESTREL\PlaytestReports\'+$match.Matches[0].Groups[1].Value); $report=Get-Content -Raw -LiteralPath $file | ConvertFrom-Json; if ($report.schemaVersion -ne 3 -or $report.startView.benchmarkScene -ne 'KestrelStart' -or $report.startView.frameCount -ne 300 -or $report.busiestView.benchmarkScene -ne 'KestrelStress' -or !$report.capability -or $report.busiestView.frameCount -ne 300 -or $report.resolution.width -ne 1920 -or $report.resolution.height -ne 1080) {exit 1}; Write-Host 'Report saved to' $file"
if not "%ERRORLEVEL%"=="0" goto failed
popd
exit /b 0
:failed
echo Benchmark did not finish. Check OloEngine.log in this folder and available disk space.
popd
exit /b 1
