"""A scheduled run judged by several jobs is red when any job is red (#1711)."""
import io
import unittest
from contextlib import redirect_stdout
from unittest.mock import patch

import nightly_red_streak as streak

REPO = "owner/repo"
WORKFLOW = "video-ffmpeg.yml"


def job(name, conclusion, minutes=30, failed_step=None):
    steps = [{"name": failed_step, "conclusion": "failure"}] if failed_step else []
    return {"name": name, "conclusion": conclusion, "steps": steps,
            "started_at": "2026-11-16T06:00:00Z",
            "completed_at": f"2026-11-16T{6 + minutes // 60:02d}:{minutes % 60:02d}:00Z"}


def run(run_id, conclusion="failure"):
    return {"id": run_id, "status": "completed", "conclusion": conclusion,
            "created_at": f"2026-11-{run_id:02d}T06:00:00Z",
            "html_url": f"https://github.com/{REPO}/actions/runs/{run_id}"}


class FakeGitHub:
    """Answers the three API reads the script makes; records every write."""

    def __init__(self, jobs_by_run, scheduled, open_issues=()):
        self.jobs_by_run = jobs_by_run
        self.scheduled = scheduled
        self.open_issues = list(open_issues)
        self.writes = []
        self.bodies = []

    def gh(self, *args, stdin=None):
        if args[0] == "api":
            path = args[1]
            if path.endswith("/jobs?per_page=100"):
                run_id = int(path.split("/")[-2])
                return streak.json.dumps({"jobs": self.jobs_by_run.get(run_id, [])})
            if "/workflows/" in path:
                return streak.json.dumps({"workflow_runs": self.scheduled})
            if "/issues?" in path:
                return streak.json.dumps(self.open_issues)
            raise AssertionError(f"unexpected API read {path}")
        self.writes.append(args)
        self.bodies.append(stdin)
        return ""


def main(fake, *extra, judged=("--job", "windows", "--job", "linux")):
    out = io.StringIO()
    with patch.object(streak, "gh", fake.gh), redirect_stdout(out):
        code = streak.main(["--repo", REPO, "--workflow", WORKFLOW, *judged,
                            "--timeout-minutes", "360", "--threshold", "1", "--run-id", "9", *extra])
    return code, out.getvalue()


class CombineTest(unittest.TestCase):
    def test_any_red_leg_makes_the_run_red(self):
        self.assertEqual(streak.combine(["green", "red"]), "red")
        self.assertEqual(streak.combine(["neutral", "red"]), "red")

    def test_green_needs_every_leg_green(self):
        self.assertEqual(streak.combine(["green", "green"]), "green")
        self.assertEqual(streak.combine(["green", "neutral"]), "neutral")
        self.assertEqual(streak.combine([]), "neutral")

    def test_a_missing_job_in_a_green_past_run_is_never_green(self):
        self.assertEqual(streak.job_verdict(run(1, "success"), None, 360), "neutral")
        self.assertEqual(streak.job_verdict(run(1, "failure"), None, 360), "red")


class MultiJobMainTest(unittest.TestCase):
    def test_red_linux_leg_beside_green_windows_opens_the_issue_on_the_first_red_week(self):
        tonight = [job("windows", "success", 240), job("linux", "failure", 20, "Configure (FFmpeg ON)")]
        fake = FakeGitHub({9: tonight, 2: [job("windows", "success"), job("linux", "success")]},
                          scheduled=[run(9), run(2, "success")])
        code, out = main(fake, "--result", "failure")
        self.assertEqual(code, 0)
        self.assertIn("1 red scheduled run(s) in a row", out)
        self.assertEqual([w[:2] for w in fake.writes], [("label", "create"), ("issue", "create")])
        self.assertIn("linux: Configure (FFmpeg ON)", fake.bodies[1])
        self.assertNotIn("windows:", fake.bodies[1])

    def test_dry_run_counts_the_streak_across_both_legs_and_writes_nothing(self):
        # Week 2 red on linux only, week 3 red on windows only, week 1 green on both.
        fake = FakeGitHub({9: [job("windows", "failure", 200, "Run video tests"), job("linux", "success")],
                           3: [job("windows", "failure"), job("linux", "success")],
                           2: [job("windows", "success"), job("linux", "failure")],
                           1: [job("windows", "success"), job("linux", "success")]},
                          scheduled=[run(3), run(2), run(1, "success")])
        code, out = main(fake, "--result", "failure", "--dry-run")
        self.assertEqual(code, 0)
        self.assertIn("3 red scheduled run(s) in a row", out)
        self.assertIn("[dry run] would open an issue", out)
        self.assertIn("windows: Run video tests", out)
        self.assertEqual(fake.writes, [])

    def test_a_leg_cancelled_by_its_timeout_is_red_although_the_other_is_green(self):
        tonight = [job("windows", "cancelled", 358), job("linux", "success")]
        fake = FakeGitHub({9: tonight}, scheduled=[run(9)])
        _, out = main(fake, "--result", "cancelled", "--dry-run")
        self.assertIn("would open an issue", out)

    def test_both_legs_green_closes_the_open_issue(self):
        fake = FakeGitHub({9: [job("windows", "success"), job("linux", "success")]}, scheduled=[],
                          open_issues=[{"number": 77, "body": (
                              f"`{WORKFLOW}` has been red on 1 scheduled runs in a row.\n\n"
                              "This issue is maintained by `scripts/nightly_red_streak.py` (#1473): "
                              "it is retitled and commented on each red scheduled run.")
                          }])
        code, out = main(fake, "--result", "success")
        self.assertEqual(code, 0)
        self.assertEqual([w[:2] for w in fake.writes], [("issue", "comment"), ("issue", "close")])

    def test_green_does_not_close_a_human_bug_report_about_the_workflow(self):
        fake = FakeGitHub({9: [job("windows", "success"), job("linux", "success")]}, scheduled=[],
                          open_issues=[{"number": 77, "body": (
                              f"## What happens\n\n`{WORKFLOW}` crashes in the test step.\n\n"
                              "Add an alert with `scripts/nightly_red_streak.py` (#1473).")
                          }])
        code, out = main(fake, "--result", "success")
        self.assertEqual(code, 0)
        self.assertIn("no open red-streak issue", out)
        self.assertEqual(fake.writes, [])

    def test_red_comments_on_the_orchestrators_alert_instead_of_opening_a_second_issue(self):
        tonight = [job("windows", "failure", 200, "Run video tests"), job("linux", "success")]
        fake = FakeGitHub({9: tonight}, scheduled=[run(9)],
                          open_issues=[{"number": 78, "body": (
                              f"The scheduled **Video** (`{WORKFLOW}`) run on `master` has been red on "
                              "2026-11-08 and 2026-11-09 (two nights in a row; filed by "
                              "`fleet.py ci nightly --file`, #1892 part D).")
                          }])
        code, out = main(fake, "--result", "failure")
        self.assertEqual(code, 0)
        self.assertIn("orchestrator's alert #78", out)
        self.assertEqual([w[:3] for w in fake.writes], [("issue", "comment", "78")])

    def test_an_open_orchestrator_alert_hears_of_a_red_night_below_the_threshold(self):
        tonight = [job("windows", "failure", 200, "Run video tests"), job("linux", "success")]
        fake = FakeGitHub({9: tonight}, scheduled=[run(9)],
                          open_issues=[{"number": 78, "body": (
                              f"The scheduled **Video** (`{WORKFLOW}`) run on `master` has been red on "
                              "2026-11-08 and 2026-11-09 (two nights in a row; filed by "
                              "`fleet.py ci nightly --file`, #1892 part D).")
                          }])
        code, out = main(fake, "--result", "failure", "--threshold", "2")
        self.assertEqual(code, 0)
        self.assertEqual([w[:3] for w in fake.writes], [("issue", "comment", "78")])

    def test_green_comments_on_the_orchestrators_alert_and_leaves_it_open(self):
        fake = FakeGitHub({9: [job("windows", "success"), job("linux", "success")]}, scheduled=[],
                          open_issues=[{"number": 78, "body": (
                              f"The scheduled **Video** (`{WORKFLOW}`) run on `master` has been red on "
                              "2026-11-08 and 2026-11-09 (two nights in a row; filed by "
                              "`fleet.py ci nightly --file`, #1892 part D).")
                          }])
        code, out = main(fake, "--result", "success")
        self.assertEqual(code, 0)
        self.assertEqual([w[:3] for w in fake.writes], [("issue", "comment", "78")])

    def test_a_report_quoting_the_orchestrators_alert_is_not_the_alert(self):
        tonight = [job("windows", "failure", 200, "Run video tests"), job("linux", "success")]
        fake = FakeGitHub({9: tonight}, scheduled=[run(9)],
                          open_issues=[{"number": 79, "body": (
                              "## Triage\n\nThe alert said: The scheduled **Video** "
                              f"(`{WORKFLOW}`) run ... filed by `fleet.py ci nightly --file`.")
                          }])
        code, out = main(fake, "--result", "failure")
        self.assertEqual(code, 0)
        self.assertEqual([w[:2] for w in fake.writes], [("label", "create"), ("issue", "create")])

    def test_a_prefix_judges_every_shard_whatever_a_night_had(self):
        # Three shards tonight, two on run 3, one job without a number on runs 2 and 1. The
        # alert's own job never counts.
        alert = job("Red-streak alert", "success")
        fake = FakeGitHub({9: [job("lava 1/3", "success"), job("lava 2/3", "success"),
                               job("lava 3/3", "failure", 200, "Run scenes"), alert],
                           3: [job("lava 1/2", "failure"), job("lava 2/2", "success"), alert],
                           2: [job("lava", "failure"), alert],
                           1: [job("lava", "success"), alert]},
                          scheduled=[run(3), run(2), run(1, "success")])
        code, out = main(fake, "--result", "failure", "--dry-run", judged=("--job-prefix", "lava"))
        self.assertEqual(code, 0)
        self.assertIn("3 red scheduled run(s) in a row", out)
        self.assertIn("last green scheduled run: 2026-11-01", out)
        self.assertIn("lava 3/3: Run scenes", out)

    def test_a_prefix_no_job_has_fails_the_step(self):
        fake = FakeGitHub({9: [job("windows", "success")]}, scheduled=[])
        code, out = main(fake, "--result", "success", judged=("--job-prefix", "lava"))
        self.assertEqual(code, 1)
        self.assertIn("no job named 'lava'", out)

    def test_a_job_name_that_no_longer_matches_fails_the_step(self):
        fake = FakeGitHub({9: [job("windows", "success"), job("linux (renamed)", "success")]}, scheduled=[])
        code, out = main(fake, "--result", "success")
        self.assertEqual(code, 1)
        self.assertIn("no job named 'linux'", out)


if __name__ == "__main__":
    unittest.main()
