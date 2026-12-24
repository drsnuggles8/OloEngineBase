"""Attribution for the opt-in integrated KestrelStress profiling campaigns (#2081)."""
from collections import defaultdict
import json
import math


PROBES = ("Full", "NoCrowd", "NoGuestShadows", "AllGuestShadowCascades", "NoForest", "NoLifts",
          "NoShadows", "HalfResolution", "HoldClock", "RayRecords", "ClipBatches", "ClipBatchesNearBones")
SPEED5_FRAMES = 24
# What a frame prepared for rays, as KestrelStress counts it (#2167).
RAY_WORK = ("crowdRayRecords", "tlasInstances", "tlasBuilds", "blasBuilds")


# The path a crowd draws with (#1928). ClipBatches is what shipped before the pose
# store. ClipBatchesNearBones asks what the near tier's posed vertices are worth
# within that path, so its pair has ClipBatches on the other side, not Full.
CROWD_PATH = {"ClipBatches": "clips", "ClipBatchesNearBones": "clips-near-bones"}
MEMBER_BYTES = 272


def probe_base(probe):
    """The other side of a probe's pair."""
    return "ClipBatches" if probe == "ClipBatchesNearBones" else "Full"


def probe_poses(probe):
    """The parked poses a probe is paired at. #2167 and #1928 need the strategy view too."""
    return ("close", "mountain") if probe == "RayRecords" or probe in CROWD_PATH else ("close",)


def probe_arm(probe):
    """The scene arm a probe needs: probes that remove a whole family reuse its arm."""
    return probe if probe in ("NoCrowd", "NoForest", "NoLifts") else "Full"


def profile_cells(cell, campaign, pairs, frames):
    if campaign == "profile":
        for speed in (1, 5):
            for pose in ("close", "mountain", "tour"):
                # Keep the offline tour's complete path at speed 1. At speed 5
                # each frame spends the clock's wall budget, so a faster host
                # covers more of the day: 4090 OpenGL fell below 20,000 active
                # after about 33 frames while Vulkan held 60. Stop well before.
                count = SPEED5_FRAMES if speed == 5 else 300 if pose == "tour" else frames
                yield cell(pose, frames=count, speed=speed, probe="Full")
        return

    for probe in PROBES:
        for pose in probe_poses(probe):
            for trial in range(pairs):
                for side in ("AB" if trial % 2 == 0 else "BA"):
                    change = probe_base(probe) if side == "A" else probe
                    yield cell(pose, arm=probe_arm(change), probe=change, frames=frames,
                               pair=f"{pose}-{probe}-20000", trial=trial, side=side)


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def self_times(spans, wall):
    """Charge only direct children against a parent. Threads are never pooled."""
    stack = []
    times = defaultdict(float)
    roots = []
    previous = 0.0
    for name, depth, start, duration in spans:
        check(isinstance(name, str) and name and type(depth) is int and 0 <= depth <= len(stack),
              "invalid zone depth or name")
        check(all(type(t) in (float, int) and math.isfinite(t) and t >= 0 for t in (start, duration)),
              "invalid zone time")
        stop = start + duration
        check(start >= previous and stop <= wall + 1e-6, "zone outside frame")
        previous = start
        if depth < len(stack):
            check(stack[depth][1] <= start + 1e-6, "overlapping sibling zones")
        del stack[depth:]
        if stack:
            parent, end = stack[-1]
            check(stop <= end + 1e-6, "zone outside parent")
            times[parent] -= duration
        else:
            roots.append(name)
        stack.append((name, stop))
        times[name] += duration
    check(roots == ["Stress::Step", "Stress::Render"], "missing frame scopes")
    return {key: max(0, value) for key, value in times.items()}


def attribute(directory, header, result, stats):
    request = header["request"]
    check(request["probe"] in PROBES, "unknown profile arm")
    _, *rows, end = map(json.loads, (directory / "frames.jsonl").read_text().splitlines())
    cpu = [self_times(row["zones"], row["workWallMs"]) for row in rows]
    names = set().union(*cpu)
    # Per-frame sums include zero on frames that did not run a logical tick.
    zones = {key: dict(stats([z.get(key, 0) for z in cpu]), frames=sum(key in z for z in cpu),
                       mean=sum(z.get(key, 0) for z in cpu) / len(rows)) for key in sorted(names)}
    nested = defaultdict(list)
    begin = header["beforeGpu"]
    outside = []
    for sample in end["timers"]:
        if begin < sample["gpuId"] <= begin + len(rows):
            outside.append(sample["gpuMs"] - sum(sample["passes"].values()))
            for key, ms in sample["nestedMs"].items():
                check(type(ms) in (float, int) and math.isfinite(ms) and ms >= 0, "invalid GPU subpass")
                nested[key].append(ms)
    census = end["shadows"]
    enabled = request["probe"] != "NoShadows"
    check(census["enabled"] is enabled and bool(census["cascades"]) == enabled, "shadow switch failed")
    if enabled:
        check(census["resolution"] > 0 and len(census["cascades"]) == 4, "unexpected CSM layout")
        if request["backend"] == "opengl":
            check(len(nested["ShadowPass/Csm"]) == len(rows), "missing CSM timings")
    check(result["simulation"]["minActive"] >= 20000, "not the integrated world")
    return dict(selfMs=zones, top10=sorted(zones, key=lambda name: -zones[name]["mean"])[:10],
                gpuMinusParentsMs=stats(outside),
                nestedMs={key: dict(stats(values), samples=len(values)) for key, values in nested.items()},
                shadows=census, draws=stats([r["draws"] for r in rows]),
                rayWork=ray_work(rows), crowd=crowd_work(rows, end),
                probe=request["probe"], frames=len(rows))


def ray_work(rows):
    """Judge each frame by itself: extremes over the run hide one bad frame."""
    if not all(key in r for r in rows for key in (*RAY_WORK, "crowdBodyParts", "tlasSkipped", "tlasComplete")):
        return None  # a capture from before the counters existed
    return dict(most={key: max(r[key] for r in rows) for key in RAY_WORK},
                records=all(r["crowdRayRecords"] == r["crowdBodyParts"] > 0 for r in rows),
                # Other instances can make up for a missing guest in the total, so
                # no instance may be refused and no structure may have failed.
                structures=all(r["tlasBuilds"] > 0 and r["tlasInstances"] >= r["crowdRayRecords"]
                               and r["tlasSkipped"] == 0 and r["tlasComplete"] is True for r in rows))


def crowd_work(rows, end):
    """Which path drew the crowd, what it uploaded and what it holds (#1928)."""
    if not all("crowdPath" in r for r in rows):
        return None  # a capture from before the paths existed
    once = [r["members"] * MEMBER_BYTES for r in rows]
    parts = [r["crowdBodyParts"] * MEMBER_BYTES for r in rows]
    uploads = [r["crowdInputBytes"] for r in rows]
    return dict(paths=sorted({r["crowdPath"] for r in rows}), inputBytes=max(uploads),
                onceForAllParts=uploads == once, oncePerPart=uploads == parts,
                # On Vulkan a small buffer is a slice of a page that is booked to the buffer heaps.
                gpuBytes=sum(o["gpuBytes"] + o.get("gpuSuballocatedBytes", 0)
                             for o in end["memory"]["owners"] if o["owner"].startswith("Crowd ")))


def validate_profiles(plan, pairs):
    """Check camera invariance and publish only matched, counterbalanced changes."""
    if plan["campaign"] == "profile":
        check(not pairs and all(c["probe"] == c["arm"] == "Full" for c in plan["cells"]),
              "unexpected profile control")
        return
    check(pairs and all(c.get("pair") for c in plan["cells"]), "unpaired probe")
    for cell in plan["cells"]:
        probe = cell["probe"]
        # The pair's name is what the report prints, so both sides must be it.
        pose, _, paired = cell["pair"].removesuffix("-20000").partition("-")
        arm = probe if probe in ("NoCrowd", "NoForest", "NoLifts") else "Full"
        check(cell["pose"] == pose, "camera pose differs from the pair's name")
        check(cell["arm"] == arm and cell["speed"] == 1 and pose in probe_poses(paired)
              and cell["population"] == 20000 and cell["mode"] == "native" and cell["path"] == "Forward"
              and cell["preset"] == "default", "wrong integrated probe workload")
    vulkan = {(c["pair"], c["trial"]): c["backend"] == "vulkan" for c in plan["cells"]}
    for name, trials in pairs.items():
        check(len(trials) >= 2 and len(trials) % 2 == 0 and set(trials) == set(range(len(trials))),
              "incomplete AB/BA trials")
        pose, _, probe = name.removesuffix("-20000").partition("-")
        check(probe in PROBES and pose in probe_poses(probe) and name == f"{pose}-{probe}-20000", "unknown probe")
        for trial, sides in trials.items():
            check(list(sides) == list("BA" if trial % 2 else "AB"), "wrong trial order")
            a, b = sides["A"], sides["B"]
            left, right = a["profile"], b["profile"]
            check(left["probe"] == probe_base(probe) and right["probe"] == probe and left["frames"] == right["frames"],
                  "mismatched trial")
            if probe != "HoldClock":
                for field in ("finalSecond", "events", "digest"):
                    check(a["simulation"][field] == b["simulation"][field], "different replay in pair")
            expected = left["shadows"]["resolution"] // (2 if probe == "HalfResolution" else 1)
            check(right["shadows"]["resolution"] == expected, "unexpected shadow resolution")
            if probe == "RayRecords":
                # Every frame, not a median: one record left on the Full side is
                # the work #2167 removes. The other side must do all of it.
                without, requested = left["rayWork"], right["rayWork"]
                check(without and requested, "no ray work counters")
                check(not any(without["most"].values()), "ray work without a consumer")
                check(requested["records"], "not every body part of the crowd has a ray record")
                check(requested["structures"] or not vulkan[name, trial], "incomplete acceleration structure")
            if probe in CROWD_PATH:
                # Each side must have drawn with its own path in every frame, and
                # done that path's work: a switch nobody read would pair the
                # crowd with itself and call the change free.
                for run, side in ((left, probe_base(probe)), (right, probe)):
                    crowd = run["crowd"]
                    check(crowd, "no crowd path counters")
                    check(crowd["paths"] == [CROWD_PATH.get(side, "store")], "the crowd drew with another path")
                    check(crowd["oncePerPart" if side in CROWD_PATH else "onceForAllParts"], "unexpected crowd upload")
        if probe in ("NoCrowd", "NoGuestShadows", "AllGuestShadowCascades", "NoLifts"):
            # Mesh instances count submesh submissions, not distinct guests.
            # Isolate the omitted family at the parked final pose.
            for sides in trials.values():
                left, right = (sides[s]["profile"]["shadows"]["cascades"] for s in "AB")
                sides["B"]["profile"]["removedByCascade"] = [
                    {key: a[key] - b[key] for key in ("meshDraws", "meshInstances", "meshIndices")}
                    for a, b in zip(left, right, strict=True)]


def print_profiles(runs, paired):
    print("\n## Integrated diagnostics\n")
    if paired:
        print("Full minus control, median paired change in frame p95. Positive means faster without the work."
              " ClipBatchesNearBones is paired with ClipBatches instead of Full.\n")
        for key, results in paired.items():
            change = results["completedMs.p95"]
            print(f"- {key} {change['pairedMedian']:+.3f} ms across {change['pairs']} pairs"
                  f" (interval {change['interval'] or 'unavailable'})")
        crowds = defaultdict(list)
        for run in runs.values():
            if crowd := run["profile"]["crowd"]:
                crowds[", ".join(crowd["paths"])].append(crowd)
        for path, sides in sorted(crowds.items()):
            held, sent = (max(side[key] for side in sides) / 2**20 for key in ("gpuBytes", "inputBytes"))
            print(f"- crowd path {path}: at most {held:.1f} MiB held and {sent:.1f} MiB of members uploaded a frame")
        return
    print("CPU rows give mean self time per frame on the calling thread. GPU children overlap their parents.")
    for key, run in runs.items():
        profile = run["profile"]
        print(f"\n### {key}\n")
        print("| Calling thread | mean ms | p95 ms | active frames |")
        print("|---|---:|---:|---:|")
        for name in profile["top10"]:
            value = profile["selfMs"][name]
            print(f"| {name} | {value['mean']:.3f} | {value['p95']:.3f} | {value['frames']} |")
        print("\n| GPU bracket | p50 ms | p95 ms | samples |")
        print("|---|---:|---:|---:|")
        for name, value in sorted((run["passMs"] | profile["nestedMs"]).items()):
            print(f"| {name} | {value['p50']:.3f} | {value['p95']:.3f} | {value['samples']} |")
        print(f"\nSimulation achieved {run['simulation']['achieved']:.3f} simulated seconds per second.")
        shadows = profile["shadows"]
        print(f"Shadow resolution {shadows['resolution']} px. The census uses the final pose.\n")
        for i, cascade in enumerate(shadows["cascades"]):
            print(f"- Cascade {i} had {cascade['meshDraws']} mesh draws, {cascade['meshInstances']} mesh instances"
                  f" and {cascade['terrainDraws']} terrain draws. Tree lists `{cascade['treeCull']}`")
