# Windows PowerShell 5.1. Run in a writable, extracted package.
param(
    [ValidateSet(1080,1440)] [int] $Height = 1080,
    [ValidateSet('opengl','vulkan')] [string] $Backend = 'opengl',
    [ValidateSet('show','on','off')] [string] $Mode = 'show'
)
$ErrorActionPreference = 'Stop'
$originalHeight = $env:UI_DATA_HEIGHT
$originalMeasurement = $env:UI_DATA_MEASURE
$originalLog = $env:OLO_LOG_FILE
Set-Location -LiteralPath $PSScriptRoot
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$results = Join-Path $PSScriptRoot "Results\$stamp-$Height-$Backend-$Mode"
New-Item -ItemType Directory -Path $results | Out-Null
$env:UI_DATA_HEIGHT = "$Height"
$env:UI_DATA_MEASURE = $Mode
$env:OLO_LOG_FILE = Join-Path $results 'runtime.log'
$csv = "ui-$Mode.csv"
if ($Mode -ne 'show' -and (Test-Path -LiteralPath $csv)) {
    Move-Item -LiteralPath $csv -Destination (Join-Path $results 'previous.csv')
}
try {
    $player = Start-Process -FilePath (Join-Path $PSScriptRoot 'UIData.exe') -ArgumentList "--rhi=$Backend" -WorkingDirectory $PSScriptRoot -PassThru
    $player.WaitForExit()
    if ($player.ExitCode -ne 0) { throw "Player exited with $($player.ExitCode). Check $results" }
} finally {
    $env:UI_DATA_HEIGHT = $originalHeight
    $env:UI_DATA_MEASURE = $originalMeasurement
    $env:OLO_LOG_FILE = $originalLog
}
if ($Mode -eq 'show') { return }
$file = Join-Path $results 'samples.csv'
Move-Item -LiteralPath $csv -Destination $file
$width = if ($Height -eq 1080) { 1920 } else { 2560 }
$frames = @(Import-Csv $file | Where-Object { [int]$_.height -eq $Height -and [int]$_.width -eq $width } | Select-Object -Skip 300)
if ($frames.Count -lt 600) { throw 'Fewer than 600 frames after warm-up at the requested size. See samples.csv.' }
$gpu = @{}
foreach ($frame in $frames) {
    if ($frame.composite_ms -ne '') { $gpu[$frame.gpu_frame] = [double]$frame.composite_ms }
}
function Get-Distribution($Values) {
    $sorted = @($Values | Sort-Object)
    if (!$sorted.Count) { return 'no valid samples' }
    $p50 = $sorted[[math]::Ceiling(0.5*$sorted.Count)-1]
    $p95 = $sorted[[math]::Ceiling(0.95*$sorted.Count)-1]
    return "n=$($sorted.Count)  p50=$p50 ms  p95=$p95 ms"
}
$summary = foreach ($group in 'all','refresh') {
    $rows = @($frames | Where-Object { $group -eq 'all' -or [int]$_.refreshed -gt 0 })
    $cpuTimes = @($rows | ForEach-Object { [double]$_.update_ms + [double]$_.draw_ms })
    $gpuTimes = @($rows | Where-Object { $gpu.ContainsKey($_.frame) } | ForEach-Object { $gpu[$_.frame] })
    "$group CPU $(Get-Distribution $cpuTimes)"
    "$group GPU composite $(Get-Distribution $gpuTimes)"
}
$summary | Tee-Object -FilePath (Join-Path $results 'summary.txt')
if (!$gpu.Count) { throw 'No valid GPU timestamps. Do not treat this run as GPU evidence.' }
Write-Output $results
