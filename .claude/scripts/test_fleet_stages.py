"""Offline tests for the staged task loop (#2048): STATE.md, stage launches per provider, the event
dispatcher, the usage meters and the ledger rows. Run:
    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import json
import os
import sys
import unittest
from datetime import datetime
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
import fleet_stages as st  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


def grant_round_section() -> str:
    """task-loop.md's grant-round section, whitespace collapsed (its prose wraps across lines)."""
    loop = (REPO / st.LOOP_DOC).read_text(encoding="utf-8")
    body = loop.split(f"\n### {st.GRANT_ROUND}\n", 1)[1].split("\n## ", 1)[0]
    return " ".join(body.split())
EXES = {"claude": "claude", "codex": "codex", "agy": "agy"}
STATE = """# STATE: #2050 trail tool

stage: C
status: done
next: D
pr: #2050
head: 0123456789abcdef
holds: none

## Build and test commands
stage: Z is prose here, never parsed
"""


def decide(state, **kw):
    args = dict(held=False, live=False, findings_ready=False, pr=None, newest_review=None, gpu_grant=None,
                handled=set())
    args.update(kw)
    return st.decide("x", state, **args)


def pr(**kw):
    base = {"head": "0123456789abcdef", "mergeable": "MERGEABLE", "threads": 0,
            "checks": {"success": ["build"], "pending": [], "failed": [], "other": []}}
    base.update(kw)
    return base


FULL_REVIEW_ORDER = {"claude": ("agy", "codex"), "codex": ("claude", "agy"), "agy": ("claude", "codex")}
_real_review_order: dict = {}


def setUpModule():
    """These tests check the choice between three providers. The real roster may leave one out (Codex
    since 2026-12-25, no subscription), so they run with all three in the review order."""
    order = st.roster().review_order
    _real_review_order.update(order)
    order.update(FULL_REVIEW_ORDER)


def tearDownModule():
    st.roster().review_order.update(_real_review_order)


class StateFileTest(unittest.TestCase):
    def test_effort_is_optional_and_only_four_levels_are_valid(self):
        for value in ("low", "medium", "high", "xhigh", ""):
            state = st.parse_state(st.set_state(STATE, {"effort": value}))
            self.assertEqual(state.get("effort"), value)
            self.assertEqual(st.state_problems(state), [])
        bad = st.parse_state(st.set_state(STATE, {"effort": "max"}))
        self.assertIn("effort", " ".join(st.state_problems(bad)))
        self.assertEqual(decide(bad, pr=pr()).action, "report")

    def test_bad_pr_cannot_abort_a_snapshot(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            for value in ("²", "#1²", "9" * 5000, "+12", "1_2"):
                (Path(tmp) / st.STATE_FILE).write_text(STATE.replace("#2050\n", value + "\n"), encoding="utf-8")
                state, _, _ = fleet.state_snapshot(tmp)
                self.assertIsNone(state["pr"])
                self.assertIn("stage C has no `pr:` number", st.state_problems(state))

    def test_header_is_parsed_and_prose_is_not(self):
        state = st.parse_state(STATE)
        self.assertEqual(state, {"stage": "C", "status": "done", "next": "D", "pr": 2050,
                                 "head": "0123456789abcdef", "holds": "none"})
        self.assertEqual(st.state_problems(state), [])

    def test_free_form_state_has_no_header(self):
        # The interim short sessions wrote `- **PR:** #2034` bullets: not on the staged loop.
        self.assertEqual(st.parse_state("# STATE\n\n- **PR:** #2034\n- **New head:** `b61b0c9`\n"), {})

    def test_problems_name_each_missing_or_wrong_key(self):
        problems = st.state_problems({"stage": "E", "status": "finished", "next": "D"})
        self.assertIn("missing `head:`", problems)
        self.assertTrue(any("stage `E`" in p for p in problems))
        self.assertTrue(any("status `finished`" in p for p in problems))
        self.assertIn("stage D has no `pr:` number", st.state_problems({"stage": "D", "status": "done", "next": "D", "head": "a"}))

    def test_set_state_replaces_keys_in_place_and_keeps_the_sections(self):
        out = st.set_state(STATE, {"stage": "B", "next": "C", "extra": "1"})
        state = st.parse_state(out)
        self.assertEqual((state["stage"], state["next"], state["pr"]), ("B", "C", 2050))
        self.assertIn("extra: 1\n\n## Build and test commands", out)
        self.assertIn("stage: Z is prose here", out)

    def test_set_state_on_a_new_file(self):
        state = st.parse_state(st.set_state("", {"stage": "A", "status": "done", "next": "B", "head": "abc"}))
        self.assertEqual(st.state_problems(state), [])


class GoalTest(unittest.TestCase):
    goals = st.stage_goals((REPO / st.GOALS_FILE).read_text(encoding="utf-8"))

    def test_every_stage_has_one_paragraph_goal(self):
        self.assertEqual(sorted(self.goals), list(st.STAGES))
        for stage, text in self.goals.items():
            self.assertIn(f"Stage {stage}", text)
            self.assertNotIn("\n", text)
        self.assertIn("{event}", self.goals["D"])

    def test_claude_gets_a_goal_except_the_one_shot_review(self):
        self.assertTrue(st.goal_text(self.goals, "C", "claude", "s", head="abc123", handoff="id").startswith("/goal Stage C"))
        self.assertTrue(st.goal_text(self.goals, "B", "claude", "s", head="abc123").startswith("Stage B"))

    def test_only_state_writers_get_a_terminal_handoff_id(self):
        for provider in st.PROVIDERS:
            for stage in st.STAGES:
                args = self.goals, stage, provider, "s", "event", "abc123"
                if stage == "B":
                    self.assertNotIn("handoff:", st.goal_text(*args))
                    continue
                with self.assertRaisesRegex(ValueError, "handoff"):
                    st.goal_text(*args)
                goal = st.goal_text(*args, handoff="unique")
                self.assertIn(f"`stage: {stage}` and `handoff: unique`", goal)
                self.assertIn("terminal status", goal)

    def test_b_and_c_are_bound_to_the_head_they_are_recorded_for(self):
        # CodeRabbit on #2050: a commit made after STATE.md's head must not change what B reviews or
        # whose findings C fixes; the run is keyed `stage:B:<head>`.
        b = st.goal_text(self.goals, "B", "claude", "s", head="abc123")
        self.assertIn("review `git diff origin/master...abc123`", b)
        self.assertIn("`git show abc123:<path>`", b)
        self.assertNotIn("origin/master...HEAD", b)
        c = st.goal_text(self.goals, "C", "claude", "s", head="abc123", handoff="id")
        self.assertIn("FINDINGS.md reviewed commit abc123: if `git rev-parse HEAD` is another commit", c)
        self.assertIn("`status: blocked`", c)
        for stage in ("B", "C"):
            self.assertNotIn("{head}", st.goal_text(self.goals, stage, "claude", "s", head="abc123", handoff="id"))
            with self.assertRaises(ValueError):
                st.goal_text(self.goals, stage, "claude", "s", handoff="id")

    def test_other_providers_get_the_agents_md_preamble_and_the_slug(self):
        text = st.goal_text(self.goals, "D", "agy", "kestrel-x", "CodeRabbit reviewed", handoff="id")
        self.assertTrue(text.startswith("This session runs in Antigravity"))
        self.assertIn("Skip the Phase 0 mod probe", text)
        for stage in st.STAGES:
            codex = st.goal_text(self.goals, stage, "codex", "x", "event", "abc", handoff="id")
            self.assertIn("trusted Codex hook adapter must refuse", codex)
            self.assertNotIn("Skip the Phase 0", codex)
        self.assertIn("git push -u origin feature/kestrel-x", text)
        self.assertIn("The event: CodeRabbit reviewed.", text)
        self.assertNotIn("{", text)

    def test_an_older_worktree_gets_the_loop_doc_that_goes_with_the_goals(self):
        goal = st.goal_text(self.goals, "A", "claude", "s", handoff="id")
        self.assertEqual(st.loop_doc_for(goal, "# loop\n\n## The stages\n", "C:/x/task-loop.md"), goal)
        older = st.loop_doc_for(goal, "# loop\n\n## Phase 0\n", "C:/x/task-loop.md")
        self.assertIn("follow ./HANDOVER.md and C:/x/task-loop.md, stage A", older)
        self.assertNotIn(st.LOOP_DOC, older)
        self.assertNotIn(st.LOOP_DOC, st.loop_doc_for(goal, None, "C:/x/task-loop.md"))

    def test_fixing_stages_review_their_own_fix_diff_before_the_push(self):
        # The owner's 2026-12-15 addition: 53-80 % of confirming-review findings sat in the
        # previous fix round's own code, so C and D review their fix diff, themselves and by
        # another model, before they push, and record it.
        for stage in ("C", "D"):
            text = st.goal_text(self.goals, stage, "claude", "s", "x", "abc123", handoff="id")
            self.assertIn("reviewed before the push (task-loop 5c", text, stage)
            self.assertIn("another model family", text, stage)
            self.assertIn("if the session committed anything", text, stage)
            self.assertIn("`fleet.py ledger s --fix-review`", text, stage)
        for stage in ("C", "D"):
            self.assertIn("fix diff (the head at session start to HEAD), if the session committed anything", self.goals[stage], stage)
        self.assertIn("categories CodeRabbit raised", self.goals["D"])
        loop = (REPO / st.LOOP_DOC).read_text(encoding="utf-8")
        self.assertIn("**Review the fix diff before the push.**", loop)
        self.assertIn("--fix-review", loop)

    def test_c_opens_a_normal_pr(self):
        self.assertIn("a normal PR opened with `gh pr create --title ... --body-file <file>`", self.goals["C"])
        loop = (REPO / st.LOOP_DOC).read_text(encoding="utf-8")
        self.assertIn('gh pr create --title "<type>(<scope>): <summary>" --body-file <file>', loop)
        for instructions in (self.goals["C"], loop):
            self.assertNotIn("--draft", instructions)

    def test_the_timing_rule_is_in_the_goals_and_the_loop(self):
        # #2082: build and verify before a timing claim, measure within 2 minutes, never build in a grant.
        self.assertIn("`fleet.py gpu claim --kind timing --ready <binaries>` (task-loop 2c)", self.goals["A"])
        self.assertIn("a timing grant used only to measure: started within 2 minutes of its start (or ack) with the claim's "
                      "`--ready` binaries, nothing compiled or linked while it holds", self.goals["D"])
        loop = (REPO / st.LOOP_DOC).read_text(encoding="utf-8")
        self.assertIn("**A timing grant is for measuring, never for building.**", loop)
        self.assertIn(f"Start measuring within {st.TIMING_START_MINUTES} minutes of `gpu start`", loop)
        # CodeRabbit on #2084: a whole-loop `--wait` grant rechecks the binaries, as a stage D round does.
        self.assertIn("run `fleet.py gpu ready` on the same binaries as soon as it returns", " ".join(loop.split()))
        # The owner's 2026-12-17 addition beside it: no visible window on the owner's PC (#2059's CMD pop-ups).
        self.assertIn("**Open no visible window on the owner's PC.**", loop)
        agents = (REPO / "AGENTS.md").read_text(encoding="utf-8")
        self.assertIn("On the owner's PC, open no visible window (console or app)", agents)

    def test_a_gpu_round_that_returns_to_b_or_c_is_not_contradicted_by_the_d_goal(self):
        # The event says `next: B` (and, before the PR, not to push); the D goal's own exit
        # condition must leave room for both, or the session follows the goal and skips B.
        grant = "2026-12-14T23:05:00+01:00"
        event = st.decide("s", {"stage": "A", "status": "done", "next": "B", "head": "0123456789abcdef",
                                "holds": "gpu pc correctness"}, held=False, live=False, pr=None,
                          newest_review=None, gpu_grant=grant, handled=set()).text
        text = st.goal_text(self.goals, "D", "claude", "s", event, handoff="id")
        self.assertIn("`next: B`", text)
        self.assertIn("do not push", text)
        self.assertIn("unless the event says not to push", text)
        self.assertIn("`next: D` (or the `next:` the event names", text)
        self.assertIn("the PR body (when a PR exists)", text)  # a pre-PR round has no PR body to keep

    def test_stage_d_without_an_event_is_refused(self):
        with self.assertRaises(ValueError):
            st.goal_text(self.goals, "D", "claude", "s", handoff="id")

    def test_stage_d_preserves_event_text_and_refuses_missing_placeholder(self):
        # Issue #2064 compatibility: Stage D preserves indentation/whitespace verbatim and refuses a missing `{event}`.
        for raw in ("  indented event  ", "   "):
            text = st.goal_text(self.goals, "D", "claude", "s", raw, handoff="id")
            self.assertIn(f"The event: {raw}.", text, repr(raw))
        missing_placeholder = {**self.goals, "D": "Stage D. `stage: D` and `handoff: {handoff}`"}
        with self.assertRaisesRegex(ValueError, "event"):
            st.goal_text(missing_placeholder, "D", "claude", "s", "review", handoff="id")

    def test_stages_a_b_c_carry_event_as_orchestrator_message_for_every_provider(self):
        # Regression for #2064: `--event` was silently dropped for stages A, B and C.
        note = "Owner cleared editing Foo.cpp (keep {slug} {head} {handoff} {event} literal)"
        for stage in ("A", "B", "C"):
            for provider in st.PROVIDERS:
                plain = st.goal_text(self.goals, stage, provider, "s", None, "abc123", handoff="id")
                self.assertNotIn("Message from the orchestrator", plain, (stage, provider))
                with_event = st.goal_text(self.goals, stage, provider, "s", f"  {note}  ", "abc123", handoff="id")
                self.assertTrue(with_event.startswith(plain), (stage, provider))
                self.assertEqual(with_event, f"{plain}\n\nMessage from the orchestrator: {note}", (stage, provider))
                for blank in ("", "   "):
                    with self.assertRaisesRegex(ValueError, "event"):
                        st.goal_text(self.goals, stage, provider, "s", blank, "abc123", handoff="id")

    def test_older_worktree_loop_doc_fallback_preserves_paths_in_event(self):
        # Stage B finding on #2064: loop_doc_for must not corrupt `docs/process/task-loop.md` inside --event.
        script_doc = "C:/repos/base/docs/process/task-loop.md"
        note = "Owner approved editing C:/repos/feature/docs/process/task-loop.md"
        for stage in st.STAGES:
            for provider in st.PROVIDERS:
                goal = st.goal_text(self.goals, stage, provider, "s", note, "abc123", handoff="id",
                                    loop_doc=script_doc)
                self.assertIn(f"{script_doc}, stage {stage}", goal, (stage, provider))
                self.assertIn(note, goal, (stage, provider))
                self.assertNotIn(f"C:/repos/feature/{script_doc}", goal, (stage, provider))
        # Direct loop_doc_for() on a completed A-C goal also leaves the orchestrator message untouched.
        for stage in ("A", "B", "C"):
            raw = st.goal_text(self.goals, stage, "claude", "s", note, "abc123", handoff="id")
            rewritten = st.loop_doc_for(raw, "# loop\n\n## Phase 0\n", script_doc)
            self.assertIn(f"{script_doc}, stage {stage}", rewritten, stage)
            self.assertTrue(rewritten.endswith(f"\n\nMessage from the orchestrator: {note}"), stage)
            self.assertNotIn(f"C:/repos/feature/{script_doc}", rewritten, stage)


class GoalLimitTest(unittest.TestCase):
    """Orchestrator finding 2026-12-19: Claude Code refuses a `/goal` over 4000 characters
    ("Goal condition is limited to 4000 characters (got 6448)"), and the GPU-grant event made the D
    goal ~6450, so four grant rounds started a session that did nothing while it held the box."""

    goals = st.stage_goals((REPO / st.GOALS_FILE).read_text(encoding="utf-8"))
    slug = "kestrel-main-menu-settings-and-a-long-name-1759"  # longer than any worktree slug so far
    grant = "d13bd9461c6c4c7385b2f534cb254912"

    def test_the_grant_round_of_the_2026_12_19_incident_fits_a_goal(self):
        # crowd-near-cascade-shadows-2086-D-2: a timing grant on an open PR.
        state = {"stage": "D", "status": "done", "next": "D", "head": "0" * 40, "pr": "2086", "holds": "gpu pc timing"}
        d = st.decide("crowd-near-cascade-shadows-2086", state, held=False, live=False, pr=pr(), newest_review=None,
                      gpu_grant=self.grant, handled=set())
        self.assertEqual(d.events, [f"gpu:{self.grant}"])
        goal = st.goal_text(self.goals, "D", "claude", "crowd-near-cascade-shadows-2086", d.text, handoff="a" * 32)
        self.assertLessEqual(len(goal.removeprefix("/goal ")), st.GOAL_LIMIT)

    def test_every_event_at_once_still_fits_a_goal(self):
        # The worst D the dispatcher can build: a conflict, a review, a reply, red CI with many
        # failed and cancelled checks and a side-claim timing grant, on a long slug.
        failed = [f"Build and test job number {i} (Linux, clang-19, Release)" for i in range(20)]
        rollup = [{"name": n, "conclusion": "CANCELLED" if i < 5 else "FAILURE", "startedAt": "t"}
                  for i, n in enumerate(failed)]
        pr_view = {"head": "a" * 40, "mergeable": "CONFLICTING", "threads": 99, "rollup": rollup,
                   "checks": {"failed": failed, "pending": []}}
        events = st.pr_events(pr_view, "2026-12-19T10:00:00Z", self.grant, True, set(), "2026-12-19T10:05:00Z",
                              f"{self.slug}-check", owner=self.slug, kind="timing")
        self.assertEqual(len(events), 5, events)
        text = "; ".join(t for _, t in events)
        self.assertIn("and 11 more (`gh pr checks`)", text)  # the list is capped, not the failures
        self.assertIn("(cancelled, not failed: Build and test job number 0 (Linux, clang-19, Release) and 4 more", text)
        # decide() takes what fits: the grant always, then the others in order; the rest wait a round.
        state = {"stage": "D", "status": "done", "next": "D", "head": "a" * 40, "pr": "7", "holds": "gpu pc timing"}
        d = st.decide(self.slug, state, held=False, live=False, pr=pr_view, newest_review="2026-12-19T10:00:00Z",
                      newest_reply="2026-12-19T10:05:00Z", gpu_grant=self.grant, gpu_claim=f"{self.slug}-check",
                      gpu_kind="timing", handled=set())
        self.assertIn(f"gpu:{self.grant}", d.events)
        self.assertLess(len(d.events), 5)
        self.assertLessEqual(len(d.text), st.EVENT_BUDGET)
        later = st.decide(self.slug, state, held=False, live=False, pr=pr_view, newest_review="2026-12-19T10:00:00Z",
                          newest_reply="2026-12-19T10:05:00Z", gpu_grant=self.grant, gpu_claim=f"{self.slug}-check",
                          gpu_kind="timing", handled=set(d.events))
        self.assertEqual(later.action, "launch")  # what waited gets the next round
        self.assertFalse(set(later.events) & set(d.events))
        for provider in st.PROVIDERS:  # goal_text refuses a body over the limit, the preamble aside
            st.goal_text(self.goals, "D", provider, self.slug, d.text, handoff="a" * 32,
                         loop_doc="C:/repos/OloEngineBaseBase/docs/process/task-loop.md")

    def test_the_d_body_leaves_the_event_budget(self):
        # Any slug a worktree can have (60 characters) and an older worktree's absolute loop doc.
        body = st.goal_text(self.goals, "D", "claude", "s" * 60, "e", handoff="a" * 32,
                            loop_doc="C:/repos/OloEngineBaseBase-with-a-long-folder-name/docs/process/task-loop.md")
        self.assertLessEqual(len(body.removeprefix("/goal ")) - 1 + st.EVENT_BUDGET, st.GOAL_LIMIT)
        # A single event bigger than the budget still goes (the grant), and an empty list stays empty.
        big = [("gpu:g", "x" * (st.EVENT_BUDGET + 1)), ("review:t", "y")]
        self.assertEqual(st.fit_events(big), [big[0]])
        self.assertEqual(st.fit_events([]), [])
        order = [("conflict:h", "a"), ("gpu:g", "b"), ("review:t", "c")]
        self.assertEqual(st.fit_events(order), order)  # all fit: unchanged, in order

    def test_a_goal_over_the_limit_is_refused_before_any_launch(self):
        event = "x" * st.GOAL_LIMIT
        for stage in st.STAGES:
            for provider in st.PROVIDERS:
                with self.assertRaisesRegex(ValueError, f"at most {st.GOAL_LIMIT}"):
                    st.goal_text(self.goals, stage, provider, "s", event, "abc123", handoff="id")
        # At the limit it passes: the count is the condition's characters, as Claude Code counts them.
        base = len(st.goal_text(self.goals, "D", "claude", "s", "e", handoff="id")) - len("/goal ") - 1
        st.goal_text(self.goals, "D", "claude", "s", "e" * (st.GOAL_LIMIT - base), handoff="id")
        with self.assertRaises(ValueError):
            st.goal_text(self.goals, "D", "claude", "s", "e" * (st.GOAL_LIMIT - base + 1), handoff="id")

    def test_the_whole_loop_goal_fits(self):
        goal = fleet.extract_goal((REPO / fleet.START_WORK_SKILL).read_text(encoding="utf-8"))
        self.assertLessEqual(len(goal.removeprefix("/goal ")), st.GOAL_LIMIT)

    def test_the_session_answer_to_its_goal_is_read_from_the_transcript(self):
        # The line session c094bb23 wrote on 2026-12-19 (its args cut short here).
        refused = json.dumps({"type": "system", "subtype": "local_command", "content":
                              "<local-command-stdout>Goal condition is limited to 4000 characters (got 6448)"
                              "</local-command-stdout>", "commandRun": {"command": "goal", "args": "Stage D ..."}})
        accepted = json.dumps({"type": "system", "subtype": "local_command", "content":
                               "<local-command-stdout>Goal set: Stage D ...</local-command-stdout>",
                               "commandRun": {"command": "goal", "args": "Stage D ..."}})
        other = json.dumps({"type": "user", "message": {"content": "the goal is near"}})
        self.assertEqual(st.goal_outcome([other, refused]),
                         (False, "Goal condition is limited to 4000 characters (got 6448)"))
        self.assertEqual(st.goal_outcome([other, accepted]), (True, ""))
        # The last answer counts: a session resumed with a shorter /goal after a refusal works on.
        self.assertEqual(st.goal_outcome([refused, other, accepted]), (True, ""))
        self.assertFalse(st.goal_outcome([accepted, refused])[0])
        self.assertEqual(st.goal_outcome([other, "not json {"]), (None, ""))
        # Without the command record, the refusal text alone still counts.
        bare = json.dumps({"type": "system", "content": "<local-command-stdout>Goal condition is limited to 4000 "
                                                         "characters (got 5000)</local-command-stdout>"})
        self.assertFalse(st.goal_outcome([bare])[0])

    def test_a_refused_goal_after_launch_is_reported_at_once(self):
        import io
        import tempfile
        from unittest import mock
        line = json.dumps({"type": "system", "subtype": "local_command", "commandRun": {"command": "goal"},
                           "content": "<local-command-stdout>Goal condition is limited to 4000 characters (got 6448)"
                                      "</local-command-stdout>"})
        with tempfile.TemporaryDirectory() as tmp:
            worktree = "C:/repos/OloEngine-x"
            folder = Path(tmp) / fleet.project_dir_name(worktree)
            folder.mkdir()
            (folder / "u-1.jsonl").write_text(line + "\n", encoding="utf-8")
            out = io.StringIO()
            with mock.patch.object(fleet, "CLAUDE_PROJECTS", Path(tmp)), mock.patch("sys.stdout", out):
                code = fleet.report_bg_state("abc", "u-1", "idle", worktree)
                self.assertEqual(code, fleet.GOAL_REFUSED)
                self.assertIn("NEEDS A LOOK: session abc refused its /goal (Goal condition is limited", out.getvalue())
                self.assertIn("`claude stop abc`", out.getvalue())
                (folder / "u-1.jsonl").write_text(line.replace("Goal condition is limited to 4000 characters (got 6448)",
                                                               "Goal set: x") + "\n", encoding="utf-8")
                self.assertEqual(fleet.report_bg_state("abc", "u-1", "busy", worktree), 0)
                self.assertEqual(fleet.report_bg_state("abc", "u-2", "busy", worktree), 0)  # no transcript: no claim

    def test_the_limit_counts_what_claude_code_counts(self):
        # Fix-diff review: Claude Code is JavaScript and counts UTF-16 units; a character outside
        # the Basic Multilingual Plane is two of them, one for Python's len().
        self.assertEqual((st.goal_length("ab"), st.goal_length("\u00fc"), st.goal_length("\U0001F642")), (2, 1, 2))
        base = st.goal_length(st.goal_text(self.goals, "D", "claude", "s", "e", handoff="id")) - len("/goal ") - 1
        room = st.GOAL_LIMIT - base
        st.goal_text(self.goals, "D", "claude", "s", "e" * room, handoff="id")
        with self.assertRaises(ValueError):  # the same code points, one of them two units long
            st.goal_text(self.goals, "D", "claude", "s", "e" * (room - 1) + "\U0001F642", handoff="id")
        # 903 code points, 1803 units: it fits only if counted as Python counts.
        self.assertEqual(st.fit_events([("gpu:g", "a"), ("review:t", "\U0001F642" * 900)], budget=1001),
                         [("gpu:g", "a")])

    def test_a_refusal_after_the_launch_settled_is_caught_by_the_watcher(self):
        # Fix-diff review: a session behind a startup dialog answers its /goal only after a person
        # clears it; the launch had settled by then, so the dispatcher checks every running session.
        import tempfile
        from unittest import mock
        refused = json.dumps({"type": "system", "subtype": "local_command", "commandRun": {"command": "goal"},
                              "content": "<local-command-stdout>Goal condition is limited to 4000 characters "
                                         "(got 4100)</local-command-stdout>"})
        with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory() as projects:
            (Path(tmp) / st.STATE_FILE).write_text("stage: C\nstatus: done\nnext: D\nhead: 0123456789abcdef\n"
                                                   "pr: 7\nholds: none\n", encoding="utf-8")
            folder = Path(projects) / fleet.project_dir_name(tmp)
            folder.mkdir()
            run = {"stage": "D", "provider": "claude", "background": True, "session_id": "abc123",
                   "session_uuid": "u-9", "events": ["review:t"]}
            ledger = {"holds": {}, "launches": {}, "stages": {"x": [run]}}
            def one():
                with mock.patch.object(fleet, "CLAUDE_PROJECTS", Path(projects)):
                    return fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger,
                                              [], {}, {"claude": "c"}, False, None, 0.0, [], {"prs": {}},
                                              live_sessions=[])[0]
            self.assertEqual(one().action, "wait")  # no answer yet: a running session
            (folder / "u-9.jsonl").write_text(refused + "\n", encoding="utf-8")
            d = one()
            self.assertEqual(d.action, "report")
            self.assertIn("the stage D session abc123 refused its /goal (Goal condition is limited", d.text)
            self.assertIn("`claude stop abc123`", d.text)
            with mock.patch.object(fleet, "CLAUDE_PROJECTS", Path(projects)):
                busy = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger,
                                          [], {}, {"claude": "c"}, False, None, 0.0, [], {"prs": {}},
                                          live_sessions=[{"id": "abc123", "cwd": tmp, "status": "busy"}])[0]
            self.assertNotEqual(busy.action, "report")  # listed busy: it works
            run["ended"] = "t"  # a closed run is not reported again
            self.assertNotEqual(one().text, d.text)

    def test_a_whole_loop_refusal_after_the_launch_settled_is_caught_by_the_watcher(self):
        # Confirming review: a whole-loop launch records no stage run, so refused_goal never saw it.
        import tempfile
        from unittest import mock
        refused = json.dumps({"type": "system", "subtype": "local_command", "commandRun": {"command": "goal"},
                              "content": "<local-command-stdout>Goal condition is limited to 4000 characters "
                                         "(got 4100)</local-command-stdout>"})
        with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory() as projects:
            folder = Path(projects) / fleet.project_dir_name(tmp)
            folder.mkdir()
            (folder / "u-7.jsonl").write_text(refused + "\n", encoding="utf-8")
            ledger = {"holds": {}, "launches": {"x": {"session_id": "abc123", "session_uuid": "u-7",
                                                      "launched_at": "t", "model": "m", "effort": "high"}}}
            def one(status="idle", launch=None):
                if launch is not None:
                    ledger["launches"]["x"] = launch
                session = {"id": "abc123", "cwd": tmp, "status": status}
                with mock.patch.object(fleet, "CLAUDE_PROJECTS", Path(projects)):
                    return fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger,
                                              [], {}, {"claude": "c"}, False, None, 0.0, [], {"prs": {}},
                                              live_sessions=[session])[0]
            d = one()
            self.assertEqual(d.action, "report")
            self.assertIn("the whole-loop session abc123 refused its /goal (Goal condition is limited", d.text)
            self.assertIsNone(one("stopped"))  # stopped: not reported again (and not on the staged loop)
            self.assertIsNone(one("busy"))  # it works (a resume with a shorter /goal): not idle
            self.assertIsNone(one("blocked"))  # a dialog waits for a person
            accepted = refused.replace("Goal condition is limited to 4000 characters (got 4100)", "Goal set: x")
            (folder / "u-7.jsonl").write_text(refused + "\n" + accepted + "\n", encoding="utf-8")
            self.assertIsNone(one("idle"))  # re-goaled and done: the last answer counts
            filler = json.dumps({"type": "assistant", "message": {"content": "w" * 1000}}) + "\n"
            (folder / "u-7.jsonl").write_text(refused + "\n" + filler * 1200 + accepted + "\n", encoding="utf-8")
            self.assertIsNone(one("idle"))  # resumed after more than 1 MB of work: still the last answer
            (folder / "u-7.jsonl").write_text(refused + "\n", encoding="utf-8")
            self.assertIsNone(one(launch={**ledger["launches"]["x"], "stage": "D"}))  # a stage launch: refused_goal's

    def test_the_launch_waits_for_the_goal_answer_not_for_busy(self):
        # Fix-diff review: busy came before the transcript's answer, so a refusal was never read.
        from unittest import mock
        answers = [(None, ""), (None, ""), (False, "Goal condition is limited to 4000 characters (got 4100)")]
        calls = []
        def answer(cwd, uuid):
            calls.append(uuid)
            return answers[min(len(calls), len(answers)) - 1]
        launched = mock.Mock(returncode=0, stdout="backgrounded \u00b7 abc123 \u00b7 x", stderr="")
        busy = [{"id": "abc123", "sessionId": "u-1", "cwd": "C:/w", "status": "busy"}]
        with (mock.patch.object(fleet, "claude_command", return_value=launched),
              mock.patch.object(fleet, "sessions", return_value=busy),
              mock.patch.object(fleet, "session_status", side_effect=lambda s: s["status"]),
              mock.patch.object(fleet, "goal_answer", side_effect=answer),
              mock.patch.object(fleet.time, "sleep"), mock.patch("sys.stdout")):
            code, sid, uuid, state = fleet.start_claude_bg(["claude"], "C:/w", Path("unused"), goal=True)
        self.assertEqual((code, sid, uuid, state), (0, "abc123", "u-1", "busy"))
        self.assertEqual(len(calls), 3)  # it polled until the transcript answered
        # A blocked session (a dialog) settles at once: the watcher checks its answer later.
        calls.clear()
        busy[0]["status"] = "blocked"
        with (mock.patch.object(fleet, "claude_command", return_value=launched),
              mock.patch.object(fleet, "sessions", return_value=busy),
              mock.patch.object(fleet, "session_status", side_effect=lambda s: s["status"]),
              mock.patch.object(fleet, "goal_answer", side_effect=answer),
              mock.patch.object(fleet.time, "sleep"), mock.patch("sys.stdout")):
            self.assertEqual(fleet.start_claude_bg(["claude"], "C:/w", Path("unused"), goal=True)[3], "blocked")
        self.assertEqual(calls, [])
        # A resume sends no /goal: busy settles it, as before.
        busy[0]["status"] = "busy"
        with (mock.patch.object(fleet, "claude_command", return_value=launched),
              mock.patch.object(fleet, "sessions", return_value=busy),
              mock.patch.object(fleet, "session_status", side_effect=lambda s: s["status"]),
              mock.patch.object(fleet, "goal_answer", side_effect=answer),
              mock.patch.object(fleet.time, "sleep"), mock.patch("sys.stdout")):
            self.assertEqual(fleet.start_claude_bg(["claude"], "C:/w", Path("unused"))[3], "busy")
        self.assertEqual(calls, [])

    def test_an_older_worktree_gets_a_grant_round_doc_that_has_the_branches(self):
        event = st.gpu_event(self.grant, True, claim="x", kind="correctness")[0][1]
        script_doc = "C:/repos/base/docs/process/task-loop.md"
        self.assertEqual(st.grant_doc_for(event, f"# loop\n\n### {st.GRANT_ROUND}\n\ntext\n", script_doc), event)
        older = st.grant_doc_for(event, "# loop\n\n## The stages\n", script_doc)
        self.assertIn(st.grant_round_ref(script_doc), older)
        self.assertNotIn(st.grant_round_ref(), older)
        self.assertIn(st.grant_round_ref(script_doc), st.grant_doc_for(event, None, script_doc))
        # Any other path in an event is left alone (#2064's Stage B finding).
        note = "Owner approved editing C:/repos/feature/docs/process/task-loop.md"
        self.assertEqual(st.grant_doc_for(note, "# loop\n", script_doc), note)
        self.assertIsNone(st.grant_doc_for(None, "# loop\n", script_doc))
        # This checkout's task-loop.md has the section the event names.
        self.assertIn(f"\n### {st.GRANT_ROUND}\n", (REPO / st.LOOP_DOC).read_text(encoding="utf-8"))


class ProviderTest(unittest.TestCase):
    ALL = {"claude", "codex", "agy"}

    def test_review_runs_on_another_provider(self):
        def pick(a, installed=None, preferred=None):
            return st.review_choice(a, {}, self.ALL if installed is None else installed, preferred=preferred).provider
        # Owner, 2026-12-23: Codex is for the engine foundation work, so agy reviews Claude's work first.
        self.assertEqual(pick("claude"), "agy")
        self.assertEqual(pick("claude", {"claude", "codex"}), "codex")
        self.assertEqual(pick("claude", preferred="codex"), "codex")
        self.assertEqual(pick("codex"), "claude")
        self.assertEqual(pick("agy", {"agy", "codex"}), "codex")
        # Owner, 2026-12-18: with no other provider, a fresh session on A's own reviews instead of deferring.
        only_a = st.review_choice("claude", {}, {"claude"})
        self.assertEqual((only_a.provider, only_a.same_provider), ("claude", True))
        self.assertEqual(only_a.skipped, ["agy is not installed", "codex is not installed"])
        self.assertFalse(st.review_choice("claude", {}, self.ALL).same_provider)
        self.assertIsNone(pick("claude", set()))
        self.assertEqual(pick("codex", preferred="agy"), "agy")
        self.assertEqual(pick("codex", preferred="codex"), "claude")  # never A's own
        self.assertEqual(pick("codex", {"codex", "claude"}, preferred="agy"), "claude")

    def test_agy_reviews_on_whichever_pool_is_under_its_line(self):
        # #2082: A on Codex, Claude over its line and agy's Claude pool at 100 %: the dispatcher deferred
        # with "no other provider" for hours while Neon, in agy's Gemini pool, was free.
        meters = {"claude": st.Meter("claude", 40, None, 96, None), "codex": st.Meter("codex", 10, None, 10, None),
                  "agy-claude": st.Meter("agy-claude", 100, None, 100, None),
                  "agy-gemini": st.Meter("agy-gemini", 5, None, 30, None)}
        choice = st.review_choice("codex", meters, self.ALL, engine=True)
        self.assertEqual((choice.provider, choice.model), ("agy", st.agy_model('review')))
        self.assertEqual(choice.skipped, [
            "claude: claude is over its quota line (5h 40 %, week 96 %)",
            f"agy {st.agy_model('engine_review')}: agy-claude is over its quota line (5h 100 %, week 100 %)"])
        # Work outside the engine tries Neon first, so only Claude is skipped.
        choice = st.review_choice("codex", meters, self.ALL, engine=False)
        self.assertEqual((choice.provider, choice.model, len(choice.skipped)), ("agy", st.agy_model('review'), 1))
        # Engine work with both agy pools free keeps Opus in agy's Claude pool.
        meters["agy-claude"] = st.Meter("agy-claude", 5, None, 5, None)
        self.assertEqual(st.review_choice("codex", meters, self.ALL, engine=True).model, st.agy_model('engine_review'))
        # A full Gemini pool on non-engine work falls back to agy's Claude pool.
        meters["agy-gemini"] = st.Meter("agy-gemini", 95, None, 30, None)
        self.assertEqual(st.review_choice("codex", meters, self.ALL).model, st.agy_model('engine_review'))

    def test_a_deferral_names_every_provider_it_skipped(self):
        from unittest import mock
        meters = {"claude": st.Meter("claude", 5, None, 75, None),
                  "agy-claude": st.Meter("agy-claude", 100, None, 100, None),
                  "agy-gemini": st.Meter("agy-gemini", 20, None, 97, None)}
        meters["codex"] = st.Meter("codex", 95, None, 40, None)  # A's own, the fallback, is over its line too
        with mock.patch.object(st.roster(), "review_claude_weekly_max", 70):
            choice = st.review_choice("codex", meters, self.ALL, engine=True)
        self.assertEqual((choice.provider, choice.model), (None, None))
        self.assertEqual(choice.skipped, [
            "claude: claude's weekly use 75 % is at or over the review line 70 %",
            f"agy {st.agy_model('engine_review')}: agy-claude is over its quota line (5h 100 %, week 100 %)",
            f"agy {st.agy_model('review')}: agy-gemini is over its quota line (5h 20 %, week 97 %)",
            "codex (stage A's, the fallback): codex is over its quota line"])
        self.assertEqual(st.review_choice("codex", {}, set()).skipped,
                         ["claude is not installed", "agy is not installed",
                          "codex (stage A's, the fallback) is not installed"])

    def test_with_every_other_pool_over_a_fresh_session_on_a_s_provider_reviews(self):
        # Owner, 2026-12-18: replace the cross-provider review rather than defer it; say so and why.
        meters = {"claude": st.Meter("claude", 95, None, 40, None), "agy-claude": st.Meter("agy-claude", 100, None, 100, None),
                  "agy-gemini": st.Meter("agy-gemini", 20, None, 97, None), "codex": st.Meter("codex", 5, None, 10, None)}
        choice = st.review_choice("codex", meters, self.ALL)
        self.assertEqual((choice.provider, choice.model, choice.same_provider), ("codex", None, True))
        self.assertEqual(len(choice.skipped), 3)
        # agy's own fallback checks its pools, the work's review model first.
        choice = st.review_choice("agy", {**meters, "agy-claude": st.Meter("agy-claude", 5, None, 5, None),
                                          "codex": st.Meter("codex", 95, None, 40, None)}, self.ALL)
        self.assertEqual((choice.provider, choice.model, choice.same_provider), ("agy", st.agy_model("engine_review"), True))
        note = st.same_provider_note("codex", ["claude: over", "agy: over"])
        self.assertIn("Begin your findings file with the line `Cross-provider review replaced: a fresh codex session "
                      "reviewed; passed over: claude: over; agy: over.`", note)

    def test_the_dispatcher_launches_b_on_the_free_agy_pool_and_logs_the_skips(self):
        a_on_codex = [{"stage": "A", "provider": "codex"}]
        meters = [st.Meter("claude", 92, None, 50, None), st.Meter("agy-claude", 100, None, 100, None),
                  st.Meter("agy-gemini", 5, None, 30, None), st.Meter("codex", error="unread")]
        exes = {"claude": "claude", "codex": "codex", "agy": "agy"}
        notes: list[str] = []
        self.assertEqual(fleet.stage_choice("B", a_on_codex, meters, exes, None, notes=notes),
                         ("agy", st.agy_model('review')))
        self.assertEqual(len(notes), 1)
        self.assertTrue(notes[0].startswith(f"stage B runs on agy {st.agy_model('review')}; skipped: claude: "), notes[0])
        notes = []
        self.assertEqual(fleet.stage_choice("B", a_on_codex, meters, {"codex": "codex"}, None, notes=notes),
                         ("codex", None))
        self.assertEqual(notes, ["stage B runs on codex as a fresh session on stage A's provider (the cross-provider "
                                 "review is replaced); skipped: claude is not installed; agy is not installed"])
        notes = []
        self.assertEqual(fleet.stage_choice("B", a_on_codex, meters, {}, None, notes=notes), (None, None))
        self.assertTrue(notes[0].startswith("stage B has no provider; skipped: "), notes)
        notes = []
        self.assertEqual(fleet.stage_choice("B", a_on_codex, [], exes, None, notes=notes), ("claude", None))
        self.assertEqual(notes, [])  # nothing skipped, nothing logged

    def test_a_same_provider_b_says_so_in_its_goal_and_its_ledger_run(self):
        import io
        import tempfile
        from unittest import mock
        head = "0123456789abcdef" + "0" * 24
        with tempfile.TemporaryDirectory() as fdir, tempfile.TemporaryDirectory() as tree:
            runs = [{"stage": "A", "provider": "codex", "events": ["stage:A"], "ended": "t"}]
            fleet.save(Path(fdir) / "ledger.json", {"stages": {"x": runs}})
            meters = [st.Meter("claude", 95, None, 40, None), st.Meter("agy-claude", 100, None, 100, None),
                      st.Meter("agy-gemini", 20, None, 97, None), st.Meter("codex", 5, None, 10, None)]
            with (mock.patch.object(fleet, "stage_exes", return_value={"claude": "c", "codex": "codex", "agy": "a"}),
                  mock.patch.object(fleet, "spawn_detached", return_value=4242),
                  mock.patch.object(fleet, "process_start", return_value="t"),
                  mock.patch("sys.stdout", new_callable=io.StringIO) as out, mock.patch("sys.stderr", io.StringIO())):
                code = fleet.launch_stage("base", Path(fdir), "x", tree, "B", "codex", None, None,
                                          [f"stage:B:{head[:12]}"], None, meters, False, head)
            self.assertEqual(code, 0, out.getvalue())
            goal = next(Path(fdir, "runs").glob("x-B-1.goal.txt")).read_text(encoding="utf-8")
            self.assertIn("Message from the orchestrator: The cross-provider review was replaced", goal)
            self.assertIn("passed over: claude: claude is over its quota line", goal)
            run = json.loads((Path(fdir) / "ledger.json").read_text(encoding="utf-8"))["stages"]["x"][-1]
            self.assertTrue(run["review_replaced"])
            self.assertEqual((run["provider"], run["effort"]), ("codex", "high"))

    def test_a_named_provider_for_b_is_never_a_s_own(self):
        a_on_claude = [{"stage": "A", "provider": "claude"}]
        self.assertIsNone(fleet.stage_provider("B", a_on_claude, [], {}, "claude"))
        self.assertEqual(fleet.stage_provider("B", a_on_claude, [], {}, "agy"), "agy")
        self.assertEqual(fleet.stage_provider("C", a_on_claude, [], {}, "codex"), "codex")  # only B has the rule

    def test_d_runs_on_state_md_s_provider_unless_it_is_over_its_line(self):
        # The orchestrator on #2050: the watcher launched D on claude (A's provider) although STATE.md
        # said `provider: codex`, here and on codex-hook-adapter-2043.
        a_on_claude = [{"stage": "A", "provider": "claude"}]
        exes = {"claude": "claude", "codex": "codex"}
        self.assertEqual(fleet.stage_provider("D", a_on_claude, [], exes, None, state_provider="codex"), "codex")
        self.assertEqual(fleet.stage_provider("D", a_on_claude, [], exes, None), "claude")  # none named: A's
        self.assertEqual(fleet.stage_provider("D", a_on_claude, [], exes, "agy", state_provider="codex"), "agy")
        self.assertEqual(fleet.stage_provider("C", a_on_claude, [], exes, None, state_provider="codex"), "claude")
        notes = []
        over = [st.Meter("codex", 95, None, 10, None)]
        self.assertEqual(fleet.stage_provider("D", a_on_claude, over, exes, None, state_provider="codex", notes=notes),
                         "claude")
        self.assertIn("over its quota line", notes[0])
        notes = []
        self.assertEqual(fleet.stage_provider("D", a_on_claude, [], {"claude": "claude"}, None, state_provider="codex",
                                              notes=notes), "claude")
        self.assertIn("not installed", notes[0])
        # No `provider:` in STATE.md: the newest launch that named one by hand (`launch --provider`).
        pinned = a_on_claude + [{"stage": "D", "provider": "codex", "pinned_provider": True},
                                {"stage": "D", "provider": "claude"}]
        self.assertEqual(fleet.stage_provider("D", pinned, [], exes, None), "codex")
        self.assertEqual(fleet.stage_provider("D", pinned, [], exes, None, state_provider="claude"), "claude")
        b_pinned = a_on_claude + [{"stage": "B", "provider": "codex", "pinned_provider": True}]
        self.assertEqual(fleet.stage_provider("D", b_pinned, [], exes, None), "claude")  # a review never pins D
        notes = []
        self.assertEqual(fleet.stage_provider("D", pinned, over, exes, None, notes=notes), "claude")
        self.assertIn("`launch --provider` of A, C or D names codex, which is over its quota line", notes[0])
        notes = []
        self.assertEqual(fleet.stage_provider("D", pinned, [], exes, None, state_provider="gpt", notes=notes), "codex")
        self.assertIn("`provider: gpt` is not one of", notes[0])  # said, then the pinned one

    def test_an_unknown_state_provider_is_a_state_problem(self):
        base = {"stage": "D", "status": "done", "next": "D", "head": "a" * 40, "pr": "1"}
        self.assertEqual(st.state_problems({**base, "provider": "codex"}), [])
        self.assertIn("provider `gpt` is not one of claude, codex, agy", st.state_problems({**base, "provider": "gpt"}))

    def test_claude_reviews_above_the_old_line_still_obey_the_pool_limit(self):
        meters = {"claude": st.Meter("claude", 5, None, 81, None)}
        self.assertEqual(st.review_choice("codex", meters, {"claude", "agy"}).provider, "claude")
        meters["claude"].weekly = 95
        self.assertEqual(st.review_choice("codex", meters, {"claude", "agy"}).provider, "agy")

    def test_claude_reviews_only_under_its_weekly_line(self):
        from unittest import mock
        meters = {"claude": st.Meter("claude", 5, None, 81, None)}
        with mock.patch.object(st.roster(), "review_claude_weekly_max", 70):
            self.assertEqual(st.review_choice("codex", meters, {"claude", "agy"}).provider, "agy")
            meters["claude"].weekly = 60
            self.assertEqual(st.review_choice("codex", meters, {"claude"}).provider, "claude")

    def test_engine_work_is_engine_or_shader_paths(self):
        self.assertTrue(st.engine_work(["notes/x.md", "OloEngine/src/OloEngine/Renderer/A.cpp"]))
        self.assertTrue(st.engine_work(["OloEditor/assets/shaders/X.glsl"]))
        self.assertFalse(st.engine_work([".github/workflows/video-ffmpeg.yml", "OloEditor/src/Panels/P.cpp"]))

    def test_start_work_claude_example_uses_the_roster_default(self):
        skill = (REPO / fleet.START_WORK_SKILL).read_text(encoding="utf-8")
        expected = st.roster().default("claude")
        self.assertEqual(fleet.parse_model_effort(skill), expected)
        self.assertEqual(st.handover_worker(skill), ("claude", *expected))

    def test_handover_line_names_the_provider(self):
        self.assertEqual(st.handover_worker("**Opus 5.5, effort high**"), ("claude", "claude-opus-5-5", "high"))
        self.assertEqual(st.handover_worker("**Astra 6.3, effort xhigh**"), ("codex", "gpt-6.3-astra", "xhigh"))
        self.assertEqual(st.handover_worker("**Gemini 4 Carbon, high** (`agy`)"), ("agy", "gemini-4-carbon-high", None))
        # Stage B's finding: a Gemini family without a version (Helium, the first trial candidate) parsed as nothing.
        self.assertEqual(st.handover_worker("## Recommended model + effort\n\nGemini Helium, medium\n"),
                         ("agy", "gemini-helium-medium", None))
        self.assertEqual(st.launch_model("A", "agy", st.handover_worker("Gemini Helium, medium"))[0],
                         "gemini-helium-medium", "named in HANDOVER.md, the trial model runs")
        self.assertIsNone(st.handover_worker("Opus, high"))
        pilot = ("# HANDOVER\n\nModels: Opus 5.5, effort high reviewed it.\n\n## Recommended model + effort\n\n"
                 "Astra 6.3, effort xhigh (Codex, `gpt-6.3-astra`).\n\n## Plan\n")
        self.assertEqual(st.handover_worker(pilot), ("codex", "gpt-6.3-astra", "xhigh"))

    def test_stage_model(self):
        opus = ("claude", "claude-opus-5-5", "high")
        self.assertEqual(st.stage_model("C", "claude", opus), ("claude-opus-5-5", "high"))
        self.assertEqual(st.stage_model("D", "claude", opus, effort="medium"), ("claude-opus-5-5", "medium"))
        self.assertEqual(st.stage_model("B", "codex", opus), ("gpt-6.3-astra", "high"))
        self.assertEqual(st.stage_model("B", "agy", opus), ("gemini-4-neon-medium", None))
        self.assertEqual(st.stage_model("B", "agy", opus, engine=True), ("claude-opus-5-5-high", None))
        for stage in ("A", "C", "D"):
            self.assertEqual(st.stage_model(stage, "agy", opus), ("gemini-4-neon-medium", None), stage)
        self.assertEqual(st.stage_model("B", "claude", ("agy", "gemini-4-carbon-high", None)), ("claude-opus-5-6", "high"))
        with self.assertRaises(ValueError):
            st.stage_model("A", "claude", None)
        a_run = {"stage": "A", "provider": "codex", "model": "gpt-6.3-astra", "effort": "xhigh"}
        self.assertEqual(st.stage_model("C", "codex", None, a_run=a_run), ("gpt-6.3-astra", "xhigh"))
        self.assertEqual(st.stage_model("C", "codex", None, a_run=a_run, state_effort="low"), ("gpt-6.3-astra", "low"))
        self.assertEqual(st.stage_model("C", "codex", None, a_run=a_run, state_effort=""), ("gpt-6.3-astra", "xhigh"))
        with self.assertRaisesRegex(ValueError, "STATE.md: effort"):
            st.stage_model("D", "codex", None, state_effort="max")
        self.assertEqual(st.stage_model("B", "codex", None, a_run=a_run), ("gpt-6.3-astra", "high"))


class LaunchCommandTest(unittest.TestCase):
    def cmd(self, provider, stage):
        return st.launch_command(provider, stage, "s", "C:/repos/w", "m", "high", "/goal G", "R/s-X-1", EXES, "uuid-1")

    def test_claude_fixing_stage_is_a_background_session_with_its_goal(self):
        cmd = self.cmd("claude", "D")
        self.assertTrue(cmd.background)
        self.assertEqual(cmd.argv[:4], ["claude", "--bg", "-n", "s-D"])
        self.assertEqual(cmd.argv[-3:], ["--permission-mode", "auto", "/goal G"])
        self.assertEqual(self.cmd("claude", "A").argv[3], "s")  # stage A keeps the worktree's name

    def test_every_review_is_read_only_and_writes_findings(self):
        claude, codex, agy = (self.cmd(p, "B") for p in ("claude", "codex", "agy"))
        self.assertIn("--session-id", claude.argv)
        # Into the run folder, never the worktree: a review that fails to start leaves no empty FINDINGS.md.
        self.assertEqual(claude.stdout, "R/s-X-1.findings.md")
        self.assertEqual(codex.argv[codex.argv.index("-s") + 1], "read-only")
        self.assertEqual(codex.argv[codex.argv.index("--output-last-message") + 1], "R/s-X-1.findings.md")
        self.assertEqual(agy.argv[agy.argv.index("--mode") + 1], "plan")
        self.assertEqual(agy.stdout, "R/s-X-1.findings.md")
        for cmd in (claude, codex, agy):
            self.assertEqual(cmd.stdin, "R/s-X-1.goal.txt")

    def test_a_claude_review_gets_read_tools_only_not_plan_mode(self):
        # Owner, 2026-12-19: plan mode does not stop a shell command from writing. Claude Code enforces
        # the tool list: no Bash or PowerShell, no Edit or Write, no MCP server, no user or project
        # settings (their allow rules and the Stop hook's pre-commit run); dontAsk denies the rest.
        argv = self.cmd("claude", "B").argv
        self.assertEqual(argv[argv.index("--tools") + 1], "Read,Grep,Glob")
        self.assertEqual(argv[argv.index("--permission-mode") + 1], "dontAsk")
        self.assertIn("--restricted", argv)
        self.assertIn("--strict-mcp-config", argv)
        self.assertNotIn("plan", argv)
        self.assertEqual(argv[argv.index("--add-dir") + 1], "R")  # the runs directory: the review pack
        self.assertEqual(argv[argv.index("--add-dir") + 2], "--output-format")  # nothing else is added
        tools = set(st.CLAUDE_REVIEW_TOOLS.split(","))
        self.assertFalse(tools & {"Bash", "PowerShell", "Edit", "Write", "NotebookEdit", "Agent", "WebFetch"})

    def test_codex_and_agy_fixing_stages_read_the_goal_from_stdin(self):
        codex, agy = self.cmd("codex", "C"), self.cmd("agy", "C")
        self.assertEqual(codex.argv[-1], "-")
        self.assertEqual(codex.argv[codex.argv.index("-s") + 1], "danger-full-access")
        self.assertNotIn("-p", agy.argv)  # -p= with stdin gives "empty prompt"
        self.assertEqual(agy.argv[agy.argv.index("--output-format") + 1], "stream-json")
        self.assertEqual((codex.stdout, agy.stderr), ("R/s-X-1.log", "R/s-X-1.err.log"))


class ClaudeReviewPackTest(unittest.TestCase):
    """A read-only Claude stage B cannot run git or gh: the launch writes the diff, the files at the
    reviewed head when HEAD has moved past it, and the issues beside the run, and the goal says where."""

    def repo(self, tmp: str) -> tuple[str, str]:
        import subprocess

        def git(*args):
            return subprocess.run(["git", "-C", tmp, *args], check=True, capture_output=True, text=True).stdout.strip()
        git("init", "-q")
        git("config", "user.email", "t@example.com")
        git("config", "user.name", "t")
        git("config", "commit.gpgsign", "false")  # a signer the box may not have is not this test's subject
        git("config", "core.quotepath", "true")  # git's default: a non-ASCII name comes quoted without -z
        (Path(tmp) / "HANDOVER.md").write_text("# Roster (#2099), GPU (#2100)\n\nsee #7\n", encoding="utf-8")
        (Path(tmp) / "a.txt").write_text("one\n", encoding="utf-8")
        (Path(tmp) / "b.txt").write_text("bee\n", encoding="utf-8")
        git("add", ".")
        git("commit", "-qm", "base")
        git("update-ref", "refs/remotes/origin/master", "HEAD")
        (Path(tmp) / "a.txt").write_text("two\n", encoding="utf-8")
        git("commit", "-qam", "reviewed")
        return git("rev-parse", "HEAD"), git

    def run_pack(self, tmp, head, gh_ok=True):
        from unittest import mock
        real = fleet.ws.run

        def run(args, cwd=None, check=True):
            if args[0] == "gh":
                return SimpleNamespace(returncode=0 if gh_ok else 1, stdout=f"body of {args[3]}\n",
                                       stderr="" if gh_ok else "HTTP 502")
            return real(args, cwd=cwd, check=check)
        base = str(Path(tmp) / "runs" / "x-B-1")
        (Path(tmp) / "runs").mkdir(exist_ok=True)
        with mock.patch.object(fleet.ws, "run", side_effect=run) as calls:
            note = fleet.claude_review_pack(tmp, head, base, write=True)
        return note, base, calls

    def test_the_pack_holds_the_diff_and_the_issues_and_the_goal_names_them(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            head, _ = self.repo(tmp)
            note, base, calls = self.run_pack(tmp, head)
            self.assertIn("+two", Path(base + ".diff").read_text(encoding="utf-8"))
            issues = Path(base + ".issues.md").read_text(encoding="utf-8")
            self.assertIn("# Issue #2099\n\nbody of 2099", issues)
            self.assertIn("# Issue #2100", issues)
            self.assertNotIn("#7", issues)  # only the title line names the task's issues
            self.assertFalse(Path(base + ".files").exists())  # HEAD is the reviewed head
            self.assertIn(f"is in {base}.diff", note)
            self.assertIn(f"The working tree is at {head}", note)
            self.assertIn(f"(#2099, #2100), with their comments, are in {base}.issues.md", note)

    def test_a_moved_head_gets_the_files_at_the_reviewed_head(self):
        # Every file the diff changes or a later commit changed, as it is at the reviewed head: the
        # reviewer has no `git show`. A file the later commit added did not exist then.
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            head, git = self.repo(tmp)
            (Path(tmp) / "a.txt").write_text("three\n", encoding="utf-8")
            (Path(tmp) / "b.txt").write_text("changed later\n", encoding="utf-8")
            (Path(tmp) / "c.txt").write_text("new\n", encoding="utf-8")
            git("add", ".")
            git("commit", "-qm", "later")
            (Path(tmp) / "renamed").mkdir()
            git("mv", "HANDOVER.md", "renamed/HANDOVER.md")
            git("commit", "-qm", "rename")
            note, base, _ = self.run_pack(tmp, head)
            files = Path(base + ".files")
            self.assertEqual((files / "a.txt").read_text(encoding="utf-8"), "two\n")
            self.assertEqual((files / "b.txt").read_text(encoding="utf-8"), "bee\n")
            self.assertFalse((files / "c.txt").exists())
            self.assertTrue((files / "HANDOVER.md").is_file(), "a later rename lists its old path")
            self.assertIn(f"moved past {head}", note)

    def test_an_uncommitted_edit_and_a_non_ascii_name_are_read_at_the_reviewed_head(self):
        # CodeRabbit on #2101: with HEAD at the reviewed head, an edited file in the tree read as the
        # reviewed one; and `git diff --name-only` quoted `café.txt`, which the pack then missed.
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            _, git = self.repo(tmp)
            (Path(tmp) / "café.txt").write_text("v1\n", encoding="utf-8")
            git("add", ".")
            git("commit", "-qm", "reviewed too")
            head = git("rev-parse", "HEAD")
            (Path(tmp) / "café.txt").write_text("v2\n", encoding="utf-8")
            (Path(tmp) / "a.txt").write_text("edited\n", encoding="utf-8")
            note, base, _ = self.run_pack(tmp, head)
            files = Path(base + ".files")
            self.assertEqual((files / "café.txt").read_text(encoding="utf-8"), "v1\n")
            self.assertEqual((files / "a.txt").read_text(encoding="utf-8"), "two\n")
            self.assertIn(f"moved past {head}", note)
            self.assertIn("an uncommitted edit changed", note)

    def test_an_abbreviated_head_at_head_has_not_moved(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            head, _ = self.repo(tmp)
            note, base, _ = self.run_pack(tmp, head[:10])
            self.assertIn(f"The working tree is at {head[:10]}", note)
            self.assertFalse(Path(base + ".files").exists())

    def test_an_issue_fetch_that_fails_is_said_and_a_missing_diff_refuses(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            head, _ = self.repo(tmp)
            note, base, _ = self.run_pack(tmp, head, gh_ok=False)
            self.assertIn("could not be fetched (`gh issue view 2099` failed: HTTP 502)", note)
            self.assertFalse(Path(base + ".issues.md").exists())
            with self.assertRaisesRegex(ValueError, "git diff origin/master...f{40}` failed"):
                self.run_pack(tmp, "f" * 40)

    def test_a_dry_run_writes_nothing(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            head, _ = self.repo(tmp)
            base = str(Path(tmp) / "x-B-1")
            self.assertIn("no shell and no write tool", fleet.claude_review_pack(tmp, head, base, write=False))
            self.assertFalse(Path(base + ".diff").exists())


class FixReviewChoiceTest(unittest.TestCase):
    """task-loop 5c: the second-model review of a fix diff goes to another model family on a pool
    under its line (owner, 2026-12-19), else a fresh session on the fix's own provider."""
    ALL = {"claude", "codex", "agy"}

    def meters(self, **weekly):
        return {name: st.Meter(name, 5, None, weekly.get(name.replace("-", "_"), 10), None)
                for name in ("claude", "codex", "agy-gemini", "agy-claude")}

    def test_the_c_round_of_2099_would_not_have_run_on_neon(self):
        # The C round's review ran on Neon with agy's Gemini pool at its 95 % line, Codex at 97 %.
        choice = st.fix_review_choice("claude", None, self.meters(codex=97, agy_gemini=95, agy_claude=100), self.ALL)
        self.assertEqual((choice.provider, choice.model, choice.same_provider), ("claude", None, True))
        self.assertEqual(choice.skipped, [
            f"agy {st.agy_model('review')}: agy-gemini is over its quota line (5h 5 %, week 95 %)",
            f"agy {st.agy_model('engine_review')}: the same model family (claude) as the fix",
            "codex: codex is over its quota line (5h 5 %, week 97 %)"])

    def test_a_meter_with_neither_window_read_is_no_reading(self):
        # 2026-12-19: an empty Codex meter (both windows unknown) passed as under its line.
        meters = {**self.meters(agy_gemini=95), "codex": st.Meter("codex", None, None, None, None, as_of="Sat 12:33")}
        choice = st.fix_review_choice("claude", None, meters, self.ALL)
        self.assertEqual((choice.provider, choice.same_provider), ("claude", True))
        self.assertIn("codex: its quota meter codex has no reading (neither window read)", choice.skipped)
        own = st.fix_review_choice("codex", None, {**meters, "claude": st.Meter("claude", 5, None, 99, None)}, {"codex"})
        self.assertIsNone(own.provider)
        self.assertIn("codex (the fix's own provider, the fallback): its quota meter codex has no reading "
                      "(neither window read)", own.skipped)

    def test_another_family_under_its_line_reviews(self):
        under = self.meters()
        neon = st.fix_review_choice("claude", None, under, self.ALL)
        self.assertEqual((neon.provider, neon.model), ("agy", st.agy_model("review")))
        # Neon at its line: agy's Opus is the fix's own family, so Codex takes it.
        self.assertEqual(st.fix_review_choice("claude", None, self.meters(agy_gemini=95), self.ALL).provider, "codex")
        self.assertEqual(st.fix_review_choice("codex", None, under, self.ALL).provider, "claude")
        # agy's Opus pool wrote it: Claude is the same family, Neon on agy itself is not.
        opus = st.fix_review_choice("agy", "claude-opus-5-5-medium", under, self.ALL)
        self.assertEqual((opus.provider, opus.model), ("agy", st.agy_model("review")))
        self.assertIn("claude: the same model family (claude) as the fix", opus.skipped)
        self.assertEqual(st.fix_review_choice("agy", "claude-opus-5-5-medium", self.meters(agy_gemini=95),
                                              self.ALL).provider, "codex")
        # Neon wrote it: Claude first, then agy's Opus pool, and Codex when neither can.
        self.assertEqual(st.fix_review_choice("agy", st.agy_model("fix"), under, self.ALL).provider, "claude")
        gem = st.fix_review_choice("agy", st.agy_model("fix"), self.meters(claude=96), self.ALL)
        self.assertEqual((gem.provider, gem.model, gem.same_provider), ("agy", st.agy_model("engine_review"), False))
        self.assertEqual(st.fix_review_choice("agy", st.agy_model("fix"), self.meters(claude=96, agy_claude=100),
                                              self.ALL).provider, "codex")

    def test_nothing_under_its_line_refuses(self):
        over = self.meters(claude=96, codex=97, agy_gemini=95, agy_claude=100)
        choice = st.fix_review_choice("claude", None, over, self.ALL)
        self.assertIsNone(choice.provider)
        self.assertTrue(choice.skipped[-1].startswith("claude (the fix's own provider, the fallback): claude is over"))
        self.assertIsNone(st.fix_review_choice("claude", None, {}, set()).provider)

    def test_a_pool_with_no_reading_does_not_review(self):
        # CodeRabbit on #2101: an unreadable Claude usage file dropped its meter, and Claude then
        # reviewed a Codex fix as if under its line.
        meters = self.meters()
        del meters["claude"]
        choice = st.fix_review_choice("codex", None, meters, self.ALL, unread={"claude": "usage file unreadable"})
        self.assertEqual(choice.provider, "agy")
        self.assertEqual(choice.skipped[0], "claude: its quota meter claude has no reading (usage file unreadable)")
        alone = st.fix_review_choice("codex", None, {}, {"codex"})
        self.assertIsNone(alone.provider)
        self.assertIn("codex (the fix's own provider, the fallback): its quota meter codex has no reading "
                      "(none gathered)", alone.skipped)

    def test_the_agy_fallback_runs_only_a_model_the_roster_lets_review(self):
        # CodeRabbit on #2101: a fix Carbon wrote before it was stopped got Carbon as its fallback reviewer.
        meters = self.meters(agy_claude=100)
        choice = st.fix_review_choice("agy", "gemini-4-carbon-high", meters, {"agy"})
        self.assertEqual((choice.provider, choice.model, choice.same_provider), ("agy", st.agy_model("review"), True))
        self.assertTrue(any(line.startswith("agy gemini-4-carbon-high (the fix's own provider, the fallback): it is "
                                            "stopped") for line in choice.skipped), choice.skipped)
        unknown = st.fix_review_choice("agy", "gemini-9-mystery-high", meters, {"agy"})
        self.assertIn("agy gemini-9-mystery-high (the fix's own provider, the fallback): it is not in the roster",
                      unknown.skipped)

    def test_an_agy_fix_must_name_its_model(self):
        # Fix review of #2101's round: without --model the family was guessed as agy's Opus pool, but an
        # agy A with no model now runs Neon, so a Neon fix would have been reviewed by Neon.
        import io
        from unittest import mock
        args = SimpleNamespace(author="agy", model=None, prompt="p.goal.txt", dry_run=True)
        with (mock.patch.object(fleet, "gather_usage", side_effect=AssertionError("read meters")),
              mock.patch("sys.stderr", new_callable=io.StringIO) as err):
            self.assertEqual(fleet.cmd_fix_reviewer(args, "base", "o/r"), 1)
        self.assertIn("--author agy needs --model", err.getvalue())

    def test_the_cli_prints_the_read_only_command_or_refuses(self):
        import io
        import tempfile
        from unittest import mock
        prompt = os.path.join(tempfile.gettempdir(), "fr.goal.txt")
        for weekly, code in ((dict(codex=97, agy_gemini=95, agy_claude=100), 0), (dict(claude=96, codex=97, agy_gemini=95,
                                                                                     agy_claude=100), 1)):
            meters = list(self.meters(**weekly).values())
            args = SimpleNamespace(author="claude", model=None, prompt=prompt, dry_run=True)
            with (mock.patch.object(fleet, "gather_usage", return_value=meters),
                  mock.patch.object(fleet, "stage_exes", return_value=EXES),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path("C:/f")),
                  mock.patch("sys.stdout", new_callable=io.StringIO) as out,
                  mock.patch("sys.stderr", new_callable=io.StringIO) as err):
                self.assertEqual(fleet.cmd_fix_reviewer(args, "base", "o/r"), code)
            if code == 0:
                self.assertIn(f"--tools Read,Grep,Glob --permission-mode dontAsk --add-dir {tempfile.gettempdir()} ",
                              out.getvalue())  # the prompt's directory: the prompt carries the diff
                self.assertIn(f"< {prompt} > {prompt[:-len('.goal.txt')]}.findings.md", out.getvalue())
                self.assertIn("fresh claude session reviews", out.getvalue())
            else:
                self.assertIn("refused: no provider under its quota line", err.getvalue())

    def test_the_review_runs_and_must_answer_and_leave_the_worktree_as_it_was(self):
        import subprocess
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(["git", "init", "-q", tmp], check=True)
            prompt = Path(tmp, "out", "fr.goal.txt")
            prompt.parent.mkdir()
            prompt.write_text("review this", encoding="utf-8")
            base = fleet.fix_review_base(str(prompt))

            def review(code: str, exit_code: int = 0):
                cmd = st.LaunchCommand([sys.executable, "-c", code + f"; raise SystemExit({exit_code})"], stdin=str(prompt),
                                       stdout=st.run_findings(base), stderr=base + ".err.log")
                return fleet.run_fix_review(cmd, tmp, st.run_findings(base))
            self.assertEqual(review("import sys; print(sys.stdin.read().upper())"), (
                0, f"findings: {st.run_findings(base)} (unchanged: {fleet.REVIEW_CHECKED})"))
            self.assertEqual(Path(st.run_findings(base)).read_text(encoding="utf-8").strip(), "REVIEW THIS")
            self.assertEqual(review("print('None.')", 2)[0], 1)
            self.assertIn("answered nothing", review("pass")[1])
            wrote = review("open('written.txt', 'w').write('x'); print('None.')")
            self.assertEqual(wrote[0], 1)
            self.assertIn("was not read-only", wrote[1])
            # A second write to a file already dirty, and a write to an ignored one, show too.
            Path(tmp, ".gitignore").write_text("/STATE.md\n", encoding="utf-8")
            Path(tmp, "STATE.md").write_text("stage: D\n", encoding="utf-8")
            self.assertIn("was not read-only", review("open('written.txt', 'a').write('y'); print('None.')")[1])
            self.assertIn("was not read-only", review("open('STATE.md', 'a').write('z'); print('None.')")[1])
            Path(tmp, "Überblick.md").write_text("a\n", encoding="utf-8")  # git quotes it without -z
            self.assertIn("was not read-only", review(
                "open('\\u00dcberblick.md', 'a', encoding='utf-8').write('b'); print('None.')")[1])
            Path(tmp, "Überblick.md").unlink()
            Path(tmp, "written.txt").unlink()
            # Codex writes its answer apart from stdout: an earlier pass's answer there is not this one's.
            codex = st.LaunchCommand([sys.executable, "-c", f"open({st.run_findings(base)!r}, 'w').write('old')"],
                                     stdin=str(prompt), stdout=base + ".log", stderr=base + ".err.log")
            self.assertEqual(fleet.run_fix_review(codex, tmp, st.run_findings(base))[0], 0)
            silent = st.LaunchCommand([sys.executable, "-c", "pass"], stdin=str(prompt), stdout=base + ".log",
                                      stderr=base + ".err.log")
            self.assertIn("answered nothing", fleet.run_fix_review(silent, tmp, st.run_findings(base))[1])
            # A prompt in the worktree itself: the review's own findings and error log are not a write.
            prompt = Path(tmp, "fr.goal.txt")
            prompt.write_text("at the root", encoding="utf-8")
            base = fleet.fix_review_base(str(prompt))
            self.assertEqual(review("print('None.')")[0], 0)


class DispatchTest(unittest.TestCase):
    a_done = {"stage": "A", "status": "done", "next": "B", "head": "0123456789abcdef"}
    c_done = st.parse_state(STATE)

    def test_live_held_and_off_loop_worktrees_wait(self):
        self.assertEqual(decide(self.c_done, live=True).action, "wait")
        self.assertEqual(decide(self.c_done, held=True).action, "wait")
        self.assertEqual(decide(None).action, "wait")
        self.assertEqual(decide({}).action, "wait")

    def test_stage_a_that_wrote_no_state_needs_a_look(self):
        self.assertEqual(decide(None, handled={"stage:A"}).action, "report")

    def test_a_done_launches_the_review_once(self):
        d = decide(self.a_done)
        self.assertEqual((d.action, d.stage, d.events), ("launch", "B", ["stage:B:0123456789ab"]))
        self.assertEqual(decide(self.a_done, handled={"stage:B:0123456789ab"}).action, "report")

    def test_findings_advance_to_the_fix_stage(self):
        reviewed = {"stage:B:0123456789ab"}
        self.assertEqual(decide(self.a_done, findings_ready=True, handled=reviewed).action, "advance")
        # Findings from a review of another head (`state --set next=B head=HEAD` after new commits) do not count.
        d = decide(self.a_done, findings_ready=True, handled={"stage:B:fedcba987654"})
        self.assertEqual((d.action, d.stage), ("launch", "B"))
        d = decide({**self.a_done, "stage": "B", "next": "C"}, findings_ready=True)
        self.assertEqual((d.action, d.stage), ("launch", "C"))
        # `next: C` at a head no review wrote findings for (a GPU round committed): B reviews it first,
        # and `next: C` stays, so C follows once that review is in.
        d = decide({**self.a_done, "stage": "D", "next": "C"})
        self.assertEqual((d.action, d.stage, d.events), ("launch", "B", ["stage:B:0123456789ab"]))
        self.assertEqual(decide({**self.a_done, "stage": "D", "next": "C"}, handled={"stage:B:0123456789ab"}).action,
                         "report")  # that review ran and wrote nothing: not launched again

    def test_unfinished_or_blocked_stages_need_a_person(self):
        self.assertEqual(decide({**self.c_done, "status": "working"}).action, "report")
        self.assertEqual(decide({**self.c_done, "status": "blocked"}).action, "report")
        self.assertEqual(decide({**self.c_done, "head": ""}).action, "report")

    def test_quiet_pr_waits(self):
        self.assertEqual(decide(self.c_done, pr=pr()).action, "wait")

    def test_a_green_thread_free_pr_gets_its_closing_session_once(self):
        d = decide(self.c_done, pr=pr(gate=True))
        self.assertEqual((d.action, d.stage, d.events), ("launch", "D", ["gate:0123456789ab"]))
        self.assertIn("next: done", d.text)
        self.assertEqual(decide(self.c_done, pr=pr(gate=True), handled={"gate:0123456789ab"}).action, "wait")
        self.assertEqual(decide({**self.c_done, "next": "done"}, pr=pr(gate=True)).action, "wait")

    def test_closing_needs_a_green_view_of_the_handoff_head(self):
        for missing in ("", None):
            d = decide({**self.c_done, "head": missing}, pr=pr(gate=True))
            self.assertEqual(d.action, "report")
            self.assertIn("missing `head:`", d.text)
        for stale in ("0123456789abffff", "", None):
            d = decide(self.c_done, pr=pr(gate=True, head=stale))
            self.assertEqual(d.action, "report")
            self.assertIn("stale PR view", d.text)
            self.assertFalse(d.events)
        fresh = pr(gate=True, head=self.c_done["head"] + "0" * 24)
        self.assertEqual(decide(self.c_done, pr=fresh).events, ["gate:0123456789ab"])
        self.assertEqual(decide({**self.c_done, "head": "0123"}, pr=fresh).action, "report")

    def test_red_ci_waits_for_a_complete_picture(self):
        running = pr(checks={"failed": ["Windows"], "pending": ["Linux"]})
        self.assertEqual(decide(self.c_done, pr=running).action, "wait")
        red = pr(checks={"failed": ["Windows"], "pending": []},
                 rollup=[{"name": "Windows", "startedAt": "2026-12-14T20:00:00Z"}, {"name": "Linux", "startedAt": "2026-12-14T21:00:00Z"}])
        d = decide(self.c_done, pr=red)
        self.assertEqual((d.action, d.stage, d.events), ("launch", "D", [st.ci_key("0123456789ab", ["Windows@2026-12-14T20:00:00Z"])]))
        self.assertIn("Windows", d.text)

    def test_cancelled_checks_are_reported_not_given_a_session(self):
        # #2050 at 84042309a: ten checks cancelled together at 09:22:02Z, none failed; the red-CI
        # event launched a whole stage D to find that out.
        url = "https://github.com/o/r/actions/runs/{}/job/{}"
        cancelled = pr(checks={"failed": ["ASan 2/4", "Steam"], "pending": []},
                       rollup=[{"name": "ASan 2/4", "conclusion": "CANCELLED", "startedAt": "2026-12-15T08:34:26Z",
                                "detailsUrl": url.format(111, 1)},
                               {"name": "Steam", "conclusion": "CANCELLED", "startedAt": "2026-12-15T08:40:00Z",
                                "detailsUrl": url.format(222, 2)}])
        d = decide(self.c_done, pr=cancelled)
        self.assertEqual(d.action, "report")
        self.assertIn("checks cancelled at 0123456789ab, none failed: ASan 2/4, Steam", d.text)
        # The PR's head, not STATE.md's: a view cached before a push still names the run's own head.
        d = decide({**self.c_done, "head": "fedcba9876543210"}, pr=cancelled)
        self.assertIn("checks cancelled at 0123456789ab", d.text)
        self.assertIn("gh run rerun --failed 111", d.text)
        self.assertIn("gh run rerun --failed 222", d.text)
        # Still running: the picture is not complete, so neither a report nor a launch.
        running = pr(checks={"failed": ["Steam"], "pending": ["Linux"]}, rollup=cancelled["rollup"])
        self.assertEqual(decide(self.c_done, pr=running).action, "wait")
        # A cancel does not hold back another event: a review still gets its session.
        d = decide(self.c_done, pr={**cancelled, "threads": 2}, newest_review="2026-12-15T09:00:00Z")
        self.assertEqual((d.action, d.events), ("launch", ["review:2026-12-15T09:00:00Z"]))

    def test_a_real_failure_beside_a_cancel_is_keyed_on_the_failure(self):
        mixed = pr(checks={"failed": ["UBSan", "Steam"], "pending": []},
                   rollup=[{"name": "UBSan", "conclusion": "FAILURE", "startedAt": "2026-12-15T08:00:00Z"},
                           {"name": "Steam", "conclusion": "CANCELLED", "startedAt": "2026-12-15T09:00:00Z",
                            "detailsUrl": "https://github.com/o/r/actions/runs/42/job/7"}])
        d = decide(self.c_done, pr=mixed)
        self.assertEqual((d.action, d.events), ("launch", [st.ci_key("0123456789ab", ["UBSan@2026-12-15T08:00:00Z"])]))
        self.assertIn("these failed: UBSan (cancelled, not failed: Steam)", d.text)
        # One name in two workflows, one cancelled and one failed: the failure is not hidden.
        shared = pr(checks={"failed": ["build"], "pending": []},
                    rollup=[{"name": "build", "conclusion": "CANCELLED", "startedAt": "2026-12-15T09:00:00Z"},
                            {"name": "build", "conclusion": "FAILURE", "startedAt": "2026-12-15T08:00:00Z"}])
        d = decide(self.c_done, pr=shared)
        self.assertEqual((d.action, d.events), ("launch", [st.ci_key("0123456789ab", ["build@2026-12-15T08:00:00Z"])]))
        self.assertNotIn("cancelled, not failed", d.text)
        # The cancelled twin finishing later does not re-key the failure already handled, nor a stale one.
        self.assertEqual(decide(self.c_done, pr=shared, handled={st.ci_key("0123456789ab", ["build@2026-12-15T08:00:00Z"])}).action, "wait")
        stale = pr(checks=shared["checks"], rollup=[{**shared["rollup"][0], "conclusion": "STALE"}, shared["rollup"][1]])
        self.assertEqual(decide(self.c_done, pr=stale, handled={st.ci_key("0123456789ab", ["build@2026-12-15T08:00:00Z"])}).action, "wait")
        # Once the failure's event is handled, the cancel beside it is not reported as "none failed".
        d = decide(self.c_done, pr=mixed, handled={st.ci_key("0123456789ab", ["UBSan@2026-12-15T08:00:00Z"])})
        self.assertEqual(d.action, "report")
        self.assertIn("Steam", d.text)
        self.assertIn("gh run rerun --failed 42", d.text)
        self.assertNotIn("none failed", d.text)
        # A failed name the rollup cannot place still counts as failed.
        unplaced = pr(checks={"failed": ["Windows"], "pending": []}, rollup=[])
        self.assertEqual(decide(self.c_done, pr=unplaced).action, "launch")

    def test_a_check_name_holding_the_old_separator_is_one_item(self):
        # `linux|sonar` handled, then a check named `sonar` fails: a `|`-joined key covered it.
        odd = pr(checks={"failed": ["linux|sonar"], "pending": []}, rollup=[{"context": "linux|sonar", "state": "ERROR"}])
        handled = set(decide(self.c_done, pr=odd).events)
        sonar = pr(checks={"failed": ["sonar"], "pending": []}, rollup=[{"context": "sonar", "state": "ERROR"}])
        self.assertEqual(decide(self.c_done, pr=sonar, handled=handled).events, [st.ci_key("0123456789ab", ["sonar@"])])
        self.assertEqual(st.ci_key("0123456789ab", ["linux|sonar@"]), 'ci:0123456789ab:["linux|sonar@"]')
        # An older ledger's time key covers nothing: one round too many, never a missed one.
        self.assertTrue(st.new_failures(["sonar@"], {"ci:0123456789ab:2026-12-15T08:56:06Z"}, "0123456789ab"))

    def test_a_failed_rerun_at_the_same_head_is_a_new_event(self):
        rerun = pr(checks={"failed": ["Windows"], "pending": []}, rollup=[{"name": "Windows", "startedAt": "2026-12-14T23:00:00Z"}])
        d = decide(self.c_done, pr=rerun, handled={st.ci_key("0123456789ab", ["Windows@2026-12-14T20:00:00Z"])})
        self.assertEqual(d.events, [st.ci_key("0123456789ab", ["Windows@2026-12-14T23:00:00Z"])])

    def test_a_passing_rerun_of_the_newest_failure_does_not_relaunch_the_older_one(self):
        # A fails at 08:00 and B at 09:00; one round handled both. B is re-run and passes, its failed
        # row drops out of the rollup: what is left was handled (a newest-time key fell to 08:00).
        both = pr(checks={"failed": ["A", "B"], "pending": []},
                  rollup=[{"name": "A", "conclusion": "FAILURE", "startedAt": "2026-12-15T08:00:00Z"},
                          {"name": "B", "conclusion": "FAILURE", "startedAt": "2026-12-15T09:00:00Z"}])
        self.assertEqual(decide(self.c_done, pr=both).events, [st.ci_key("0123456789ab", ["A@2026-12-15T08:00:00Z", "B@2026-12-15T09:00:00Z"])])
        handled = {st.ci_key("0123456789ab", ["A@2026-12-15T08:00:00Z", "B@2026-12-15T09:00:00Z"])}
        a_left = pr(checks={"failed": ["A"], "pending": []}, rollup=[both["rollup"][0]])
        self.assertEqual(decide(self.c_done, pr=a_left, handled=handled).action, "wait")
        # A failure that starts after the handled round is still a new event at the same head.
        again = pr(checks={"failed": ["A"], "pending": []},
                   rollup=[{"name": "A", "conclusion": "FAILURE", "startedAt": "2026-12-15T10:00:00Z"}])
        self.assertEqual(decide(self.c_done, pr=again, handled=handled).events, [st.ci_key("0123456789ab", ["A@2026-12-15T10:00:00Z"])])
        # A failure with no start time is an item of its own: new while no round saw it, handled after.
        sonar = {"__typename": "StatusContext", "context": "sonar", "state": "ERROR"}
        untimed = pr(checks={"failed": ["sonar"], "pending": []}, rollup=[sonar])
        self.assertEqual(decide(self.c_done, pr=untimed, handled=handled).events, [st.ci_key("0123456789ab", ["sonar@"])])
        # ... and it does not hide behind a timed failure still red beside it, nor re-launch once that one passes.
        a_and_sonar = pr(checks={"failed": ["A", "sonar"], "pending": []}, rollup=[both["rollup"][0], sonar])
        self.assertEqual(decide(self.c_done, pr=a_and_sonar, handled=handled).events, [st.ci_key("0123456789ab", ["A@2026-12-15T08:00:00Z", "sonar@"])])
        handled_both = {st.ci_key("0123456789ab", ["A@2026-12-15T08:00:00Z", "sonar@"])}
        self.assertEqual(decide(self.c_done, pr=untimed, handled=handled_both).action, "wait")
        # Any unseen item counts, wherever it sorts: A re-run and failing beside B's handled failure.
        a_again_b = pr(checks={"failed": ["A", "B"], "pending": []},
                       rollup=[{"name": "A", "conclusion": "FAILURE", "startedAt": "2026-12-15T10:00:00Z"}, both["rollup"][1]])
        self.assertEqual(decide(self.c_done, pr=a_again_b, handled=handled).events,
                         [st.ci_key("0123456789ab", ["A@2026-12-15T10:00:00Z", "B@2026-12-15T09:00:00Z"])])
        # The items are per head: the same start time at a new head is its own event.
        self.assertEqual(decide({**self.c_done, "head": "fedcba9876543210"}, pr=pr(head="fedcba9876543210", **{
            k: a_left[k] for k in ("checks", "rollup")}), handled=handled).action, "launch")

    def test_review_and_conflict_go_at_once_in_one_session(self):
        d = decide(self.c_done, pr=pr(mergeable="CONFLICTING", threads=3,
                                      checks={"failed": [], "pending": ["Linux"]}), newest_review="2026-12-14T20:00:00Z")
        self.assertEqual(d.events, ["conflict:0123456789ab", "review:2026-12-14T20:00:00Z"])
        self.assertIn("3 unresolved", d.text)

    def test_a_handled_event_is_not_launched_again(self):
        handled = {"review:2026-12-14T20:00:00Z"}
        self.assertEqual(decide(self.c_done, pr=pr(threads=2), newest_review="2026-12-14T20:00:00Z", handled=handled).action, "wait")

    def test_threads_without_a_review_and_a_review_without_threads_wait(self):
        self.assertEqual(decide(self.c_done, pr=pr(threads=2)).action, "wait")
        self.assertEqual(decide(self.c_done, pr=pr(), newest_review="2026-12-14T20:00:00Z").action, "wait")

    def test_gpu_grant_only_for_a_stage_that_holds_for_it(self):
        grant = "2026-12-14T23:05:00+01:00"
        self.assertEqual(decide(self.c_done, pr=pr(), gpu_grant=grant).action, "wait")
        d = decide({**self.c_done, "holds": "gpu pc correctness"}, pr=pr(), gpu_grant=grant)
        self.assertEqual((d.action, d.events), ("launch", [f"gpu:{grant}"]))
        later = decide({**self.c_done, "holds": "gpu pc timing"}, pr=pr(), gpu_grant="2026-12-15T23:00:00+01:00",
                       handled={f"gpu:{grant}"})
        self.assertEqual(later.action, "launch")  # a second grant at the same head

    def test_a_timing_grant_is_for_measuring_only(self):
        # #2082: #2059's worker spent 25+ min of its 120-min timing grant linking the editor.
        grant = "2026-12-14T23:05:00+01:00"
        timing = decide({**self.c_done, "holds": "gpu pc timing"}, pr=pr(), gpu_grant=grant).text
        self.assertIn("Timing grant: measure only, with binaries `fleet.py gpu ready` passes, from within "
                      f"{st.TIMING_START_MINUTES} minutes of the ack", timing)
        # Every requeue names the binaries.
        self.assertIn(f"--minutes <N> --ready <the binaries its status line names> --after-grant {grant}`", timing)
        self.assertEqual(timing.count("fleet.py gpu claim"), timing.count("--ready <the binaries"))
        # A grant before the PR carries the same rule.
        early = decide({"stage": "A", "status": "done", "next": "B", "head": "a" * 40, "holds": "gpu pc timing"},
                       pr=None, gpu_grant=grant).text
        self.assertLess(early.index("Timing grant: measure only"), early.index("No PR yet"))
        correctness = decide({**self.c_done, "holds": "gpu pc correctness"}, pr=pr(), gpu_grant=grant).text
        self.assertNotIn("timing grant", correctness)
        self.assertNotIn("--ready", correctness)
        # The round's timing branch, which the event points to.
        section = grant_round_section()
        self.assertIn("**A timing grant is for measuring only:** compile and link nothing while it holds. In an "
                      "older worktree's timing round, before (f) runs a cell, `fleet.py gpu ready` on the binaries the line names after `measures` must exit 0, "
                      "and the first measurement starts within 2 minutes of the ack", section)
        self.assertIn("run no cell, release at once, build and verify the binaries after the release, then queue the "
                      "claim again as the last step with `--ready` naming them", section)
        # #2158: a claim whose clock starts with `gpu start` checks its binaries first, while builds still run.
        started = decide({**self.c_done, "holds": "gpu pc timing"}, pr=pr(), gpu_grant=grant, gpu_start=True).text
        self.assertLess(started.index("`fleet.py gpu ready` on its binaries first"), started.index("then the start"))
        self.assertLess(section.index("1. `fleet.py gpu ready`"), section.index("2. The event's start command"))
        for code in ("**0**: measure now", "**3**, not quiet", "**4**, it no longer fits", "**1**, this grant no longer holds"):
            self.assertIn(code, section)

    def test_the_grant_names_the_claim_that_gpu_release_takes(self):
        grant = "2026-12-14T23:05:00+01:00"
        holding = {**self.c_done, "holds": "gpu pc correctness"}
        rel = f"`fleet.py gpu release x-check --grant {grant}`"
        self.assertIn(rel, decide(holding, pr=pr(), gpu_grant=grant, gpu_claim="x-check").text)
        self.assertIn(f"`fleet.py gpu release x --grant {grant}`", decide(holding, pr=pr(), gpu_grant=grant).text)
        # The grant was read from a ledger a release may have changed: the session confirms it first,
        # with the commands the event fills in, and the branches of task-loop.md's grant round.
        text = decide(holding, pr=pr(), gpu_grant=grant, gpu_claim="x-check").text
        self.assertIn(f"granted (grant `{grant}`): run {st.grant_round_ref()}", text)
        self.assertLess(text.index(f"ack `fleet.py gpu ack x-check --grant {grant}`"), text.index(f"release {rel}"))
        self.assertLess(text.index(f"release {rel}"), text.index("requeue `"))
        # Every release names the grant, so it never acts on a replacement grant of the same slug.
        self.assertEqual(text.count("`fleet.py gpu release x-check`"), 0)
        self.assertEqual(text.count("`fleet.py gpu release x-check --grant"), text.count("fleet.py gpu release"))
        # The requeue: a side claim keeps its worktree, never `--wait`, never renews a holder.
        self.assertIn(f"`fleet.py gpu claim x-check --for x --on pc --kind correctness --minutes <N> "
                      f"--after-grant {grant}`", text)
        self.assertEqual(text.count("fleet.py gpu claim"), text.count(f"--after-grant {grant}`"))
        self.assertNotIn("--wait", text)
        own = decide(holding, pr=pr(), gpu_grant=grant).text  # the worktree's own claim needs no --for
        self.assertIn("`fleet.py gpu claim x --on pc", own)
        self.assertNotIn("--for", own)
        self.assertNotIn("{", text)  # every placeholder filled
        self.assertNotIn("status: blocked", text)
        early = decide({**self.a_done, "holds": "gpu pc correctness"}, gpu_grant=grant, gpu_claim="x-check")
        self.assertIn(rel, early.text)
        self.assertIn("`fleet.py gpu claim x-check --for x --on pc", early.text)  # the pre-PR route keeps --for too

    def test_the_grant_round_branches_are_in_the_loop_doc(self):
        # 2026-12-19: the branches, inline in the event, made the goal ~6450 characters; /goal refused it
        # and four grant rounds idled. They live in task-loop.md now; each rule the event once carried
        # is checked there, in its branch, in order.
        section = grant_round_section()
        head, rest = section.split("**(a)**", 1)
        a, rest = rest.split("**(b)**", 1)
        b, rest = rest.split("**(c)**", 1)
        c, rest = rest.split("**(d)**", 1)
        d_, rest = rest.split("**(e)**", 1)
        e, rest = rest.split("**(f)**", 1)
        f, tail = rest.split("Around every branch:", 1)
        self.assertIn("Run the ack, then `fleet.py gpu status --no-ack`, and take the first branch, in this order, "
                      "that matches", head)
        self.assertIn("The status does not list `<claim>` itself as holding", a)
        self.assertIn("another claim of this worktree does not count", a)
        self.assertIn("run no cell; queue the claim again", a)
        self.assertIn("the line does not read `grant <grant>`", b)
        self.assertIn("the ack failed, or the line names another kind than `holds:`", b)
        self.assertIn("run no cell, and neither release nor queue it again", b)
        self.assertIn("The ack exits 0, the line reads `grant <grant>` and says `reserved between runs`", c)
        self.assertIn("run no cell, and release, extend or queue nothing", c)
        self.assertIn("As (c) but the line says `WAITING`, or `gpu status --no-ack` warns that it cannot tell whether "
                      "builds still run", d_)
        self.assertIn("run no cell; release at once and queue the claim again", d_)
        self.assertIn("less time left than the cells need: `fleet.py gpu extend <claim> --grant <grant> --minutes N`", e)
        self.assertIn("read `gpu status --no-ack` again and take the branch it matches now", e)
        self.assertIn("(e) a second time runs no cell, releases at once and queues the claim again", e)
        self.assertIn("Exit 4 (refused): run no cell, release at once, queue the claim again", e)
        self.assertIn("Exit 1, the extension left the claim untouched: run no cell; if its message says reserved "
                      "between runs, queue nothing, as in (c); otherwise (the claim is gone, or holds under another "
                      "grant) queue the claim again", e)
        self.assertIn("the time the cells need: run the GPU cells `STATE.md` owes, then release at once and write "
                      "`holds: none`", f)
        self.assertEqual(section.count("run the GPU cells"), 1)  # only (f) runs them
        self.assertIn("Handle the round's other events in every branch.", tail)
        self.assertIn("A claim this round still holds under its own grant, not reserved, and cannot use is released "
                      "at once, before the other work", tail)
        self.assertIn("Queuing the claim again is the round's last step", tail)
        self.assertIn("Exit 4 (a timing run that no longer fits before 08:00): add `--not-before 23:00`", tail)
        self.assertIn("the slug still holds this grant, then release and queue again; it holds under another grant "
                      "or is reserved between runs, then queue nothing", tail)
        self.assertIn("Every extend and release of the round carries `--grant <grant>`", tail)
        self.assertIn("Any `--grant` command that exits 1 because the claim is reserved between runs ends the round's "
                      "GPU part as (c) does: no cell, nothing queued", tail)
        self.assertIn("**After any branch that ran no cell**, keep `holds:` and leave the cells owed", tail)

    def test_a_gpu_hold_keeps_the_closing_gate_off(self):
        holding = {**self.c_done, "holds": "gpu pc timing"}
        d = decide(holding, pr=pr(gate=True), gpu_pending="queued")
        self.assertEqual(d.action, "wait")
        self.assertIn("GPU claim queued", d.text)
        d = decide(holding, pr=pr(gate=True), gpu_pending="held, waiting for 1 build still running (y)")
        self.assertEqual(d.action, "wait")
        grant = "2026-12-14T23:05:00+01:00"
        d = decide(holding, pr=pr(gate=True), gpu_grant=grant)
        self.assertEqual(d.events, [f"gpu:{grant}"])  # the cells first, not the gate beside them
        d = decide(holding, pr=pr(gate=True), gpu_grant=grant, handled={f"gpu:{grant}"})
        self.assertEqual(d.action, "wait")  # its round ran but STATE.md still holds: no gate yet
        d = decide(holding, pr=pr(gate=True))
        self.assertEqual(d.action, "report")  # a hold the ledger has no claim for is said, not waited on
        self.assertIn("does not have", d.text)
        self.assertEqual(decide({**holding, "holds": "none"}, pr=pr(gate=True)).events, ["gate:0123456789ab"])
        self.assertIn("`next: done` while `holds:` names the GPU",
                      " ".join(st.state_problems({**holding, "next": "done"})))

    def test_a_claim_queued_before_the_pr_lets_the_route_go_on(self):
        # task-loop 2c: the grant interrupts B or C when it comes; the queue does not stop them.
        d = decide({**self.a_done, "holds": "gpu pc timing"}, gpu_pending="queued")
        self.assertEqual((d.action, d.stage), ("launch", "B"))

    def test_a_claim_that_ran_out_before_its_round_needs_a_person(self):
        d = decide({**self.c_done, "holds": "gpu pc timing"}, pr=pr(), gpu_problem="GPU claim `x` ran out at 08:00")
        self.assertEqual((d.action, d.text), ("report", "GPU claim `x` ran out at 08:00"))
        self.assertEqual(decide(self.c_done, pr=pr(), gpu_problem="ran out").action, "wait")  # no hold: not its claim

    def test_no_pr_for_stage_d_needs_a_look(self):
        self.assertEqual(decide(self.c_done).action, "report")

    def test_a_gpu_grant_before_the_pr_goes_first_and_keeps_next(self):
        grant = "2026-12-14T23:05:00+01:00"
        for nxt, back in (("B", "B"), ("C", "C"), ("D", "B")):  # A stopped for the box (task-loop 2c), no PR yet
            a_waiting = {**self.a_done, "next": nxt, "holds": "gpu pc correctness"}
            d = decide(a_waiting, gpu_grant=grant)
            self.assertEqual((d.action, d.stage, d.events), ("launch", "D", [f"gpu:{grant}"]), nxt)
            self.assertIn(f"`next: {back}`", d.text)  # without a PR, `next: D` would wait for an event forever
            self.assertEqual(d.text.count("`next: "), 1, d.text)  # one instruction, not "write X, not X"
            self.assertIn("do not push", d.text)
        for nxt in ("B", "C"):  # an open PR sent back to B or C: the grant still goes first, and it may push
            d = decide({**self.c_done, "next": nxt, "holds": "gpu pc correctness"}, pr=pr(), gpu_grant=grant)
            self.assertEqual((d.action, d.stage, d.events), ("launch", "D", [f"gpu:{grant}"]), nxt)
            self.assertIn(f"`next: {nxt}`", d.text)
            self.assertNotIn("No PR exists", d.text)
            self.assertNotIn("do not push", d.text)
            self.assertIn("Push once and write", d.text)
        after = decide({**self.a_done, "holds": "gpu pc correctness"}, gpu_grant=grant, handled={f"gpu:{grant}"})
        self.assertEqual((after.action, after.stage), ("launch", "B"))  # the grant handled: back on the route
        self.assertEqual(decide({**self.a_done, "next": "D"}, gpu_grant=grant).action, "report")  # no hold: no grant

    def test_the_state_a_pre_pr_gpu_round_writes_is_valid_and_resumes_the_route(self):
        grant = "2026-12-14T23:05:00+01:00"
        for back in ("B", "C"):  # what the round above was told to write: stage D, no PR, the stage it interrupted
            written = {"stage": "D", "status": "done", "next": back, "head": "fedcba9876543210", "holds": "none"}
            self.assertEqual(st.state_problems(written), [], back)
            d = decide(written, gpu_grant=grant, handled={f"gpu:{grant}", "stage:B:0123456789ab"})
            # The round committed: the findings were for 0123456789ab, so C waits for B on the new head.
            self.assertEqual((d.action, d.stage, d.events), ("launch", "B", ["stage:B:fedcba987654"]), back)
            d = decide(written, gpu_grant=grant, findings_ready=True,
                       handled={f"gpu:{grant}", "stage:B:0123456789ab", "stage:B:fedcba987654"})
            self.assertEqual((d.action, d.stage, d.events),
                             ("advance", "C", []) if back == "B" else ("launch", "C", ["stage:C:fedcba987654"]), back)
        for nxt in ("D", "done"):  # any other stage D still needs its PR
            self.assertIn("stage D has no `pr:` number",
                          st.state_problems({"stage": "D", "status": "done", "next": nxt, "head": "a"}), nxt)
        self.assertIn("stage C has no `pr:` number", st.state_problems({"stage": "C", "status": "done", "next": "B", "head": "a"}))

    def test_a_coderabbit_answer_that_leaves_its_thread_open_is_an_event(self):
        bots = {"coderabbitai", "coderabbitai[bot]"}

        def thread(*comments, resolved=False):
            return {"isResolved": resolved, "comments": {"nodes": [{"author": {"login": a}, "createdAt": t} for a, t in comments]}}
        answered = thread(("coderabbitai", "2026-12-14T23:10:46Z"), ("drsnuggles8", "2026-12-14T23:18:46Z"),
                          ("coderabbitai", "2026-12-14T23:24:01Z"))
        threads = [
            answered,
            thread(("coderabbitai", "2026-12-14T23:10:46Z"), ("drsnuggles8", "2026-12-14T23:19:07Z"),
                   ("coderabbitai", "2026-12-14T23:23:55Z")),
            thread(("coderabbitai", "2026-12-14T23:30:00Z")),  # the review's own comment: the review event
            thread(("coderabbitai", "2026-12-14T23:10:46Z"), ("drsnuggles8", "2026-12-14T23:19:00Z"),
                   ("coderabbitai", "2026-12-14T23:40:00Z"), resolved=True),  # answered and resolved
            thread(("coderabbitai", "2026-12-14T23:10:46Z"), ("drsnuggles8", "2026-12-14T23:45:00Z")),  # our word last
        ]
        since = "2026-12-14T23:00:00+00:00"  # the last D round started before the answers
        self.assertEqual(st.newest_open_reply(threads, bots, since), "2026-12-14T23:24:01Z")
        self.assertIsNone(st.newest_open_reply(threads, bots, "2026-12-14T23:25:00+00:00"))  # that round saw them
        self.assertIsNone(st.newest_open_reply([threads[2]], bots, None))
        d = decide(self.c_done, pr=pr(threads=2), newest_review="2026-12-14T23:10:46Z",
                   newest_reply="2026-12-14T23:24:01Z", handled={"review:2026-12-14T23:10:46Z"})
        self.assertEqual((d.action, d.stage, d.events), ("launch", "D", ["reply:2026-12-14T23:24:01Z"]))
        self.assertIn("left the thread open", d.text)
        again = decide(self.c_done, pr=pr(threads=2), newest_reply="2026-12-14T23:24:01Z",
                       handled={"reply:2026-12-14T23:24:01Z"})
        self.assertEqual(again.action, "wait")  # never twice for the same answer
        self.assertEqual(decide(self.c_done, pr=pr(threads=0), newest_reply="2026-12-14T23:24:01Z").action, "wait")

    def test_the_reply_floor_is_the_newest_round_told_to_work_the_threads(self):
        runs = [{"stage": "C", "events": ["stage:C:0123"], "started": "2026-12-14T21:00:00+00:00"},
                {"stage": "D", "events": ["review:2026-12-14T23:10:46Z"], "started": "2026-12-14T23:12:10+00:00"},
                {"stage": "D", "events": ["ci:0123:x"], "started": "2026-12-14T23:40:00+00:00"}]
        self.assertEqual(st.thread_round_start(runs), "2026-12-14T23:12:10+00:00")  # the CI round read no thread
        # A hand-run --event round may be about anything: it does not move the floor past an answer it never read.
        self.assertEqual(st.thread_round_start(runs + [{"stage": "D", "events": ["manual:t"], "started": "t"}]),
                         "2026-12-14T23:12:10+00:00")
        self.assertIsNone(st.thread_round_start(runs[:1]))

    def test_consecutive_rounds_in_the_same_second_are_told_apart(self):
        # `started` has whole seconds: D1 wrote STATE.md at 22:00:00.3, D2 was launched at 22:00:00.8.
        d1_write = st.state_stamp(b"stage: D\nstatus: done\n", 1797285600_300000000)
        d2 = {"stage": "D", "events": ["reply:x"], "started": "2026-12-14T22:00:00+00:00",
              "ended": "2026-12-14T22:20:00+00:00", "state_before": d1_write}
        d_state = {**self.c_done, "stage": "D"}
        mtime = datetime.fromisoformat(d2["started"]).timestamp() + 0.3  # by mtime alone, D1's write passes for D2's
        self.assertIn("stage D (reply:x) ended without writing STATE.md", st.interrupted_run([d2], d_state, mtime, d1_write))
        d2_write = st.state_stamp(b"stage: D\nstatus: done\n", 1797286800_000000000)  # same bytes, a later write
        self.assertIsNone(st.interrupted_run([d2], d_state, mtime, d2_write))
        self.assertIsNotNone(st.interrupted_run([{**d2, "state_before": None}], d_state, None, None))  # never written
        self.assertIsNone(st.interrupted_run([{**d2, "state_before": None}], d_state, mtime, d2_write))  # first write

    def test_a_round_that_ended_without_writing_state_needs_a_look(self):
        started = "2026-12-14T22:00:00+00:00"
        at = datetime.fromisoformat(started).timestamp()
        d_run = {"stage": "D", "events": ["ci:0123456789ab:x"], "started": started, "ended": "2026-12-14T22:30:00+00:00"}
        why = st.interrupted_run([d_run], self.c_done, at - 60)  # C's STATE.md, older than the D launch
        self.assertIn("stage D (ci:0123456789ab:x) ended without writing STATE.md", why)
        d = decide(self.c_done, pr=pr(), handled={"ci:0123456789ab:x"}, interrupted=why)
        self.assertEqual(d.action, "report")
        self.assertIsNone(st.interrupted_run([d_run], {**self.c_done, "stage": "D"}, at + 60))  # D handed over
        self.assertIsNotNone(st.interrupted_run([d_run], self.c_done, at + 60))  # a write that names C is not D's
        self.assertIsNone(st.interrupted_run([{**d_run, "ended": None}], self.c_done, at - 60))  # still running
        self.assertIsNone(st.interrupted_run([{**d_run, "stage": "B"}], self.c_done, None))  # B: FINDINGS.md decides

    def test_over_quota_defers(self):
        d = decide(self.a_done, quota_ok=False)
        self.assertEqual(d.action, "wait")
        self.assertTrue(d.text.startswith("deferred"))


class UsageTest(unittest.TestCase):
    def test_claude_meter(self):
        m = st.claude_meter({"saved_at": 1797284412, "rate_limits": {"five_hour": {"used_percentage": 2, "resets_at": 1797298800},
                                                                       "seven_day": {"used_percentage": 96, "resets_at": 1797537600}}})
        self.assertEqual((m.five_hour, m.weekly), (2, 96))
        self.assertTrue(m.over(now=1797290000))  # before both resets: the test must not expire with the fixture
        self.assertIsNotNone(st.claude_meter(None).error)

    def test_codex_meter_takes_the_newest_non_null_rate_limits(self):
        lines = [
            json.dumps({"timestamp": "2026-12-14T10:00:00Z", "payload": {"type": "token_count", "rate_limits": {
                "primary": {"used_percent": 50.0, "window_minutes": 10080, "resets_at": 1797671075}}}}),
            json.dumps({"timestamp": "2026-12-14T11:00:00Z", "payload": {"type": "token_count", "rate_limits": {
                "primary": {"used_percent": 93.0, "window_minutes": 10080, "resets_at": 1797671075},
                "secondary": {"used_percent": 12.0, "window_minutes": 300, "resets_at": 1797300000}}}}),
            json.dumps({"timestamp": "2026-12-14T12:00:00Z", "payload": {"type": "token_count", "rate_limits": None}}),
        ]
        m = st.codex_meter(lines)
        self.assertEqual((m.weekly, m.five_hour), (93.0, 12.0))
        self.assertIsNotNone(st.codex_meter(lines[2:]).error)

    def test_codex_meter_skips_another_limits_nulls(self):
        # 2026-12-19: Codex at 100 % weekly logged a `premium` limit with both windows null after it;
        # the meter read empty (under its line) and the fix review went to Codex, which refused.
        weekly = json.dumps({"timestamp": "2026-12-19T11:32:08Z", "payload": {"type": "token_count", "rate_limits": {
            "limit_id": "codex", "primary": {"used_percent": 100.0, "window_minutes": 10080, "resets_at": 1797891181},
            "secondary": None}}})
        premium = json.dumps({"timestamp": "2026-12-19T11:33:50Z", "payload": {"type": "token_count", "rate_limits": {
            "limit_id": "premium", "primary": None, "secondary": None, "credits": {"has_credits": False}}}})
        m = st.codex_meter([weekly, premium])
        self.assertEqual((m.weekly, m.error), (100.0, None))
        self.assertTrue(m.over(now=1797680100))  # after both log lines, before the reset
        self.assertIsNotNone(st.codex_meter([premium]).error)
        import tempfile, os, time
        with tempfile.TemporaryDirectory() as tmp:
            older, newer = Path(tmp) / "a.jsonl", Path(tmp) / "b.jsonl"
            older.write_text(weekly + "\n", encoding="utf-8")
            newer.write_text(premium + "\n", encoding="utf-8")
            now = time.time()
            os.utime(older, (now - 60, now - 60))
            self.assertEqual(st.codex_meter(fleet.newest_codex_lines(Path(tmp))).weekly, 100.0)

    def test_agy_usage_reports_remaining_so_the_meter_inverts_it(self):
        text = ("Gemini Models\tWeekly Limit Remaining\t53%\t2026-12-21T10:48:53Z\n"
                "Gemini Models\tFive Hour Limit Remaining\t87%\t2026-12-15T01:48:53Z\n"
                "Claude and GPT models\tWeekly Limit Remaining\t62%\t2026-12-21T17:17:11Z\n"
                "Claude and GPT models\tFive Hour Limit Remaining\t4%\t\n")
        gemini, claude = st.agy_meters(text)
        self.assertEqual((gemini.name, gemini.weekly, gemini.five_hour), ("agy-gemini", 47.0, 13.0))
        self.assertEqual((claude.name, claude.weekly, claude.five_hour), ("agy-claude", 38.0, 96.0))
        self.assertTrue(claude.over())
        self.assertTrue(all(m.error for m in st.agy_meters("error: not signed in")))

    def test_a_passed_reset_reads_zero_so_a_stale_meter_cannot_lock_a_provider_out(self):
        m = st.Meter("codex", weekly=96.0, weekly_reset_at=1000.0)
        self.assertTrue(m.over(now=999.0))
        self.assertFalse(m.over(now=1001.0))
        self.assertEqual(m.used("weekly", now=1001.0), 0.0)

    def test_agy_review_reads_the_pool_of_its_model(self):
        meters = {"agy-claude": st.Meter("agy-claude", 97, None, 40, None), "agy-gemini": st.Meter("agy-gemini", 10, None, 20, None)}
        self.assertIn("agy-claude is over its quota line", st.review_block("agy", meters["agy-claude"]))
        self.assertIsNone(st.review_block("agy", meters["agy-gemini"]))
        self.assertIsNone(st.review_block("agy", None))  # an unread meter does not block

    def test_meter_for_agy_follows_the_model_pool(self):
        self.assertEqual(st.meter_for("agy", "claude-opus-5-5-medium"), "agy-claude")
        self.assertEqual(st.meter_for("agy", "gemini-4-neon-medium"), "agy-gemini")
        self.assertEqual(st.meter_for("codex", None), "codex")

    def test_table_has_one_row_per_meter(self):
        table = st.usage_table([st.Meter("claude", 5, None, 80, None, "Mon 22:49"), st.Meter("codex", error="none")])
        self.assertEqual(len(table.splitlines()), 3)
        self.assertIn("80%", table)


class LedgerTest(unittest.TestCase):
    def test_claude_units_count_each_message_once(self):
        usage = {"input_tokens": 10, "cache_read_input_tokens": 1000, "output_tokens": 2}
        lines = [json.dumps({"type": "assistant", "message": {"id": "m1", "usage": usage}})] * 2
        lines.append(json.dumps({"type": "user", "message": {"content": "x"}}))
        self.assertAlmostEqual(st.claude_units(lines), 10 + 100 + 10)

    def test_codex_tokens_take_the_last_total(self):
        lines = [json.dumps({"payload": {"info": {"total_token_usage": {"input_tokens": n}}}}) for n in (1, 5)]
        self.assertEqual(st.codex_tokens(lines), {"input_tokens": 5})
        self.assertIsNone(st.codex_tokens(["{}"]))

    def test_stage_rows_and_quota_delta(self):
        runs = [{"stage": "A", "provider": "claude", "model": "claude-opus-5-5", "effort": "high", "events": ["stage:A"],
                 "started": "2026-12-14T10:00:00+00:00", "ended": "2026-12-14T11:30:00+00:00", "meter": "claude",
                 "usage_before": {"claude": 60.0}, "usage_after": {"claude": 63.5}, "tokens": "40.0 M units"},
                {"stage": "B", "provider": "codex", "started": "2026-12-14T11:31:00+00:00"}]
        rows = st.stage_rows(runs)
        self.assertIn("1.50", rows[1])
        self.assertIn("+3.5 pt wk", rows[1])
        self.assertIn("running", rows[2])
        self.assertEqual(st.review_density(12, 4000), "3.0")
        ledger = {}
        st.add_fix_review(ledger, "s", "0123456789abcdef", " self: 1, neon: 2, fixed: 3 ", "2026-12-15T10:00:00+01:00")
        st.add_fix_review(ledger, "s", "fedcba9876543210", "self: 0, neon: 0, fixed: 0", "2026-12-15T11:00:00+01:00")
        self.assertEqual(st.fix_review_rows(ledger["fix_reviews"]["s"]),
                         ["fix review 0123456789ab (2026-12-15T10:00:00+01:00): self: 1, neon: 2, fixed: 3",
                          "fix review fedcba987654 (2026-12-15T11:00:00+01:00): self: 0, neon: 0, fixed: 0"])
        with self.assertRaises(ValueError):
            st.add_fix_review(ledger, "s", "abc", "  ", "now")
        self.assertEqual(len(ledger["fix_reviews"]["s"]), 2)
        self.assertEqual(st.review_density(1, 0), "?")


class RunLifecycleTest(unittest.TestCase):
    """fleet.py's side: when a stage run counts as finished, and B's findings hand-off."""

    def setUp(self):
        import tempfile
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.run = {"stage": "D", "provider": "claude", "background": True, "session_id": "abc12345",
                    "started": "2026-12-14T22:00:00+00:00"}

    def tearDown(self):
        self.tmp.cleanup()

    def test_whole_loop_shares_ownership_checks_and_launch_lock(self):
        import io
        from unittest import mock
        args = mock.Mock(slug="x", stage=None, dry_run=False, ignore_hold=False, event=None)
        tree = mock.Mock(branch="feature/x", path=str(self.root), status="incomplete-standby")
        (self.root / "HANDOVER.md").write_text("**Opus 5.5, effort high**")
        pending = fleet.pending_launch(self.root, "x")
        pending.parent.mkdir()
        ledger = self.root / "ledger.json"
        run = dict(stage="A", pid=42, provider="codex")
        fleet.save(ledger, {"stages": {"x": [run]}})
        with (mock.patch.object(fleet, "fleet_dir", return_value=self.root),
              mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
              mock.patch.object(fleet.ws, "classify"),
              mock.patch.object(fleet, "sessions", return_value=[]) as sessions,
              mock.patch.object(fleet, "process_alive", return_value=True),
              mock.patch.object(fleet, "claude_exe", return_value="claude"),
              mock.patch.object(fleet, "ensure_mcp_approval", return_value="ok"),
              mock.patch.object(fleet, "start_claude_bg", return_value=(0, "abc", None, "busy")) as start,
              mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
            def launch():
                return fleet.cmd_launch(args, str(REPO), "o/r")

            self.assertEqual(launch(), 1)
            run["ended"] = "t"
            fleet.save(ledger, {"stages": {"x": [run]}})
            pending.touch()
            self.assertEqual(launch(), 1)
            pending.unlink()
            for status in ("busy", "blocked", "idle"):
                sessions.return_value = [dict(cwd=tree.path, status=status)]
                self.assertEqual(launch(), 1)
            sessions.return_value = [dict(cwd=tree.path, status="stopped")]
            with fleet.dispatch_lock(self.root), mock.patch.object(fleet.time, "monotonic", side_effect=[0, 601]):
                self.assertEqual(launch(), 1)
            start.assert_not_called()
            with mock.patch.object(fleet, "extract_goal", return_value="/goal " + "\U0001F642" * 2001):
                self.assertEqual(launch(), 1)  # 2001 code points, 4002 UTF-16 units: over Claude Code's limit
            start.assert_not_called()
            self.assertEqual(launch(), 0)
            start.assert_called_once()
            self.assertEqual(start.call_args.kwargs, {"goal": True})  # it settles on the goal's answer
            self.assertFalse(pending.exists())
            self.assertEqual(fleet.load(ledger, {})["launches"]["x"]["session_id"], "abc")

    def test_operator_commands_refuse_lock_timeout_before_selecting_targets(self):
        import io
        from unittest import mock
        args = mock.Mock(slug="x", after_pr=[], note="pause", all=True, handoff_file=None, dry_run=False)
        with (mock.patch.object(fleet, "fleet_dir", return_value=self.root),
              mock.patch.object(fleet, "sessions") as sessions, fleet.dispatch_lock(self.root)):
            for action, params in ((fleet.cmd_hold, (args, "base", "o/r")), (fleet.cmd_release, (args, "base", "o/r")),
                                   (fleet.cmd_pause, (args, "base", "o/r")), (fleet.resume_one, ("base", "x", args))):
                with (mock.patch.object(fleet.time, "monotonic", side_effect=[0, 601]),
                      mock.patch("sys.stderr", io.StringIO()) as err):
                    self.assertEqual(action(*params), 1)
                    self.assertIn("dispatch.lock", err.getvalue())
            sessions.assert_not_called()
        self.assertFalse((self.root / "ledger.json").exists())

    def test_unexpected_usage_shape_does_not_prevent_run_completion(self):
        from unittest import mock
        run = dict(stage="D", provider="claude", session_uuid="id")
        project = self.root / fleet.project_dir_name(str(self.root))
        project.mkdir()
        (project / "id.jsonl").write_bytes(b'\xff\n{"type":"assistant","message":{"usage":null}}\n')
        with mock.patch.object(fleet, "CLAUDE_PROJECTS", self.root):
            lines, _ = fleet.finalize_runs({"stages": {"x": [run]}}, [], [], {"x": str(self.root)})
        self.assertTrue(run["ended"])
        self.assertIsNone(run["tokens"])
        self.assertTrue(any("token data unavailable" in line for line in lines))

    def test_stopped_session_is_neither_a_live_run_nor_a_worktree_owner(self):
        for status in ("stopped", "failed", "finished"):
            session = {"status": status, "id": self.run["session_id"]}
            self.assertFalse(fleet.run_alive(self.run, [session]))
            self.assertFalse(fleet.session_owns_tree(session, [self.run]))

    def test_only_a_definite_start_failure_clears_the_marker(self):
        import io
        from unittest import mock
        pending = self.root / "pending"
        with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()) as errors:
            pending.touch()
            code, *_ = fleet.start_claude_bg([str(self.root / "missing.exe")], str(self.root), pending)
            self.assertEqual(code, 1)
            self.assertFalse(pending.exists())
            pending.touch()
            code, *_ = fleet.start_claude_bg([sys.executable, "-c", "print('no session id')"], str(self.root), pending)
            self.assertEqual(code, 1)
            self.assertTrue(pending.exists())
            self.assertIn(str(pending), errors.getvalue())
            with mock.patch.object(fleet, "CLAUDE_COMMAND_SECONDS", 0.1):
                code, *_ = fleet.start_claude_bg([sys.executable, "-c", "import time; time.sleep(20)"], str(self.root), pending)
                self.assertEqual(code, 1)
            self.assertTrue(pending.exists())

    def test_launcher_cleanup_has_its_own_deadline_and_keeps_the_marker(self):
        import subprocess
        from unittest import mock
        pending = self.root / "pending"
        pending.touch()
        with mock.patch.object(fleet.subprocess, "Popen") as start:
            child = start.return_value
            child.wait.side_effect = subprocess.TimeoutExpired("claude", 1)
            with self.assertRaisesRegex(RuntimeError, "cleanup failed"):
                fleet.claude_command(["claude", "--bg"], timeout=1, pending=pending)
            child.kill.assert_called_once()
            self.assertEqual(child.wait.call_args_list, [mock.call(timeout=1), mock.call(timeout=5)])
            self.assertTrue(pending.exists())

    def test_failed_session_discovery_cannot_finalize_a_predecessor(self):
        import io
        import subprocess
        from unittest import mock
        tree = mock.Mock(branch="feature/x", path=str(self.root), status="incomplete-dirty")
        ledger = {"stages": {"x": [{**self.run, "stage": "A"}]}}
        fleet.save_ledger(self.root, ledger)
        with (mock.patch.object(fleet, "fleet_dir", return_value=self.root),
              mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
              mock.patch.object(fleet.ws, "classify") as classify,
              mock.patch("sys.stderr", io.StringIO()),
              mock.patch.object(fleet, "gather_view", return_value={}),
              mock.patch.object(fleet, "claude_exe", return_value="claude"),
              mock.patch.object(fleet, "claude_command") as command,
              mock.patch.object(fleet, "finalize_runs") as finalize):
            for code, output in [(1, "[]"), (0, "null"), (0, ""), (0, "[{}]"),
                                 (0, '[{"cwd":"elsewhere","id":"abc12345"}, {"id":"missing-cwd"}]')]:
                command.return_value = subprocess.CompletedProcess([], code, output, "")
                with self.assertRaisesRegex(RuntimeError, "cannot list Claude sessions"):
                    fleet.dispatch("base", "o/r", True, None)
                self.assertGreater(command.call_args.kwargs["timeout"], 0)
                args = mock.Mock(slug="x", stage="A", dry_run=False)
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
            classify.assert_not_called()
            finalize.assert_not_called()
            self.assertEqual(fleet.load_ledger(self.root), ledger)
            command.return_value = subprocess.CompletedProcess([], 0, "[]", "")
            self.assertEqual(fleet.sessions(), [])

    def test_provider_edit_cannot_complete_an_idle_or_interrupted_round(self):
        import io
        from unittest import mock
        idle = [{"id": self.run["session_id"], "status": "idle"}]
        path = self.root / st.STATE_FILE
        path.write_text(st.set_state(STATE, {"stage": "D", "handoff": "previous"}), encoding="utf-8")
        run = {**self.run, "handoff": "current", "state_before": fleet.state_stamp(str(self.root))}
        with (mock.patch.object(fleet, "worktree_for", return_value=mock.Mock(path=str(self.root))),
              mock.patch.object(fleet, "fleet_dir", return_value=self.root),
              mock.patch("sys.stdout", io.StringIO())):
            self.assertEqual(fleet.cmd_state(mock.Mock(slug="x", set=["provider=codex"]), "base", "o/r"), 0)
        ledger = {"stages": {"x": [run]}}
        self.assertEqual(fleet.finalize_runs(ledger, idle, [], {"x": str(self.root)}), ([], []))
        self.assertNotIn("ended", run)
        ended = [{**run, "ended": "t"}]
        self.assertIsNotNone(st.interrupted_run(ended, *fleet.state_snapshot(str(self.root))))
        for marker, status, complete in (("", "done", False), ("current", "working", False),
                                         ("current", "blocked", True), ("current", "done", True)):
            path.write_text(st.set_state(STATE, {"stage": "D", "status": status, "handoff": marker}), encoding="utf-8")
            self.assertEqual(fleet.run_alive(run, idle, str(self.root)), not complete)
            self.assertEqual(st.interrupted_run(ended, *fleet.state_snapshot(str(self.root))) is None, complete)

    def test_an_idle_claude_stage_is_alive_until_it_hands_over(self):
        idle = [{"id": "abc12345", "status": "idle", "state": "idle"}]
        state = self.root / st.STATE_FILE
        self.assertTrue(fleet.run_alive(self.run, idle, str(self.root)))  # waiting on a background build
        state.write_text("stage: D\nstatus: working\n", encoding="utf-8")  # a checkpoint, then a background build
        self.assertTrue(fleet.run_alive(self.run, idle, str(self.root)))
        state.write_text("stage: C\nstatus: done\n", encoding="utf-8")  # fresh, but names another stage
        self.assertTrue(fleet.run_alive(self.run, idle, str(self.root)))
        self.assertTrue(fleet.run_alive(self.run, idle))  # no worktree to read: still alive
        for status in ("done", "blocked"):
            state.write_text(f"stage: D\nstatus: {status}\n", encoding="utf-8")  # written now, after the start
            self.assertFalse(fleet.run_alive(self.run, idle, str(self.root)), status)
        self.assertTrue(fleet.run_alive(self.run, [{"id": "abc12345", "status": "busy"}], str(self.root)))
        self.assertFalse(fleet.run_alive(self.run, [], str(self.root)))  # gone

    def test_an_idle_round_is_not_finished_by_the_previous_rounds_write(self):
        idle = [{"id": "abc12345", "status": "idle", "state": "idle"}]
        state = self.root / st.STATE_FILE
        state.write_text("stage: D\nstatus: done\n", encoding="utf-8")  # the previous D round's hand-off
        run = {**self.run, "started": fleet.now_iso(), "state_before": fleet.state_stamp(str(self.root))}
        self.assertTrue(fleet.run_alive(run, idle, str(self.root)))  # same second, same stage: still not this run's
        state.write_text("stage: D\nstatus: done\nhead: b\n", encoding="utf-8")
        self.assertFalse(fleet.run_alive(run, idle, str(self.root)))

    def test_the_state_snapshot_reads_again_when_a_write_lands_mid_read(self):
        from unittest import mock
        (self.root / st.STATE_FILE).write_text("stage: D\nstatus: done\n", encoding="utf-8")
        real, calls = os.fstat, []

        def moving(fd):
            calls.append(fd)
            result = real(fd)
            if len(calls) == 1:  # the first read's "before": a write moved the file under it
                return os.stat_result((result.st_mode, 0, 0, 0, 0, 0, result.st_size + 1, 0, 0, 0))
            return result
        with mock.patch.object(fleet.os, "fstat", moving), mock.patch.object(fleet.time, "sleep", lambda s: None):
            state, mtime, stamp = fleet.state_snapshot(str(self.root))
        self.assertEqual(len(calls), 4)  # two reads
        self.assertEqual(state["stage"], "D")
        self.assertEqual(stamp, fleet.state_stamp(str(self.root)))
        always = lambda fd: os.stat_result((0,) * 6 + (len(calls.append(fd) or calls),) + (0,) * 3)  # noqa: E731
        with mock.patch.object(fleet.os, "fstat", always), mock.patch.object(fleet.time, "sleep", lambda s: None):
            with self.assertRaises(RuntimeError):
                fleet.state_snapshot(str(self.root))
            idle = [{"id": "abc12345", "status": "idle", "state": "idle"}]
            self.assertTrue(fleet.run_alive(self.run, idle, str(self.root)))  # never closed on a torn read
        self.assertEqual(fleet.state_snapshot(str(self.root / "none")), (None, None, None))

    def test_snapshot_retries_a_cut_utf8_note_and_stamps_the_complete_read(self):
        from unittest import mock
        path = self.root / st.STATE_FILE
        complete = (STATE + "café").encode("utf-8")
        path.write_bytes(complete[:-1])
        with mock.patch.object(fleet.time, "sleep", side_effect=lambda _: path.write_bytes(complete)) as retry:
            state, mtime, stamp = fleet.state_snapshot(str(self.root))
        retry.assert_called_once()
        self.assertEqual(state, st.parse_state(STATE))
        ns = path.stat().st_mtime_ns
        self.assertEqual((mtime, stamp), (ns / 1e9, st.state_stamp(complete, ns)))

    def test_invalid_byte_keeps_an_idle_session_alive_and_prevents_cleanup_until_repaired(self):
        from unittest import mock
        path = self.root / st.STATE_FILE
        idle = [{"id": "abc12345", "status": "idle"}]
        header = b"stage: D\nstatus: done\n\n## Notes\n"
        path.write_bytes(header)
        status = fleet.run_status(self.run, idle, str(self.root))
        self.assertEqual(status.handoff, "done")
        path.write_bytes(header + b"\xff\nmore notes")
        with (mock.patch.object(fleet.time, "sleep"),
              mock.patch.object(fleet, "claude_command", side_effect=AssertionError("unexpected stop"))):
            self.assertTrue(fleet.run_status(self.run, idle, str(self.root)).alive)
            self.assertIn("unreadable", fleet.stop_finished_session("s", self.run, status, str(self.root))[0])
        path.write_bytes(header + b"repaired")
        self.assertEqual(fleet.run_status(self.run, idle, str(self.root)).handoff, "done")

    def success(self, log):
        marker = Path(log + ".ok")
        marker.touch()
        return str(marker)

    def test_failed_publication_and_missing_transcript_do_not_block_other_trees(self):
        from unittest import mock
        runs, paths = {}, {}
        for slug in ("broken", "healthy"):
            tree = self.root / slug
            tree.mkdir()
            paths[slug] = str(tree)
            log = str(tree / "review")
            Path(st.run_findings(log)).write_text("None.", encoding="utf-8")
            runs[slug] = [dict(stage="B", provider="codex", log=log, review_ok=self.success(log))]
        (self.root / "broken" / st.FINDINGS_FILE).mkdir()
        with mock.patch.object(fleet, "stage_tokens", side_effect=[FileNotFoundError("gone"), "123"]):
            lines, _ = fleet.finalize_runs({"stages": runs}, [], [], paths)
        self.assertTrue(all(r[0].get("ended") for r in runs.values()))
        self.assertIsNone(runs["broken"][0]["tokens"])
        self.assertEqual(runs["healthy"][0]["tokens"], "123")
        self.assertTrue(any("broken" in line and "cannot publish" in line for line in lines), lines)
        self.assertEqual((self.root / "healthy" / st.FINDINGS_FILE).read_text(), "None.")

    def test_unavailable_agy_does_not_hide_other_meters(self):
        from unittest import mock
        with (mock.patch.object(fleet, "stage_exes", return_value=EXES),
              mock.patch.object(fleet, "CLAUDE_USAGE", self.root / "absent"),
              mock.patch.object(fleet, "CODEX_SESSIONS", self.root),
              mock.patch.object(fleet.subprocess, "run", side_effect=PermissionError("denied"))):
            meters = {m.name: m for m in fleet.gather_usage(self.root)}
        self.assertTrue({"claude", "codex"} <= meters.keys())
        for name in st.AGY_POOLS.values():
            self.assertIn("denied", meters[name].error)

    def test_findings_count_only_from_the_review_of_this_head(self):
        old, new = str(self.root / "s-B-1"), str(self.root / "s-B-2")
        Path(st.run_findings(old)).write_text("### a.py:1 - bug\n", encoding="utf-8")
        runs = [{"stage": "B", "events": ["stage:B:aaaaaaaaaaaa"], "log": old, "ended": "t"},
                {"stage": "B", "events": ["stage:B:bbbbbbbbbbbb"], "log": new, "ended": "t"}]
        self.assertFalse(fleet.findings_ready(runs, "aaaaaaaaaaaa0000"))  # no proof of exit on old rows
        for run in runs:
            run["review_ok"] = self.success(run["log"])
        self.assertTrue(fleet.findings_ready(runs, "aaaaaaaaaaaa0000"))
        self.assertFalse(fleet.findings_ready(runs, "bbbbbbbbbbbb0000"))  # its own review wrote nothing
        Path(st.run_findings(new)).write_text("None.\n", encoding="utf-8")
        self.assertTrue(fleet.findings_ready(runs, "bbbbbbbbbbbb0000"))
        self.assertFalse(fleet.findings_ready([{**runs[1], "ended": None}], "bbbbbbbbbbbb0000"))  # still running
        self.assertFalse(fleet.findings_ready(runs, None))

    def test_a_preview_finalises_in_memory_and_writes_no_findings(self):
        base = str(self.root / "runs-s-B-1")
        Path(st.run_findings(base)).write_text("### a.py:1 - bug\n", encoding="utf-8")
        (self.root / "s").mkdir()
        ledger = {"stages": {"s": [{"stage": "B", "provider": "codex", "pid": 0, "log": base, "review_ok": self.success(base),
                                    "started": "2026-12-14T22:00:00+00:00"}]}}
        lines, _ = fleet.finalize_runs(ledger, [], [], {"s": str(self.root / "s")}, publish=False)
        self.assertFalse((self.root / "s" / st.FINDINGS_FILE).exists())
        self.assertTrue(ledger["stages"]["s"][0].get("ended"))  # the caller's copy only
        self.assertTrue(any(line.startswith("findings s:") for line in lines))

    def test_a_finished_review_hands_its_findings_to_the_worktree(self):
        base = str(self.root / "runs-s-B-1")
        Path(st.run_findings(base)).write_text("### a.py:1 - bug\n", encoding="utf-8")
        empty_base = str(self.root / "runs-t-B-1")
        Path(st.run_findings(empty_base)).write_text("", encoding="utf-8")
        (self.root / "s").mkdir()
        (self.root / "t").mkdir()
        ledger = {"stages": {"s": [{"stage": "B", "provider": "codex", "pid": 0, "log": base, "review_ok": self.success(base), "started": "2026-12-14T22:00:00+00:00"}],
                             "t": [{"stage": "B", "provider": "codex", "pid": 0, "log": empty_base, "review_ok": self.success(empty_base), "started": "2026-12-14T22:00:00+00:00"}]}}
        lines, _ = fleet.finalize_runs(ledger, [], [], {"s": str(self.root / "s"), "t": str(self.root / "t")})
        self.assertEqual((self.root / "s" / st.FINDINGS_FILE).read_text(encoding="utf-8"), "### a.py:1 - bug\n")
        self.assertFalse((self.root / "t" / st.FINDINGS_FILE).exists())  # a review that wrote nothing hands over nothing
        self.assertTrue(all(r[0].get("ended") for r in ledger["stages"].values()))
        self.assertTrue(any(line.startswith("findings s:") for line in lines))

    def test_a_same_provider_review_is_published_with_its_disclosure_line(self):
        # CodeRabbit on #2101: the goal asked for the line, but findings without it still reached C.
        line = st.same_provider_line("claude", ["codex: over its quota line"])
        for written, label in (("### a.py:1 - bug\n", "left out"), (f"{line}\n\n### a.py:1 - bug\n", "written")):
            base = str(self.root / f"runs-s-B-{label}")
            Path(st.run_findings(base)).write_text(written, encoding="utf-8")
            (self.root / "s").mkdir(exist_ok=True)
            ledger = {"stages": {"s": [{"stage": "B", "provider": "claude", "pid": 0, "log": base,
                                        "review_ok": self.success(base), "review_replaced": line,
                                        "started": "2026-12-14T22:00:00+00:00"}]}}
            fleet.finalize_runs(ledger, [], [], {"s": str(self.root / "s")})
            self.assertEqual((self.root / "s" / st.FINDINGS_FILE).read_text(encoding="utf-8"),
                             f"{line}\n\n### a.py:1 - bug\n", label)
            self.assertEqual(Path(st.run_findings(base)).read_text(encoding="utf-8"),
                             f"{line}\n\n### a.py:1 - bug\n", "C restores the run's own file")
        self.assertIn(f"`{line}`", st.same_provider_note("claude", ["codex: over its quota line"]))

    def test_a_disclosure_that_cannot_be_written_keeps_the_review_from_c(self):
        # CodeRabbit's follow-up on #2101: a findings file readable but not writable was published
        # without the line and its run ended, so C could take it. Now the run stays open and is retried.
        from unittest import mock
        line = st.same_provider_line("claude", ["codex: over its quota line"])
        base = str(self.root / "runs-s-B-ro")
        Path(st.run_findings(base)).write_text("### a.py:1 - bug\n", encoding="utf-8")
        (self.root / "s").mkdir()
        run = {"stage": "B", "provider": "claude", "pid": 0, "log": base, "review_ok": self.success(base),
               "review_replaced": line, "events": ["stage:B:abc"], "started": "2026-12-14T22:00:00+00:00"}
        ledger = {"stages": {"s": [run]}}
        real_write = Path.write_text

        def refuse(path, *args, **kwargs):
            if str(path) == st.run_findings(base):
                raise PermissionError(13, "read-only", str(path))
            return real_write(path, *args, **kwargs)

        with mock.patch.object(Path, "write_text", refuse):
            lines, _ = fleet.finalize_runs(ledger, [], [st.Meter("claude", weekly=1.0)], {"s": str(self.root / "s")})
        self.assertNotIn("ended", run)
        self.assertFalse((self.root / "s" / st.FINDINGS_FILE).exists())
        self.assertFalse(fleet.findings_ready([run], "abc"))
        self.assertTrue(any("cannot add the same-provider line" in x and "retried next pass" in x for x in lines))
        # Fix review: the held run has no process left, so it takes no Claude capacity, and a preview
        # (which writes nothing) keeps it open as the applied pass does.
        self.assertTrue(run["exited_at"])
        run["exited_at"] = exited = "2026-12-19T10:00:00+00:00"  # earlier than any retry pass
        self.assertEqual(fleet.foreground_claude_load(ledger), 0.0)
        self.assertEqual(fleet.foreground_claude_load({"stages": {"s": [dict(run, exited_at=None)]}}), 1.0)
        preview = json.loads(json.dumps(ledger))
        fleet.finalize_runs(preview, [], [], {"s": str(self.root / "s")}, publish=False)
        self.assertNotIn("ended", preview["stages"]["s"][0])
        fleet.finalize_runs(ledger, [], [st.Meter("claude", weekly=50.0)], {"s": str(self.root / "s")})  # writable again
        self.assertEqual(run["ended"], exited, "its wall time ends when it exited, not at the retry")
        self.assertNotIn("exited_at", run)
        self.assertEqual(run["usage_after"], {"claude": 1.0}, "the meters as it exited, not as at the retry")
        self.assertEqual((self.root / "s" / st.FINDINGS_FILE).read_text(encoding="utf-8"),
                         f"{line}\n\n### a.py:1 - bug\n")

    def test_a_same_provider_review_ending_beside_a_running_fix_is_disclosed_for_c(self):
        # Fix review of #2101's round: the line was added only where FINDINGS.md was copied, so a
        # review that ended while a C ran (or with its worktree unlisted) reached its own C without it.
        line = st.same_provider_line("codex", ["claude: over its review line"])
        base = str(self.root / "runs-s-B-late")
        Path(st.run_findings(base)).write_text("None.\n", encoding="utf-8")
        review = {"stage": "B", "provider": "codex", "pid": 0, "log": base, "review_ok": self.success(base),
                  "review_replaced": line, "started": "2026-12-14T22:00:00+00:00"}
        fixing = {"stage": "C", "provider": "codex", "pid": os.getpid(), "pid_start": fleet.process_start(os.getpid()),
                  "started": "2026-12-14T21:00:00+00:00"}
        for paths in ({"s": str(self.root)}, {}):
            Path(st.run_findings(base)).write_text("None.\n", encoding="utf-8")
            fleet.finalize_runs({"stages": {"s": [fixing, dict(review)]}}, [], [], paths)
            self.assertEqual(Path(st.run_findings(base)).read_text(encoding="utf-8"), f"{line}\n\nNone.\n", paths)
        self.assertFalse((self.root / st.FINDINGS_FILE).exists(), "not copied over the running fix")

    def test_a_late_review_is_not_copied_over_a_running_fix(self):
        # Codex on #2050's fix: C restored its head's findings; a B for another head finalised while C
        # ran would overwrite FINDINGS.md under it.
        from unittest import mock
        base = str(self.root / "runs-s-B-2")
        Path(st.run_findings(base)).write_text("### other head\n", encoding="utf-8")
        (self.root / "s").mkdir()
        (self.root / "s" / st.FINDINGS_FILE).write_text("### this head\n", encoding="utf-8")
        fix = {"stage": "C", "provider": "claude", "session_id": "c", "started": "2026-12-14T22:30:00+00:00"}
        ledger = {"stages": {"s": [{"stage": "B", "provider": "codex", "pid": 0, "log": base, "review_ok": self.success(base),
                                    "started": "2026-12-14T22:00:00+00:00"}, fix]}}
        with mock.patch.object(fleet, "run_status", lambda run, live, path: fleet.RunStatus(run is fix)):
            fleet.finalize_runs(ledger, [], [], {"s": str(self.root / "s")})
        self.assertEqual((self.root / "s" / st.FINDINGS_FILE).read_text(encoding="utf-8"), "### this head\n")
        self.assertTrue(ledger["stages"]["s"][0].get("ended"))  # the review is still closed

    def test_only_the_done_handoff_that_closed_the_run_can_stop_it(self):
        from unittest import mock
        path = self.root / st.STATE_FILE
        idle = [{"id": "abc12345", "status": "idle", "state": "idle"}]
        for initial, replacement, reason in (("blocked", "done", "blocked"), ("done", "blocked", "changed"),
                                             ("done", "done", "changed"), ("done", None, "unreadable")):
            path.write_text(f"stage: D\nstatus: {initial}\nhead: b\n", encoding="utf-8")
            ledger = {"stages": {"s": [dict(self.run)]}}
            with mock.patch.object(fleet, "claude_command", side_effect=AssertionError("unexpected stop")):
                _, cleanup = fleet.finalize_runs(ledger, idle, [], {"s": str(self.root)})
                self.assertTrue(ledger["stages"]["s"][0]["ended"])
                if replacement:
                    path.write_text(f"stage: D\nstatus: {replacement}\nhead: c\n", encoding="utf-8")
                else:
                    path.unlink()
                line, = fleet.stop_finished_session(*cleanup[0], str(self.root))
                self.assertIn("left s:", line)
                self.assertIn(reason, line)
        for live, publish in (([], True), (idle, False)):
            path.write_text("stage: D\nstatus: done\nhead: b\n", encoding="utf-8")
            _, cleanup = fleet.finalize_runs({"stages": {"s": [dict(self.run)]}}, live, [], {"s": str(self.root)},
                                             publish=publish)
            self.assertEqual(cleanup, [])

    def test_cleanup_failures_leave_the_run_closed_and_warn(self):
        import subprocess
        from unittest import mock
        (self.root / st.STATE_FILE).write_text("stage: D\nstatus: done\nhead: d\n", encoding="utf-8")
        status = fleet.run_status(self.run, [{"id": "abc12345", "status": "idle"}], str(self.root))
        with mock.patch.object(fleet, "state_snapshot", side_effect=RuntimeError("torn")):
            self.assertIn("unreadable", fleet.stop_finished_session("s", self.run, status, str(self.root))[0])
        with mock.patch.object(fleet, "claude_exe", side_effect=RuntimeError("missing CLI")):
            self.assertIn("missing CLI", fleet.stop_finished_session("s", self.run, status, str(self.root))[0])
        for err in (subprocess.TimeoutExpired("claude", 60), FileNotFoundError("claude"), None):
            with (mock.patch.object(fleet, "claude_exe", return_value="claude"),
                  mock.patch.object(fleet, "claude_command", side_effect=err,
                                    return_value=subprocess.CompletedProcess([], 1, "", "x")) as run):
                lines = fleet.stop_finished_session("s", self.run, status, str(self.root))
            self.assertIn("not stopped", lines[0])
            self.assertEqual(run.call_args.kwargs["timeout"], 60)


class DispatchPassTest(unittest.TestCase):
    """An applied dispatch pass promotes a due `--not-before` GPU claim, so its grant can start D."""

    def run_pass(self, fdir: Path, apply: bool, live=None, trees=None, load: float = 0.0,
                 now: str = "2026-12-14T23:01:00+01:00", exes: dict | None = None):
        from unittest import mock
        with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
              mock.patch.object(fleet, "gather_view", lambda *a, **k: {}),
              mock.patch.object(fleet, "sessions", lambda: live or []),
              mock.patch.object(fleet, "attach_local", lambda *a: {"worktrees": trees or {}, "prs": {}}),
              mock.patch.object(fleet.ws, "list_worktrees", lambda base: [
                  SimpleNamespace(branch=f"feature/{slug}", path=rec["path"]) for slug, rec in (trees or {}).items()]),
              mock.patch.object(fleet, "gather_usage", lambda fdir: []),
              mock.patch.object(fleet, "capacity", lambda cur: {"load": load}),
              mock.patch.object(fleet, "stage_exes", lambda: exes or {"claude": "claude"}),
              mock.patch.object(fleet, "handover_worker", lambda path: ("claude", "claude-opus-5-5", "high")),
              mock.patch.object(fleet, "local_now", lambda: datetime.fromisoformat(now))):
            return fleet.dispatch_pass("base", "o/r", apply, None, None)

    def test_idle_whole_loop_worker_is_not_hidden_by_a_finished_stage(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n")
            ended = dict(stage="A", provider="claude", background=True, session_id="abc", ended="t")
            fleet.save(root / "ledger.json", {"stages": {"x": [ended]}})
            live = [dict(id="abc", status="idle", cwd=tmp), dict(id="def", status="idle", cwd=tmp)]
            decisions, _ = self.run_pass(root, False, live, {"x": dict(kind="feature", path=tmp)})
            self.assertEqual(decisions[0].text, "a stage session is running")

    def test_stop_runs_after_the_ledger_is_saved_and_unlocked(self):
        import subprocess
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            (fdir / st.STATE_FILE).write_text("stage: D\nstatus: done\nhead: b\n", encoding="utf-8")
            run = {"stage": "D", "provider": "claude", "background": True, "session_id": "abc12345",
                   "started": "2026-12-14T22:00:00+00:00"}
            ledger = fdir / "ledger.json"
            ledger.write_text(json.dumps({"stages": {"x": [run]}}), encoding="utf-8")

            def stop(argv, **kwargs):
                self.assertEqual(argv, ["claude", "stop", "abc12345"])
                with fleet.ledger_lock(fdir, timeout=0):
                    self.assertTrue(json.loads(ledger.read_text(encoding="utf-8"))["stages"]["x"][0]["ended"])
                return subprocess.CompletedProcess(argv, 0, "", "")

            with (mock.patch.object(fleet, "claude_exe", return_value="claude"),
                  mock.patch.object(fleet, "claude_command", stop)):
                _, log = self.run_pass(fdir, True, [{"id": "abc12345", "status": "idle"}], {"x": {"path": tmp}})
            self.assertTrue(any("stopped x:" in line and "abc12345" in line for line in log), log)

    def test_applied_pass_promotes_a_due_claim_and_a_dry_run_does_not(self):
        import tempfile
        queued = {"slug": "x", "kind": "correctness", "minutes": 30, "queued_at": "2026-12-14T15:00:00+01:00",
                  "not_before": "2026-12-14T23:00:00+01:00",  # no worktree: promoted while its --pid runs
                  "pid": os.getpid(), "pid_start": fleet.process_start(os.getpid())}
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            (fdir / "ledger.json").write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [queued]}}),
                                              encoding="utf-8")
            self.run_pass(fdir, apply=False)
            self.assertIsNone(json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))["gpu"]["holder"])
            self.run_pass(fdir, apply=True)
            self.assertEqual(json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))["gpu"]["holder"]["slug"], "x")

    def test_a_foreground_review_that_ended_takes_no_capacity_in_the_same_pass(self):
        # CodeRabbit on #2101: the pass counted a dead foreground `claude -p` review before
        # finalize_runs ended it, so its slot was charged to the GPU round planning and every launch.
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as fdir_tmp, tempfile.TemporaryDirectory() as tree:
            fdir = Path(fdir_tmp)
            dead = {"stage": "B", "provider": "claude", "model": "claude-opus-5-5", "pid": 0,
                    "started": "2026-12-14T22:00:00+01:00"}
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "stages": {"y": [dead]}})
            seen = []
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (seen.append(a[11]), (None, 0.0))[1]):
                self.run_pass(fdir, True, trees={"x": dict(kind="feature", path=tree)}, load=1.0)
            self.assertEqual(seen, [1.0])
            self.assertTrue(fleet.load(fdir / "ledger.json", {})["stages"]["y"][0]["ended"])

    def test_a_grant_goes_to_a_sessionless_worktree_only_when_its_round_can_start(self):
        # #2100, #1759's case: a 180-min grant went to a worktree whose D the pass then deferred.
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as fdir_tmp, tempfile.TemporaryDirectory() as tree:
            fdir = Path(fdir_tmp)
            (Path(tree) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                    "holds: gpu pc correctness\n", encoding="utf-8")
            queued = {"slug": "x", "kind": "correctness", "minutes": 180, "queued_at": "2026-12-14T13:00:00+01:00"}
            ledger = fdir / "ledger.json"
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [queued]}}),
                              encoding="utf-8")
            trees = {"a": dict(kind="feature", path=fdir_tmp), "x": dict(kind="feature", path=tree)}
            order = []
            with mock.patch.object(fleet, "dispatch_one", lambda base, repo, fdir, slug, *a, **k: (order.append(slug), (None, 0.0))[1]):
                _, log = self.run_pass(fdir, True, trees=trees, load=fleet.CAPACITY_CAP)
                self.assertIsNone(json.loads(ledger.read_text(encoding="utf-8"))["gpu"]["holder"])
                self.assertIn("gpu-not-promoted x: no live session in its worktree, and its GPU round cannot start "
                              "now: Claude capacity is full (load 6 + 1 > 6)", log)
                entry = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]["queue"][0]
                self.assertEqual(entry["passed_over"]["why"], "Claude capacity is full (load 6 + 1 > 6)", "`gpu status` shows it")
                with mock.patch.object(fleet.ws, "list_worktrees", return_value=[mock.Mock(branch="feature/x", path=tree)]):
                    self.assertIn("could not start at the watcher's last look: Claude capacity is full",
                                  fleet.GpuLiveness("base", live=[]).why_unused(entry))
                order.clear()
                _, log = self.run_pass(fdir, True, trees=trees, load=0.0)
            self.assertEqual(json.loads(ledger.read_text(encoding="utf-8"))["gpu"]["holder"]["slug"], "x")
            self.assertIn("gpu-promoted x: for its GPU round, which this pass launches when due", log)
            # A worktree with a live session is promoted for the session, and the log says so.
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(queued, slug="a")]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, live=[{"id": "s", "status": "busy", "cwd": fdir_tmp}], trees=trees,
                                       load=fleet.CAPACITY_CAP)
            self.assertIn("gpu-promoted a: its live session holds it", log)
            self.assertEqual(order, ["x", "a"], "the promoted worktree is dispatched first, on the capacity it was promoted on")

    def test_no_grant_to_a_blocked_stage_and_one_worker_slot_feeds_one_sharer(self):
        # Stage B's findings on #2100: a blocked stage got a grant decide() would never start a round
        # for, and two sessionless shareable claims both got grants for the one worker slot left.
        import tempfile
        from unittest import mock
        done = "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: gpu pc correctness\n"
        share = {"kind": "correctness", "minutes": 60, "shareable": True, "queued_at": "2026-12-14T13:00:00+01:00"}
        with (tempfile.TemporaryDirectory() as fdir_tmp, tempfile.TemporaryDirectory() as tx,
              tempfile.TemporaryDirectory() as ty):
            fdir, ledger = Path(fdir_tmp), Path(fdir_tmp) / "ledger.json"
            trees = {"x": dict(kind="feature", path=tx), "y": dict(kind="feature", path=ty)}
            (Path(tx) / st.STATE_FILE).write_text(done.replace("status: done", "status: blocked"), encoding="utf-8")
            (Path(ty) / st.STATE_FILE).write_text(done, encoding="utf-8")

            def run(load: float) -> list[str]:
                with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                    return self.run_pass(fdir, True, trees=trees, load=load)[1]

            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(share, slug="x")]}}), encoding="utf-8")
            log = run(0.0)
            self.assertIsNone(json.loads(ledger.read_text(encoding="utf-8"))["gpu"]["holder"], log)
            self.assertIn("gpu-not-promoted x: no live session in its worktree, and its GPU round cannot start now: "
                          "a grant would start no round: stage A is blocked: a person reads STATE.md", log)

            (Path(tx) / st.STATE_FILE).write_text(done, encoding="utf-8")
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(share, slug="x"), dict(share, slug="y")]}}), encoding="utf-8")
            log = run(fleet.CAPACITY_CAP - 1)
            gpu = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]
            self.assertEqual(gpu["holder"]["slug"], "x", log)
            self.assertFalse(gpu.get("co_holder"), "the one free worker slot is x's")
            self.assertIn("gpu-not-promoted y: no live session in its worktree, and its GPU round cannot start now: "
                          "Claude capacity is full (load 6 + 1 > 6)", log)
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(share, slug="x"), dict(share, slug="y")]}}), encoding="utf-8")
            run(fleet.CAPACITY_CAP - 2)
            gpu = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]
            self.assertEqual((gpu["holder"]["slug"], gpu["co_holder"]["slug"]), ("x", "y"), "two slots feed both")

    def test_the_last_worker_slot_goes_to_the_claim_promotion_picks(self):
        # A claim requeued for a missed ack sits at the head of the queue but is promoted last: the
        # capacity count must follow promotion's order, or the slot is counted for a claim that never gets it.
        import tempfile
        from unittest import mock
        done = "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: gpu pc correctness\n"
        claim = {"kind": "correctness", "minutes": 60, "queued_at": "2026-12-14T13:00:00+01:00"}
        with (tempfile.TemporaryDirectory() as fdir_tmp, tempfile.TemporaryDirectory() as tx,
              tempfile.TemporaryDirectory() as ty, tempfile.TemporaryDirectory() as tz):
            fdir, ledger = Path(fdir_tmp), Path(fdir_tmp) / "ledger.json"
            trees = {"x": dict(kind="feature", path=tx), "y": dict(kind="feature", path=ty),
                     "z": dict(kind="feature", path=tz, open_pr=7)}
            for tree in (tx, ty, tz):
                (Path(tree) / st.STATE_FILE).write_text(done, encoding="utf-8")
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(claim, slug="z"), dict(claim, slug="x", requeued_at="2026-12-14T22:50:00+01:00"),
                dict(claim, slug="y")]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, trees=trees, load=fleet.CAPACITY_CAP - 1)
            self.assertEqual(json.loads(ledger.read_text(encoding="utf-8"))["gpu"]["holder"]["slug"], "y", log)
            self.assertIn("gpu-not-promoted z: no live session in its worktree, and its GPU round cannot start now: "
                          "the fleet view and STATE.md disagree about its PR, so no round starts until a person checks",
                          log)

    def test_a_claim_its_live_session_uses_takes_its_place_in_the_slot_count(self):
        # Neon's review of the fix diff: a live session's claim was left out of the count, so a
        # non-shareable claim was counted into the box it never got and the sharer was denied the slot.
        import tempfile
        from unittest import mock
        done = "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: gpu pc correctness\n"
        claim = {"kind": "correctness", "minutes": 60, "queued_at": "2026-12-14T13:00:00+01:00"}
        with (tempfile.TemporaryDirectory() as fdir_tmp, tempfile.TemporaryDirectory() as ta,
              tempfile.TemporaryDirectory() as tb, tempfile.TemporaryDirectory() as tc):
            fdir, ledger = Path(fdir_tmp), Path(fdir_tmp) / "ledger.json"
            trees = {"live-a": dict(kind="feature", path=ta), "solo-b": dict(kind="feature", path=tb),
                     "sharer-c": dict(kind="feature", path=tc)}
            for tree in (tb, tc):
                (Path(tree) / st.STATE_FILE).write_text(done, encoding="utf-8")
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(claim, slug="live-a", shareable=True), dict(claim, slug="solo-b"),
                dict(claim, slug="sharer-c", shareable=True)]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, live=[{"id": "s", "status": "busy", "cwd": ta}], trees=trees,
                                       load=fleet.CAPACITY_CAP - 1)
            gpu = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]
            self.assertEqual((gpu["holder"]["slug"], gpu["co_holder"]["slug"]), ("live-a", "sharer-c"), log)
            self.assertEqual([e["slug"] for e in gpu["queue"]], ["solo-b"])
            # Neon's confirming pass: the live worktree's side claim, allowed now behind its own timing claim
            # that is not, takes the box too; one owner's two claims are two entries to promote().
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(claim, slug="live-a", kind="timing", minutes=60),
                dict(claim, slug="live-a-check", shareable=True, **{"for": "live-a"}), dict(claim, slug="solo-b"),
                dict(claim, slug="sharer-c", shareable=True)]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, live=[{"id": "s", "status": "busy", "cwd": ta}], trees=trees,
                                       load=fleet.CAPACITY_CAP - 1, now="2026-12-14T13:00:00+01:00")
            gpu = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]
            self.assertEqual((gpu["holder"]["slug"], gpu["co_holder"]["slug"]), ("live-a-check", "sharer-c"), log)
            # A sessionless worktree's second claim takes a place too, and counts its round's weight: the
            # last slot is not handed to a second sessionless sharer as well.
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(claim, slug="solo-b", kind="timing", minutes=60),
                dict(claim, slug="solo-b-check", shareable=True, **{"for": "solo-b"}),
                dict(claim, slug="sharer-c", shareable=True)]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, trees=trees, load=fleet.CAPACITY_CAP - 1,
                                       now="2026-12-14T13:00:00+01:00")
            gpu = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]
            self.assertEqual(gpu["holder"]["slug"], "solo-b-check", log)
            self.assertFalse(gpu.get("co_holder"), "the one free worker slot is solo-b's round")
            # Neon's second confirming pass: solo-b's first claim (not allowed now) must not make solo-b
            # launchable before one of its claims takes a place; its side claim behind sharer-c then
            # found the slot taken.
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(claim, slug="solo-b", kind="timing", minutes=60), dict(claim, slug="sharer-c", shareable=True),
                dict(claim, slug="solo-b-check", shareable=True, **{"for": "solo-b"})]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, trees=trees, load=fleet.CAPACITY_CAP - 1,
                                       now="2026-12-14T13:00:00+01:00")
            gpu = json.loads(ledger.read_text(encoding="utf-8"))["gpu"]
            self.assertEqual(gpu["holder"]["slug"], "sharer-c", log)
            self.assertFalse(gpu.get("co_holder"), "the one free worker slot is sharer-c's round")
            # Neon's third confirming pass: a round on Codex takes no Claude slot, even past the cap.
            (Path(tb) / st.STATE_FILE).write_text(done + "provider: codex\n", encoding="utf-8")
            ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [
                dict(claim, slug="solo-b")]}}), encoding="utf-8")
            with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                _, log = self.run_pass(fdir, True, trees=trees, load=fleet.CAPACITY_CAP + 1,
                                       now="2026-12-14T13:00:00+01:00", exes={"codex": "codex"})
            self.assertEqual(json.loads(ledger.read_text(encoding="utf-8"))["gpu"]["holder"]["slug"], "solo-b", log)

    def test_only_a_claim_whose_round_dispatch_starts_is_promoted(self):
        # Neon's final pass over gpu_round_starts: a claim of another kind than `holds:` names, a
        # worktree's second claim, and a D that cannot launch (CLI missing, model refused) were promoted
        # and then sat idle, because dispatch_one starts no round for them.
        import tempfile
        from unittest import mock
        done = "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: gpu pc correctness\n"
        claim = {"kind": "correctness", "minutes": 60, "queued_at": "2026-12-14T13:00:00+01:00"}
        noon = "2026-12-14T13:00:00+01:00"
        with (tempfile.TemporaryDirectory() as fdir_tmp, tempfile.TemporaryDirectory() as tw,
              tempfile.TemporaryDirectory() as to):
            fdir, ledger = Path(fdir_tmp), Path(fdir_tmp) / "ledger.json"
            trees = {"wt": dict(kind="feature", path=tw), "other": dict(kind="feature", path=to)}
            (Path(tw) / st.STATE_FILE).write_text(done.replace("correctness", "timing"), encoding="utf-8")
            (Path(to) / st.STATE_FILE).write_text(done, encoding="utf-8")

            def run(queue, **kw) -> tuple[dict, list[str]]:
                ledger.write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": queue}}),
                                  encoding="utf-8")
                with mock.patch.object(fleet, "dispatch_one", lambda *a, **k: (None, 0.0)):
                    _, log = self.run_pass(fdir, True, trees=trees, now=noon, **kw)
                return json.loads(ledger.read_text(encoding="utf-8"))["gpu"], log

            gpu, log = run([dict(claim, slug="wt"), dict(claim, slug="other")])
            self.assertEqual(gpu["holder"]["slug"], "other", "wt's STATE.md holds for a timing run, not this claim")
            self.assertTrue(any(line.startswith("gpu-not-promoted wt:") and "of the kind STATE.md holds for" in line
                                for line in log), log)

            (Path(tw) / st.STATE_FILE).write_text(done, encoding="utf-8")
            share = dict(claim, shareable=True)
            gpu, log = run([dict(share, slug="wt"), dict(share, slug="wt-check", **{"for": "wt"}),
                            dict(share, slug="other")])
            self.assertEqual((gpu["holder"]["slug"], gpu["co_holder"]["slug"]), ("wt", "other"),
                             "one D round answers one grant: wt's second claim waits")

            gpu, log = run([dict(claim, slug="wt")], exes={"codex": "codex"})
            self.assertIsNone(gpu["holder"])
            self.assertIn("gpu-not-promoted wt: no live session in its worktree, and its GPU round cannot start now: "
                          "stage D's provider claude is not installed", log)
            with mock.patch.object(fleet, "planned_model", lambda *a: None):
                gpu, log = run([dict(claim, slug="wt")])
            self.assertIsNone(gpu["holder"])
            self.assertTrue(any("no model the roster allows for stage D on claude" in line for line in log), log)

    def test_a_preview_leaves_the_ledger_file_alone(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            ended = {"holds": {}, "launches": {}, "stages": {"x": [{"stage": "B", "provider": "codex", "pid": 0,
                                                                     "started": "2026-12-14T22:00:00+00:00"}]}}
            (fdir / "ledger.json").write_text(json.dumps(ended), encoding="utf-8")
            before = (fdir / "ledger.json").read_bytes()
            self.run_pass(fdir, apply=False)
            self.assertEqual((fdir / "ledger.json").read_bytes(), before)  # the dead run is not closed by a preview
            self.run_pass(fdir, apply=True)
            self.assertTrue(json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))["stages"]["x"][0].get("ended"))


class DispatchOneTest(unittest.TestCase):
    """fleet.dispatch_one on a real worktree directory: the wiring decide() gets, with and without a GPU hold."""

    def test_effort_for_manual_launches_and_watcher_preserves_a_history(self):
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / st.STATE_FILE
            path.write_text(st.set_state(STATE, {"effort": "medium"}), encoding="utf-8")
            a = {"stage": "A", "provider": "codex", "model": "gpt-6.3-astra", "effort": "xhigh",
                 "events": ["stage:A"], "ended": "t"}
            ledger = {"stages": {"x": [a]}}
            fleet.save_ledger(root, ledger)
            tree = fleet.ws.Worktree(path=tmp, head="0123456789abcdef", branch="feature/x")
            tree.status = "incomplete-standby"
            args = mock.Mock(slug="x", dry_run=True, ignore_hold=False, event="retry")
            with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet.ws, "classify"),
                  mock.patch.object(fleet, "fleet_dir", return_value=root),
                  mock.patch.object(fleet, "sessions", return_value=[]),
                  mock.patch.object(fleet, "gather_usage", return_value=[]),
                  mock.patch.object(fleet, "stage_exes", return_value=EXES),
                  mock.patch.object(fleet, "handover_worker", return_value=("claude", "claude-opus-5-5", "high")),
                  mock.patch.object(fleet, "newest_coderabbit_review", return_value="t1"),
                  mock.patch.object(fleet, "newest_open_reply", return_value=None),
                  mock.patch.object(fleet, "spawn_detached", return_value=4242) as spawn,
                  mock.patch.object(fleet, "process_start", return_value="t"),
                  mock.patch("sys.stdout", new_callable=io.StringIO) as out, mock.patch("sys.stderr", io.StringIO())):
                for stage, provider, model, effort, option in (
                        ("A", "claude", None, None, "--effort medium"),
                        ("D", "codex", None, None, "model_reasoning_effort=medium"),
                        ("D", "codex", None, "low", "model_reasoning_effort=low"),
                        ("D", "codex", "gpt-6.3-astra", None, "model_reasoning_effort=medium"),
                        ("D", "agy", None, None, "--effort medium"),
                        ("B", "claude", None, None, "--effort high")):
                    with self.subTest(stage=stage, provider=provider, effort=effort):
                        args.stage, args.provider, args.model, args.effort = stage, provider, model, effort
                        start = out.tell()
                        self.assertEqual(fleet.launch_locked(args, "base", "o/r"), 0)
                        self.assertIn(option, out.getvalue()[start:].split("Goal:", 1)[0])
                # Even a manual launch must not use a superseded effort after preparing the command.
                args.stage, args.provider, args.dry_run = "D", "codex", False

                def change_effort(_):
                    path.write_text(st.set_state(STATE, {"effort": "low"}), encoding="utf-8")
                    return {}

                with mock.patch.object(fleet, "weekly_snapshot", side_effect=change_effort):
                    self.assertEqual(fleet.launch_locked(args, "base", "o/r"), 1)
                spawn.assert_not_called()
                path.write_text(st.set_state(STATE, {"effort": "medium"}), encoding="utf-8")
                rec = {"kind": "feature", "path": tmp, "open_pr": 2050}
                view = {"prs": {"2050": {"number": 2050, "threads": 1, "checks": [], "mergeable": "MERGEABLE"}}}
                d, _ = fleet.dispatch_one("base", "o/r", root, "x", rec, ledger, [], {}, EXES, True, None, 0.0, [], view)
                self.assertEqual((d.action, d.stage), ("launch", "D"), d.text)
                self.assertIn("model_reasoning_effort=medium", spawn.call_args.args[0].argv)
                self.assertEqual([r["effort"] for r in fleet.load_ledger(root)["stages"]["x"]], ["xhigh", "medium"])

    HEAD = "0123456789abcdef" + "0" * 24  # the head every STATE.md here names: the worktree is checked out at it

    def setUp(self):
        from unittest import mock
        patcher = mock.patch.object(fleet, "worktree_head", lambda path: self.HEAD)
        patcher.start()
        self.addCleanup(patcher.stop)

    def decision(self, state_text: str, gpu: dict | None = None):
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text(state_text, encoding="utf-8")
            rec = {"kind": "feature", "path": tmp}
            ledger = {"stages": {"x": [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"}]},
                      "gpu": gpu or {"holder": None, "queue": []}}
            with mock.patch.object(fleet, "live_holder_waits", lambda base, g: ({}, None)):
                decision, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, ledger, [], {}, {}, False, None,
                                                 0.0, [], {"prs": {}})
        return decision

    def test_gate_requires_a_fresh_open_green_pr_even_at_the_same_commit(self):
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text(STATE, encoding="utf-8")
            rec = dict(kind="feature", path=tmp, open_pr=2050)
            cached = {"prs": {"2050": pr(gate=True)}}
            ok = dict(state="OPEN", headRefOid=self.HEAD, mergeable="MERGEABLE",
                      statusCheckRollup=[dict(name="build", status="COMPLETED", conclusion="SUCCESS")])
            for change, threads, expected in (({}, 0, "launch"), ({}, 1, "wait"), ({}, None, "wait"),
                                              (dict(headRefOid="a" * 40), 0, "wait"), (dict(state="CLOSED"), 0, "wait"),
                                              (dict(mergeable="UNKNOWN"), 0, "wait"), (dict(statusCheckRollup=[]), 0, "wait"),
                                              (dict(statusCheckRollup=[dict(status="QUEUED")]), 0, "wait"),
                                              (dict(statusCheckRollup=[dict(conclusion="FAILURE")]), 0, "wait")):
                with (mock.patch.object(fleet, "run_json", return_value={**ok, **change}),
                      mock.patch.object(fleet, "unresolved_threads", return_value=threads),
                      mock.patch.object(fleet, "newest_coderabbit_review", return_value=None),
                      mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                      mock.patch.object(fleet, "stage_meter", return_value="codex")):
                    decision, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, {}, [], {}, EXES,
                                                     False, None, 0.0, [], cached)
                self.assertEqual(decision.action, expected, (change, threads, decision))
            self.assertIn("Immediately before writing `next: done`", GoalTest.goals["D"])
            (Path(tmp) / st.STATE_FILE).write_text(STATE.replace("stage: C", "stage: D"), encoding="utf-8")
            prev = dict(stage="D", provider="codex", events=["gate:" + self.HEAD[:12]], ended="t")
            with (mock.patch.object(fleet, "run_json", return_value=ok),
                  mock.patch.object(fleet, "unresolved_threads", return_value=0),
                  mock.patch.object(fleet, "newest_coderabbit_review", return_value=None),
                  mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                  mock.patch.object(fleet, "stage_meter", return_value="codex")):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, {"stages": {"x": [prev]}},
                                          [], {}, EXES, False, None, 0.0, [], cached)
                self.assertEqual(d.events, prev["events"], "a closing D that deferred must be retryable")
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, {"stages": {"x": [prev, prev]}},
                                          [], {}, EXES, False, None, 0.0, [], cached)
                self.assertEqual(d.action, "report")
                self.assertIn("deferred twice", d.text)

    def test_legacy_partial_review_gets_one_fresh_attempt_before_c(self):
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: C\nhead: " + self.HEAD)
            rec = dict(kind="feature", path=tmp)
            old = dict(stage="B", provider="codex", log=str(Path(tmp) / "old"),
                       events=["stage:B:" + self.HEAD[:12]], ended="t")
            Path(st.run_findings(old["log"])).write_text("partial")
            runs = [old]
            with (mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                  mock.patch.object(fleet, "stage_meter", return_value="codex")):
                def route():
                    return fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, {"stages": {"x": runs}},
                                              [], {}, EXES, False, None, 0.0, [], {"prs": {}})[0]
                self.assertEqual(route().stage, "B")
                runs.append({**old, "log": str(Path(tmp) / "new"), "review_ok": str(Path(tmp) / "ok")})
                self.assertEqual(route().action, "report")
                Path(st.run_findings(runs[-1]["log"])).write_text("None.")
                Path(runs[-1]["review_ok"]).touch()
                self.assertEqual(route().stage, "C")

    def test_cached_ready_list_cannot_override_the_current_hold(self):
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: " + self.HEAD)
            rec = dict(kind="feature", path=tmp)
            ledger = {"holds": {"x": {"after_prs": [7]}}}
            for ready, status, expected in ((["x"], "OPEN", "wait"), ([], "MERGED", "launch")):
                with (mock.patch.object(fleet, "pr_state", return_value=status),
                      mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                      mock.patch.object(fleet, "stage_meter", return_value="codex")):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, ledger, [], {}, EXES,
                                              False, None, 0.0, [], {"prs": {}, "ready_to_launch": ready})
                self.assertEqual(d.action, expected, d)

    def test_an_absent_or_incomplete_handoff_never_reaches_launch(self):
        for state in ("", "stage: A\nstatus: done\nnext: B\n", "stage: D\nstatus: done\nnext: D\n"):
            d = self.decision(state)
            self.assertEqual(d.action, "report")
            self.assertIn("missing `head:`" if state else "without writing STATE.md", d.text)

    def test_a_worktree_without_a_gpu_hold_is_decided(self):
        d = self.decision("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n")
        self.assertEqual((d.action, d.stage), ("wait", "B"))  # B, deferred only because no review CLI is installed here
        self.assertIn("deferred", d.text)

    def test_a_grant_released_after_the_pass_read_the_ledger_is_not_launched(self):
        # The pass read X holding; a `gpu release x` then promoted y before the launch.
        import tempfile
        from unittest import mock
        since = fleet.local_now().isoformat()
        holder = {"slug": "x", "kind": "correctness", "minutes": 600, "since": since}
        state = "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: gpu pc correctness\n"
        side = {**holder, "slug": "x-check", "for": "x", "shareable": True}  # promoted with x: the same `since`
        for snapshot, on_disk, launched in (
                (holder, {"holder": holder, "queue": []}, True),
                (holder, {"holder": {**holder, "slug": "y", "since": "later"}, "queue": []}, False),
                (holder, {"holder": None, "queue": []}, False),
                (holder, {"holder": side, "queue": []}, False)):  # x released; its side claim holds at the same time
            with tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / st.STATE_FILE).write_text(state, encoding="utf-8")
                (Path(tmp) / "ledger.json").write_text(json.dumps({"gpu": on_disk}), encoding="utf-8")
                ledger = {"stages": {"x": [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"}]},
                          "gpu": {"holder": snapshot, "co_holder": side if on_disk["holder"] is side else None, "queue": []}}
                calls = []
                with (mock.patch.object(fleet, "live_holder_waits", lambda base, g: ({}, None)),
                      mock.patch.object(fleet, "launch_stage", lambda *a, **k: calls.append(a) or 0),
                      mock.patch.object(fleet, "handover_worker", lambda path: None)):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger, [],
                                              {}, {"claude": "claude"}, True, None, 0.0, [], {"prs": {}})
            self.assertEqual(bool(calls), launched, on_disk)
            self.assertEqual(d.events, [f"gpu:{since}"])
            if not launched:
                self.assertEqual(d.action, "wait")
                self.assertIn("GPU claim changed", d.text)

    def test_an_open_pr_missing_from_the_view_is_reported_not_taken_for_no_pr(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: C\nstatus: done\nnext: D\nhead: 0123456789abcdef\npr: 7\n"
                                                   "holds: none\n", encoding="utf-8")
            d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp, "open_pr": 7},
                                      {"stages": {}}, [], {}, {}, False, None, 0.0, [], {"prs": {}})
        self.assertEqual(d.action, "report")
        self.assertIn("PR #7 is open but not in the fleet view", d.text)

    def test_a_pr_named_in_state_but_missing_from_the_view_is_reported(self):
        # A view cached before the PR opened: decide() would take the no-PR branch (a GPU round told not to push).
        import tempfile
        state = "stage: D\nstatus: done\nnext: B\nhead: 0123456789abcdef\npr: 7\nholds: gpu pc correctness\n"
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text(state, encoding="utf-8")
            d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp, "open_pr": None},
                                      {"stages": {}}, [], {}, {}, False, None, 0.0, [], {"prs": {}})
            self.assertEqual(d.action, "report")
            self.assertIn("STATE.md names PR #7, but the fleet view has no open PR", d.text)
            # A worktree whose STATE.md names no PR is still decided on the view.
            (Path(tmp) / st.STATE_FILE).write_text(state.replace("pr: 7\n", ""), encoding="utf-8")
            d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp, "open_pr": None},
                                      {"stages": {"x": [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"}]}},
                                      [], {}, {}, False, None, 0.0, [], {"prs": {}})
            self.assertNotIn("names PR", d.text or "")
            # A worktree whose PR merged (`next: done`) is not reported for its STATE.md `pr:`.
            (Path(tmp) / st.STATE_FILE).write_text(state.replace("next: B", "next: done").replace(
                "holds: gpu pc correctness", "holds: none"), encoding="utf-8")
            d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp, "open_pr": None},
                                      {"stages": {"x": [{"stage": "D", "provider": "claude", "events": ["gate:a"],
                                                         "ended": "t"}]}}, [], {}, {}, False, None, 0.0, [], {"prs": {}})
            self.assertNotIn("names PR", d.text or "")
            # A live session or a hold comes first, as in decide(): a PR opened mid-session is no report.
            (Path(tmp) / st.STATE_FILE).write_text(state, encoding="utf-8")
            live = {"stages": {"x": [{"stage": "C", "provider": "claude", "events": ["stage:C:0123456789ab"]}]}}
            held = {"stages": {}, "holds": {"x": {"note": "rework"}}}
            busy = {"session": {"status": "busy"}}
            # Both guards (STATE.md's PR missing from the view, and an open PR missing from it), each behind
            # every kind of liveness: an unended run, a busy session, a hold.
            for open_pr in (None, 7):
                for ledger, extra in ((live, {}), ({"stages": {}}, busy), (held, {})):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp,
                                                                             "open_pr": open_pr, **extra},
                                              ledger, [], {}, {}, False, None, 0.0, [], {"prs": {}})
                    self.assertEqual(d.action, "wait", (open_pr, ledger, extra))

    def test_the_advance_to_c_keeps_the_findings_it_advanced_on(self):
        # The second decide() after an advance gets the same findings_ready: without it, C would go back to B.
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: none\n", encoding="utf-8")
            runs = [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"},
                    {"stage": "B", "provider": "codex", "events": ["stage:B:0123456789ab"], "ended": "t", "log": "b.log"}]
            with mock.patch.object(fleet, "findings_ready", lambda r, h: True):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                          {"stages": {"x": runs}}, [], {}, {}, False, None, 0.0, [], {"prs": {}})
        self.assertEqual((d.stage, d.events), ("C", ["stage:C:0123456789ab"]))

    def test_a_replacement_pr_the_view_does_not_show_is_reported(self):
        # CodeRabbit on #2050: STATE.md names PR 8, a cached view still shows PR 7 open for the branch.
        import tempfile
        from unittest import mock
        offline = (mock.patch.object(fleet, "newest_coderabbit_review", lambda repo, n: None),
                   mock.patch.object(fleet, "newest_open_reply", lambda repo, n, since: None))
        for patcher in offline:  # the open PR in the view would otherwise ask GitHub for its reviews
            patcher.start()
            self.addCleanup(patcher.stop)
        with tempfile.TemporaryDirectory() as tmp:
            state = "stage: D\nstatus: done\nnext: D\nhead: 0123456789abcdef\npr: 8\nholds: none\n"
            (Path(tmp) / st.STATE_FILE).write_text(state, encoding="utf-8")
            view = {"prs": {"7": {"number": 7, "gate": True, "checks": {}, "threads": 0}}}
            rec = {"kind": "feature", "path": tmp, "open_pr": 7}
            d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, {"stages": {}}, [], {}, {}, False, None,
                                      0.0, [], view)
            self.assertEqual(d.action, "report")
            self.assertIn("STATE.md names PR #8, but the fleet view shows PR #7", d.text)
            # The same PR, or a merged one (`next: done`), is decided as before.
            for text in (state.replace("pr: 8", "pr: 7"), state.replace("next: D", "next: done")):
                (Path(tmp) / st.STATE_FILE).write_text(text, encoding="utf-8")
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, {"stages": {}}, [], {}, {}, False, None,
                                          0.0, [], view)
                self.assertNotIn("fleet view shows", d.text or "")
            # A live session comes first.
            (Path(tmp) / st.STATE_FILE).write_text(state, encoding="utf-8")
            live = {"stages": {"x": [{"stage": "D", "provider": "claude", "events": ["review:t"]}]}}
            d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", rec, live, [], {}, {}, False, None, 0.0, [], view)
            self.assertEqual(d.action, "wait")

    def test_b_and_c_are_not_routed_when_the_worktree_moved_past_states_head(self):
        # CodeRabbit on #2050: a commit after STATE.md's head would be reviewed under the old head's key,
        # or C would fix findings about another commit.
        from unittest import mock
        moved = "fedcba9876543210" + "0" * 24
        with mock.patch.object(fleet, "worktree_head", lambda path: moved):
            d = self.decision("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n")
        self.assertEqual((d.action, d.stage), ("report", "B"))
        self.assertIn("STATE.md names head 0123456789ab, but the worktree is at fedcba987654", d.text)
        self.assertIn("`fleet.py state x --set head=HEAD`", d.text)
        # A head too short to name the commit the event key records is not taken as a match.
        d = self.decision("stage: A\nstatus: done\nnext: B\nhead: 0123\nholds: none\n")
        self.assertEqual((d.action, d.stage), ("report", "B"))
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: B\nstatus: done\nnext: C\nhead: 0123456789abcdef\n"
                                                   "holds: none\n", encoding="utf-8")
            runs = [{"stage": "B", "provider": "codex", "events": ["stage:B:0123456789ab"], "ended": "t", "log": "b"}]
            with (mock.patch.object(fleet, "worktree_head", lambda path: moved),
                  mock.patch.object(fleet, "findings_ready", lambda r, h: True)):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                          {"stages": {"x": runs}}, [], {}, {}, False, None, 0.0, [], {"prs": {}})
        self.assertEqual((d.action, d.stage), ("report", "C"))

    def test_a_launch_reviews_the_head_its_event_key_records(self):
        # Codex on #2050's fix: a manual `launch --stage B` keys the run on the checked-out HEAD; the
        # goal reviewed STATE.md's (older) head, and the review was later accepted for the new one.
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: " + "a" * 40 + "\n"
                                                   "holds: none\n", encoding="utf-8")
            out = io.StringIO()
            with (mock.patch.object(fleet, "stage_exes", lambda: {"codex": "codex"}),
                  mock.patch.object(fleet, "handover_worker", lambda path: None), mock.patch("sys.stdout", out)):
                code = fleet.launch_stage("base", Path(tmp), "x", tmp, "B", "codex", None, None,
                                          ["stage:B:" + "b" * 12], None, [], dry_run=True, head="b" * 40)
        self.assertEqual(code, 0, out.getvalue())
        self.assertIn("review `git diff origin/master..." + "b" * 40 + "`", out.getvalue())
        self.assertIn("manual B uses the checked-out head", out.getvalue())
        self.assertNotIn("a" * 12, out.getvalue())
        # C fixes the findings of the head they reviewed, STATE.md's, whatever a manual launch keyed on:
        # its HEAD check then blocks a C started past it.
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: B\nstatus: done\nnext: C\nhead: " + "a" * 40 + "\n"
                                                   "holds: none\n", encoding="utf-8")
            out = io.StringIO()
            with (mock.patch.object(fleet, "stage_exes", lambda: {"claude": "claude"}),
                  mock.patch.object(fleet, "handover_worker", lambda path: None),
                  mock.patch.object(fleet, "ensure_mcp_approval", lambda base, wt: ""), mock.patch("sys.stdout", out)):
                code = fleet.launch_stage("base", Path(tmp), "x", tmp, "C", "claude", "claude-opus-5-5", "high",
                                          ["stage:C:" + "a" * 12], None, [], dry_run=True, head="a" * 40)
        self.assertEqual(code, 0, out.getvalue())
        self.assertIn("FINDINGS.md reviewed commit " + "a" * 40, out.getvalue())

    def test_dry_run_launch_carries_event_for_stages_a_b_c_d_across_all_providers(self):
        # Acceptance for #2064: A, B, C and D all carry --event into the printed goal on every provider,
        # and non-dry-run A/B/C launches record the event in the run's .goal.txt while keeping stage event keys.
        import argparse
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            head = "a" * 40
            (root / st.STATE_FILE).write_text(
                f"stage: B\nstatus: done\nnext: C\nhead: {head}\npr: 7\nholds: none\n", encoding="utf-8"
            )
            log_b = str(root / "x-B-0")
            Path(st.run_findings(log_b)).write_text("None.\n", encoding="utf-8")
            Path(log_b + ".ok").touch()
            prior_b = {"stage": "B", "provider": "codex", "events": [f"stage:B:{head[:12]}"],
                       "ended": "t", "log": log_b, "review_ok": log_b + ".ok"}
            tree = fleet.ws.Worktree(path=tmp, head=head, branch="feature/x")
            tree.status = "incomplete-standby"
            probe = "PROBE: owner cleared blocker"
            for stage in st.STAGES:
                for provider in st.PROVIDERS:
                    # Stage B must run on a provider other than stage A's.
                    a_prov = "codex" if provider == "claude" else "claude"
                    runs = [{"stage": "A", "provider": a_prov, "model": "claude-opus-5-5", "effort": "high",
                             "events": ["stage:A"], "ended": "t"}, prior_b]
                    fleet.save(root / "ledger.json", {"stages": {"x": runs}})
                    args = argparse.Namespace(slug="x", stage=stage, provider=provider, model=None, effort=None,
                                              event=probe, dry_run=True, ignore_hold=False)
                    out, err = io.StringIO(), io.StringIO()
                    with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                          mock.patch.object(fleet.ws, "classify"),
                          mock.patch.object(fleet, "fleet_dir", return_value=root),
                          mock.patch.object(fleet, "sessions", return_value=[]),
                          mock.patch.object(fleet, "gather_usage", return_value=[]),
                          mock.patch.object(fleet, "stage_exes", return_value=EXES),
                          mock.patch.object(fleet, "handover_worker",
                                            return_value=("claude", "claude-opus-5-5", "high")),
                          mock.patch("sys.stdout", out), mock.patch("sys.stderr", err)):
                        code = fleet.cmd_launch(args, "base", "o/r")
                    self.assertEqual(code, 0, (stage, provider, err.getvalue()))
                    printed = out.getvalue()
                    self.assertIn("dry run: nothing started. Goal:\n", printed, (stage, provider))
                    if stage == "D":
                        self.assertIn(f"The event: {probe}.", printed, (stage, provider))
                        self.assertNotIn("Message from the orchestrator:", printed, (stage, provider))
                    else:
                        self.assertIn(f"\n\nMessage from the orchestrator: {probe}", printed, (stage, provider))
            # Non-dry-run A, B and C record the event in <run>.goal.txt just as D does, keeping their stage keys.
            for stage, key in (("A", ["stage:A"]), ("B", [f"stage:B:{head[:12]}"]), ("C", [f"stage:C:{head[:12]}"])):
                fleet.save(root / "ledger.json", {"stages": {"x": [prior_b]}})
                with (mock.patch.object(fleet, "stage_exes", return_value={"codex": "codex"}),
                      mock.patch.object(fleet, "handover_worker", return_value=None),
                      mock.patch.object(fleet, "spawn_detached", return_value=4242),
                      mock.patch.object(fleet, "process_start", return_value="t"),
                      mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()) as err):
                    code = fleet.launch_stage("base", root, "x", tmp, stage, "codex", "gpt-6.3-astra", "high",
                                              key, probe, [], dry_run=False, head=head)
                self.assertEqual(code, 0, (stage, err.getvalue()))
                row = fleet.load(root / "ledger.json", {})["stages"]["x"][-1]
                self.assertEqual(row["events"], key)
                goal_txt = Path(row["log"] + ".goal.txt").read_text(encoding="utf-8")
                self.assertIn(f"\n\nMessage from the orchestrator: {probe}", goal_txt)
            # Claude background launches (A, C) also receive the appended event directly in argv and .goal.txt.
            captured_argv, captured_kw = [], []
            fleet.save(root / "ledger.json", {"stages": {"x": []}})
            with (mock.patch.object(fleet, "stage_exes", return_value={"claude": "claude"}),
                  mock.patch.object(fleet, "handover_worker", return_value=("claude", "claude-opus-5-5", "high")),
                  mock.patch.object(fleet, "ensure_mcp_approval", return_value=""),
                  mock.patch.object(fleet, "start_claude_bg",
                                    lambda argv, cwd, pending, **kw: captured_argv.append(argv) or captured_kw.append(kw)
                                    or (0, "sid12345", None, "busy")),
                  mock.patch.object(fleet, "report_bg_state", return_value=0),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()) as err):
                code = fleet.launch_stage("base", root, "x", tmp, "A", "claude", None, None,
                                          ["stage:A"], probe, [], dry_run=False, head=head)
            self.assertEqual(code, 0, err.getvalue())
            self.assertEqual(len(captured_argv), 1)
            self.assertEqual(captured_kw, [{"goal": True}])  # a /goal launch settles on the goal's answer
            self.assertIn(f"\n\nMessage from the orchestrator: {probe}", captured_argv[0][-1])
            row = fleet.load(root / "ledger.json", {})["stages"]["x"][-1]
            self.assertIn(f"\n\nMessage from the orchestrator: {probe}",
                          Path(row["log"] + ".goal.txt").read_text(encoding="utf-8"))

    def test_launch_refuses_event_when_it_cannot_be_carried_or_is_empty(self):
        # No silent drop (#2064): whole-loop launch (no --stage) refuses --event; blank --event is refused everywhere.
        import argparse
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "HANDOVER.md").write_text("**Opus 5.5, effort high**\n", encoding="utf-8")
            tree = fleet.ws.Worktree(path=tmp, head=self.HEAD, branch="feature/x")
            tree.status = "incomplete-standby"
            for stage, bad_events, expect_msg in (
                    (None, ("PROBE", ""), "--stage"),
                    ("A", ("", "   "), "empty"),
                    ("B", ("", "   "), "empty"),
                    ("C", ("", "   "), "empty"),
                    ("D", (None, ""), "needs --event"),
            ):
                for bad in bad_events:
                    args = argparse.Namespace(slug="x", stage=stage, provider="codex", model=None, effort=None,
                                              event=bad, dry_run=True, ignore_hold=False)
                    err = io.StringIO()
                    with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                          mock.patch.object(fleet.ws, "classify"),
                          mock.patch.object(fleet, "fleet_dir", return_value=root),
                          mock.patch.object(fleet, "sessions", return_value=[]),
                          mock.patch.object(fleet, "gather_usage", return_value=[]),
                          mock.patch.object(fleet, "launch_stage", side_effect=AssertionError("started")),
                          mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err)):
                        code = fleet.cmd_launch(args, "base", "o/r")
                    self.assertEqual(code, 1, (stage, bad))
                    self.assertIn("refused:", err.getvalue(), (stage, bad))
                    self.assertIn(expect_msg, err.getvalue(), (stage, bad))

    def test_launch_stage_older_worktree_keeps_event_paths_intact(self):
        # End-to-end check for Stage B finding 1: launch_stage on a worktree lacking `## The stages`.
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            head = "a" * 40
            (root / st.STATE_FILE).write_text(
                f"stage: B\nstatus: done\nnext: C\nhead: {head}\npr: 7\nholds: none\n", encoding="utf-8"
            )
            event = "Owner approved editing C:/repos/feature/docs/process/task-loop.md"
            script_doc = (fleet.SCRIPT_CHECKOUT / st.LOOP_DOC).as_posix()
            for stage, key in (("A", ["stage:A"]), ("B", [f"stage:B:{head[:12]}"]),
                               ("C", [f"stage:C:{head[:12]}"]), ("D", ["manual:t"])):
                for provider in st.PROVIDERS:
                    out = io.StringIO()
                    with (mock.patch.object(fleet, "stage_exes", return_value=EXES),
                          mock.patch.object(fleet, "handover_worker",
                                            return_value=("claude", "claude-opus-5-5", "high")),
                          mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO()) as err):
                        code = fleet.launch_stage("base", root, "x", tmp, stage, provider, None, None,
                                                  key, event, [], dry_run=True, head=head)
                    self.assertEqual(code, 0, (stage, provider, err.getvalue()))
                    printed = out.getvalue()
                    self.assertIn(f"{script_doc}, stage {stage}", printed, (stage, provider))
                    self.assertIn(event, printed, (stage, provider))
                    self.assertNotIn(f"C:/repos/feature/{script_doc}", printed, (stage, provider))

    def test_repeated_event_flag_is_refused_by_cli_parser(self):
        # Stage B finding on #2064: repeated --event must not silently drop earlier messages.
        import io
        from unittest import mock
        parser = fleet.build_parser()
        single = parser.parse_args(["launch", "x", "--stage", "A", "--event", "only once"])
        self.assertEqual(single.event, "only once")
        omitted = parser.parse_args(["launch", "x", "--stage", "A"])
        self.assertIsNone(omitted.event)
        for argv in (
                ["launch", "x", "--stage", "A", "--event", "Do not edit Foo.cpp", "--event", "Owner approved Bar.cpp"],
                ["launch", "x", "--stage", "B", "--event", "", "--event", "second"],
                ["launch", "x", "--stage", "C", "--event", "one", "--event", "two"],
                ["launch", "x", "--stage", "D", "--event", "one", "--event", "two"],
                ["launch", "x", "--event", "one", "--event", "two"],
        ):
            err = io.StringIO()
            with mock.patch("sys.stderr", err):
                with self.assertRaises(SystemExit) as ctx:
                    parser.parse_args(argv)
            self.assertEqual(ctx.exception.code, 2, argv)
            self.assertIn("--event", err.getvalue(), argv)
            self.assertIn("only once", err.getvalue(), argv)

    def test_manual_stages_respect_a_fleet_hold(self):
        import argparse
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            tree = fleet.ws.Worktree(path=tmp, head=self.HEAD, branch="feature/x")
            fleet.save(Path(tmp) / "ledger.json", {"holds": {"x": {"note": "paused"}}})
            with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch.object(fleet, "sessions", return_value=[]),
                  mock.patch.object(fleet, "gather_usage", return_value=[]) as usage,
                  mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                  mock.patch.object(fleet, "launch_stage", return_value=0)):
                for stage in "BCD":
                    args = argparse.Namespace(slug="x", stage=stage, provider=None, model=None, effort=None,
                                              event="review", dry_run=False, ignore_hold=False)
                    self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
                usage.assert_not_called()
                args.ignore_hold = True
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 0)

    def test_interruption_after_spawn_blocks_both_launch_routes(self):
        import argparse
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = fleet.ws.Worktree(path=tmp, head=self.HEAD, branch="feature/x")
            args = argparse.Namespace(slug="x", stage="D", provider="codex", model=None, effort=None,
                                      event="review", dry_run=False, ignore_hold=False)
            with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet, "fleet_dir", return_value=root),
                  mock.patch.object(fleet, "sessions", return_value=[]),
                  mock.patch.object(fleet, "gather_usage", return_value=[]),
                  mock.patch.object(fleet, "stage_exes", return_value={"codex": "codex"}),
                  mock.patch.object(fleet, "spawn_detached", return_value=4242) as spawn,
                  mock.patch.object(fleet, "process_start", side_effect=KeyboardInterrupt)):
                with self.assertRaises(KeyboardInterrupt):
                    fleet.cmd_launch(args, "base", "o/r")
                self.assertTrue(fleet.load(fleet.pending_launch(root, "x"), {})["handoff"])
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
                decision, _ = fleet.dispatch_one("base", "o/r", root, "x", {"kind": "feature", "path": tmp},
                                                 {}, [], {}, {}, True, None, 0, [], {"prs": {}})
                self.assertEqual(decision.action, "report")
                self.assertIn("interrupted launch", decision.text)
                spawn.assert_called_once()

    def test_b_must_finish_successfully_before_c_can_use_its_output(self):
        import subprocess
        import sys
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for result in (1, 0):
                def review(cmd, cwd):
                    with open(cmd.stdout, "w") as stream:
                        rc = subprocess.run(cmd.argv[:3] + [sys.executable, "-c", f"print('review'); raise SystemExit({result})"],
                                            stdout=stream, cwd=cwd).returncode
                    self.assertEqual(rc, result)
                    return 4242

                with (mock.patch.object(fleet, "stage_exes", return_value={"agy": "agy"}),
                      mock.patch.object(fleet, "spawn_detached", review),
                      mock.patch.object(fleet, "process_start", return_value=None)):
                    self.assertEqual(fleet.launch_stage("base", root, "x", tmp, "B", "agy", None, None,
                                                       ["stage:B:" + self.HEAD[:12]], None, [], False, self.HEAD), 0)
                    ledger = fleet.load(root / "ledger.json", {})
                    fleet.finalize_runs(ledger, [], [], {"x": tmp})
                runs = ledger["stages"]["x"]
                self.assertTrue(Path(st.run_findings(runs[-1]["log"])).stat().st_size)
                self.assertEqual(fleet.findings_ready(runs, self.HEAD), result == 0)
                self.assertEqual((root / st.FINDINGS_FILE).exists(), result == 0)
                fleet.save(root / "ledger.json", ledger)

    def test_a_gemini_launch_runs_at_effort_medium_at_most(self):
        # Owner, 2026-12-18: Neon at effort medium, "definitely not higher than that". A `--model`
        # or HANDOVER.md `-high`/`-xhigh` and an `--effort` above medium are lowered, with a note.
        import io
        import tempfile
        from unittest import mock
        self.assertEqual(st.agy_model('review'), "gemini-4-neon-medium")
        self.assertEqual(st.cap_effort("agy", "gemini-4-neon-medium", None), ("gemini-4-neon-medium", None, []))
        self.assertEqual(st.cap_effort("agy", "gemini-4-neon-low", "low"), ("gemini-4-neon-low", "low", []))
        self.assertEqual(st.cap_effort("agy", "claude-opus-5-5-high", "high"), ("claude-opus-5-5-high", "high", []))
        model, effort, notes = st.cap_effort("agy", "gemini-4-neon-xhigh", "high")
        self.assertEqual((model, effort), ("gemini-4-neon-medium", "medium"))
        self.assertEqual(notes, ["gemini-4-neon-xhigh lowered to gemini-4-neon-medium: Gemini Neon runs at effort "
                                 "medium at most (.claude/fleet/models.json)",
                                 "effort high lowered to medium: Gemini Neon runs at effort medium at most "
                                 "(.claude/fleet/models.json)"])
        with tempfile.TemporaryDirectory() as tmp:
            out = io.StringIO()
            with (mock.patch.object(fleet, "stage_exes", return_value={"agy": "agy"}),
                  mock.patch("sys.stdout", out)):
                self.assertEqual(fleet.launch_stage("base", Path(tmp), "x", tmp, "B", "agy", "gemini-4-neon-high", "xhigh",
                                                   ["stage:B:" + self.HEAD[:12]], None, [], True, self.HEAD), 0)
            shown = out.getvalue()
            self.assertIn("note: gemini-4-neon-high lowered to gemini-4-neon-medium", shown)
            self.assertIn("note: effort xhigh lowered to medium", shown)
            self.assertIn("--model gemini-4-neon-medium --effort medium", shown)
            self.assertNotIn("neon-high", shown.split("note:")[-1].split("\n", 1)[1])

    def test_c_preview_sees_an_exited_successful_b_before_the_watcher_closes_it(self):
        import argparse
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / st.STATE_FILE).write_text(f"stage: A\nstatus: done\nnext: B\nhead: {self.HEAD}\n", encoding="utf-8")
            run = dict(stage="B", provider="agy", log=str(root / "b"), review_ok=str(root / "b.ok"),
                       events=["stage:B:" + self.HEAD[:12]])
            Path(st.run_findings(run["log"])).write_text("review", encoding="utf-8")
            ledger = root / "ledger.json"
            fleet.save(ledger, {"stages": {"x": [run]}})
            before = ledger.read_bytes()
            tree = fleet.ws.Worktree(path=tmp, head=self.HEAD, branch="feature/x")
            args = argparse.Namespace(slug="x", stage="C", provider=None, model=None, effort=None,
                                      event=None, dry_run=True, ignore_hold=False)
            with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet, "fleet_dir", return_value=root),
                  mock.patch.object(fleet, "sessions", return_value=[]),
                  mock.patch.object(fleet, "gather_usage", return_value=[]),
                  mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                  mock.patch.object(fleet, "launch_stage", return_value=0) as launch):
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
                Path(run["review_ok"]).touch()
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 0)
                launch.assert_called_once()
            self.assertEqual(ledger.read_bytes(), before)
            self.assertFalse((root / st.FINDINGS_FILE).exists())

    def test_a_hand_launched_c_needs_findings_for_states_head_and_is_keyed_on_it(self):
        # Codex on #2050's fix: a manual C keyed on a moved HEAD consumed that head's C event, and one
        # at a head no review covered (a GPU round's commit) was told FINDINGS.md reviewed it.
        import argparse
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: D\nstatus: done\nnext: C\nhead: " + "a" * 40 + "\n"
                                                   "holds: none\n", encoding="utf-8")
            tree = fleet.ws.Worktree(path=tmp, head="b" * 40, branch="feature/x")
            calls = []
            args = argparse.Namespace(slug="x", stage="C", provider=None, model=None, effort=None, event=None,
                                      dry_run=True, ignore_hold=False)
            for reviewed, expect in ((False, 1), (True, 0)):
                with (mock.patch.object(fleet.ws, "list_worktrees", lambda base: [tree]),
                      mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)),
                      mock.patch.object(fleet, "sessions", lambda: []),
                      mock.patch.object(fleet, "gather_usage", lambda fdir: []),
                      mock.patch.object(fleet, "stage_choice", lambda *a, **k: ("claude", None)),
                      mock.patch.object(fleet, "findings_ready", lambda runs, head: reviewed and head == "a" * 40),
                      mock.patch.object(fleet, "launch_stage", lambda *a, **k: calls.append(a) or 0),
                      mock.patch("sys.stderr", io.StringIO()) as err):
                    self.assertEqual(fleet.launch_locked(args, "base", "o/r"), expect, err.getvalue())
            self.assertEqual(len(calls), 1)
            self.assertEqual(calls[0][8], ["stage:C:" + "a" * 12])  # STATE.md's head, not the checked-out one
            self.assertEqual(calls[0][-1], "a" * 40)

    def test_manual_launch_closes_only_its_predecessor_before_replacing_the_handoff(self):
        import argparse
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            ledger = Path(tmp) / "ledger.json"
            tree = fleet.ws.Worktree(path=tmp, head="a" * 40, branch="feature/x")
            run = dict(stage="D", provider="claude", background=True, session_id="abc", handoff="first")
            idle = [{"id": "abc123", "status": "idle"}]
            fleet.save(ledger, {"stages": {"x": [run], "other": [run]}})
            args = argparse.Namespace(slug="x", stage="D", provider="codex", model=None, effort=None,
                                      event="review", dry_run=False, ignore_hold=False)

            def launch(*a, **k):
                rows = fleet.load(ledger, {})["stages"]
                self.assertNotIn("ended", rows["other"][0])
                self.assertEqual(bool(rows["x"][0].get("ended")), not args.dry_run)
                if not args.dry_run:
                    path.write_text("stage: D\nstatus: done\nhandoff: second\n", encoding="utf-8")
                return 0

            with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch.object(fleet, "sessions", return_value=idle),
                  mock.patch.object(fleet, "gather_usage", return_value=[]),
                  mock.patch.object(fleet, "stage_choice", return_value=("codex", None)),
                  mock.patch.object(fleet, "stop_finished_session", return_value=[]) as stop,
                  mock.patch.object(fleet, "launch_stage", side_effect=launch) as spawn):
                path.write_text("stage: D\nstatus: done\nhandoff: wrong\n", encoding="utf-8")
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
                spawn.assert_not_called()
                path.write_text("stage: D\nstatus: done\nhandoff: first\n", encoding="utf-8")
                args.dry_run = True
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 0)
                stop.assert_not_called()
                args.dry_run = False
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 0)
                stop.assert_called_once()
                self.assertTrue(fleet.load(ledger, {})["stages"]["x"][0]["ended"])

    def test_a_hand_launch_reads_state_md_s_provider_and_pins_a_named_one(self):
        # Neon on #2050's fix: nothing pinned `launch_locked`'s wiring to the provider choice.
        import argparse
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: D\nstatus: done\nnext: D\nhead: " + "a" * 40 + "\npr: 7\n"
                                                   "holds: none\nprovider: codex\n", encoding="utf-8")
            tree = fleet.ws.Worktree(path=tmp, head="a" * 40, branch="feature/x")
            for wanted in (None, "agy"):
                seen, launched = [], []
                args = argparse.Namespace(slug="x", stage="D", provider=wanted, model=None, effort=None, event="e",
                                          dry_run=True, ignore_hold=False)
                with (mock.patch.object(fleet.ws, "list_worktrees", lambda base: [tree]),
                      mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)),
                      mock.patch.object(fleet, "sessions", lambda: []),
                      mock.patch.object(fleet, "gather_usage", lambda fdir: []),
                      mock.patch.object(fleet, "stage_exes", lambda: {"claude": "c", "codex": "x", "agy": "a"}),
                      mock.patch.object(fleet, "stage_choice",
                                        lambda *a, **k: seen.append(k.get("state_provider")) or (a[4] or "codex", None)),
                      mock.patch.object(fleet, "launch_stage", lambda *a, **k: launched.append((a[5], k)) or 0),
                      mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                    self.assertEqual(fleet.launch_locked(args, "base", "o/r"), 0)
                self.assertEqual(seen, ["codex"])
                self.assertEqual(launched, [(wanted or "codex", {"pinned": bool(wanted)})])
            # and launch_stage records the pin in the ledger row
            with (mock.patch.object(fleet, "stage_exes", lambda: {"codex": "codex"}),
                  mock.patch.object(fleet, "handover_worker", lambda path: None),
                  mock.patch.object(fleet, "spawn_detached", lambda cmd, cwd: 4242),
                  mock.patch.object(fleet, "process_start", lambda pid: "t"),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                for pinned in (True, False):
                    self.assertEqual(fleet.launch_stage("base", Path(tmp), "x", tmp, "D", "codex", "gpt-6.3-astra", "high",
                                                        ["manual:t"], "e", [], dry_run=False, head="a" * 40,
                                                        pinned=pinned), 0)
            rows = json.loads((Path(tmp) / "ledger.json").read_text(encoding="utf-8"))["stages"]["x"]
            self.assertEqual([r.get("pinned_provider") for r in rows], [True, None])
            self.assertNotEqual(rows[0]["handoff"], rows[1]["handoff"])
            for row in rows:
                self.assertIn(f"handoff: {row['handoff']}", Path(row["log"] + ".goal.txt").read_text(encoding="utf-8"))
            # Neon on #2050's fix: a torn read at launch is a deferral for dispatch, a refusal by hand.
            with (mock.patch.object(fleet, "stage_exes", lambda: {"codex": "codex"}),
                  mock.patch.object(fleet, "handover_worker", lambda path: None),
                  mock.patch.object(fleet, "state_snapshot", mock.Mock(side_effect=RuntimeError("kept changing"))),
                  mock.patch.object(fleet, "spawn_detached", lambda cmd, cwd: self.fail("started")),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                for expect_stamp, code in (("s", fleet.STALE_HANDOFF), (None, 1)):
                    self.assertEqual(fleet.launch_stage("base", Path(tmp), "x", tmp, "D", "codex", "gpt-6.3-astra",
                                                        "high", ["manual:t"], "e", [], dry_run=False, head="a" * 40,
                                                        expect_stamp=expect_stamp), code)

    def test_c_fixes_the_findings_of_its_own_head(self):
        # Codex on #2050's fix: FINDINGS.md is shared, and a later B for another head overwrote it; C
        # gets its head's findings back from that B run's own file, or is not started.
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            wt, fdir = Path(tmp) / "wt", Path(tmp) / "fleet"
            wt.mkdir()
            fdir.mkdir()
            (wt / st.STATE_FILE).write_text("stage: B\nstatus: done\nnext: C\nhead: " + "a" * 40 + "\nholds: none\n",
                                            encoding="utf-8")
            (wt / st.FINDINGS_FILE).write_text("findings of b\n", encoding="utf-8")
            runs = []
            for head, text in (("a", "findings of a\n"), ("b", "findings of b\n")):
                log = str(fdir / f"x-B-{head}")
                Path(st.run_findings(log)).write_text(text, encoding="utf-8")
                Path(log + ".ok").touch()
                runs.append({"stage": "B", "provider": "codex", "events": [f"stage:B:{head * 12}"],
                             "ended": "t", "log": log, "review_ok": log + ".ok"})
            spawned = []

            def start_c(cmd, cwd):
                spawned.append((Path(cwd) / st.FINDINGS_FILE).read_text(encoding="utf-8"))
                return 4242

            with (mock.patch.object(fleet, "stage_exes", lambda: {"claude": "claude", "codex": "codex"}),
                  mock.patch.object(fleet, "handover_worker", lambda path: None),
                  mock.patch.object(fleet, "spawn_detached", start_c),
                  mock.patch.object(fleet, "process_start", lambda pid: "t"),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()) as err):
                # The handoff moved to a after selecting b. Both heads have findings. Refuse before
                # copying a's file, consuming b's event or starting a worker.
                ledger = json.dumps({"stages": {"x": runs}})
                (fdir / "ledger.json").write_text(ledger, encoding="utf-8")
                code = fleet.launch_stage("base", fdir, "x", str(wt), "C", "codex", "gpt-6.3-astra", "high",
                                          ["stage:C:" + "b" * 12], None, [], dry_run=False, head="b" * 40)
                self.assertEqual(code, 1)
                self.assertIn("STATE.md changed", err.getvalue())
                self.assertFalse(spawned)
                self.assertEqual((fdir / "ledger.json").read_text(encoding="utf-8"), ledger)
                self.assertEqual((wt / st.FINDINGS_FILE).read_text(encoding="utf-8"), "findings of b\n")
                # The last check must still protect the shared file after preparing C's findings.
                original = (wt / st.FINDINGS_FILE).read_bytes()
                stamp = fleet.state_stamp(str(wt))
                copy = fleet.shutil.copyfile

                def edit_after_copy(src, dst):
                    copy(src, dst)
                    (wt / st.STATE_FILE).write_bytes(b"stage: B\nstatus: blocked\n")

                saved = (wt / st.STATE_FILE).read_bytes()
                with mock.patch.object(fleet.shutil, "copyfile", edit_after_copy):
                    code = fleet.launch_stage("base", fdir, "x", str(wt), "C", "codex", "gpt-6.3-astra", "high",
                                              ["stage:C:" + "a" * 12], None, [], False, "a" * 40, expect_stamp=stamp)
                self.assertEqual(code, fleet.STALE_HANDOFF)
                self.assertFalse(spawned)
                self.assertEqual((wt / st.FINDINGS_FILE).read_bytes(), original)
                self.assertEqual((fdir / "ledger.json").read_text(encoding="utf-8"), ledger)
                self.assertEqual(set(wt.iterdir()), {wt / st.STATE_FILE, wt / st.FINDINGS_FILE})
                (wt / st.STATE_FILE).write_bytes(saved)
                replace = os.replace

                def refuse_findings(src, dst):
                    if dst == wt / st.FINDINGS_FILE:
                        raise PermissionError("busy")
                    replace(src, dst)

                with mock.patch.object(os, "replace", side_effect=refuse_findings):
                    code = fleet.launch_stage("base", fdir, "x", str(wt), "C", "codex", "gpt-6.3-astra", "high",
                                              ["stage:C:" + "a" * 12], None, [], False, "a" * 40)
                self.assertEqual(code, 1)
                self.assertFalse(spawned)
                self.assertEqual((wt / st.FINDINGS_FILE).read_bytes(), original)
                self.assertEqual(set(wt.iterdir()), {wt / st.STATE_FILE, wt / st.FINDINGS_FILE})
                for ledger_runs, expect in ((runs[1:], 1), (runs, 0)):  # without a's review, then with it
                    (fdir / "ledger.json").write_text(json.dumps({"stages": {"x": ledger_runs}}), encoding="utf-8")
                    code = fleet.launch_stage("base", fdir, "x", str(wt), "C", "codex", "gpt-6.3-astra", "high",
                                              ["stage:C:" + "a" * 12], None, [], dry_run=False, head="a" * 40)
                    self.assertEqual(code, expect, err.getvalue())
            self.assertEqual(spawned, ["findings of a\n"])
            self.assertEqual((wt / st.FINDINGS_FILE).read_text(encoding="utf-8"), "findings of a\n")

    def test_a_block_written_after_the_snapshot_stops_the_advance(self):
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            state = "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n"
            path.write_text(state, encoding="utf-8")
            blocked = state.replace("status: done", "status: blocked")

            def block(_):
                path.write_text(blocked, encoding="utf-8")
                return self.HEAD

            runs = [{"stage": "B", "events": ["stage:B:0123456789ab"], "ended": "t"}]
            with (mock.patch.object(fleet, "worktree_head", block),
                  mock.patch.object(fleet, "findings_ready", return_value=True),
                  mock.patch.object(fleet, "launch_stage") as launch):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                          {"stages": {"x": runs}}, [], {}, {}, True, None, 0.0, [], {"prs": {}})
            self.assertEqual(d.action, "wait")
            self.assertIn("STATE.md changed", d.text)
            launch.assert_not_called()
            self.assertEqual(path.read_text(encoding="utf-8"), blocked)

            # The operator saves while the replacement header is being prepared.
            path.write_text(state, encoding="utf-8")
            render = st.set_state

            def edit_while_rendering(text, values):
                block(None)
                return render(text, values)

            with (mock.patch.object(fleet, "worktree_head", return_value=self.HEAD),
                  mock.patch.object(fleet, "findings_ready", return_value=True),
                  mock.patch.object(st, "set_state", edit_while_rendering),
                  mock.patch.object(fleet, "launch_stage") as launch):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                          {"stages": {"x": runs}}, [], {}, {}, True, None, 0.0, [], {"prs": {}})
            self.assertEqual(d.action, "wait")
            launch.assert_not_called()
            self.assertEqual(path.read_text(encoding="utf-8"), blocked)

    def test_the_advance_hands_its_own_write_s_stamp_to_the_c_launch(self):
        # The pass's own B->C write changes the stamp: C is checked against that write, not deferred by it.
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: none\n", encoding="utf-8")
            runs = [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"},
                    {"stage": "B", "provider": "codex", "events": ["stage:B:0123456789ab"], "ended": "t"}]
            seen = []
            with (mock.patch.object(fleet, "findings_ready", return_value=True),
                  mock.patch.object(fleet, "handover_worker", lambda p: None),
                  mock.patch.object(fleet, "launch_stage",
                                    lambda *a, **k: seen.append((a[4], k["expect_stamp"], fleet.state_stamp(tmp))) or 0)):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                          {"stages": {"x": runs}}, [], {}, {"claude": "claude"}, True, None, 0.0, [],
                                          {"prs": {}})
            self.assertEqual((d.action, d.stage), ("launch", "C"), d.text)
            self.assertEqual(len(seen), 1)
            stage, expected, actual = seen[0]
            self.assertEqual((stage, expected), ("C", actual))
            self.assertEqual(fleet.read_state(tmp)["next"], "C")
            # Neon on #2050's fix: an advance whose write does not read back as itself, or that reads
            # torn, defers C instead of launching on another STATE.md.
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: none\n", encoding="utf-8")
            torn = mock.Mock(side_effect=[fleet.state_snapshot(tmp), RuntimeError("kept changing")])

            set_state = st.set_state
            cut = (Path(tmp) / st.STATE_FILE).read_bytes() + b"\n## Notes\n\xe2"

            def cut_during_advance(text, values):
                (Path(tmp) / st.STATE_FILE).write_bytes(cut)
                return set_state(text, values)

            cutting = mock.patch.object(fleet.st, "set_state", cut_during_advance)
            for patch in (mock.patch.object(fleet.st, "set_state", lambda text, values: text.replace("done", "blocked")),
                          cutting,
                          mock.patch.object(fleet, "state_snapshot", torn),
                          mock.patch.object(Path, "read_text", mock.Mock(side_effect=FileNotFoundError("gone"))),
                          mock.patch.object(Path, "read_text", mock.Mock(side_effect=UnicodeDecodeError("utf-8", b"\xe2", 0, 1, "cut")))):
                (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                       "holds: none\n", encoding="utf-8")
                with (patch, mock.patch.object(fleet, "findings_ready", return_value=True),
                      mock.patch.object(fleet, "handover_worker", lambda p: None),
                      mock.patch.object(fleet, "launch_stage", lambda *a, **k: self.fail("launched"))):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                              {"stages": {"x": runs}}, [], {}, {"claude": "claude"}, True, None, 0.0,
                                              [], {"prs": {}})
                self.assertEqual((d.action, d.text), ("wait", "deferred: STATE.md changed during the advance"))
                if patch is cutting:
                    self.assertEqual((Path(tmp) / st.STATE_FILE).read_bytes(), cut)

    def test_failed_advance_preserves_b_for_retry(self):
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            before = b"stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n\n## Notes\nkeep me\n"
            path.write_bytes(before)
            runs = [{"stage": "B", "provider": "codex", "events": ["stage:B:0123456789ab"], "ended": "t"}]

            def partial_write(target, *args, **kwargs):
                target.write_bytes(b"stage: B")
                raise OSError("disk full")

            for failure in (mock.patch.object(Path, "write_text", partial_write),
                            mock.patch.object(os, "replace", side_effect=PermissionError("busy"))):
                with (failure, mock.patch.object(fleet, "findings_ready", return_value=True),
                      mock.patch.object(fleet, "launch_stage") as launch):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                              {"stages": {"x": runs}}, [], {}, {"claude": "claude"}, True, None, 0.0,
                                              [], {"prs": {}})
                self.assertEqual(d.action, "wait")
                self.assertIn("cannot advance", d.text)
                launch.assert_not_called()
                self.assertEqual(path.read_bytes(), before)
                self.assertEqual(list(Path(tmp).iterdir()), [path])

    def test_the_watcher_starts_d_on_state_md_s_provider(self):
        # The orchestrator on #2050: `watch` started D on claude (A's) although STATE.md said codex.
        import tempfile
        from unittest import mock
        runs = [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"},
                {"stage": "D", "provider": "claude", "events": ["review:t0"], "ended": "t"}]
        pr = {"number": 7, "threads": 1, "checks": [], "mergeable": "MERGEABLE"}
        for line, expect in (("provider: codex\n", "codex"), ("", "claude")):
            with tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / st.STATE_FILE).write_text("stage: D\nstatus: done\nnext: D\nhead: 0123456789abcdef\n"
                                                       "pr: 7\nholds: none\n" + line, encoding="utf-8")
                launched = []
                with (mock.patch.object(fleet, "newest_coderabbit_review", lambda repo, n: "t1"),
                      mock.patch.object(fleet, "newest_open_reply", lambda *a: None),
                      mock.patch.object(fleet, "handover_worker", lambda p: None),
                      mock.patch.object(fleet, "launch_stage", lambda *a, **k: launched.append(a[5]) or 0)):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp, "open_pr": 7},
                                              {"stages": {"x": runs}}, [], {}, {"claude": "claude", "codex": "codex"},
                                              True, None, 0.0, [], {"prs": {"7": pr}})
            self.assertEqual((d.action, d.stage, launched), ("launch", "D", [expect]), d.text)

    def test_a_handoff_edited_after_the_pass_read_it_is_not_launched(self):
        # CodeRabbit on #2050 (PRRT_kwDOGiS2f87ErSpK): a direct edit to `status: blocked` keeps the head,
        # so the launch's head check passed it. Every automatic launch checks the stamp the pass decided on.
        import io
        import tempfile
        from unittest import mock
        real_launch = fleet.launch_stage
        for stage, state, runs in (
                ("B", "stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n",
                 [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"}]),
                ("D", "stage: D\nstatus: done\nnext: D\nhead: 0123456789abcdef\npr: 7\nholds: none\n",
                 [{"stage": "A", "provider": "claude", "model": "claude-opus-5-5", "effort": "high",
                   "events": ["stage:A"], "ended": "t"},
                  {"stage": "D", "provider": "claude", "events": ["review:t0"], "ended": "t"}])):
            for edit, launched in (("early", False), ("late", False), ("torn", False), (None, True)):
                with tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp) / st.STATE_FILE
                    path.write_text(state, encoding="utf-8")
                    (Path(tmp) / "ledger.json").write_text(json.dumps({"stages": {"x": runs}}), encoding="utf-8")
                    spawned, seen = [], []

                    def launch(*a, **k):
                        seen.append(k.get("expect_stamp"))
                        if edit == "early":  # the direct edit lands between the pass's read and the launch
                            path.write_text(state.replace("status: done", "status: blocked"), encoding="utf-8")
                        return real_launch(*a, **k)

                    def prepare(meters):
                        if edit == "late":
                            path.write_text(state.replace("status: done", "status: blocked"), encoding="utf-8")
                        if edit == "torn":
                            path.write_bytes(state.encode("utf-8") + b"\n## Notes\n\xe2")
                        return {}

                    pr = {"number": 7, "threads": 1, "checks": [], "mergeable": "MERGEABLE"}
                    with (mock.patch.object(fleet, "launch_stage", launch),
                          mock.patch.object(fleet, "weekly_snapshot", prepare),
                          mock.patch.object(fleet.time, "sleep"),
                          mock.patch.object(fleet, "newest_coderabbit_review", lambda repo, n: "t1"),
                          mock.patch.object(fleet, "newest_open_reply", lambda *a: None),
                          mock.patch.object(fleet, "stage_exes", lambda: {"claude": "claude", "codex": "codex"}),
                          mock.patch.object(fleet, "handover_worker", lambda p: None),
                          mock.patch.object(fleet, "spawn_detached", lambda cmd, cwd: spawned.append(cmd) or 4242),
                          mock.patch.object(fleet, "process_start", lambda pid: "t"),
                          mock.patch.object(fleet, "start_claude_bg", lambda argv, cwd, pending, **kw: spawned.append(argv) or (0, "s", None, "started")),
                          mock.patch.object(fleet, "report_bg_state", lambda *a: 0),
                          mock.patch.object(fleet, "ensure_mcp_approval", lambda *a: ""),
                          mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                        d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x",
                                                  {"kind": "feature", "path": tmp, "open_pr": 7 if stage == "D" else None},
                                                  {"stages": {"x": runs}}, [], {}, {"claude": "claude", "codex": "codex"},
                                                  True, None, 0.0, [], {"prs": {"7": pr} if stage == "D" else {}})
                    self.assertEqual(d.stage, stage)
                    self.assertTrue(seen and seen[0], (stage, d))  # the pass's own stamp went to the launch
                    self.assertEqual(bool(spawned), launched, (stage, edit, d))
                    self.assertEqual(d.action, "launch" if launched else "wait", (stage, edit, d.text))
                    if not launched:
                        self.assertIn("STATE.md changed", d.text)
                        self.assertEqual(json.loads((Path(tmp) / "ledger.json").read_text(encoding="utf-8")),
                                         {"stages": {"x": runs}})  # the event stays unhandled

    def test_cut_utf8_in_notes_defers_dispatch_and_refuses_manual_launch(self):
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            path.write_bytes(b"stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n\n## Notes\n\xe2\x80")
            ledger = {"stages": {"x": [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"}]}}
            tree = mock.Mock(branch="feature/x", path=tmp)
            args = mock.Mock(slug="x", stage="D", dry_run=False, event="retry")
            with (mock.patch.object(fleet.time, "sleep") as retry,
                  mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch.object(fleet, "sessions", return_value=[]),
                  mock.patch.object(fleet, "gather_usage", return_value=[]),
                  mock.patch.object(fleet, "launch_stage", side_effect=AssertionError("started")),
                  mock.patch("sys.stderr", io.StringIO()) as err):
                decision, weight = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                                       ledger, [], {}, EXES, True, None, 0.0, [], {"prs": {}})
                self.assertEqual((decision.action, weight), ("wait", 0.0))
                self.assertEqual(retry.call_count, 5)
                self.assertTrue(decision.text.startswith("deferred:"))
                self.assertIn(str(path), decision.text)
                self.assertIn(f"UTF-8 at byte {path.stat().st_size - 2}", decision.text)
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
                self.assertIn("refused:", err.getvalue())
                self.assertIn("UTF-8", err.getvalue())

    def test_unstable_manual_dry_run_refuses_without_taking_dispatch_lock(self):
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            args = mock.Mock(slug="x", stage="D", dry_run=True, event="retry")
            tree = mock.Mock(branch="feature/x", path=tmp)
            with (mock.patch.object(fleet.ws, "list_worktrees", return_value=[tree]),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch.object(fleet, "dispatch_lock", side_effect=AssertionError("dry run took lock")),
                  mock.patch.object(fleet, "sessions", return_value=[]),
                  mock.patch.object(fleet, "gather_usage", return_value=[]),
                  mock.patch.object(fleet, "state_snapshot", side_effect=RuntimeError("unstable")),
                  mock.patch("sys.stderr", io.StringIO()) as err):
                self.assertEqual(fleet.cmd_launch(args, "base", "o/r"), 1)
                self.assertIn("refused: unstable", err.getvalue())

    def test_state_set_refuses_invalid_provider_or_pr_and_preserves_state_on_failure(self):
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            path.write_text(STATE, encoding="utf-8")
            args = mock.Mock(slug="x", set=["status=blocked", "provider=gpt"])
            with (mock.patch.object(fleet, "worktree_for", return_value=mock.Mock(path=tmp)),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch("sys.stderr", io.StringIO()) as err, mock.patch("sys.stdout", io.StringIO())):
                before = fleet.state_stamp(tmp)
                self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 1)
                self.assertIn("refused: provider", err.getvalue())
                self.assertEqual(fleet.state_stamp(tmp), before)
                for edit in ("stage=E", "status=oops", "next=E", "head=", "pr=", "next=", "stats=blocked",
                             "provider", "effort=max", "=value", "handoff", "holds=none\nstats=blocked"):
                    args.set = [edit]
                    self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 1, edit)
                    self.assertEqual(fleet.state_stamp(tmp), before)
                for bad in ("²", "9" * 5000):
                    args.set = ["status=blocked", "pr=" + bad]
                    self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 1)
                    self.assertEqual(fleet.state_stamp(tmp), before)
                args.set = ["stage=D", "status=done", "handoff=new", "effort=low"]
                with mock.patch.object(os, "replace", side_effect=PermissionError("busy")):
                    self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 1)
                self.assertEqual(fleet.state_stamp(tmp), before)
                self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 0)
                self.assertEqual(fleet.read_state(tmp)["handoff"], "new")
                self.assertEqual(fleet.read_state(tmp)["effort"], "low")
                for status in ("working", "blocked"):
                    args.set = ["status=" + status, "handoff="]
                    self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 0)
                    self.assertEqual(fleet.read_state(tmp)["status"], status)
                    self.assertEqual(fleet.read_state(tmp)["handoff"], "")
                for provider in (*st.PROVIDERS, ""):
                    args.set = ["provider=" + provider]
                    self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 0)
                    self.assertEqual(fleet.read_state(tmp)["provider"], provider)

    def test_state_set_cannot_write_inside_an_applied_dispatch(self):
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            path.write_text(STATE, encoding="utf-8")
            args = mock.Mock(slug="x", set=["status=blocked"])
            with (mock.patch.object(fleet, "worktree_for", return_value=mock.Mock(path=tmp)),
                  mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch("sys.stderr", io.StringIO()), mock.patch("sys.stdout", io.StringIO())):
                with fleet.dispatch_lock(Path(tmp)), mock.patch.object(fleet.time, "monotonic", side_effect=[0, 601]):
                    self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 1)
                    self.assertEqual(path.read_text(encoding="utf-8"), STATE)
                self.assertEqual(fleet.cmd_state(args, "base", "o/r"), 0)
                self.assertEqual(fleet.read_state(tmp)["status"], "blocked")

    def test_an_advance_after_a_gpu_round_keeps_its_handover_readable(self):
        # CodeRabbit on #2050: a pre-PR GPU round D returned to B for a head whose findings exist; the
        # advance wrote `stage: B` over D's handoff, C was deferred, and the next pass read D as a
        # round that never wrote STATE.md.
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            path.write_text("stage: D\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n", encoding="utf-8")
            runs = [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t", "started": "2026-12-15T10:00:00"},
                    {"stage": "B", "provider": "codex", "events": ["stage:B:0123456789ab"], "ended": "t", "log": "b",
                     "started": "2026-12-15T11:00:00"},
                    {"stage": "D", "provider": "claude", "events": ["gpu:g"], "ended": "t", "state_before": "before",
                     "started": "2026-12-15T12:00:00"}]
            ledger = {"stages": {"x": runs}}
            with (mock.patch.object(fleet, "findings_ready", lambda r, h: True),
                  mock.patch.object(fleet, "stage_choice", lambda *a, **k: (None, None))):  # every provider over its line
                for _ in range(2):  # the applied pass that advances, then the pass after the deferred C
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger,
                                              [], {}, {}, True, None, 0.0, [], {"prs": {}})
                    self.assertEqual((d.action, d.stage), ("wait", "C"), d.text)
                    self.assertIn("deferred", d.text)
            header = st.parse_state(path.read_text(encoding="utf-8"))
            self.assertEqual((header["stage"], header["status"], header["next"]), ("D", "done", "C"))
        # After a B run the advance still names B as the stage that finished.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / st.STATE_FILE
            path.write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: none\n", encoding="utf-8")
            with (mock.patch.object(fleet, "findings_ready", lambda r, h: True),
                  mock.patch.object(fleet, "stage_choice", lambda *a, **k: (None, None))):
                fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                   {"stages": {"x": runs[:2]}}, [], {}, {}, True, None, 0.0, [], {"prs": {}})
            self.assertEqual(st.parse_state(path.read_text(encoding="utf-8"))["stage"], "B")

    def test_a_held_claim_reaches_decide_as_a_grant(self):
        holder = {"slug": "x", "kind": "correctness", "minutes": 600, "since": fleet.local_now().isoformat()}
        d = self.decision("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\nholds: gpu pc correctness\n",
                          {"holder": holder, "queue": []})
        self.assertEqual((d.stage, d.events), ("D", [f"gpu:{holder['since']}"]))

    def test_the_last_check_before_a_gpu_launch_uses_the_kind_the_goal_was_written_for(self):
        # Gemini on #2082's fix: with a bare `holds: gpu pc` the goal follows the held claim's kind, so the
        # recheck must too; given None it would let a renewal as another kind through under the same grant.
        import tempfile
        from unittest import mock
        holder = {"slug": "x", "kind": "correctness", "minutes": 600, "since": fleet.local_now().isoformat()}
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: gpu pc\n", encoding="utf-8")
            ledger = {"stages": {"x": [{"stage": "A", "provider": "claude", "events": ["stage:A"], "ended": "t"}]},
                      "gpu": {"holder": holder, "queue": []}}
            kinds, launched = [], []
            with (mock.patch.object(fleet, "gpu_grant_current", lambda *a: kinds.append(a[5]) or False),
                  mock.patch.object(fleet, "launch_stage", lambda *a, **k: launched.append(a) or 0)):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger, [], {},
                                          {"claude": "c"}, True, None, 0.0, [], {"prs": {}})
        self.assertEqual(kinds, ["correctness"])
        self.assertEqual((d.action, launched), ("wait", []))
        self.assertIn("the GPU claim changed after this pass read the ledger", d.text)

    def test_a_gpu_round_refused_before_it_starts_gives_its_grant_back(self):
        # CodeRabbit on #2101: the refused launch left its grant held until the ack timeout.
        import tempfile
        from unittest import mock
        holder = {"slug": "x", "kind": "correctness", "minutes": 600, "since": fleet.local_now().isoformat(),
                  "grant_id": "g1", "promoted_at": fleet.local_now().isoformat()}
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: gpu pc correctness\n", encoding="utf-8")
            ledger = {"holds": {}, "launches": {}, "stages": {"x": [{"stage": "A", "provider": "claude",
                                                                      "events": ["stage:A"], "ended": "t"}]},
                      "gpu": {"holder": holder, "queue": []}}
            fleet.save(Path(tmp) / "ledger.json", ledger)
            log = []
            with (mock.patch.object(fleet, "gpu_grant_current", lambda *a: True),
                  mock.patch.object(fleet, "launch_stage", lambda *a, **k: 1)):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger, [], {},
                                          {"claude": "c"}, True, None, 0.0, log, {"prs": {}})
            gpu = fleet.load(Path(tmp) / "ledger.json", {})["gpu"]
        self.assertEqual((d.action, d.text), ("report", "launch failed (exit 1); grant requeued"))
        self.assertIsNone(gpu["holder"])
        self.assertEqual(gpu["queue"][0]["slug"], "x")
        self.assertTrue(gpu["queue"][0]["requeued_at"])
        self.assertTrue(any(line.startswith("gpu-requeued x: grant g1") and "refused (exit 1)" in line
                            for line in log), log)

    def test_a_gpu_round_deferred_by_a_state_change_gives_its_grant_back_in_its_place(self):
        # CodeRabbit's follow-up on #2101: a launch deferred because STATE.md changed starts no worker
        # either, yet kept its grant. It goes back unmarked: the next promotion takes it first again.
        import tempfile
        from unittest import mock
        holder = {"slug": "x", "kind": "correctness", "minutes": 600, "since": fleet.local_now().isoformat(),
                  "grant_id": "g1", "promoted_at": fleet.local_now().isoformat()}
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: gpu pc correctness\n", encoding="utf-8")
            ledger = {"holds": {}, "launches": {}, "stages": {"x": [{"stage": "A", "provider": "claude",
                                                                      "events": ["stage:A"], "ended": "t"}]},
                      "gpu": {"holder": holder, "queue": [{"slug": "y", "kind": "correctness", "minutes": 60,
                                                            "queued_at": fleet.local_now().isoformat()}]}}
            fleet.save(Path(tmp) / "ledger.json", ledger)
            log = []
            with (mock.patch.object(fleet, "gpu_grant_current", lambda *a: True),
                  mock.patch.object(fleet, "launch_stage", lambda *a, **k: fleet.STALE_HANDOFF)):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger, [], {},
                                          {"claude": "c"}, True, None, 0.0, log, {"prs": {}})
            gpu = fleet.load(Path(tmp) / "ledger.json", {})["gpu"]
        self.assertEqual((d.action, d.text), ("wait", "deferred: STATE.md changed after this pass read it; grant requeued"))
        self.assertIsNone(gpu["holder"])
        self.assertEqual([e["slug"] for e in gpu["queue"]], ["x", "y"])
        self.assertNotIn("requeued_at", gpu["queue"][0])
        self.assertTrue(any("deferred (STATE.md changed)" in line for line in log), log)
        self.assertTrue(any(line.startswith("gpu-requeued x: grant g1") for line in log), log)

    def test_a_round_whose_session_refused_its_goal_needs_a_look(self):
        # 2026-12-19: four grant rounds sat idle behind a refused /goal and nobody was told.
        import tempfile
        from unittest import mock
        holder = {"slug": "x", "kind": "correctness", "minutes": 600, "since": fleet.local_now().isoformat(),
                  "grant_id": "g1", "promoted_at": fleet.local_now().isoformat()}
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / st.STATE_FILE).write_text("stage: A\nstatus: done\nnext: B\nhead: 0123456789abcdef\n"
                                                   "holds: gpu pc correctness\n", encoding="utf-8")
            ledger = {"holds": {}, "launches": {}, "stages": {"x": [{"stage": "A", "provider": "claude",
                                                                      "events": ["stage:A"], "ended": "t"}]},
                      "gpu": {"holder": holder, "queue": []}}
            fleet.save(Path(tmp) / "ledger.json", ledger)
            with (mock.patch.object(fleet, "gpu_grant_current", lambda *a: True),
                  mock.patch.object(fleet, "launch_stage", lambda *a, **k: fleet.GOAL_REFUSED)):
                d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp}, ledger, [], {},
                                          {"claude": "c"}, True, None, 0.0, [], {"prs": {}})
        self.assertEqual(d.action, "report")
        self.assertIn("refused its /goal and runs idle", d.text)
        self.assertIn("it holds this round's GPU grant: release it", d.text)
        self.assertEqual(fleet.decision_line(d)[:len("x: NEEDS A LOOK")], "x: NEEDS A LOOK")

    def test_a_launch_whose_goal_is_too_long_is_refused_and_starts_nothing(self):
        import io
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            head = "a" * 40
            (Path(tmp) / st.STATE_FILE).write_text(f"stage: C\nstatus: done\nnext: D\nhead: {head}\npr: 7\n"
                                                   "holds: none\n", encoding="utf-8")
            err = io.StringIO()
            with (mock.patch.object(fleet, "stage_exes", return_value=EXES),
                  mock.patch.object(fleet, "handover_worker", return_value=("claude", "claude-opus-5-5", "high")),
                  mock.patch.object(fleet, "spawn_detached") as spawn,
                  mock.patch.object(fleet, "start_claude_bg") as bg,
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err)):
                code = fleet.launch_stage("base", Path(tmp), "x", tmp, "D", "claude", None, None, ["manual:t"],
                                          "y" * st.GOAL_LIMIT, [], dry_run=False, head=head)
            self.assertEqual(code, 1)
            self.assertIn(f"Claude Code's /goal takes at most {st.GOAL_LIMIT}", err.getvalue())
            spawn.assert_not_called()
            bg.assert_not_called()
            self.assertFalse(list((Path(tmp) / "runs").glob("*.goal.txt")) if (Path(tmp) / "runs").exists() else [])

    def test_b_after_a_codex_a_launches_on_neon_and_a_deferral_names_the_skips(self):
        # #2082: #2068 waited 3 h and #2078 ~1 h on "deferred: no other provider is over its quota line".
        import tempfile
        from unittest import mock
        head = "0123456789abcdef"
        runs = [{"stage": "A", "provider": "codex", "events": ["stage:A"], "ended": "t", "started": "2026-12-17T10:00:00"}]
        claude_over, agy_claude_full = st.Meter("claude", 95, None, 80, None), st.Meter("agy-claude", 100, None, 100, None)
        codex_over = st.Meter("codex", 95, None, 40, None)  # A's own: the fallback, over its line too
        for gemini, expected in ((st.Meter("agy-gemini", 5, None, 30, None), "launch"),
                                 (st.Meter("agy-gemini", 5, None, 99, None), "wait")):
            meters = [claude_over, agy_claude_full, gemini, codex_over]
            with tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / st.STATE_FILE).write_text(f"stage: A\nstatus: done\nnext: B\nhead: {head}\nholds: none\n",
                                                       encoding="utf-8")
                launched, log = [], []
                with (mock.patch.object(fleet, "worktree_head", lambda path: head + "0" * 24),
                      mock.patch.object(fleet, "launch_stage", lambda *a, **k: launched.append(a[5:7]) or 0)):
                    d, _ = fleet.dispatch_one("base", "o/r", Path(tmp), "x", {"kind": "feature", "path": tmp},
                                              {"stages": {"x": runs}}, meters, {m.name: m for m in meters},
                                              {"claude": "c", "codex": "x", "agy": "a"}, True, None, 0.0, log, {"prs": {}})
            self.assertEqual(d.action, expected, d.text)
            self.assertIn("skipped: claude: claude is over its quota line", log[0])
            if expected == "launch":
                self.assertEqual(launched, [("agy", st.agy_model('review'))])  # the pool that was checked
            else:
                self.assertEqual(launched, [])
                self.assertIn(f"agy {st.agy_model('review')}: agy-gemini is over its quota line", d.text)
                self.assertIn(f"agy {st.agy_model('engine_review')}: agy-claude is over its quota line", d.text)


class GpuClaimViewTest(unittest.TestCase):
    """What the dispatcher passes decide() for a worktree's GPU claim."""
    now = datetime.fromisoformat("2026-12-14T23:30:00+01:00")

    def view(self, gpu, handled=frozenset(), waits=({}, None), kind=None):
        from unittest import mock
        with mock.patch.object(fleet, "live_holder_waits", lambda base, g: waits):
            return fleet.gpu_claim_view("base", gpu, "x", set(handled), self.now, kind)

    def test_only_owed_cells_route_again_on_resumption(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "correctness", 60, self.now)
        old = fleet.grant_of(gpu["holder"])
        handled = {"gpu:" + old}
        state = st.parse_state(STATE.replace("holds: none", "holds: gpu pc correctness"))
        fleet.gpu_release(gpu, "x", self.now, hold_for=5)
        self.assertEqual(decide(state, pr=pr(), handled=handled, **self.view(gpu, handled)).action, "wait")
        fleet.gpu_claim(gpu, "x", "correctness", 60, self.now)
        view = self.view(gpu, handled)
        event = "gpu:" + fleet.grant_of(gpu["holder"])
        self.assertEqual(decide(state, pr=pr(), handled=handled, **view).events, [event])
        self.assertEqual(decide(state, pr=pr(), handled=handled | {event}, **view).action, "wait")
        self.assertEqual(decide(st.parse_state(STATE), pr=pr(), handled=handled, **view).action, "wait")

    def test_the_last_check_before_a_launch_compares_the_kind_too(self):
        # Codex on #2050's fix: a renewal as another kind keeps the grant ID.
        import tempfile
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            (fdir / "ledger.json").write_text(json.dumps({"gpu": {"holder": self.holder(kind="correctness"), "queue": []}}),
                                              encoding="utf-8")
            with (mock.patch.object(fleet, "live_holder_waits", lambda base, g: ({}, None)),
                  mock.patch.object(fleet, "local_now", lambda: self.now)):
                grant = "2026-12-14T23:00:00+01:00"
                self.assertFalse(fleet.gpu_grant_current("base", fdir, "x", "x-check", grant, "timing"))
                self.assertTrue(fleet.gpu_grant_current("base", fdir, "x", "x-check", grant, "correctness"))

    def test_a_kind_change_under_a_handled_grant_is_reported_not_waited_on(self):
        # Codex on #2050's fix: a renewal as another kind keeps the handled grant's ID; passed through,
        # decide() would wait on it forever.
        grant = "2026-12-14T23:00:00+01:00"
        v = self.view({"holder": self.holder(kind="correctness"), "queue": []}, handled={f"gpu:{grant}"}, kind="timing")
        self.assertIsNone(v["gpu_grant"])
        self.assertIn("holds the box as correctness", v["gpu_problem"])
        # Its round ran: fixing `holds:` would leave the cells owed with no new grant to start them.
        self.assertNotIn("fix `holds:`", v["gpu_problem"])
        unhandled = self.view({"holder": self.holder(kind="correctness"), "queue": []}, kind="timing")
        self.assertIn("or fix `holds:`", unhandled["gpu_problem"])

    def test_a_claim_of_another_kind_than_the_hold_is_reported(self):
        # Codex on #2050's fix: a correctness claim someone queued for a timing hold would run the
        # timing cells under it, in the daytime and past running builds.
        v = self.view({"holder": self.holder(kind="correctness"), "queue": []}, kind="timing")
        self.assertIsNone(v["gpu_grant"])
        self.assertIn("holds the box as correctness, but STATE.md holds for a timing run", v["gpu_problem"])
        self.assertEqual(self.view({"holder": self.holder(), "queue": []}, kind="timing")["gpu_grant"],
                         "2026-12-14T23:00:00+01:00")
        self.assertEqual([st.held_gpu_kind({"holds": h}) for h in ("gpu pc timing", "gpu pc correctness (x-check)",
                                                                   "gpu", "none")],
                         ["timing", "correctness", None, None])

    def test_a_hold_without_a_kind_follows_the_held_claims_kind(self):
        # Stage B on #2082: `holds: gpu pc` is valid, and the ledger's timing claim is granted as timing,
        # but the grant's goal took its kind from `holds:` alone and lost the timing-only rules and `--ready`.
        state = st.parse_state(STATE.replace("holds: none", "holds: gpu pc"))
        v = self.view({"holder": self.holder(), "queue": []})
        self.assertEqual(v["gpu_kind"], "timing")
        text = decide(state, pr=pr(), **v).text
        self.assertIn("Timing grant: measure only", text)
        self.assertIn("--kind timing --minutes <N> --ready <the binaries its status line names> --after-grant", text)
        correctness = decide(state, pr=pr(), **self.view({"holder": self.holder(kind="correctness"), "queue": []})).text
        self.assertNotIn("timing grant", correctness)
        self.assertIn("--kind correctness --minutes <N> --after-grant", correctness)
        # `holds:` naming the kind still decides it (a mismatch is gpu_claim_view's report, above).
        self.assertIn("Timing grant: measure only", decide({**state, "holds": "gpu pc timing"}, pr=pr(), gpu_grant=v["gpu_grant"],
                                                       gpu_claim="x-check").text)

    def holder(self, **kw):
        return {"slug": "x-check", "for": "x", "kind": "timing", "minutes": 60, "since": "2026-12-14T23:00:00+01:00", **kw}

    def test_a_held_claim_in_its_window_with_a_quiet_box_is_a_grant(self):
        v = self.view({"holder": self.holder(), "queue": []})
        self.assertEqual((v["gpu_grant"], v["gpu_claim"]), ("2026-12-14T23:00:00+01:00", "x-check"))

    def test_a_timing_grant_waits_for_the_builds_that_were_running(self):
        v = self.view({"holder": self.holder(), "queue": []}, waits=({"x-check": [{"slug": "y"}]}, None))
        self.assertIsNone(v["gpu_grant"])
        self.assertIn("y", v["gpu_pending"])
        v = self.view({"holder": self.holder(), "queue": []}, waits=(None, "lock unreadable"))
        self.assertIsNone(v["gpu_grant"])
        self.assertIn("unknown", v["gpu_pending"])
        v = self.view({"holder": self.holder(kind="correctness"), "queue": []}, waits=({"x-check": [{"slug": "y"}]}, None))
        self.assertIsNotNone(v["gpu_grant"])  # a correctness run does not wait on builds

    def test_a_claim_past_its_window_is_a_problem_until_its_round_ran(self):
        late = self.holder(since="2026-12-14T22:00:00+01:00", minutes=30)
        v = self.view({"holder": late, "queue": []})
        self.assertIsNone(v["gpu_grant"])
        self.assertIn("gpu release x-check", v["gpu_problem"])
        v = self.view({"holder": late, "queue": []}, handled={"gpu:2026-12-14T22:00:00+01:00"})
        self.assertEqual(v["gpu_grant"], "2026-12-14T22:00:00+01:00")  # its round ran: decide() skips the key

    def test_queued_and_reserved_claims_are_pending(self):
        v = self.view({"holder": None, "queue": [{"slug": "x", "kind": "timing", "minutes": 30}]})
        self.assertEqual((v["gpu_grant"], v["gpu_pending"], v["gpu_claim"]), (None, "queued", "x"))
        v = self.view({"holder": self.holder(reserved_at="2026-12-14T23:20:00+01:00"), "queue": []})
        self.assertEqual(v["gpu_pending"], "reserved between runs")
        self.assertEqual(self.view({"holder": None, "queue": []})["gpu_pending"], None)


class DisposableTest(unittest.TestCase):
    def test_a_rename_is_disposable_only_when_both_sides_are(self):
        import worktree_status as ws
        entries = ws.parse_porcelain_z("?? STATE.md\0 M FINDINGS.md\0R  STATE.md\0notes.md\0R  FINDINGS.md\0my notes.md\0"
                                       "R  STATE.md\0HANDOVER.md\0 M OloEngine/src/a.cpp\0")
        self.assertEqual([ws.disposable(paths) for _, paths in entries], [True, True, False, False, True, False])
        self.assertEqual(entries[2], ("R  notes.md -> STATE.md", ["STATE.md", "notes.md"]))  # its own path first

    def test_a_name_holding_an_arrow_is_one_name(self):
        import worktree_status as ws
        entries = ws.parse_porcelain_z("?? HANDOVER.md -> STATE.md -> FINDINGS.md\0")
        self.assertEqual(entries, [("?? HANDOVER.md -> STATE.md -> FINDINGS.md", ["HANDOVER.md -> STATE.md -> FINDINGS.md"])])
        self.assertFalse(ws.disposable(entries[0][1]))

    def test_classify_and_the_activity_note_read_a_real_rename_alike(self):
        import tempfile
        import worktree_status as ws
        with tempfile.TemporaryDirectory() as tmp:
            git = lambda *a: ws.run(["git", "-C", tmp, *a])  # noqa: E731
            git("init", "-q")
            git("config", "status.renames", "true")
            git("config", "commit.gpgSign", "false")
            git("-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "--allow-empty", "-m", "i")
            Path(tmp, "notes.md").write_text("n\n", encoding="utf-8")
            git("add", "notes.md")
            git("-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "-m", "n")
            git("mv", "notes.md", "STATE.md")
            Path(tmp, "HANDOVER.md").write_text("h\n", encoding="utf-8")
            tree = ws.Worktree(path=tmp, head="h", branch=None)
            ws.add_porcelain(tree)
            self.assertEqual((tree.wip_files, tree.wip_paths, tree.disposable_files),
                             (["R  notes.md -> STATE.md"], ["STATE.md"], 1))
            self.assertEqual(fleet.quick_activity(tmp).split(":")[1], "1")  # the note counts the rename too


if __name__ == "__main__":
    unittest.main()
