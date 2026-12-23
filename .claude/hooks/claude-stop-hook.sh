#!/usr/bin/env sh
# POSIX companion to claude-stop-hook.ps1: runs the end-of-turn check on Linux/macOS (and Windows
# via Git Bash). Wired up via .claude/settings.json (Stop hook), which prefers pwsh + the .ps1 when
# pwsh is available and falls back to this script otherwise.
#
# The check is `pre-commit run --all-files` (not --files <changed>), so formatting drift in
# untouched files is caught too. claude-stop-check.py skips what cannot have changed since the last
# run that passed; without Python 3.11 everything runs.
#
# Always exit 0: pre-commit exits non-zero when it auto-fixes files. That is expected, and its own
# output already says what it fixed; a non-zero Stop hook would show as an error in the Claude UI.

here=$(cd "$(dirname "$0")" && pwd)
repo_root=$(git rev-parse --show-toplevel 2>/dev/null)
if [ -z "$repo_root" ]; then
    echo "[claude-stop-hook] not in a git repo, skipping"
    exit 0
fi

cd "$repo_root" || exit 0

# The probe passes over an old Python and the Microsoft Store's stand-in for one.
for python in python python3; do
    if "$python" -c 'import sys; sys.exit(sys.version_info < (3, 11))' >/dev/null 2>&1; then
        "$python" "$here/claude-stop-check.py"
        exit 0
    fi
done

if ! command -v pre-commit >/dev/null 2>&1; then
    echo "[claude-stop-hook] pre-commit not installed, skipping"
    exit 0
fi

echo "[claude-stop-hook] no Python 3.11 on PATH: running pre-commit on all files..."
pre-commit run --all-files
echo "[claude-stop-hook] done"
exit 0
