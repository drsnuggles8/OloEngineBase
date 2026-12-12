"""Report the paired 1080p mountain captures, preserving each independent run."""
import argparse
import csv
import json
import math
from collections import defaultdict
from pathlib import Path
from statistics import median

POSES = ("station", "slope", "valley", "ridge", "massif")


def duration(value):
    ms = float(value)
    if not math.isfinite(ms) or ms < 0:
        raise ValueError(f"invalid duration {value}")
    return ms


def read_run(directory):
    result = json.loads((directory / "result.json").read_text(encoding="utf-8"))
    actual = result["output"]["actual"]
    if not actual or [actual[k] for k in ("renderWidth", "renderHeight", "displayWidth", "displayHeight")] != [1920, 1080] * 2:
        raise ValueError(f"{directory} is not native 1080p")
    provenance = result["provenance"]
    memory = result["memory"]
    peak = memory["gpu"]["peakBytes"]
    terrain = next((row.get("gpuPeakBytes") for row in memory["owners"] if row["owner"] == "Terrain"), None)
    with (directory / "host.tsv").open(encoding="utf-8") as trace:
        host = list(csv.DictReader(trace, delimiter="\t"))
    if not host or not any(row["clients"] for row in host) or any(row["clients"].split() not in ([], [row["pid"]]) for row in host):
        raise ValueError(f"no exclusive GPU trace for {directory}")
    rss = max(int(row["peak_KiB"]) for row in host) * 1024
    with (directory / "measurement.csv").open(newline="", encoding="utf-8") as stream:
        samples = list(csv.DictReader(stream))
    valid = {}
    counts = defaultdict(int)
    for row in samples:
        key = row["camera"]
        counts[key] += 1
        if row["gpuStatus"] != "valid":
            continue
        frame = int(row["gpuFrameId"])
        if frame <= 0 or frame in valid:
            raise ValueError(f"repeated or missing GPU frame {frame}")
        valid[frame] = (key, int(row["index"]), duration(row["gpuMs"]))
    if counts != dict.fromkeys(POSES, 180):
        raise ValueError(f"incomplete workload {counts}")
    # Repeated caster brackets are separate cascades in the same frame.
    # Never add a child to its parent, or a missing timestamp as zero.
    per_pass = defaultdict(list)
    with (directory / "measurement-passes.jsonl").open(encoding="utf-8") as stream:
        for line in stream:
            entry = json.loads(line)
            camera = entry["camera"]
            frame = valid.get(entry["gpuFrameId"])
            if not frame or frame[:2] != (camera, entry["index"]):
                continue
            grouped = defaultdict(list)
            for timing in entry["passes"]:
                grouped[timing["pass"]].append(timing)
            for name, group in grouped.items():
                if all(t["status"] == "valid" for t in group):
                    per_pass[camera, name].append(sum(duration(t["gpuMs"]) for t in group))
    frames = {}
    for pose in POSES:
        times = [ms for name, _, ms in valid.values() if name == pose]
        if len(times) < 100:
            raise ValueError(f"{directory} {pose} has only {len(times)} valid timestamps")
        frames[pose] = median(times)
    return {
        "device": provenance["gpuRenderer"], "backend": provenance["backend"],
        "gpu": frames, "peak": peak, "rss": rss, "terrain": terrain,
        "passes": {key: median(times) for key, times in per_pass.items() if len(times) >= 100},
    }


def report(folder):
    pairs = [(read_run(folder / f"control-{trial}"), read_run(folder / f"terrain-{trial}")) for trial in range(3)]
    devices = {(arm["device"], arm["backend"]) for pair in pairs for arm in pair}
    if len(devices) != 1:
        raise ValueError(f"mixed devices {devices}")
    print("### Five strategy views at 1920 × 1080")
    print()
    print(" / ".join(devices.pop()))
    print()
    print("GPU milliseconds. Each pair subtracts its control median from its terrain median.")
    print()
    print("| pose | frame | pair 1 | pair 2 | pair 3 | median increase |")
    print("| --- | ---: | ---: | ---: | ---: | ---: |")
    for pose in POSES:
        frame = median(full["gpu"][pose] for _, full in pairs)
        delta = [full["gpu"][pose] - base["gpu"][pose] for base, full in pairs]
        print("|", pose, "|", " | ".join(f"{n:.3f}" for n in (frame, *delta, median(delta))), "|")
    print()
    print("Terrain passes in GPU milliseconds. Subtract the matched control for colour and depth.")
    print("The shadow caster bracket is already terrain-only. Total is the median of the three paired sums.")
    print()
    print("| pose | colour | depth prepass | terrain casters | total | largest paired sum |")
    print("| --- | ---: | ---: | ---: | ---: | ---: |")
    for pose in POSES:
        costs = []
        for base, full in pairs:
            color = (pose, "ScenePass/Color")
            depth = (pose, "ScenePrepassPass/DepthPrepass")
            shadow = (pose, "ShadowPass/Csm/TerrainCasters")
            # Missing timestamps must fail the attribution, even when a
            # complete full-frame sample exists. Zero is a valid duration.
            costs.append((full["passes"][color] - base["passes"][color],
                          full["passes"][depth] - base["passes"][depth], full["passes"][shadow]))
        totals = [sum(parts) for parts in costs]
        columns = [median(column) for column in zip(*costs)] + [median(totals), max(totals)]
        print("|", pose, "|", " | ".join(f"{value:.3f}" for value in columns), "|")
    print()
    for name in ("terrain", "peak", "rss"):
        values = [arm[name] for _, arm in pairs]
        if all(v is not None for v in values):
            label = {"terrain": "Terrain GPU backing", "peak": "Whole renderer GPU backing", "rss": "Process RSS"}[name]
            print(f"- {label} peaked at {max(values) / 2**20:.1f} MiB.")
    print()
    print("Median GPU milliseconds by pass in the terrain runs. Nested intervals overlap.")
    print()
    print("| pass | " + " | ".join(POSES) + " |")
    print("| --- |" + " ---: |" * len(POSES))
    for name in sorted({name for _, arm in pairs for _, name in arm["passes"]}):
        row = []
        for pose in POSES:
            times = [arm["passes"].get((pose, name)) for _, arm in pairs]
            row.append("—" if None in times else f"{median(times):.3f}")
        print("|", name, "|", " | ".join(row), "|")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    report(parser.parse_args().folder)
