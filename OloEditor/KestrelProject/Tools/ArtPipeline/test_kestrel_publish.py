"""kestrel_publish: a transaction a killed publisher left behind is rolled back, not fatal.

Run: python -m unittest discover -s OloEditor/KestrelProject/Tools/ArtPipeline -p test_kestrel_publish.py
"""

from __future__ import annotations

import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path

import kestrel_publish

DEAD_PID = 2**22 + 12345  # above every PID the test machines hand out


class InterruptedPublish(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.destination = self.root / "Hut"
        self.destination.mkdir()
        self.staged = self.root / "staged"
        self.staged.mkdir()

    def owner(self, pid: int, started: str | None) -> str:
        return json.dumps({"pid": pid, "started": started})

    def leave_transaction(self, owner: str, name: str = ".kestrel-publish") -> Path:
        """The state a hard kill leaves after replacing a.txt (changed) and new.txt (added)."""
        (self.destination / "a.txt").write_text("new a", encoding="utf-8")
        (self.destination / "new.txt").write_text("new file", encoding="utf-8")
        (self.destination / "b.txt").write_text("old b", encoding="utf-8")
        recovery = self.destination / name
        recovery.mkdir()
        (recovery / "owner.json").write_text(owner, encoding="utf-8")
        (recovery / "a.txt.previous").write_text("old a", encoding="utf-8")
        (recovery / "b.txt.previous").write_text("old b", encoding="utf-8")
        (recovery / "b.txt.pending").write_text("new b", encoding="utf-8")  # not yet replaced
        (recovery / "transaction.plan").write_text(json.dumps(["a.txt", "b.txt", "new.txt"]), encoding="utf-8")
        return recovery

    def assert_rolled_back(self) -> None:
        self.assertEqual((self.destination / "a.txt").read_text(encoding="utf-8"), "old a")
        self.assertEqual((self.destination / "b.txt").read_text(encoding="utf-8"), "old b")
        self.assertFalse((self.destination / "new.txt").exists())
        self.assertEqual([p.name for p in self.destination.iterdir() if p.name.startswith(".kestrel-publish")], [])

    def test_a_killed_publisher_is_rolled_back_and_the_next_publish_runs(self) -> None:
        self.leave_transaction(self.owner(DEAD_PID, "1"))
        (self.staged / "c.txt").write_text("c", encoding="utf-8")
        self.assertEqual(kestrel_publish.publish(self.staged, self.destination), ["c.txt"])
        self.assert_rolled_back()

    def test_a_running_publishers_transaction_is_left_alone(self) -> None:
        parent = os.getppid()  # alive: the process that started this test
        self.leave_transaction(self.owner(parent, kestrel_publish._process_started(parent)))
        with self.assertRaisesRegex(RuntimeError, "still running"):
            kestrel_publish.recover(self.destination)
        self.assertEqual((self.destination / "a.txt").read_text(encoding="utf-8"), "new a")

    def test_a_reused_pid_does_not_keep_a_dead_transaction_alive(self) -> None:
        # The recorded PID now names an unrelated live process that started at another time.
        self.leave_transaction(self.owner(os.getppid(), "started at some other time"))
        kestrel_publish.recover(self.destination)
        self.assert_rolled_back()

    def test_a_transaction_without_a_plan_changed_nothing(self) -> None:
        recovery = self.destination / ".kestrel-publish"
        recovery.mkdir()
        (recovery / "owner.json").write_text(self.owner(DEAD_PID, "1"), encoding="utf-8")
        (recovery / "x.txt.pending").write_text("x", encoding="utf-8")
        self.assertEqual(kestrel_publish.recover(self.destination), [])
        self.assertFalse(recovery.exists())
        self.assertFalse((self.destination / "x.txt").exists())

    def test_a_rollback_a_killed_run_had_begun_is_finished(self) -> None:
        self.leave_transaction(self.owner(DEAD_PID, "1"), name=f".kestrel-publish.{DEAD_PID}.recovering")
        kestrel_publish.recover(self.destination)
        self.assert_rolled_back()

    def test_a_claim_that_never_became_the_transaction_is_cleared(self) -> None:
        claim = self.destination / f".kestrel-publish.{DEAD_PID}.new"
        claim.mkdir()
        (claim / "owner.json").write_text(self.owner(DEAD_PID, "1"), encoding="utf-8")
        (self.staged / "c.txt").write_text("c", encoding="utf-8")
        self.assertEqual(kestrel_publish.publish(self.staged, self.destination), ["c.txt"])
        self.assertFalse(claim.exists())

    def test_the_transaction_directory_appears_with_its_owner(self) -> None:
        # publish() renames a finished claim into place, so a concurrent recover() never sees
        # the directory without an owner record.
        seen: list[bool] = []
        real_rename = os.rename

        def watching_rename(src, dst):
            if Path(dst).name == ".kestrel-publish":
                seen.append((Path(src) / "owner.json").is_file())
            return real_rename(src, dst)

        (self.staged / "c.txt").write_text("c", encoding="utf-8")
        kestrel_publish.os.rename = watching_rename
        try:
            kestrel_publish.publish(self.staged, self.destination)
        finally:
            kestrel_publish.os.rename = real_rename
        self.assertEqual(seen, [True])


if __name__ == "__main__":
    unittest.main()
