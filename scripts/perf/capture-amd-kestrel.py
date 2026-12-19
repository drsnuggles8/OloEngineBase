"""Run one KestrelStress campaign on a reserved Radeon or Windows trend host."""
import argparse
import collections
import errno
import json
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess
import time

from busy_view import PROBES, probe_arm, profile_cells

ROOT = Path(__file__).resolve().parents[2]
EDITOR = ROOT / "OloEditor"
ASSETS = EDITOR / "KestrelProject/Assets"
TOOLS = ROOT / "scripts/perf"
STRATEGY = ("station", "slope", "valley", "ridge", "massif")
BUSY = ("close", "mountain")
ARMS = ("NoForest", "NoCrowd", "NoLifts", "NoBuildings", "NoWeather", "NoUI", "Terrain")
CAMPAIGNS = ("baseline", "calibrate", "arms", "visual", "ladder", "speeds", "ultra", "tour", "profile", "probes")
NODE = Path("/dev/dri/renderD128")
GPU = Path("/sys/class/drm/renderD128/device")
POLL_SECONDS = 0.25
# Outside CPU is judged over this window at OUTSIDE_SHARE of one core. A single
# poll is too short: the host's metrics daemon alone bursts past 10% of a core
# for a quarter second while averaging under 1%.
WINDOW_SECONDS = 5.0
OUTSIDE_SHARE = 0.1
PF_KTHREAD = 0x00200000
# A cell whose process overlapped outside CPU use is discarded and repeated in a
# fresh process, up to this many attempts. The host's own timers (pmlogger_check
# every 30 min, dnf-makecache hourly) each burst for about a core-second.
CONTENTION_ATTEMPTS = 3
# How long to wait for a quiet window after a discarded attempt before treating
# the contention as sustained.
SETTLE_SECONDS = 120.0


def cells(campaign, backend, pairs, frames):
    def cell(pose, **changes):
        args = dict(pose=pose, backend=backend, path="Forward", mode="native", arm="Full",
                    population=20000, speed=1, preset="default", frames=frames)
        args.update(changes)
        return args

    if campaign in ("profile", "probes"):
        yield from profile_cells(cell, campaign, pairs, frames)
    elif campaign == "baseline":
        for pose in BUSY:
            yield cell(pose)
    elif campaign == "ultra":
        for pose in BUSY:
            yield cell(pose, preset="Ultra")
    elif campaign == "tour":
        yield cell("tour", frames=300)
    elif campaign == "speeds":
        for speed in range(1, 6):
            for pose in (*BUSY, "tour"):
                yield cell(pose, speed=speed)
    elif campaign == "visual":
        for path in ("Forward", "ForwardPlus", "Deferred"):
            for mode in ("native", "scale67", "spatial", "temporal", "msaa4"):
                if mode == "msaa4" and path != "Deferred":
                    continue
                for pose in (*STRATEGY, *BUSY, "zoom", "cuts"):
                    yield cell(pose, path=path, mode=mode, speed=0)
    elif campaign in ("calibrate", "arms", "ladder"):
        arms = {"calibrate": ["Full"], "arms": ARMS, "ladder": ["NoCrowd"]}[campaign]
        poses = STRATEGY if campaign == "ladder" else (*STRATEGY, *BUSY, "zoom", "cuts")
        counts = (5000, 20000, 50000, 100000, 200000) if campaign == "ladder" else (20000,)
        for pose in poses:
            for count in counts:
                for arm in arms:
                    for trial in range(pairs):
                        for side in ("AB" if trial % 2 == 0 else "BA"):
                            yield cell(pose, arm="Full" if side == "A" else arm, speed=0, population=count,
                                       pair=f"{pose}-{arm}-{count}", trial=trial, side=side)


def schedule_cells(campaign, backend, pairs, frames, pose, arm, probe=None):
    for cell in cells(campaign, backend, pairs, frames):
        if pose and cell["pose"] != pose:
            continue
        if probe:
            # Unpaired with/without frames at any visual pose or the tour: run
            # once with the probe and once with probe Full, so both sides take
            # the same profiled path and differ only in the probe's change.
            cell.update(arm=probe_arm(probe), probe=probe)
        if arm and campaign == "visual":
            # A visual control repeats the exact cameras and settings without
            # adding the timed paired campaign's trial and side fields.
            cell["arm"] = arm
        elif arm and not cell.get("pair", "").endswith(f"-{arm}-{cell['population']}"):
            continue
        yield cell


def cpu_usage(group):
    fields = dict(line.split() for line in (group / "cpu.stat").read_text().splitlines())
    return int(fields["usage_usec"])


def group_usages(host):
    """CPU charged to each top-level cgroup: users, services and containers.

    The root counter also holds kernel threads and interrupts, which include the
    driver work the benchmark itself causes, so it is not read. Top-level mount
    units come and go with mounts and hold no CPU; one removed between listing
    and reading is skipped, as are the root's own files. A group is keyed by
    its inode too, so one recreated under the same name counts from zero; one
    replaced while it is read waits for the next poll."""
    usages = {}
    for group in host.iterdir():
        try:
            inode = group.stat().st_ino
            usage = cpu_usage(group)
            if group.stat().st_ino == inode:
                usages[group.name, inode] = usage
        except OSError as error:
            if error.errno not in (errno.ENOENT, errno.ENOTDIR, errno.ENODEV):
                raise
    return usages


def root_user_processes(host, kernel):
    """Userspace processes in the root cgroup, whose CPU no top-level group holds.

    systemd starts every process in a unit's cgroup, so only kernel threads
    should be here. `kernel` caches the kernel threads already seen, so each
    poll reads only new process IDs."""
    listed = (host / "cgroup.procs").read_text().split()
    # Forget threads that left, so a recycled process ID is inspected again.
    kernel.intersection_update(listed)
    found, gone = [], []
    for pid in listed:
        if pid in kernel:
            continue
        try:
            stat = Path(f"/proc/{pid}/stat").read_text()
        except (FileNotFoundError, ProcessLookupError):
            gone.append(pid)
            continue
        if int(stat.rsplit(")", 1)[1].split()[6]) & PF_KTHREAD:
            kernel.add(pid)
        else:
            found.append(pid)
    # An exited process leaves the list. One still listed is hidden from us.
    if hidden := set(gone) & set((host / "cgroup.procs").read_text().split()):
        raise RuntimeError(f"cannot inspect root cgroup processes {sorted(hidden)}")
    return found


class HostContention(RuntimeError):
    """Outside CPU use exceeded the window budget during a check."""


class RadeonReservation:
    """Keep both olo-ci slots and detect CPU work by other accounts on this host."""

    def __init__(self, root):
        self.lock = Path.home() / (os.environ["KESTREL_LEASE"] + ".lock")
        self.host = Path("/sys/fs/cgroup")
        group = Path("/proc/self/cgroup").read_text().strip().removeprefix("0::")
        self.job = self.host / group.lstrip("/")
        if not self.job.is_relative_to(self.host / "user.slice") or self.job.name not in (
                "actions-runner-ci-1.service", "actions-runner-ci-2.service"):
            raise RuntimeError(f"unrecognised olo-ci cgroup {group}")
        self.trace = root / "reservation.tsv"
        self.samples = collections.deque()
        self.counted, self.last, self.kernel = 0, {}, set()
        self.check()

    def accounted(self):
        # Sum each group's own increase, so a group that disappears with its
        # accumulated CPU cannot lower the total and hide other work.
        usages = group_usages(self.host)
        self.counted += sum(max(0, value - self.last.get(name, 0)) for name, value in usages.items())
        self.last.update(usages)
        return self.counted

    def check(self):
        import fcntl
        with self.lock.open() as stream:
            try:
                fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                pass
            else:
                raise RuntimeError("lost second olo-ci slot")
        # Include system services and containers as well as other users. Allow
        # 10% of one core over the interval from the newest sample at least
        # WINDOW_SECONDS old to now. Counters exist only at samples, so that
        # interval is the window plus up to one poll, or the whole gap after a
        # delayed poll; the budget scales with its length. Until a window has
        # passed, allow that window's whole budget. Any build or second
        # benchmark uses several cores and exceeds it within one poll.
        # A descheduled poll can span many cores' worth of benchmark CPU.
        # Bound outside usage at the instant we read the job counter.
        first = self.accounted()
        job = cpu_usage(self.job)
        lower = first - job
        upper = self.accounted() - job
        now = time.monotonic()
        if stray := root_user_processes(self.host, self.kernel):
            raise RuntimeError(f"userspace processes {stray} in the root cgroup escape the CPU check")
        if not self.samples:
            self.samples.append((now, lower, upper))
        while len(self.samples) > 1 and now - self.samples[1][0] >= WINDOW_SECONDS:
            self.samples.popleft()
        start, _, start_upper = self.samples[0]
        elapsed, delta = now - start, max(0, lower - start_upper)
        self.samples.append((now, lower, upper))
        with self.trace.open("a") as log:
            print(time.time(), lower, delta, elapsed, upper, sep="\t", file=log)
        if delta > OUTSIDE_SHARE * 1_000_000 * max(WINDOW_SECONDS, elapsed):
            raise HostContention(f"CPU contention outside the benchmark ({delta} us in {elapsed:.3f} s)")

    def settle(self):
        """Wait until a fresh window stays quiet for a whole window.

        Quiet is judged by the samples' own times. Contention that leaves no
        room for a whole quiet window within SETTLE_SECONDS is sustained and
        raises."""
        give_up = time.monotonic() + SETTLE_SECONDS
        while True:
            self.samples.clear()
            try:
                self.check()
                while self.samples[-1][0] - self.samples[0][0] < WINDOW_SECONDS:
                    time.sleep(POLL_SECONDS)
                    self.check()
                    # The sample's own time, so work after it cannot fail a window.
                    if self.samples[-1][0] > give_up:
                        raise HostContention(f"no quiet {WINDOW_SECONDS:.0f} s window within {SETTLE_SECONDS:.0f} s")
                return
            except HostContention:
                time.sleep(POLL_SECONDS)
                if time.monotonic() + WINDOW_SECONDS > give_up:
                    raise

    def check_during(self, proc):
        try:
            self.check()
        except Exception:
            proc.kill()
            raise


def render_node_clients(proc):
    """Process IDs holding the render node, and whether any is not `proc`."""
    clients = subprocess.run(["fuser", str(NODE)], capture_output=True, text=True)
    ids = set(clients.stdout.split())
    return ids, bool(ids - {str(proc.pid)}) or clients.returncode not in (0, 1)


def render_node_shared(proc):
    return render_node_clients(proc)[1]


def capture_cell(exe, directory, request, hardware, timing, reservation):
    """Capture one cell, repeating it when outside CPU use overlapped an attempt.

    A discarded attempt is listed in contention.tsv beside the cell directories.
    Contention that outlasts CONTENTION_ATTEMPTS attempts stops the campaign."""
    for attempt in range(1, CONTENTION_ATTEMPTS + 1):
        try:
            capture(exe, directory, request, hardware, timing, reservation)
            return
        except HostContention as error:
            if reservation is None or attempt == CONTENTION_ATTEMPTS:
                raise
            with (directory.parent / "contention.tsv").open("a") as log:
                print(time.time(), directory.name, attempt, error, sep="\t", file=log)
            shutil.rmtree(directory)
            directory.mkdir()
            # Raises, stopping the campaign, if the host never quiets.
            reservation.settle()


def capture(exe, directory, request, hardware, timing, reservation):
    filename = directory / "request.json"
    filename.write_text(json.dumps(request, indent=2))
    args = [str(exe), f"--gtest_filter=AllPaths/KestrelStressEvidence.Capture/{request['path']}",
            "--olo-require-vulkan" if request["backend"] == "vulkan" else "--olo-require-gpu",
            "--olo-rhi=" + request["backend"]]
    if os.name != "nt":
        args += ["--olo-gl-backend=egl", "--olo-perf-machine=selfhosted-amd-navi10-linux"]
    env = dict(os.environ, OLO_KESTREL_CELL=str(filename))
    observed = shared = False
    if os.name == "nt" and timing:
        if hardware()["busyProcesses"]:
            raise RuntimeError("another build, editor or game is running")
    with (directory / "process.log").open("w") as log, (directory / "host.tsv").open("w") as trace:
        with subprocess.Popen(args, cwd=EDITOR, env=env, stdout=log, stderr=subprocess.STDOUT) as proc:
            while proc.poll() is None:
                if reservation:
                    try:
                        reservation.check_during(proc)
                    except HostContention as error:
                        # A shared GPU is never repeated away, including a
                        # client that appeared since the last poll.
                        if shared or (os.name != "nt" and render_node_shared(proc)):
                            raise RuntimeError(f"non-exclusive Radeon capture in {directory}") from error
                        raise
                if os.name != "nt":
                    ids, foreign = render_node_clients(proc)
                    observed |= str(proc.pid) in ids
                    shared |= foreign
                    try:
                        busy = (GPU / "gpu_busy_percent").read_text().strip()
                    except OSError:
                        busy = "unavailable"
                    print(time.time(), busy, os.getloadavg(), " ".join(ids), sep="\t", file=trace)
                time.sleep(POLL_SECONDS)
    log = (directory / "process.log").read_text(errors="replace")
    if proc.returncode or "[ RUN      ]" not in log or "[  PASSED  ] 1 test" not in log:
        raise RuntimeError(f"capture failed in {directory}\n{log[-2000:]}")
    if os.name != "nt" and (not observed or shared):
        raise RuntimeError(f"non-exclusive Radeon capture in {directory}")
    if timing and os.name == "nt" and hardware()["busyProcesses"]:
        raise RuntimeError("host busy after capture")
    with Path(request["output"]).open() as stream:
        footer = json.loads(list(stream)[-1])
    image = EDITOR / "assets/tests/visual" / footer["image"]
    if image.stat().st_mtime_ns < filename.stat().st_mtime_ns:
        raise RuntimeError(f"stale evidence image for {directory}")
    shutil.copyfile(image, directory / image.name)
    # Last, so a repeated attempt never hides a failure of the evidence itself.
    if reservation:
        reservation.check()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--campaign", choices=CAMPAIGNS, default="baseline")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--frames", type=int)
    parser.add_argument("--pairs", type=int, default=2)
    parser.add_argument("--output", type=Path, default=ROOT / "test_results/kestrel")
    parser.add_argument("--pose", choices=(*STRATEGY, *BUSY, "zoom", "cuts", "tour"))
    parser.add_argument("--arm", choices=sorted(set(ARMS).union(PROBES)))
    parser.add_argument("--probe", choices=PROBES,
                        help="apply one #2081 probe to every visual or tour cell; run --probe Full for the other side")
    parser.add_argument("--path", choices=("Forward", "ForwardPlus", "Deferred"), help="keep one render path")
    parser.add_argument("--mode", choices=("native", "scale67", "spatial", "temporal", "msaa4"), help="keep one mode")
    parser.add_argument("--plan-only", action="store_true")
    args = parser.parse_args()
    if args.frames is None:
        # Speed 5 can leave the busy period long before 1,000 frames. Short
        # CPU profiles and visual sweeps have no p99 or deadline gate.
        args.frames = {"profile": 120, "probes": 60, "speeds": 60, "visual": 30, "ladder": 120, "calibrate": 120,
                       "arms": 120}.get(args.campaign, 1000)
    if args.frames < 1 or args.pairs < 2 or args.pairs % 2:
        parser.error("use positive frames and an even number of AB/BA pairs")
    if args.campaign in ("profile", "probes") and not 60 <= args.frames <= 512:
        parser.error("profiles require 60..512 frames")
    if args.campaign != "probes" and args.arm and args.arm not in (*ARMS, "Full"):
        parser.error("diagnostic arms require --campaign probes; use --probe for visual or tour frames")
    if args.probe and (args.campaign not in ("visual", "tour") or args.arm):
        parser.error("--probe applies to --campaign visual or tour, without --arm")
    schedule = list(schedule_cells(args.campaign, args.backend, args.pairs, args.frames, args.pose, args.arm,
                                   args.probe))
    schedule = [cell for cell in schedule if (not args.path or cell["path"] == args.path) and
                (not args.mode or cell["mode"] == args.mode)]
    if not schedule:
        parser.error("no matching cells")
    if any(cell["pose"] == "tour" and cell["frames"] < 5 for cell in schedule):
        parser.error("a tour requires at least five frames")
    if args.probe and any(cell["frames"] > 512 for cell in schedule):
        parser.error("a probe profiles every frame and allows at most 512")
    if args.plan_only:
        print(json.dumps(schedule, indent=2))
        return
    if os.name != "nt" and (args.backend != "opengl" or not NODE.exists() or
                            (GPU / "vendor").read_text().strip() != "0x1002" or not shutil.which("fuser")):
        parser.error("requires the exclusive olo-ci Radeon OpenGL host with fuser")
    controls = runpy.run_path(str(TOOLS / "controlled-benchmark.py"))
    sha256 = controls["sha256"]
    build = ROOT / ("build-cached/OloEngine/tests/Release" if os.name == "nt" else "build/OloEngine/tests")
    exe = build / ("OloEngine-Tests.exe" if os.name == "nt" else "OloEngine-Tests")
    root = args.output.resolve()
    root.mkdir(exist_ok=False, parents=True)
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    if subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"], cwd=ROOT):
        raise RuntimeError("commit tracked edits before a measured capture")
    paths = [ASSETS / "Scenes/KestrelStress.olo", EDITOR / "assets/benchmark/manifests/kestrel-stress.yaml"]
    for folder in ("Terrain/SliceValley", "Models/Conifers", "Models/Lifts/DoubleChair", "Models/Skier",
                   "Models/Buildings/Hut", "Models/Buildings/TicketOffice", "Benchmarks", "Materials"):
        paths += [p for p in (ASSETS / folder).rglob("*") if p.is_file()]
    assets = {p.relative_to(EDITOR).as_posix(): sha256(p) for p in sorted(paths)}
    (root / "assets.json").write_text(json.dumps(assets, indent=2))
    identity = dict(sha=head, build="Release", executable=sha256(exe), os=platform.platform(),
                    cpu=platform.processor() or platform.machine(), assetHash=sha256(root / "assets.json"),
                    shaderHash=controls["tree_hash"](EDITOR / "assets/shaders")["sha256"])
    if os.name != "nt":
        identity["cpu"] = subprocess.check_output(["lscpu"], text=True)
    else:
        identity["cpu"] = controls["host_state"]()["cpu"]
    for index, cell in enumerate(schedule):
        key = f"{index:04}-{cell['pose']}-{cell['arm']}-{cell['population']}-s{cell['speed']}"
        cell.update(id=key, output=str(root / key / "frames.jsonl"), identity=identity)
    timing = args.campaign != "visual"
    reservation = RadeonReservation(root) if timing and os.name != "nt" else None
    plan = {"campaign": args.campaign, "cells": schedule}
    if reservation:
        plan["lease"] = os.environ["KESTREL_LEASE"]
    (root / "plan.json").write_text(json.dumps(plan, indent=2))
    with (root / "capability.log").open("w") as log:
        subprocess.run([str(exe), "--olo-vulkan-capability-report"], cwd=EDITOR,
                       stdout=log, stderr=subprocess.STDOUT, check=True)
    if reservation:
        reservation.check()
    if args.campaign in ("speeds", "baseline"):
        server = ROOT / ("bin/Release/OloServer/OloServer.exe" if os.name == "nt" else "bin/Release/OloServer/OloServer")
        args_server = [str(server), "--project", "KestrelProject/Kestrel.oloproj",
                       "--run-fixture", "KestrelProject/Assets/Benchmarks/stress-guests.json",
                       "--config", "KestrelProject/Assets/Benchmarks/stress-speeds.json",
                       "--seeds", "42", "--report", str(root / "server.json")]
        with (root / "server.log").open("w") as log, subprocess.Popen(
                args_server, cwd=EDITOR, stdout=log, stderr=subprocess.STDOUT) as proc:
            while reservation and proc.poll() is None:
                reservation.check_during(proc)
                time.sleep(POLL_SECONDS)
            if proc.wait():
                raise subprocess.CalledProcessError(proc.returncode, args_server)
        if reservation:
            reservation.check()
    # Prime once per backend/path/mode. Priming never supplies a measured sample.
    warmed = set()
    for cell in schedule:
        variant = cell["path"], cell["mode"], cell["preset"]
        if variant not in warmed:
            warm = root / ("prime-" + "-".join(variant))
            warm.mkdir()
            capture_cell(exe, warm, dict(cell, frames=5, output=str(warm / "frames.jsonl")),
                         controls["host_state"], timing, reservation)
            warmed.add(variant)
        directory = root / cell["id"]
        directory.mkdir()
        capture_cell(exe, directory, cell, controls["host_state"], timing, reservation)
    if reservation:
        reservation.check()
        (root / "reserved.json").write_text(json.dumps({"sha": head, "lease": plan["lease"]}))


if __name__ == "__main__":
    main()
