#!/usr/bin/env bash
# Delete the scratch folders that killed test runs left in the temp directory.
#
# A test process owns <temp>/OloEngineTests-<pid>_<rand> (OloEngine/tests/TestTempDir.cpp)
# and removes it when it exits normally. A cancelled job, a timeout or a crash kills
# it first, and one full run can leave 20 GB. systemd-tmpfiles only clears /tmp after
# 10 days: on 2026-12-26 three such folders held 43 GB of the box's 70 GB root disk.
#
# Installed beside job-started.sh and job-completed.sh by scripts/setup-olo-ci-host.sh;
# both run it. A folder is kept while a process with its pid exists, because the
# runners share one account and one /tmp, so the other runner's tests may be using it.
# A recycled pid therefore keeps a dead folder until a later sweep.
#
# Never fails its caller: a job hook that exits non-zero fails the job.

temp="${TMPDIR:-/tmp}"
removed=0
kept=0
failed=0

# Without /proc every process would look dead, and live folders would be deleted.
if [ ! -d "/proc/$$" ]; then
  echo "olo-ci sweep: /proc is not available; nothing swept"
  exit 0
fi

# Only this account's real directories: /tmp is shared with other users.
while IFS= read -r -d '' dir; do
  name=${dir##*/}
  [[ "$name" =~ ^OloEngineTests-([0-9]+)_[0-9a-f]+$ ]] || continue
  if [ -d "/proc/${BASH_REMATCH[1]}" ]; then
    kept=$((kept + 1))
  elif rm -rf -- "$dir"; then
    removed=$((removed + 1))
  else
    failed=$((failed + 1))
  fi
done < <(find "$temp/" -mindepth 1 -maxdepth 1 -type d -user "$(id -u)" -name 'OloEngineTests-*' -print0)

echo "olo-ci sweep: ${temp}: removed ${removed} leftover test folder(s), kept ${kept} in use, ${failed} could not be removed; $(df -h --output=avail "$temp" | tail -n 1 | tr -d ' ') free"
if [ "$failed" -gt 0 ]; then
  echo "::warning title=Test leftovers not removed::${failed} folder(s) under ${temp} could not be deleted; see the log above."
fi
exit 0
