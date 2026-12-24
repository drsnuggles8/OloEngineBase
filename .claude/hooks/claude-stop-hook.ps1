# Runs the end-of-turn check of a Claude Code turn.
# Wired up via .claude/settings.json (Stop hook).
#
# The check is `pre-commit run --all-files` (not --files <changed>), so formatting drift in
# untouched files is caught too. claude-stop-check.py skips what cannot have changed since the
# last run that passed; without Python 3.11 everything runs.

$ErrorActionPreference = 'Continue'

$repoRoot = git rev-parse --show-toplevel 2>$null
if (-not $repoRoot) {
    Write-Host "[claude-stop-hook] not in a git repo, skipping"
    exit 0
}

Set-Location $repoRoot

# Always exit 0: pre-commit exits non-zero when it auto-fixes files. That is expected, and its own
# output already says what it fixed; a non-zero Stop hook would show as an error in the Claude UI.
# The probe passes over an old Python and the Microsoft Store's stand-in for one.
foreach ($python in Get-Command python, python3 -CommandType Application -ErrorAction SilentlyContinue) {
    & $python.Source -c 'import sys; sys.exit(sys.version_info < (3, 11))' 2>&1 | Out-Null
    if ($LASTEXITCODE -eq 0) {
        & $python.Source (Join-Path $PSScriptRoot 'claude-stop-check.py') | Out-Host
        exit 0
    }
}

if (-not (Get-Command pre-commit -ErrorAction SilentlyContinue)) {
    Write-Host "[claude-stop-hook] pre-commit not found on PATH, skipping (install it with: pip install pre-commit)"
    exit 0
}

Write-Host "[claude-stop-hook] no Python 3.11 on PATH: running pre-commit on all files..."
pre-commit run --all-files | Out-Host
Write-Host "[claude-stop-hook] done"
exit 0
