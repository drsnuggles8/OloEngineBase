"""kestrel_publish: a transaction a killed publisher left behind is rolled back, not fatal.

Run: python -m unittest discover -s OloEditor/KestrelProject/Tools/ArtPipeline -p test_kestrel_publish.py
"""

from __future__ import annotations

import json
import os
import tempfile
import unittest
from pathlib import Path

import kestrel_publish


class InterruptedPublish(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(tempfile.mkdtemp())
        self.destination = self.root / "Hut"
        self.destination.mkdir()
        self.staged = self.root / "staged"
        self.staged.mkdir()

    def leave_transaction(self, owner_pid: int) -> None:
        """The state a hard kill leaves after replacing a.txt (changed) and new.txt (added)."""
        (self.destination / "a.txt").write_text("new a", encoding="utf-8")
        (self.destination / "new.txt").write_text("new file", encoding="utf-8")
        (self.destination / "b.txt").write_text("old b", encoding="utf-8")
        recovery = self.destination / ".kestrel-publish"
        recovery.mkdir()
        (recovery / "owner.pid").write_text(str(owner_pid), encoding="utf-8")
        (recovery / "a.txt.previous").write_text("old a", encoding="utf-8")
        (recovery / "b.txt.previous").write_text("old b", encoding="utf-8")
        (recovery / "b.txt.pending").write_text("new b", encoding="utf-8")  # not yet replaced
        (recovery / "transaction.plan").write_text(json.dumps(["a.txt", "b.txt", "new.txt"]), encoding="utf-8")

    def test_a_killed_publisher_is_rolled_back_and_the_next_publish_runs(self) -> None:
        self.leave_transaction(owner_pid=2**22 + 12345)  # no such process
        (self.staged / "c.txt").write_text("c", encoding="utf-8")
        changed = kestrel_publish.publish(self.staged, self.destination)
        self.assertEqual(changed, ["c.txt"])
        self.assertEqual((self.destination / "a.txt").read_text(encoding="utf-8"), "old a")
        self.assertEqual((self.destination / "b.txt").read_text(encoding="utf-8"), "old b")
        self.assertFalse((self.destination / "new.txt").exists())
        self.assertFalse((self.destination / ".kestrel-publish").exists())

    def test_a_running_publishers_transaction_is_left_alone(self) -> None:
        self.leave_transaction(owner_pid=os.getppid())  # alive: the process that started this test
        with self.assertRaisesRegex(RuntimeError, "still running"):
            kestrel_publish.recover(self.destination)
        self.assertEqual((self.destination / "a.txt").read_text(encoding="utf-8"), "new a")

    def test_a_transaction_without_a_plan_changed_nothing(self) -> None:
        recovery = self.destination / ".kestrel-publish"
        recovery.mkdir()
        (recovery / "x.txt.pending").write_text("x", encoding="utf-8")
        self.assertEqual(kestrel_publish.recover(self.destination), [])
        self.assertFalse(recovery.exists())
        self.assertFalse((self.destination / "x.txt").exists())


if __name__ == "__main__":
    unittest.main()
