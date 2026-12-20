"""Deliver an orchestrator message to a running Codex or Antigravity (agy) worker.

The orchestrator writes %LOCALAPPDATA%/codex-runs/inbox/<worktree folder name>.md. This hook runs
after the worker's next tool call (Codex: PostToolUse in ~/.codex/hooks.json; agy: PreInvocation
through the olo-inbox plugin), prints the message as context and renames the file
`<name>.delivered-<ns>.md`, so it is delivered once.

Installed by install-fleet-inbox.ps1 as %LOCALAPPDATA%/codex-runs/inbox_hook.py: the hook command
names that path, and Codex trust is keyed on the exact command, so the path never changes.

Codex sends snake_case payloads and reads hookSpecificOutput.additionalContext. agy sends camelCase
(conversationId) and only its PreInvocation event can inject context (injectSteps).
"""

from __future__ import annotations

import json
import os
import sys
import time
from pathlib import Path, PureWindowsPath

HEADER = "MESSAGE FROM THE ORCHESTRATOR SESSION (the fleet coordinator, acting for the owner):\n"


def inbox_dir() -> Path:
    return Path(os.environ["LOCALAPPDATA"]) / "codex-runs" / "inbox"


def deliver(event: dict, inbox: Path) -> str | None:
    """Return the hook's stdout for `event`, or None when there is nothing to deliver."""
    cwd = event.get("cwd") or os.getcwd()
    # PureWindowsPath splits on both \ and /, so a Windows cwd also resolves when this runs on
    # Linux (CI), where Path would keep the whole backslashed string as the name.
    box = inbox / (PureWindowsPath(cwd).name + ".md")
    if not box.is_file() or box.stat().st_size == 0:
        return None
    msg = HEADER + box.read_text(encoding="utf-8")
    # Nanoseconds, not seconds: two messages delivered within one second collided on the rename
    # and crashed the hook (found 2026-12-20). Retry on the vanishingly rare clash that remains.
    for attempt in range(5):
        try:
            box.rename(box.with_suffix(f".delivered-{time.time_ns()}-{attempt}.md"))
            break
        except FileExistsError:
            continue
    if "conversationId" in event:  # Antigravity CLI: PreInvocation hook, strict protojson output
        return json.dumps({"injectSteps": [{"systemMessage": {"systemMessage": msg}}]})
    return json.dumps(
        {"hookSpecificOutput": {"hookEventName": event.get("hook_event_name", "PostToolUse"), "additionalContext": msg}}
    )


def main() -> int:
    try:
        event = json.load(sys.stdin)
    except Exception:
        event = {}
    out = deliver(event if isinstance(event, dict) else {}, inbox_dir())
    if out is not None:
        print(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
