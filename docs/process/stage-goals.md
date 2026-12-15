# Stage goals — the prompt each stage session starts with

`fleet.py launch --stage <X>` and `fleet.py dispatch` read the first paragraph under each heading
below and nothing else: edit a goal only here. A Claude session gets it as a `/goal` (stage B as a
one-shot `claude -p`), a Codex or Antigravity session gets it after a preamble naming `AGENTS.md`.
`{slug}` becomes the worktree's slug and, in stage D, `{event}` the event the dispatcher saw. The
stages themselves are described in [task-loop.md](task-loop.md#the-stages).

## A

Stage A (implement + verify) of the staged task loop: follow ./HANDOVER.md and docs/process/task-loop.md, stage A. If the worktree has uncommitted edits or ./STATE.md already says `stage: A`, an earlier A was interrupted (it may have stopped before writing STATE.md): read `git status` and ./STATE.md if it exists first, keep the uncommitted edits and continue from them. Done when this conversation shows the work committed on feature/{slug} (not pushed, no PR yet), the build and the test suite green from their own logs, every verification-matrix cell run or owed with a fact, and ./STATE.md written with `stage: A`, `status: done`, `next: B`, the head sha, the build and test commands, the matrix rows run and owed, and every bug found (fix commit or filed issue). Also done if the session states a blocker that only the user can clear and writes it to STATE.md with `status: blocked`.

## B

Stage B (review) of the staged task loop, read-only: follow docs/process/task-loop.md, stage B. Read ./HANDOVER.md, ./STATE.md, REVIEW.md and the issue HANDOVER.md names, then review `git diff origin/master...HEAD` of this branch. Change no file and run no build. Report only verified problems: bugs (a concrete input or state that gives a wrong result or a crash), spec gaps (an acceptance criterion, matrix cell or bug-accounting item HANDOVER.md or the issue asks for that the branch does not deliver) and broken repository rules. Your whole final answer is the findings file: one `### <file>:<line> — <claim>` section per finding, each with its failure scenario and a kind (bug, spec gap, rule), or the single line `None.` when nothing survived verification.

## C

Stage C (fix + open the PR) of the staged task loop, a fresh session: follow docs/process/task-loop.md, stage C. Read ./STATE.md, ./FINDINGS.md and ./HANDOVER.md first; they are your context. Done when this conversation shows every finding in FINDINGS.md fixed (a bug outside the task in its own commit) or dismissed with a one-line reason in STATE.md, the build and the tests the fixes touch green from their own logs, the fix diff (the head at session start to HEAD), if the session committed anything, reviewed before the push (task-loop 5c: yourself against REVIEW.md, then one read-only review of it by another model family, its valid findings fixed and the result in STATE.md and `fleet.py ledger {slug} --fix-review`), the branch pushed with `git push -u origin feature/{slug}`, the PR open with its full body (verification matrix, Found and fixed, Filed, not fixed, Review guide), and STATE.md updated to `stage: C`, `status: done`, `next: D`, the `pr:` number and the pushed head. Do not wait for CI or CodeRabbit: stop once the PR is open. Also done if the session states a blocker that only the user can clear and writes it to STATE.md with `status: blocked`.

## D

Stage D (one event round) of the staged task loop, a short session: follow docs/process/task-loop.md, stage D. The event: {event}. Read ./STATE.md first; it is your context, not the PR's history. Done when this conversation shows the event handled (fixes pushed with `git push -u origin feature/{slug}`, every review thread you took up fixed in the push or answered with a rebuttal, a CI failure classified before any code change), your own fix diff (the head at session start to HEAD), if the session committed anything, reviewed before the push (task-loop 5c: yourself against REVIEW.md and the categories CodeRabbit raised on the PR, then one read-only review of it by another model family, its valid findings fixed, the touched tests re-run, the result in STATE.md and `fleet.py ledger {slug} --fix-review`), the PR body still holding the full verification matrix and both bug sections for the new head, and STATE.md updated to `stage: D`, `status: done`, the new head, and `next: D` (or `next: done` when every Phase 6 gate item you can see holds). Do not wait for CI or CodeRabbit. Also done if the session states a blocker that only the user can clear and writes it to STATE.md with `status: blocked`.
