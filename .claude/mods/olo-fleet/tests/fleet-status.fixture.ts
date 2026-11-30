// `fleet.py status --json --no-save` recorded 2026-11-29 12:50 local during the #1884 live check
// (a correctness claim held, one queued), trimmed to five worktrees and two PRs.
export const FLEET_STATUS: unknown = {
  "events": [
    "status render-scale-probe-followups-1822-1823-1834: incomplete-standby -> incomplete-dirty",
    "session strand-cache-coat-budget-1660: busy -> idle",
    "builds-running: 0 -> 1",
    "gpu-claimed fleet-gpu-window-session-state-1884: correctness, 10 min",
    "gpu-queued fleet-gpu-live-probe: correctness, 5 min"
  ],
  "gpu": [
    "holder fleet-gpu-window-session-state-1884: correctness, 10 min from 2026-11-29T12:50:00+01:00 (~9 min left)",
    "queue 1. fleet-gpu-live-probe: correctness, 5 min, from ~2026-11-29 13:00"
  ],
  "gpu_next": [
    {
      "kind": "correctness",
      "minutes": 5,
      "queued_at": "2026-11-29T12:50:00+01:00",
      "slug": "fleet-gpu-live-probe",
      "start": "2026-11-29T13:00:00+01:00"
    }
  ],
  "now": "2026-11-29T12:50:13+01:00",
  "previous": "2026-11-29T11:41:15+00:00",
  "sessions": [
    "fleet-gpu-window-session-state-1884: working (background 'fleet-gpu-window-session-state-1884')",
    "foliage-cost-hybrid-tlas-gl-1870-1840: working (background 'foliage-cost-hybrid-tlas-gl-1870-1840')",
    "groom-short-coat-ambient-depth-1815: held: Stopped 2026-11-28 ~20:05 for the 5-hour usage limit (Fable, ~350k out/h). Resume after the reset: cd the worktree; claude --bg --resume abad362d",
    "pso-pass-declarations-skip-draw-1669-1651: idle (interactive 'oloengine-pso-pass-declarations-skip-dra-49')",
    "strand-cache-coat-budget-1660: idle (interactive 'oloengine-strand-cache-coat-budget-1660-fe')"
  ],
  "snapshot": {
    "base": "C:\\repos\\OloEngineBaseBase",
    "build_lock": {
      "queue": [],
      "slots": [
        {
          "acquired": "2026-11-29T12:49:52.1848313+01:00",
          "command": "cmake --build build-cached --target OloEngine-Tests --config Debug --parallel 6",
          "held": true,
          "name": "olo-build.lock",
          "worktree": "C:\\repos\\OloEngine-render-scale-probe-followups-1822-1823-1834"
        },
        {
          "acquired": null,
          "command": null,
          "held": false,
          "name": "olo-build.slot1.lock",
          "worktree": null
        }
      ]
    },
    "builds_running": 1,
    "closed_prs": {},
    "errors": [],
    "gpu": {
      "holder": {
        "kind": "correctness",
        "minutes": 10,
        "since": "2026-11-29T12:50:00+01:00",
        "slug": "fleet-gpu-window-session-state-1884"
      },
      "queue": [
        {
          "kind": "correctness",
          "minutes": 5,
          "queued_at": "2026-11-29T12:50:00+01:00",
          "slug": "fleet-gpu-live-probe"
        }
      ]
    },
    "holds": {
      "groom-short-coat-ambient-depth-1815": {
        "after_prs": [],
        "note": "Stopped 2026-11-28 ~20:05 for the 5-hour usage limit (Fable, ~350k out/h). Resume after the reset: cd the worktree; claude --bg --resume abad362d",
        "since": "2026-11-28T20:00:30+00:00"
      },
      "strand-cache-coat-budget-1660": {
        "after_prs": [
          1824,
          1828
        ],
        "note": "HANDOVER start condition: merge origin/master first",
        "since": "2026-11-28T09:31:10+00:00"
      }
    },
    "live_sessions_elsewhere": [
      "oloenginebasebase-09",
      "oloenginebasebase-29"
    ],
    "new_issues": [],
    "prs": {
      "1882": {
        "branch": "feature/strand-cache-coat-budget-1660",
        "checks": {
          "failed": [
            "build"
          ],
          "other": [
            "ASan + LSan (Linux) shard coverage=SKIPPED",
            "ASan + LSan (Linux) tests ${{ matrix.shard }}/${{ needs.detect-changes.outputs.asan-lsan-shards }}=SKIPPED",
            "Build + test OLO_WITH_STEAM=ON (stub SDK)=SKIPPED",
            "Windows test shard coverage=SKIPPED",
            "Windows tests ${{ matrix.shard }}/3=SKIPPED"
          ],
          "pending": [],
          "success": [
            "ASan (Windows) shard coverage",
            "ASan (Windows) tests 1/4",
            "ASan (Windows) tests 2/4",
            "ASan (Windows) tests 3/4",
            "ASan (Windows) tests 4/4",
            "ASan (Windows/clang-cl) build",
            "ASan + LSan (Linux/Clang)",
            "CodeRabbit",
            "Declared shader extensions compile on the PR-CI toolchain",
            "Detect Steam-seam changes",
            "Detect sanitizer-relevant changes",
            "LFS objects (one fetch for this run)",
            "Only one TU includes the Steamworks SDK",
            "TSan (Linux) shard coverage",
            "TSan (Linux) tests 1/4",
            "TSan (Linux) tests 2/4",
            "TSan (Linux) tests 3/4",
            "TSan (Linux) tests 4/4",
            "TSan (Linux/Clang)",
            "UBSan (Linux) shard coverage",
            "UBSan (Linux) tests 1/4",
            "UBSan (Linux) tests 2/4",
            "UBSan (Linux) tests 3/4",
            "UBSan (Linux) tests 4/4",
            "UBSan (Linux/Clang)",
            "pre-commit"
          ]
        },
        "gate": false,
        "gate_missing": [
          "failed: build",
          "not SUCCESS: ASan + LSan (Linux) shard coverage=SKIPPED, ASan + LSan (Linux) tests ${{ matrix.shard }}/${{ needs.detect-changes.outputs.asan-lsan-shards }}=SKIPPED, Build + test OLO_WITH_STEAM=ON (stub SDK)=SKIPPED, Windows test shard coverage=SKIPPED, Windows tests ${{ matrix.shard }}/3=SKIPPED",
          "14 unresolved thread(s)"
        ],
        "head": "535963f903488895e349ddf2fcee669ea697cdb7",
        "is_draft": false,
        "mergeable": "MERGEABLE",
        "threads": 14,
        "title": "perf(groom): pace drift rebakes by cost (#1818) and hold the strand cache budget by demotion (#1660)",
        "url": "https://github.com/drsnuggles8/OloEngineBase/pull/1882",
        "worktree": "strand-cache-coat-budget-1660"
      },
      "1883": {
        "branch": "feature/foliage-cost-hybrid-tlas-gl-1870-1840",
        "checks": {
          "failed": [],
          "other": [
            "Build + test OLO_WITH_STEAM=ON (stub SDK)=SKIPPED"
          ],
          "pending": [
            "ASan + LSan (Linux/Clang)",
            "build"
          ],
          "success": [
            "ASan (Windows) shard coverage",
            "ASan (Windows) tests 1/4",
            "ASan (Windows) tests 2/4",
            "ASan (Windows) tests 3/4",
            "ASan (Windows) tests 4/4",
            "ASan (Windows/clang-cl) build",
            "CodeRabbit",
            "Declared shader extensions compile on the PR-CI toolchain",
            "Detect Steam-seam changes",
            "Detect sanitizer-relevant changes",
            "LFS objects (one fetch for this run)",
            "Only one TU includes the Steamworks SDK",
            "TSan (Linux) shard coverage",
            "TSan (Linux) tests 1/4",
            "TSan (Linux) tests 2/4",
            "TSan (Linux) tests 3/4",
            "TSan (Linux) tests 4/4",
            "TSan (Linux/Clang)",
            "UBSan (Linux) shard coverage",
            "UBSan (Linux) tests 1/4",
            "UBSan (Linux) tests 2/4",
            "UBSan (Linux) tests 3/4",
            "UBSan (Linux) tests 4/4",
            "UBSan (Linux/Clang)",
            "pre-commit"
          ]
        },
        "gate": false,
        "gate_missing": [
          "2 pending",
          "not SUCCESS: Build + test OLO_WITH_STEAM=ON (stub SDK)=SKIPPED",
          "2 unresolved thread(s)"
        ],
        "head": "f054cdfb723f64685d99a5bcc31d954310cf38a8",
        "is_draft": false,
        "mergeable": "MERGEABLE",
        "threads": 2,
        "title": "perf(foliage, rt-vegetation): the forward foliage prepass without AO, and a card tier for mesh-baked impostor casters (#1870, #1840)",
        "url": "https://github.com/drsnuggles8/OloEngineBase/pull/1883",
        "worktree": "foliage-cost-hybrid-tlas-gl-1870-1840"
      }
    },
    "ready_to_launch": [],
    "taken_at": "2026-11-29T11:45:14+00:00",
    "worktrees": {
      "fleet-gpu-window-session-state-1884": {
        "activity": "533f791179e9:3:1795952694",
        "branch": "feature/fleet-gpu-window-session-state-1884",
        "dirty": 3,
        "has_handover": true,
        "head": "533f79117",
        "kind": "feature",
        "landed": "ancestor",
        "open_pr": null,
        "path": "C:/repos/OloEngine-fleet-gpu-window-session-state-1884",
        "quiet_ticks": 0,
        "session": {
          "id": "91d9003f",
          "kind": "background",
          "name": "fleet-gpu-window-session-state-1884",
          "raw_state": "working",
          "raw_status": "busy",
          "status": "busy"
        },
        "session_state": "working",
        "status": "incomplete-dirty"
      },
      "foliage-cost-hybrid-tlas-gl-1870-1840": {
        "activity": "093145c0d462:0:0",
        "branch": "feature/foliage-cost-hybrid-tlas-gl-1870-1840",
        "dirty": 0,
        "has_handover": true,
        "head": "093145c0d",
        "kind": "feature",
        "landed": "",
        "open_pr": 1883,
        "path": "C:/repos/OloEngine-foliage-cost-hybrid-tlas-gl-1870-1840",
        "quiet_ticks": 0,
        "session": {
          "id": "caec1407",
          "kind": "background",
          "name": "foliage-cost-hybrid-tlas-gl-1870-1840",
          "raw_state": "working",
          "raw_status": "busy",
          "status": "busy"
        },
        "session_state": "working",
        "status": "incomplete-open-pr"
      },
      "groom-short-coat-ambient-depth-1815": {
        "activity": "6daf143ba7e6:1:1795894599",
        "branch": "feature/groom-short-coat-ambient-depth-1815",
        "dirty": 1,
        "has_handover": true,
        "head": "6daf143ba",
        "kind": "feature",
        "landed": "",
        "open_pr": null,
        "path": "C:/repos/OloEngine-groom-short-coat-ambient-depth-1815",
        "quiet_ticks": 0,
        "session": null,
        "session_state": "held",
        "status": "incomplete-dirty"
      },
      "pso-pass-declarations-skip-draw-1669-1651": {
        "activity": "409a0c655d70:0:0",
        "branch": "feature/pso-pass-declarations-skip-draw-1669-1651",
        "dirty": 0,
        "has_handover": true,
        "head": "409a0c655",
        "kind": "feature",
        "landed": "",
        "open_pr": null,
        "path": "C:/repos/OloEngine-pso-pass-declarations-skip-draw-1669-1651",
        "quiet_ticks": 2,
        "session": {
          "id": "f261adfd",
          "kind": "interactive",
          "name": "oloengine-pso-pass-declarations-skip-dra-49",
          "raw_state": null,
          "raw_status": "idle",
          "status": "idle"
        },
        "session_state": "idle",
        "status": "incomplete-standby"
      },
      "strand-cache-coat-budget-1660": {
        "activity": "96939e3c1813:0:0",
        "branch": "feature/strand-cache-coat-budget-1660",
        "dirty": 0,
        "has_handover": true,
        "head": "96939e3c1",
        "kind": "feature",
        "landed": "",
        "open_pr": 1882,
        "path": "C:/repos/OloEngine-strand-cache-coat-budget-1660",
        "quiet_ticks": 1,
        "session": {
          "id": "5592f172",
          "kind": "interactive",
          "name": "oloengine-strand-cache-coat-budget-1660-fe",
          "raw_state": null,
          "raw_status": "idle",
          "status": "idle"
        },
        "session_state": "idle",
        "status": "incomplete-open-pr"
      }
    }
  },
  "standing": [],
  "version": 1
}
