"""Validate complete KestrelStress intervals. CPU and asynchronous GPU IDs are independent."""
import argparse
import json
import math
from collections import defaultdict
from pathlib import Path
from statistics import median

from controlled_comparison import median_interval


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def number(value, name, minimum=0):
    require(type(value) in (float, int) and math.isfinite(value) and value >= minimum,
            f"missing or invalid {name}")
    return value


def stats(values):
    ordered = sorted(values)
    return {f"p{p}": ordered[math.ceil(p * len(ordered) / 100) - 1]
            for p in (50, 95, 99) if p != 99 or len(ordered) >= 1000}


def analyse(request, header, rows, end):
    n = request["frames"]
    speed = request["speed"]
    require(header["request"] == request and header["schema"] == 1, "stale capture")
    require(header.get("dirty") is False and isinstance(header.get("buildId"), str)
            and header["buildId"] and not header["buildId"].endswith("-dirty"),
            "dirty or unverified capture build")
    require(len(header["commit"]) >= 10 and
            request["identity"]["sha"].startswith(header["commit"]), "wrong executable revision")
    require(header["scene"] == "KestrelStress" and header["seed"] == 42, "wrong fixture")
    require(header["backend"] == request["backend"] and header["path"] == request["path"],
            "wrong backend or path")
    require(header["fingerprint"] and header["hardware"]["gpu"] and header["hardware"]["driver"],
            "missing identity")
    require(end["completed"] == len(rows) == n and n > 0 and end["resolution"] == [1920, 1080],
            "incomplete measurement or wrong resolution")
    # The ring may retire a lost warm-up slot during measurement. Only the
    # exact set of valid measured IDs below establishes coverage.
    for counter in ("droppedTimers", "unstamped"):
        require(type(end[counter]) is int and end[counter] >= 0, "invalid timer counter")
    mode = request["mode"]
    require(header["samples"] == (4 if mode == "msaa4" else 1), "sample count mismatch")
    if mode in ("native", "msaa4", "scale67"):
        require(header["upscaler"] == "native" and
                abs(header["renderScale"] - (0.67 if mode == "scale67" else 1.0)) < 0.005,
                "unexpected scale or upscaler")
    else:
        require(header["upscaler"] == mode or
                (mode == "temporal" and header["upscaler"] == "spatial" and header["fallback"] != "none"),
                "unexplained upscale fallback")

    empty = request["arm"] in ("NoCrowd", "Terrain")
    if speed:
        require(header["startSecond"] == 41400 and abs(header["fixedDtSeconds"] - 1 / 60) < 1e-8,
                "warm-up moved the busy window or wrong replay step")
    previous = header["startSecond"]
    events = header["startEvents"]
    for i, row in enumerate(rows):
        require(row["index"] == i and row["cpuId"] == header["beforeCpu"] + i + 1,
                "missing or repeated CPU interval")
        # The moving paths name each stop; a parked view has one camera.
        require(request["pose"] in ("tour", "cuts", "zoom") or row["camera"] == request["pose"],
                "frame from another camera")
        require(not row["arenaOverflows"] and row["draws"] > 0, "missing draws or arena overflow")
        for field in ("completedMs", "workWallMs", "rendererCpuMs", "rssBytes", "trackedBytes"):
            number(row[field], field, 1e-12)
        for field in ("presentMs", "fenceMs", "sceneUploadBytes", "instanceUploadBytes",
                      "crowdMappingMs", "animatedSubmissionMs", "extractionMs"):
            number(row[field], field)
        if speed:
            require(row["active"] >= 20_000 and row["active"] == sum(row[key] for key in
                    ("skiing", "deciding", "queued", "riding")) and
                    row["arrived"] >= row["active"] + row["resting"], "underpopulation or inconsistent census")
            require(row["second"] >= previous and row["events"] >= events, "simulation went backwards")
            previous, events = row["second"], row["events"]
            number(row["simMs"], "simulation CPU")
        else:
            require(row["active"] == 0 and row["simMs"] is None, "synthetic run claimed simulation")
        expected = 0 if empty else (row["active"] if speed else request["population"])
        require(row["members"] == row["submitted"] == expected, "crowd submissions missing")
        if expected:
            require(row["crowdInputBytes"] > 0, "moving crowd has no member uploads")
        else:
            require(row["crowdInputBytes"] == 0, "crowd uploads survived the control")

    require(end["members"] == rows[-1]["submitted"] and len(end["visibility"]) == 3 and
            0 <= sum(end["visibility"]) <= end["members"], "incomplete final crowd draw")
    # Readbacks can trail the current interval. Never use warm-up IDs to fill a gap.
    start = header["beforeGpu"]
    resolved = {}
    # Readbacks have their own frame counter. A ring retirement can skip
    # intermediate values or repeat the latest completed frame.
    before_foliage = header.get("beforeFoliage")
    foliage = {}
    excluded = 0
    for sample in [r["foliage"] for r in rows] + end["tail"]:
        idx = sample["foliageId"]
        if before_foliage is None or idx is None or not before_foliage < idx <= before_foliage + n:
            continue
        dropped = sample["foliageDropped"]
        require(type(dropped) is int and dropped >= 0, "invalid foliage drop count")
        require(foliage.setdefault(idx, dropped) == dropped, "inconsistent foliage readback")
    observed_overflows = sum(v > 0 for v in foliage.values())
    for sample in end["timers"]:
        idx = sample["gpuId"]
        if not start < idx <= start + n:
            excluded += 1
            continue
        require(type(idx) is int and idx not in resolved, "invalid or repeated GPU ID")
        require(sample["status"] == "valid", "invalid GPU sample")
        number(sample["gpuMs"], "GPU interval", 1e-12)
        require(sample["passes"], "no GPU passes")
        for key, value in sample["passes"].items():
            number(value, key)
        resolved[idx] = sample
    require(sorted(resolved) == list(range(start + 1, start + n + 1)), "incomplete GPU interval")
    memory = end["memory"]
    peak = number(memory["trackedPeakBytes"], "VRAM high water", 1)
    heaps = memory.get("deviceLocalHeaps")
    require(isinstance(heaps, list), "missing device-local heaps")
    for heap in heaps:
        require(isinstance(heap, dict) and type(heap.get("bytes")) is int and heap["bytes"] >= 0,
                "invalid device-local heap usage")
    # One snapshot across all local heaps. It can reveal a threshold crossing
    # the tracker missed, but overlaps tracked allocations and has no peak history.
    snapshot = sum(heap["bytes"] for heap in heaps) if heaps else None
    high = max(peak, snapshot) if snapshot is not None else peak
    number(memory["rssPeakBytes"], "RSS high water", 1)
    require(memory["owners"], "missing allocation owners")
    elapsed = sum(r["completedMs"] for r in rows)
    times = {key: stats([r[key] for r in rows]) for key in (
        "completedMs", "workWallMs", "rendererCpuMs", "extractionMs", "presentMs", "fenceMs",
        "animatedSubmissionMs", "crowdMappingMs", "instanceUploadBytes", "sceneUploadBytes",
        "trackedBytes", "rssBytes", "crowdInputBytes")}
    times["gpuMs"] = stats([t["gpuMs"] for t in resolved.values()])
    times["parentPassSumMs"] = stats([sum(t["passes"].values()) for t in resolved.values()])
    passes = defaultdict(list)
    for t in resolved.values():
        for key, value in t["passes"].items():
            passes[key].append(value)
    simulation = None
    if speed:
        advanced = previous - header["startSecond"]
        held = request.get("probe") == "HoldClock"
        if held:
            require(advanced == 0 and events == header["startEvents"] and not any(r["simMs"] for r in rows),
                    "held world advanced")
        require((held or advanced > 0) and end["digest"] and header["requestedRate"] > 0, "no simulation work")
        cpu = [r["simMs"] for r in rows]
        achieved = advanced * 1000 / elapsed
        simulation = dict(frameMs=stats(cpu), cpuMsPerSimMinute=None if held else sum(cpu) * 60 / advanced,
                          requested=header["requestedRate"], achieved=achieved,
                          saturated=achieved < header["requestedRate"] * 0.99,
                          saturatedWindows=rows[-1]["saturatedWindows"],
                          minActive=min(r["active"] for r in rows), finalSecond=previous,
                          events=events, digest=end["digest"])
    return dict(times=times, simulation=simulation, peakTrackedBytes=peak,
                peakRssBytes=memory["rssPeakBytes"], deviceHeaps=heaps, deviceLocalSnapshotBytes=snapshot,
                memoryBasis="tracked estimate" if header["backend"] == "opengl" else "tracked plus separate device counters",
                passMs={name: dict(stats(values), samples=len(values)) for name, values in passes.items()},
                headroomMs=16.6 - times["completedMs"]["p95"],
                misses=sum(r["completedMs"] > 16.6 for r in rows),
                overflowFrames=observed_overflows if len(foliage) == n else None,
                observedOverflowFrames=observed_overflows if foliage else None,
                firstFrameDropped=foliage.get(before_foliage + 1) if foliage else None,
                foliageReadbacks=len(foliage), outsideWindow=excluded, visibleByTier=end["visibility"],
                droppedTimers=end["droppedTimers"], unstamped=end["unstamped"],
                trigger434=request["preset"] == "default" and request["arm"] == "Full" and high > 5_000_000_000,
                trigger1343=high > 6_000_000_000)


def load(directory):
    request = json.loads((directory / "request.json").read_text())
    lines = (directory / "frames.jsonl").read_text().splitlines()
    require(len(lines) == request["frames"] + 2, "truncated capture")
    header, *rows, footer = map(json.loads, lines)
    result = analyse(request, header, rows, footer)
    path = directory / footer["image"]
    require(path.parent == directory and path.is_file() and path.stat().st_size > 0, "missing image")
    return header, result


def compare(pairs):
    effects = defaultdict(list)
    for full, arm in pairs:
        for field in ("completedMs", "rendererCpuMs", "gpuMs", "parentPassSumMs", "instanceUploadBytes"):
            for rank in full["times"][field]:
                effects[field, rank].append(full["times"][field][rank] - arm["times"][field][rank])
    out = {}
    for (field, rank), values in effects.items():
        try:
            interval = median_interval(values, 0.05 / len(effects))
        except ValueError:
            interval = None
        out[field + "." + rank] = dict(pairedMedian=median(values), interval=interval, pairs=len(values))
    return out


def report(root):
    plan = json.loads((root / "plan.json").read_text())
    require(plan["cells"], "empty plan")
    first = plan["cells"][0]["identity"]
    if plan["campaign"] != "visual" and first["os"].startswith("Linux"):
        require(plan.get("lease") and (root / "reserved.json").is_file() and
                json.loads((root / "reserved.json").read_text()) == dict(sha=first["sha"], lease=plan["lease"])
                and (root / "reservation.tsv").is_file() and (root / "reservation.tsv").stat().st_size > 0,
                "missing or incomplete Radeon reservation")
    runs, pairs, digests = {}, defaultdict(lambda: defaultdict(dict)), {}
    identity = None
    for cell in plan["cells"]:
        key = cell["id"]
        header, result = load(root / key)
        require(header["request"] == cell and cell["identity"] == first and key not in runs,
                "stale or duplicate run")
        host = (header["hardware"], header["fingerprint"])
        require(identity is None or identity == host, "host or content changed")
        identity = host
        runs[key] = result
        if plan["campaign"] in ("profile", "probes"):
            from busy_view import attribute
            result["profile"] = attribute(root / key, header, result, stats)
        if sim := result["simulation"]:
            checkpoint = (sim["events"], sim["digest"])
            require(digests.setdefault(sim["finalSecond"], checkpoint) == checkpoint, "replay mismatch")
        if cell.get("pair"):
            trial = pairs[cell["pair"]][cell["trial"]]
            require(cell["side"] not in trial, "duplicate pair side")
            trial[cell["side"]] = result
    if plan["campaign"] in ("profile", "probes"):
        from busy_view import validate_profiles
        validate_profiles(plan, pairs)
    paired = {key: compare([(sides["A"], sides["B"]) for sides in trials.values()])
              for key, trials in pairs.items()}
    server = {}
    if plan.get("campaign") in ("speeds", "baseline"):
        require((root / "server.json").is_file(), "missing server report")
    if (root / "server.json").exists():
        batch = json.loads((root / "server.json").read_text())
        require(batch["build"].get("dirty") is False and batch["build"]["id"] == header["buildId"],
                "dirty or unmatched server build")
        require(batch["module"] == "Kestrel" and batch["fixture"]["id"] == "kestrel.cp1.guests"
                and batch["build"]["commit"] == header["commit"], "wrong server build or fixture")
        for run in batch["runs"]:
            guests = run["metrics"]["guests"]
            rate = guests["rate"]
            work, perf = run["work"], run["performance"]
            require(run["content_fingerprint"] == identity[1] and run["seed"] == "42"
                    and guests["present"] - guests["resting"] >= 20_000, "wrong headless workload")
            speed = rate["speed"]
            require(speed not in server and work["simulation_ticks"] > 0, "missing or repeated server speed")
            matched = digests.get(work["simulated_end_second"])
            if matched is not None:
                require(matched[1] == run["digest"], "headless digest mismatch")
            server[speed] = dict(rate=rate, work=work, digest=run["digest"], performance=perf,
                                 msPerTick=perf["wall_seconds"] * 1000 / work["simulation_ticks"],
                                 matchedFinalSecond=matched is not None)
        require(set(server) == set(range(1, 6)), "incomplete server ladder")
    (root / "report.json").write_text(json.dumps(dict(runs=runs, paired=paired, server=server),
                                                  indent=2, allow_nan=False))
    print("| Run | wall p50 | p95 | p99 | GPU p95 | Tracked peak GB | Local heap snapshot GB | RSS GB | headroom ms |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|---:|")
    for key, r in runs.items():
        wall = r["times"]["completedMs"]
        snapshot = r["deviceLocalSnapshotBytes"]
        local_gb = "n/a" if snapshot is None else f"{snapshot/1e9:.3f}"
        print(f"| {key} | {wall['p50']:.3f} | {wall['p95']:.3f} | {wall.get('p99', 'n/a')} | "
              f"{r['times']['gpuMs']['p95']:.3f} | {r['peakTrackedBytes']/1e9:.3f} | {local_gb} | "
              f"{r['peakRssBytes']/1e9:.3f} | {r['headroomMs']:.3f} |")
    if plan["campaign"] in ("profile", "probes"):
        from busy_view import print_profiles
        print_profiles(runs, paired)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=Path)
    report(parser.parse_args().directory)
