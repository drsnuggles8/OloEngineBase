"""Tests for fleet_inbox_hook.py, the orchestrator-to-worker inbox hook."""

import json
import tempfile
import unittest
from pathlib import Path

import fleet_inbox_hook as hook


class InboxHookTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.inbox = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _post(self, text, name="OloEngine-some-task-1"):
        (self.inbox / f"{name}.md").write_text(text, encoding="utf-8")

    def test_codex_payload_gets_additional_context_and_the_file_is_consumed(self):
        self._post("rebase on master")
        out = hook.deliver({"cwd": r"C:\repos\OloEngine-some-task-1", "hook_event_name": "PostToolUse"}, self.inbox)
        ctx = json.loads(out)["hookSpecificOutput"]
        self.assertEqual(ctx["hookEventName"], "PostToolUse")
        self.assertTrue(ctx["additionalContext"].endswith("rebase on master"))
        self.assertFalse((self.inbox / "OloEngine-some-task-1.md").exists())
        self.assertIsNone(hook.deliver({"cwd": r"C:\repos\OloEngine-some-task-1"}, self.inbox))

    def test_agy_payload_gets_inject_steps(self):
        self._post("stop after this step")
        out = json.loads(hook.deliver({"cwd": r"C:\repos\OloEngine-some-task-1", "conversationId": "c1"}, self.inbox))
        self.assertIn("stop after this step", out["injectSteps"][0]["systemMessage"]["systemMessage"])

    def test_two_deliveries_in_one_second_both_arrive(self):
        # Seconds-resolution names collided here and crashed the hook (2026-12-20).
        for text in ("first", "second"):
            self._post(text)
            self.assertIn(text, hook.deliver({"cwd": r"C:\repos\OloEngine-some-task-1"}, self.inbox))
        self.assertEqual(len(list(self.inbox.glob("*.delivered-*.md"))), 2)

    def test_other_worktree_and_empty_file_deliver_nothing(self):
        self._post("for someone else", name="OloEngine-other-2")
        self._post("")
        self.assertIsNone(hook.deliver({"cwd": r"C:\repos\OloEngine-some-task-1"}, self.inbox))
        self.assertTrue((self.inbox / "OloEngine-other-2.md").exists())


if __name__ == "__main__":
    unittest.main()
