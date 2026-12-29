#!/usr/bin/env python3
"""Verify the shipped fixture against Kestrel-Tests, or measure each ladder rung."""

import argparse
from datetime import date, timedelta
import json
import os
from pathlib import Path
import struct
import subprocess
import xml.etree.ElementTree as ET


FIXTURES = Path(__file__).resolve().parent
PROJECT = FIXTURES.parent / "Kestrel.oloproj"
EXPECTED_INVARIANTS = {"clock_delivery", "engine_step_count", "ledger_balanced", "nan_free_digest_state", "probe_steps"}


def run(server: Path, config: Path, seeds: str, report: Path, fixture: Path = FIXTURES / "cp0-probes.json",
        record_traces: bool = False) -> dict:
    subprocess.run(
        [
            str(server), "--project", str(PROJECT),
            "--run-fixture", str(fixture),
            "--config", str(config), "--seeds", seeds, "--report", str(report),
            *(["--record-traces"] if record_traces else []),
        ],
        cwd=PROJECT.parent.parent,
        env={**os.environ, "OLO_LOG_FILE": str(report.with_suffix(".log"))},
        check=True,
    )
    result = json.loads(report.read_text(encoding="utf-8"))
    require(result["schema_version"] == 4, "unexpected report schema")
    return result


def replay_trace(server: Path, trace: Path, report: Path, expected_checkpoints: int) -> dict:
    """Replays a command trace (#1849) in its own OloServer process; every checkpoint must match."""
    completed = subprocess.run(
        [str(server), "--project", str(PROJECT), "--replay-trace", str(trace), "--report", str(report)],
        cwd=PROJECT.parent.parent,
        env={**os.environ, "OLO_LOG_FILE": str(report.with_suffix(".log"))},
        check=False,
    )
    result = json.loads(report.read_text(encoding="utf-8"))
    require(completed.returncode == 0 and result["matched"] is True,
            f"OloServer's replay of {trace.name} diverged: {json.dumps(result['mismatch'])}")
    require(result["checkpoints_compared"] == result["checkpoints_total"] == expected_checkpoints,
            f"OloServer compared {result['checkpoints_compared']} of {expected_checkpoints} checkpoints of {trace.name}")
    require(result["same_build"] is True and result["same_content"] is True,
            f"{trace.name} was recorded by another build or with other content")
    return result


def fixture_with_commands(output: Path, name: str, command: str, payload: str) -> Path:
    """The probe fixture with one command at simulated second 0 (fixture schema 2)."""
    fixture = json.loads((FIXTURES / "cp0-probes.json").read_text(encoding="utf-8"))
    fixture["commands"] = [{"instant": 0, "command": command, "payload": payload}]
    path = output / name
    path.write_text(json.dumps(fixture), encoding="utf-8")
    return path


def test_properties(tests: ET.ElementTree, suite: str, name: str) -> dict:
    found = tests.find(f".//testcase[@classname='{suite}'][@name='{name}']/properties")
    require(found is not None, f"{suite}.{name} evidence missing")
    return {prop.attrib["name"]: prop.attrib["value"] for prop in found.findall("property")}


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def verify_invariants(sample: dict) -> None:
    results = sample["invariant_results"]
    require(isinstance(results, dict) and EXPECTED_INVARIANTS <= results.keys(), "expected invariants are missing")
    require(all(value is True for value in results.values()), "correctness invariant failed or was unevaluated")
    require(not sample["invariant_violations"], "correctness invariant diagnostics are present")


def verify_first_descent(server: Path, output: Path, tests: ET.ElementTree) -> None:
    """Replay the same CP1 construction and guest traces as the invariance suite."""
    traces = test_properties(tests, "KestrelReplay", "EditorFirstDescentTracesForOloServer")
    for phase in ("Construction", "Guests"):
        final = None
        for suffix, start in (("", "fixture"), ("Save", "save")):
            name = f"cp1-{phase.lower()}-{start}"
            blob = traces[f"CP1{phase}{suffix}"]
            trace = json.loads(blob)
            require(trace["initial"]["kind"] == start, f"{name} has the wrong starting point")
            checkpoints = trace["checkpoints"]
            require(len(checkpoints) >= 2 and all(point["parts"] for point in checkpoints),
                    f"{name} lacks checkpoint digests by domain")
            path = output / f"{name}.olotrace.json"
            path.write_text(blob, encoding="utf-8")
            result = replay_trace(server, path, output / f"{name}-replay.json", len(checkpoints))
            last = checkpoints[-1]
            state = (last["instant"], last["digest"], last["parts"])
            require(final is None or final == state, f"{name} and the fixture disagree at the end of {phase}")
            final = state
            print(f"OloServer replayed {name} through {last['instant']} s. "
                  f"{result['checkpoints_compared']} checkpoints matched, final digest {last['digest']}.")


def verify(server: Path, output: Path, gtest_xml: Path) -> None:
    tests = ET.parse(gtest_xml)
    prop = tests.find(
        ".//testcase[@classname='KestrelFixture'][@name='EditorFixedStepDigest']"
        "/properties/property[@name='fixture_digest']"
    )
    require(prop is not None, "KestrelFixture.EditorFixedStepDigest evidence missing")
    editor_digest = prop.attrib["value"]
    config = FIXTURES / "cp0-batch.json"
    batch = run(server, config, "42,43,42", output / "cp0-batch.json")
    replay = run(server, config, "42", output / "cp0-separate-process.json")
    baseline, slower, other, other_slower, repeated, repeated_slower = batch["runs"]
    require([sample["seed"] for sample in batch["runs"]] == ["42", "42", "43", "43", "42", "42"],
            "batch did not preserve the requested seeds")
    require(baseline["config_id"] == "baseline" and slower["config_id"] == "slower-probes",
            "batch did not preserve the requested configurations")
    for sample in [*batch["runs"], *replay["runs"]]:
        require(sample["content_fingerprint"] and sample["content_fingerprint"] == baseline["content_fingerprint"],
                "sample content fingerprint missing or different")
        verify_invariants(sample)
        require(sample["work"]["engine_steps"] == sample["work"]["simulation_ticks"] == 120,
                "expected 120 actual engine and simulation ticks")
        work = sample["work"]
        require(work["simulated_start_second"] == 0 and
                work["simulated_end_second"] == work["simulated_seconds"] == 7200 and work["events_delivered"] > 0,
                "fixture did not advance the clock and deliver events")
        require(sample["metrics"]["probe_updates"] == 16 * 120 and sample["metrics"]["ledger_postings"] == 1,
                "probe and ledger work differs from the fixture")
    for first, again, separate in zip((baseline, slower), (repeated, repeated_slower), replay["runs"], strict=True):
        require(first["digest"] == again["digest"] == separate["digest"], "same seed and config diverged")
    require(baseline["digest"] == editor_digest, "server digest differs from the in-process editor step path")
    for first, second in [(baseline, slower), (other, other_slower)]:
        require(first["digest"] != second["digest"], "CRN configuration change had no effect")
        require(first["metrics"]["guest_rng_state"] == second["metrics"]["guest_rng_state"], "CRN shifted the guest stream")
    require(baseline["digest"] != other["digest"] and
            baseline["metrics"]["guest_rng_state"] != other["metrics"]["guest_rng_state"], "batch seeds were not independent")
    print(f"Fixture verification passed. Editor, batch repeat and separate process share {editor_digest}.")

    # The editor's placement and advance bytes, as fixture commands at simulated second 0.
    properties = test_properties(tests, "KestrelFixture", "EditorRecordsPlacementBytesForOloServer")
    placement_fixture = fixture_with_commands(output, "cp0-placement-fixture.json", properties["placement_command"],
                                              properties["placement_payload"])
    placement_config = json.loads(config.read_text(encoding="utf-8"))
    placement_config["configurations"] = placement_config["configurations"][:1]
    placement_config["configurations"][0]["data"]["construction_site"] = True
    path = output / "cp0-placement-config.json"
    path.write_text(json.dumps(placement_config), encoding="utf-8")
    (applied,) = run(server, path, "42", output / "cp0-placement-replay.json", placement_fixture)["runs"]
    verify_invariants(applied)
    require(applied["invariant_results"]["placement_applied"] is True and applied["metrics"]["placed_buildings"] == 1,
            "OloServer did not apply the recorded placement")
    require(applied["invariant_results"]["fixture_commands"] is True and applied["commands"]["applied"] == 1,
            "OloServer did not apply the fixture's command")
    require(applied["content_fingerprint"] == baseline["content_fingerprint"], "placement replay used different content")
    require(applied["digest"] == properties["placement_digest"], "OloServer placement replay diverged from the recording")
    print(f"OloServer applied the recorded placement and reached {applied['digest']}.")

    recorded = test_properties(tests, "KestrelFixture", "EditorRecordsAdvanceBytesForOloServer")
    advance_fixture = fixture_with_commands(output, "cp0-advance-fixture.json", recorded["advance_command"],
                                            recorded["advance_payload"])
    advance_config = json.loads(config.read_text(encoding="utf-8"))
    advance_config["configurations"] = advance_config["configurations"][:1]
    path = output / "cp0-advance-config.json"
    path.write_text(json.dumps(advance_config), encoding="utf-8")
    (advanced,) = run(server, path, "42", output / "cp0-advance-replay.json", advance_fixture)["runs"]
    verify_invariants(advanced)
    require(advanced["invariant_results"]["advance_stopped"] is True, "OloServer's replayed advance did not stop")
    require(advanced["content_fingerprint"] == baseline["content_fingerprint"], "advance replay used different content")
    require(advanced["digest"] == recorded["advance_digest"], "OloServer advance replay diverged from the editor step path")
    require(str(advanced["metrics"]["advance_stop_at"]) == recorded["advance_stop_at"] and
            str(advanced["metrics"]["advance_stop_class"]) == recorded["advance_stop_class"],
            "OloServer's advance stopped on a different instant or cause than the HUD's")
    print(f"OloServer stopped the HUD's advance at simulated second {recorded['advance_stop_at']}, as the HUD did.")

    # More fixture commands at one instant than the queue's 1024-outcome history:
    # the runner keeps every verdict itself.
    many = json.loads((FIXTURES / "cp0-probes.json").read_text(encoding="utf-8"))
    # SetSimulationSpeedCommand: Speed, StopMask, Borrowed.
    speed = struct.pack("<3I", 1, 0, 0).hex()
    many["commands"] = [{"instant": 0, "command": "Kestrel.SetSimulationSpeed", "payload": speed}] * 1100
    many_fixture = output / "cp0-many-commands-fixture.json"
    many_fixture.write_text(json.dumps(many), encoding="utf-8")
    many_config = json.loads(config.read_text(encoding="utf-8"))
    many_config["configurations"] = many_config["configurations"][:1]
    path = output / "cp0-many-commands-config.json"
    path.write_text(json.dumps(many_config), encoding="utf-8")
    (crowded,) = run(server, path, "42", output / "cp0-many-commands.json", many_fixture)["runs"]
    require(crowded["commands"] == {"listed": 1100, "injected": 1100, "applied": 1100, "refused": 0},
            f"OloServer lost fixture command verdicts past the outcome history: {crowded['commands']}")
    require(crowded["invariant_results"]["fixture_commands"] is True, "fixture_commands failed for 1100 commands")
    print("OloServer applied 1100 fixture commands at one instant and counted every verdict.")

    # Command traces (#1849): the editor-path recordings (uneven frames, the 8000 us
    # step budget), one from a fixture and two from saves, replayed headlessly.
    replays = test_properties(tests, "KestrelReplay", "ReplayReachesEveryRecordedCheckpoint")
    saves = test_properties(tests, "KestrelReplay", "ATraceStartingFromASaveGameReplays")
    snow = test_properties(tests, "KestrelReplay", "EditorStormCheckpointForOloServer")
    for name, blob, checkpoints in [
        ("editor-fixture", replays["replay_trace"], int(replays["replay_checkpoints"])),
        ("editor-save", saves["replay_trace_save"], int(saves["replay_checkpoints_save"])),
        ("editor-snow", snow["storm_trace"], int(snow["storm_checkpoints"])),
    ]:
        trace = output / f"cp0-{name}.olotrace.json"
        trace.write_text(blob, encoding="utf-8")
        result = replay_trace(server, trace, output / f"cp0-{name}-replay.json", checkpoints)
        print(f"OloServer replayed the {name} trace: {result['checkpoints_compared']} checkpoints matched.")

    verify_first_descent(server, output, tests)

    # A trace OloServer records itself, replayed by a second process.
    recording = run(server, config, "42", output / "cp0-recorded.json", record_traces=True)
    trace = output / "cp0-server.olotrace.json"
    trace.write_text(json.dumps(recording["runs"][0]["trace"]), encoding="utf-8")
    require(recording["runs"][0]["digest"] == baseline["digest"], "recording a trace changed the run")
    replay_trace(server, trace, output / "cp0-server-replay.json", len(recording["runs"][0]["trace"]["checkpoints"]))
    print("A second OloServer process replayed the server's own trace to the same digests.")

    # One world-setup path: the start scene, named by a fixture, runs headlessly.
    (start,) = run(server, FIXTURES / "cp0-start-batch.json", "42", output / "cp0-start.json", FIXTURES / "cp0-start.json")["runs"]
    require(not start["invariant_violations"], f"start-scene fixture invariants failed: {start['invariant_violations']}")
    print(f"OloServer ran the start scene through NewWorld to {start['digest']}.")


def ladder(server: Path, output: Path, seed: str) -> None:
    config = json.loads((FIXTURES / "cp0-ladder.json").read_text(encoding="utf-8"))
    for rung in config["configurations"]:
        # A fresh process makes each resident-set peak attributable to one rung.
        path = output / f"cp0-{rung['id']}-config.json"
        path.write_text(json.dumps({**config, "configurations": [rung]}), encoding="utf-8")
        report = output / f"cp0-{rung['id']}.json"
        result = run(server, path, seed, report)
        if not rung["stress"]:
            verify_invariants(result["runs"][0])
        print(report, flush=True)


def first_descent(server: Path, output: Path, seed: str) -> None:
    """Compare two repeats per load, keeping CPU, paced time and wall throughput distinct."""
    # A summary certifies the entire batch. Invalidate it before replacing any input or report.
    summary = output / "cp1-summary.json"
    summary.unlink(missing_ok=True)
    ladder_config = json.loads((FIXTURES / "cp1-guests-ladder.json").read_text(encoding="utf-8"))
    rung = next(c for c in ladder_config["configurations"] if c["id"] == "guests-20k")
    day = output / "cp1-20k-day-config.json"
    day.write_text(json.dumps({**ladder_config, "configurations": [rung]}), encoding="utf-8")
    rows = []
    matched = {}
    fingerprint = None
    for load, day_config in (("first-descent", FIXTURES / "cp1-first-descent-day.json"), ("guests", day)):
        fixture = FIXTURES / f"cp1-{load}.json"
        for label, config in (("day", day_config), ("speeds", FIXTURES / f"cp1-{load}-speeds.json")):
            result = run(server, config, f"{seed},{seed}", output / f"cp1-{load}-{label}.json", fixture)
            cases = result["runs"]
            expected = 1 if label == "day" else 6
            require(len(cases) == 2 * expected, f"{load}: incomplete {label} batch")
            for index, sample in enumerate(cases):
                key = sample["config_id"]
                fingerprint = fingerprint or sample["content_fingerprint"]
                require(fingerprint and sample["content_fingerprint"] == fingerprint, f"{key}: content changed")
                require(sample["seed"] == seed, f"{key}: seed mismatch")
                checks = sample["invariant_results"]
                require(checks and all(value is True for value in checks.values()) and not sample["invariant_violations"],
                        f"{key}: {sample['invariant_violations']}")
                work = sample["work"]
                perf = sample["performance"]
                visitors = sample["metrics"]["guests"]
                require(visitors["rides"] and visitors["runs"], f"{key}: no rides or descents")
                if load == "guests":
                    require(visitors["peak_present"] >= 20_000, f"{key}: below 20k concurrent visitors")
                start, end = work["simulated_start_second"], work["simulated_end_second"]
                # Saturation can end two equal wall budgets at different simulated instants.
                point = (load, start, end)
                require(matched.setdefault(point, sample["digest"]) == sample["digest"], f"{key}: digest mismatch at {end}")
                rate = visitors.get("rate", {})
                if label == "day":
                    if load == "first-descent":
                        require(end == 18 * 3600, f"{key}: expected closing at 18:00, got second {end}")
                    require(visitors["present"] == 0 and not visitors["recovered"], f"{key}: guests stranded")
                else:
                    speed = index % expected
                    require(rate["speed"] == speed and work["engine_steps"] == 60, f"{key}: wrong speed or step count")
                    require(start == (630 if load == "first-descent" else 720) * 60, f"{key}: wrong warm-up")
                    require(rate["window_us"] >= 1_000_000 if speed else start == end, f"{key}: short window or pause advanced")
                    if not speed:
                        require(visitors["present"] >= (1 if load == "first-descent" else 20_000), f"{key}: idle start")
                cost = perf["cpu_seconds_per_simulated_second"]
                rows.append(dict(config=key, repeat=index // expected + 1, start=start, end=end,
                                 cpu_per_sim_hour=None if cost is None else cost * 3600,
                                 wall_rate=perf["simulated_seconds_per_wall_second"], rate=rate,
                                 peak=visitors["peak_present"], present=visitors["present"], arrived=visitors["arrived"],
                                 rides=visitors["rides"], runs=visitors["runs"], digest=sample["digest"]))
    summary.write_text(json.dumps(dict(seed=seed, content=fingerprint, rows=rows), indent=2), encoding="utf-8")
    print(f"CP1 verified {len(rows)} samples. Full reports and {summary} retained.")


def verify_business(sample: dict, key: str) -> dict:
    """The audit's own verdicts, and that the ones the lab exists for were evaluated."""
    checks = sample["invariant_results"]
    require(checks and all(value is True for value in checks.values()) and not sample["invariant_violations"],
            f"{key}: {sample['invariant_violations']}")
    expected = {"business_days_complete", "visits_conserved", "pass_sales_reconcile", "food_sales_reconcile", "days_match_ledger",
                "cash_explained", "running_costs_post", "ledger_balanced", "native_demand", "paid_operators"}
    require(expected <= checks.keys(), f"{key}: unevaluated {sorted(expected - checks.keys())}")
    return sample["metrics"]["business"]


def first_business(server: Path, output: Path, seed: str) -> None:
    """A season on the valley and on the 20k region, and demand against the day pass price.

    Every configuration runs twice on one seed and must reach the same digest."""
    summary = output / "cp2-summary.json"
    summary.unlink(missing_ok=True)
    rows, by_config, fingerprint = [], {}, None
    for name, fixture, batch in (("valley", "cp2-first-business.json", "cp2-first-business-season.json"),
                                 ("prices", "cp2-region.json", "cp2-region-prices.json"),
                                 ("season", "cp2-region.json", "cp2-region-season.json")):
        result = run(server, FIXTURES / batch, f"{seed},{seed}", output / f"cp2-{name}.json", FIXTURES / fixture)
        configured = len(json.loads((FIXTURES / batch).read_text(encoding="utf-8"))["configurations"])
        require(len(result["runs"]) == 2 * configured, f"{name}: incomplete batch")
        for index, sample in enumerate(result["runs"]):
            key = sample["config_id"]
            fingerprint = fingerprint or sample["content_fingerprint"]
            require(fingerprint and sample["content_fingerprint"] == fingerprint, f"{key}: content changed")
            require(sample["seed"] == seed, f"{key}: seed mismatch")
            business = verify_business(sample, key)
            first = by_config.setdefault(key, (sample, business))
            require(first[0]["digest"] == sample["digest"], f"{key}: the repeat reached another digest")
            rows.append(dict(config=key, repeat=index // configured + 1, digest=sample["digest"],
                             cpu_seconds=sample["performance"]["cpu_seconds"], simulated_seconds=sample["work"]["simulated_seconds"], **business))

    # One region, one week, one seed: only the day pass price differs.
    responses = sorted((entry[1] for key, entry in by_config.items() if key.startswith("region-price-")), key=lambda b: b["day_pass_price_minor"])
    require(len(responses) >= 5, "price response needs at least five prices")
    for cheaper, dearer in zip(responses, responses[1:]):
        at = f"{cheaper['day_pass_price_minor']} to {dearer['day_pass_price_minor']}"
        require(dearer["day_passes_sold"] < cheaper["day_passes_sold"], f"demand did not fall from {at}")
        require(dearer["stayed_home"] > cheaper["stayed_home"], f"no more people stayed at home from {at}")
    takings = [b["flows_minor"]["passes"] for b in responses]
    require(max(takings) not in (takings[0], takings[-1]), "the takings have no best price inside the range")
    require(max(b["peak_present"] for b in responses) >= 20_000, "the price response ran below 20k concurrent guests")
    season = by_config["region-season"][1]
    require(season["peak_present"] >= 20_000, "the season ran below 20k concurrent guests")

    # The one investment, against the same days of the same season without it.
    control, invested = by_config["valley-season-lift-only"][1], by_config["valley-season-restaurant"][1]
    require(control["meals"] == 0 < invested["meals"], "the restaurant sold nothing")
    require(control["investment"]["before"] == invested["investment"]["before"], "the seasons differ before the investment")
    without, with_it = control["investment"]["after"], invested["investment"]["after"]
    # Not the visitors: over 12 seeds the restaurant moved them by less than 0.5% either way.
    for figure in ("satisfaction", "result_minor"):
        require(with_it[figure] > without[figure], f"the restaurant did not raise {figure} in the two weeks after it")

    summary.write_text(json.dumps(dict(seed=seed, content=fingerprint, rows=rows), indent=2), encoding="utf-8")
    for b in responses:
        print(f"day pass {b['day_pass_price_minor'] / 100:6.2f}: {b['candidates']:7d} considered, {b['visitors']:7d} came, "
              f"{b['stayed_home']:7d} stayed at home, peak {b['peak_present']:6d}, passes {b['flows_minor']['passes'] / 100:12,.0f}")
    print("two weeks after day 30, a day: "
          + ", ".join(f"{name} {period['visitors']:.0f} visitors at {period['satisfaction'] / 10:.0f} % and a result of {period['result_minor'] / 100:,.0f}"
                      for name, period in (("without the restaurant", without), ("with it", with_it))))
    for key in ("valley-season-lift-only", "valley-season-restaurant", "region-season"):
        b = by_config[key][1]
        year = b["financial_years"][0]
        print(f"{key}: {b['visitors']} visits in {b['open_days']} days, satisfaction {b['satisfaction'] / 10:.0f} %, "
              f"revenue {year['revenue'] / 100:,.0f}, running costs {year['operating_expenses'] / 100:,.0f}, "
              f"depreciation {year['depreciation'] / 100:,.0f}, profit {year['net_profit'] / 100:,.0f}")
    print(f"CP2 verified {len(rows)} samples. Full reports and {summary} retained.")


# The start scene's own seed (KestrelSimulationComponent::WorldSeed): the winter every new game has today.
GAME_SEED = 0x4B45535452454C31
SKIABLE_MM = 200


def first_day(depths: list[int], minimum: int = SKIABLE_MM, start: int = 0) -> int | None:
    return next((day for day, depth in enumerate(depths) if day >= start and depth >= minimum), None)


def first_winter(server: Path, output: Path, seeds: str) -> None:
    """A new game's first winter over many seeds (#2169): when the first run and the upper mountain
    can be skied, when guests come, and how low the money gets."""
    result = run(server, FIXTURES / "cp2-first-winter-season.json", seeds, output / "cp2-first-winter.json",
                 FIXTURES / "cp2-first-winter.json")
    start = date(1950, 11, 1)
    season = (date(1950, 12, 15) - start).days

    def name(day: int | None) -> str:
        return "never" if day is None else f"{start + timedelta(days=day):%d %b}"

    rows = []
    for sample in result["runs"]:
        key = f"{sample['config_id']} seed {sample['seed']}"
        verify_business(sample, key)
        winter = sample["metrics"]["winter"]
        upper = [bands[-1] for bands in winter["bands_mm"]]
        cash = winter["cash_minor"]
        lowest = min(range(len(cash)), key=cash.__getitem__)
        rows.append(dict(
            config=sample["config_id"], seed=sample["seed"], digest=sample["digest"],
            white_on_day_one=winter["bands_white"][0],
            first_white_valley=next((d for d, w in enumerate(winter["bands_white"]) if w[0] >= 500), None),
            run_skiable=first_day(winter["run_mm"]), upper_skiable=first_day(upper),
            run_skiable_in_season=first_day(winter["run_mm"], start=season), upper_skiable_in_season=first_day(upper, start=season),
            run_skiable_days=sum(depth >= SKIABLE_MM for depth in winter["run_mm"][season:season + 121]),
            run_open=first_day(winter["runs_open"], 1), run_open_in_season=first_day(winter["runs_open"], 1, start=season),
            run_open_days=sum(count > 0 for count in winter["runs_open"][season:season + 121]),
            estimated_on_day_one=winter["opens_in_days"][0] or None,
            first_guests=first_day(winter["visitors"], 1), visitors=sum(winter["visitors"]),
            cash_after_building=cash[0], cash_at_opening=cash[season], cash_lowest=cash[lowest], cash_lowest_day=lowest,
            cash_at_end=cash[-1]))
    summary = output / "cp2-first-winter-summary.json"
    summary.write_text(json.dumps(rows, indent=2), encoding="utf-8")

    for config in dict.fromkeys(row["config"] for row in rows):
        chosen = [row for row in rows if row["config"] == config]
        print(f"{config}, {len(chosen)} seeds")
        for figure in ("first_white_valley", "run_skiable", "run_skiable_in_season", "upper_skiable", "upper_skiable_in_season", "run_open", "run_open_in_season",
                       "estimated_on_day_one", "first_guests"):
            # A winter without such a day sorts last.
            days = sorted((row[figure] is None, row[figure]) if row[figure] is not None else (True, 0) for row in chosen)
            picked = [days[min(len(days) - 1, len(days) * percent // 100)] for percent in (0, 25, 50, 75, 90, 100)]
            print(f"  {figure:24s} " + "  ".join(f"{label} {name(None if missing else day)}" for label, (missing, day)
                                                  in zip(("min", "p25", "p50", "p75", "p90", "max"), picked, strict=True)))
        for figure in ("run_skiable_days", "run_open_days", "visitors"):
            values = sorted(row[figure] for row in chosen)
            print(f"  {figure:24s} min {values[0]}  median {values[len(values) // 2]}  max {values[-1]}")
        for figure in ("cash_after_building", "cash_at_opening", "cash_lowest", "cash_at_end"):
            values = sorted(row[figure] / 100 for row in chosen)
            print(f"  {figure:24s} min {values[0]:,.0f}  median {values[len(values) // 2]:,.0f}  max {values[-1]:,.0f}")
    print(f"Per seed: {summary}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--verify", type=Path, metavar="GTEST_XML")
    mode.add_argument("--ladder", metavar="SEED")
    mode.add_argument("--first-descent", metavar="SEED", type=int)
    mode.add_argument("--first-business", metavar="SEED", type=int)
    mode.add_argument("--first-winter", metavar="SEEDS", nargs="?", const=",".join(map(str, [GAME_SEED, *range(1735, 1765)])),
                      help="comma-separated; default: the start scene's own seed and the 30 climate fixture seeds")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if args.verify is not None:
        verify(args.server.resolve(), output, args.verify)
    elif args.first_descent is not None:
        first_descent(args.server.resolve(), output, str(args.first_descent))
    elif args.first_business is not None:
        first_business(args.server.resolve(), output, str(args.first_business))
    elif args.first_winter is not None:
        first_winter(args.server.resolve(), output, args.first_winter)
    else:
        ladder(args.server.resolve(), output, args.ladder)


if __name__ == "__main__":
    main()
