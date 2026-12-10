#!/usr/bin/env python3
"""Verify the shipped fixture against Kestrel-Tests, or measure each ladder rung."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET


FIXTURES = Path(__file__).resolve().parent
PROJECT = FIXTURES.parent / "Kestrel.oloproj"
EXPECTED_INVARIANTS = {"clock_delivery", "engine_step_count", "ledger_balanced", "nan_free_digest_state", "probe_steps"}


def run(server: Path, config: Path, seeds: str, report: Path) -> dict:
    subprocess.run(
        [
            str(server), "--project", str(PROJECT),
            "--run-fixture", str(FIXTURES / "cp0-probes.json"),
            "--config", str(config), "--seeds", seeds, "--report", str(report),
        ],
        cwd=PROJECT.parent.parent,
        env={**os.environ, "OLO_LOG_FILE": str(report.with_suffix(".log"))},
        check=True,
    )
    result = json.loads(report.read_text(encoding="utf-8"))
    require(result["schema_version"] == 3, "unexpected report schema")
    return result


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def verify_invariants(sample: dict) -> None:
    results = sample["invariant_results"]
    require(isinstance(results, dict) and EXPECTED_INVARIANTS <= results.keys(), "expected invariants are missing")
    require(all(value is True for value in results.values()), "correctness invariant failed or was unevaluated")
    require(not sample["invariant_violations"], "correctness invariant diagnostics are present")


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

    placement = tests.find(".//testcase[@classname='KestrelFixture'][@name='EditorRecordsPlacementBytesForOloServer']/properties")
    require(placement is not None, "editor placement command recording missing")
    properties = {prop.attrib["name"]: prop.attrib["value"] for prop in placement.findall("property")}
    placement_config = json.loads(config.read_text(encoding="utf-8"))
    placement_config["configurations"] = placement_config["configurations"][:1]
    placement_config["configurations"][0]["data"]["placement_payload"] = json.loads(properties["placement_payload"])
    path = output / "cp0-placement-config.json"
    path.write_text(json.dumps(placement_config), encoding="utf-8")
    (applied,) = run(server, path, "42", output / "cp0-placement-replay.json")["runs"]
    verify_invariants(applied)
    require(applied["invariant_results"]["placement_applied"] is True and applied["metrics"]["placed_buildings"] == 1,
            "OloServer did not apply the recorded placement")
    require(applied["content_fingerprint"] == baseline["content_fingerprint"], "placement replay used different content")
    require(applied["digest"] == properties["placement_digest"], "OloServer placement replay diverged from the recording")
    print(f"OloServer applied the recorded placement and reached {applied['digest']}.")

    advance = tests.find(".//testcase[@classname='KestrelFixture'][@name='EditorRecordsAdvanceBytesForOloServer']/properties")
    require(advance is not None, "editor advance command recording missing")
    recorded = {prop.attrib["name"]: prop.attrib["value"] for prop in advance.findall("property")}
    advance_config = json.loads(config.read_text(encoding="utf-8"))
    advance_config["configurations"] = advance_config["configurations"][:1]
    advance_config["configurations"][0]["data"]["advance_payload"] = json.loads(recorded["advance_payload"])
    path = output / "cp0-advance-config.json"
    path.write_text(json.dumps(advance_config), encoding="utf-8")
    (advanced,) = run(server, path, "42", output / "cp0-advance-replay.json")["runs"]
    verify_invariants(advanced)
    require(advanced["invariant_results"]["advance_stopped"] is True, "OloServer's replayed advance did not stop")
    require(advanced["content_fingerprint"] == baseline["content_fingerprint"], "advance replay used different content")
    require(advanced["digest"] == recorded["advance_digest"], "OloServer advance replay diverged from the editor step path")
    require(str(advanced["metrics"]["advance_stop_at"]) == recorded["advance_stop_at"] and
            str(advanced["metrics"]["advance_stop_class"]) == recorded["advance_stop_class"],
            "OloServer's advance stopped on a different instant or cause than the HUD's")
    print(f"OloServer stopped the HUD's advance at simulated second {recorded['advance_stop_at']}, as the HUD did.")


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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--verify", type=Path, metavar="GTEST_XML")
    mode.add_argument("--ladder", metavar="SEED")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if args.verify is not None:
        verify(args.server.resolve(), output, args.verify)
    else:
        ladder(args.server.resolve(), output, args.ladder)


if __name__ == "__main__":
    main()
