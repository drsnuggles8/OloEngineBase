"""Time a packaged KESTREL launcher with a private cold/warm engine cache.

Run only in a live timing slot. Example (opens two game windows in sequence):
  python scripts/perf/launch_timeline.py KESTREL evidence --backend vulkan

The default smoke exits through the real menu. For --scenario new, click New
game and Start. For --scenario load --save path/to/slot.olosave, choose Continue and
Load. Close the game after the first playable frame, once per launch. These
interactive runs measure the last mouse release before the shell's request.
The installed driver cache is deliberately untouched. A successful present
is a software boundary, not a measurement of display scanout or usability.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time


def parse_trace(log, started_us, backend, scenario):
    """Return wall time from process launch, retaining repeated shader batches."""
    entries = re.findall(r"\[LaunchEntry\] unix_us=(\d+)", log)
    if len(entries) != 1:
        raise ValueError("expected one --launch-timeline entry")
    offset = int(entries[0]) - started_us
    if offset < 0:
        raise ValueError("wall clock moved backwards during launch")
    if re.findall(r"\[RHI\] Backend: (\w+) \(source: --rhi flag\)", log) != [backend]:
        raise ValueError(f"missing explicit {backend} backend proof")
    if "[Runtime] Asset pack loaded successfully" not in log:
        raise ValueError("runtime did not mount the asset pack")
    events = [("process", 0), ("main", offset)]
    for name, value in re.findall(r"\[Launch\] (\w+) us=(\d+)", log):
        elapsed = offset + int(value)
        if elapsed < events[-1][1]:
            raise ValueError("launch events out of order")
        events.append((name, elapsed))
    names = [name for name, _ in events]
    required = ["window_created", "first_present", "first_content", "menu_present"]
    if scenario == "menu":
        if "[Playtest] Launcher rendered and exiting" not in log:
            raise ValueError("launcher did not finish its smoke")
    else:
        required += [f"{scenario}_request", "playing_present"]
    if any(names.count(name) != 1 for name in required + ["shell_ready"]) or "scene_refused" in names:
        raise ValueError(f"incomplete or refused {scenario} launch: {names}")
    if ([name for name in names if name in required] != required
            or names.index("shell_ready") > names.index("menu_present")):
        raise ValueError("launch milestones out of order")
    times = dict(events)
    summary = {key + "_ms": times[key] / 1000 for key in required}
    if "window_painted" in names:
        if (names.count("window_painted") != 1
                or not names.index("window_created") < names.index("window_painted") < names.index("first_present")
                or "splash_painted" in names or "transition_painted" in names):
            raise ValueError("unexpected game window paint order or separate panel")
        summary["window_painted_ms"] = times["window_painted"] / 1000
    # Older captures used a separate panel.
    # Preserve the old trace format for comparisons with the unmodified arm.
    panels = re.findall(r"\[LaunchWindow\] paints=(\d+) longest_tick_ms=(\d+)", log)
    if "splash_painted" in names:
        if names.count("splash_painted") != 1 or names.index("splash_painted") > names.index("window_created"):
            raise ValueError("unexpected startup panel order")
        summary["splash_painted_ms"] = times["splash_painted"] / 1000
    if panels:
        summary["loading_windows"] = [{"paints": int(n), "longest_tick_ms": int(gap)} for n, gap in panels]
    if scenario != "menu":
        request = names.index(f"{scenario}_request")
        clicks = [t for name, t in events[names.index("menu_present") + 1:request]
                  if name == "mouse_release"]
        if not clicks or names.count("new_request") + names.count("load_request") != 1:
            raise ValueError("need a single menu selection by mouse")
        loading = dict(events[request:names.index("playing_present")]).get("loading_present")
        if "transition_painted" in names:
            if names.count("transition_painted") != 1 or not request < names.index("transition_painted") < names.index("playing_present"):
                raise ValueError("unexpected transition panel order")
            summary["click_to_panel_ms"] = (times["transition_painted"] - clicks[-1]) / 1000
        summary["click_to_loading_ms"] = None if loading is None else (loading - clicks[-1]) / 1000
        summary["click_to_playing_ms"] = (times["playing_present"] - clicks[-1]) / 1000
    frames = [(offset + int(t), int(done), int(total), phase.strip())
              for t, done, total, phase in re.findall(
                  r"\[LaunchProgress\] us=(\d+) completed=(\d+) total=(\d+) phase=([^\r\n]+)", log)]
    if frames:
        summary["loading_frame_count"] = len(frames)
        # Include the last, often expensive world draw. Exclude the time
        # waiting for the user to choose a menu action.
        startup = [t for t, *_ in frames if t <= times["menu_present"]] + [times["menu_present"]]
        transition = []
        if scenario != "menu":
            start = times[f"{scenario}_request"]
            end = times["playing_present"]
            transition = [start] + [t for t, *_ in frames if start <= t <= end] + [end]
        summary["longest_loading_gap_ms"] = max(
            (b - a for phase in (startup, transition) for a, b in zip(phase, phase[1:])), default=0) / 1000
    gaps = [(offset + int(t), int(gap)) for t, gap in
            re.findall(r"\[LaunchPump\] us=(\d+) gap_us=(\d+)", log)]
    # A launch can update both the menu and the world. Match each interval
    # locally so a second first_update_begin never overwrites the menu sample.
    passes = [(offset + int(t), name.strip(), float(ms)) for t, ms, name in re.findall(
        r"\[LaunchPass\] us=(\d+) cpu_ms=(\d+\.\d+) name=([^\r\n]+)", log)]
    updates = []
    begin = None
    graph = None
    for event, when in events:
        if event == "first_update_begin":
            if begin is not None:
                raise ValueError("nested first update")
            begin = when
            graph = None
        elif event == "graph_begin" and begin is not None and graph is None:
            graph = when
        elif event == "first_update_end":
            if begin is None:
                raise ValueError("missing first update start")
            # Parallel recording can overlap. Never sum worker durations.
            costs = [(ms, label) for t, label, ms in passes if begin <= t <= when]
            updates.append({"start_us": begin, "elapsed_ms": (when - begin) / 1000,
                            "before_graph_ms": None if graph is None else (graph - begin) / 1000,
                            "passes_cpu_ms": sorted(costs, reverse=True)})
            begin = None
    if begin is not None:
        raise ValueError("incomplete first update")
    return {"summary": summary, "events_us": events, "pump_gaps_us": gaps,
            "first_updates": updates,
            **({"loading_frames": frames} if frames else {}),
            "cumulative_work": re.findall(r"\[LaunchWork\] (.+)", log)}


def print_table(label, result):
    print(f"\n{label}    elapsed ms    delta ms    milestone")
    previous = 0
    for name, elapsed in result["events_us"]:
        print(f"{elapsed / 1000:20.3f} {((elapsed - previous) / 1000):11.3f}    {name}")
        previous = elapsed
    for work in result["cumulative_work"]:
        print("Cumulative work (overlaps wall time)", work)
    for update in result["first_updates"]:
        print(f"First update at {update['start_us'] / 1000:.3f} ms took {update['elapsed_ms']:.3f} ms")
        if update["before_graph_ms"] is not None:
            print(f"  {update['before_graph_ms']:9.3f} ms before graph execution")
        for ms, name in update["passes_cpu_ms"][:5]:
            print(f"  {ms:9.3f} ms CPU  {name}")
    for when, gap in result["pump_gaps_us"]:
        print(f"GLFW event pump gap of {gap / 1000:.3f} ms ending at {when / 1000:.3f} ms")
    print(json.dumps(result["summary"]))


def run_pair(package, output, backend, scenario, save, limit):
    if output.is_relative_to(package):
        raise ValueError("keep evidence outside the source package")
    output.mkdir(parents=True, exist_ok=False)
    install = output / "install"
    shutil.copytree(package, install, ignore=shutil.ignore_patterns("Saves"))
    if save:
        (install / "Saves").mkdir()
        shutil.copyfile(save, install / "Saves" / "baseline.olosave")
    exe = install / "KESTREL.exe"
    cache = output / "cache"
    cache.mkdir()
    profile = output / "profile"
    env = os.environ.copy()
    for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA"):
        directory = profile / key
        directory.mkdir(parents=True)
        env[key] = str(directory)
    env["OLO_SHADER_CACHE_DIR"] = str(cache)
    command = [str(exe), f"--rhi={backend.lower()}", "--launch-timeline", "--windowed"]
    if scenario == "menu":
        command.append("--playtest-smoke")
    metadata = {"backend": backend, "scenario": scenario, "command": command,
                "exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
                "manifest": (install / "game.manifest").read_text(encoding="utf-8")}
    staged = install / "assets" / "LaunchShaders" / backend.lower()
    if staged.is_dir():
        # Hash the cooked inputs independently of the mutable cache.
        metadata["launch_shaders"] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                                      for p in sorted(staged.iterdir()) if p.is_file()}
    if save:
        metadata["save_sha256"] = hashlib.sha256(save.read_bytes()).hexdigest()
    (output / "run.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    for label in ("cold", "warm"):
        path = output / f"{label}.log"
        env["OLO_LOG_FILE"] = str(path)
        print(f"Starting {label} {backend} {scenario} ({path})", flush=True)
        with (output / f"{label}.stdout").open("wb") as stream:
            started_us = time.time_ns() // 1000
            try:
                subprocess.run(command, cwd=install, env=env, stdout=stream, stderr=subprocess.STDOUT,
                               creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                               timeout=360, check=True)
            finally:
                (output / f"{label}.start").write_text(str(started_us), encoding="ascii")
        result = parse_trace(path.read_text(encoding="utf-8", errors="replace"),
                             started_us, backend, scenario)
        print_table(label, result)
        (output / f"{label}.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
        if not any(p.is_file() and p.stat().st_size for p in (cache / backend.lower()).rglob("*")):
            raise ValueError(f"no {backend} cache generated under {cache}")
        if label == "warm" and limit and result["summary"]["menu_present_ms"] >= limit:
            raise ValueError(f"warm menu missed the strict {limit} ms budget")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("package", type=Path)
    parser.add_argument("output", type=Path, help="new directory for the isolated install and logs")
    parser.add_argument("--backend", choices=["opengl", "vulkan"], required=True)
    parser.add_argument("--scenario", choices=["menu", "new", "load"], default="menu")
    parser.add_argument("--save", type=Path)
    parser.add_argument("--warm-limit-ms", type=int, help="fail at or above this menu time")
    args = parser.parse_args()
    if (args.scenario == "load") != bool(args.save):
        parser.error("--save is required for load and only valid for load")
    if args.warm_limit_ms is not None and args.warm_limit_ms <= 0:
        parser.error("warm limit must be positive")
    backend = {"opengl": "OpenGL", "vulkan": "Vulkan"}[args.backend]
    try:
        run_pair(args.package.resolve(), args.output.resolve(), backend, args.scenario,
                 args.save, args.warm_limit_ms)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        parser.exit(1, f"Launch check failed: {error}\n")


if __name__ == "__main__":
    main()
