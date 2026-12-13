"""kestrel_publish: one publisher per destination, and a killed one's transaction is rolled back.

Run: python -m unittest discover -s OloEditor/KestrelProject/Tools/ArtPipeline -p test_kestrel_publish.py
"""

from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import kestrel_publish

HERE = Path(__file__).resolve().parent

# A second process that takes the publish lock, says so, and holds it until killed.
HOLDER = """
import sys, time
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import kestrel_publish
with kestrel_publish.publish_lock(Path(sys.argv[2])):
    print("locked", flush=True)
    time.sleep(120)
"""


class Publishing(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.destination = self.root / "Hut"
        self.destination.mkdir()
        self.staged = self.root / "staged"
        self.staged.mkdir()
        (self.staged / "c.txt").write_text("c", encoding="utf-8")

    def leave_transaction(self) -> Path:
        """The state a hard kill leaves after replacing a.txt (changed) and new.txt (added)."""
        (self.destination / "a.txt").write_text("new a", encoding="utf-8")
        (self.destination / "new.txt").write_text("new file", encoding="utf-8")
        (self.destination / "b.txt").write_text("old b", encoding="utf-8")
        transaction = self.destination / ".kestrel-publish"
        transaction.mkdir()
        (transaction / "a.txt.previous").write_text("old a", encoding="utf-8")
        (transaction / "b.txt.previous").write_text("old b", encoding="utf-8")
        (transaction / "b.txt.pending").write_text("new b", encoding="utf-8")  # not yet replaced
        (transaction / "transaction.plan").write_text(json.dumps(["a.txt", "b.txt", "new.txt"]), encoding="utf-8")
        return transaction

    def assert_rolled_back(self) -> None:
        self.assertEqual((self.destination / "a.txt").read_text(encoding="utf-8"), "old a")
        self.assertEqual((self.destination / "b.txt").read_text(encoding="utf-8"), "old b")
        self.assertFalse((self.destination / "new.txt").exists())
        self.assertFalse((self.destination / ".kestrel-publish").exists())

    def start_holder(self) -> subprocess.Popen:
        holder = subprocess.Popen(
            [sys.executable, "-c", HOLDER, str(HERE), str(self.destination)], stdout=subprocess.PIPE, text=True
        )
        self.addCleanup(holder.wait)
        self.addCleanup(holder.kill)
        self.assertEqual(holder.stdout.readline().strip(), "locked")
        return holder

    def test_a_killed_publishers_transaction_is_rolled_back_by_the_next_publish(self) -> None:
        self.leave_transaction()
        self.assertEqual(kestrel_publish.publish(self.staged, self.destination), ["c.txt"])
        self.assert_rolled_back()

    def test_a_second_publisher_refuses_and_touches_nothing_while_one_holds_the_lock(self) -> None:
        self.start_holder()
        transaction = self.leave_transaction()  # the holder's transaction, in flight
        with self.assertRaisesRegex(RuntimeError, "another process is publishing"):
            kestrel_publish.publish(self.staged, self.destination, timeout=0.5)
        with self.assertRaisesRegex(RuntimeError, "another process is publishing"):
            kestrel_publish.recover(self.destination, timeout=0.5)
        self.assertTrue((transaction / "transaction.plan").is_file())
        self.assertEqual((self.destination / "a.txt").read_text(encoding="utf-8"), "new a")
        self.assertTrue((self.destination / "new.txt").exists())
        self.assertFalse((self.destination / "c.txt").exists())

    def test_the_next_run_takes_the_lock_of_a_killed_holder_and_recovers(self) -> None:
        holder = self.start_holder()
        self.leave_transaction()
        holder.kill()  # the OS releases the lock with the process
        holder.wait()
        self.assertEqual(kestrel_publish.publish(self.staged, self.destination, timeout=10), ["c.txt"])
        self.assert_rolled_back()

    def test_a_transaction_without_a_plan_changed_nothing(self) -> None:
        transaction = self.destination / ".kestrel-publish"
        transaction.mkdir()
        (transaction / "x.txt.pending").write_text("x", encoding="utf-8")
        self.assertEqual(kestrel_publish.recover(self.destination), [])
        self.assertFalse(transaction.exists())
        self.assertFalse((self.destination / "x.txt").exists())


if __name__ == "__main__":
    unittest.main()
