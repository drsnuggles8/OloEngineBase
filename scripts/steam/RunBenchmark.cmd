@echo off
setlocal
pushd "%~dp0" || exit /b 1
echo Checking Vulkan capability and running one Slice Valley tour on OpenGL.
echo The first launch may take several minutes while the shaders compile.
echo Leave the benchmark window at 1920x1080 until the tour ends.
start "" /wait ".\KESTREL.exe" --rhi=opengl --playtest-benchmark
if errorlevel 1 goto failed
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $match=Select-String -LiteralPath 'OloEngine.log' -Pattern '\[Playtest\] Wrote (benchmark-[a-f0-9]{16}\.json)' | Select-Object -Last 1; if (!$match) {exit 1}; $file=Join-Path $env:LOCALAPPDATA ('KESTREL\PlaytestReports\'+$match.Matches[0].Groups[1].Value); $report=Get-Content -Raw -LiteralPath $file | ConvertFrom-Json; if ($report.benchmarkScene -ne 'KestrelStress' -or !$report.capability -or $report.frameCount -ne 300 -or $report.resolution.width -ne 1920 -or $report.resolution.height -ne 1080) {exit 1}; Write-Host 'Report saved to' $file"
if errorlevel 1 goto failed
popd
exit /b 0
:failed
echo Benchmark did not finish. Check OloEngine.log in this folder and available disk space.
popd
exit /b 1
