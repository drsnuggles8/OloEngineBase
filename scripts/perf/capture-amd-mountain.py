"""Paired, hardware-only captures. Run in OloEditor on the Radeon runner."""
import argparse
import csv
import errno
import hashlib
from pathlib import Path
import statistics
import subprocess
import time

OUT = Path("../test_results/mountain").resolve()
ROOT = Path("KestrelProject/Benchmarks")
NODE = Path("/dev/dri/renderD128")
GPU = Path("/sys/class/drm/renderD128/device")


def utilisation():
    # The driver's counter can return EBUSY on a power-state transition.
    # Keep tracing the clients, which are the independent isolation check.
    try:
        return (GPU / "gpu_busy_percent").read_text().strip()
    except OSError as error:
        if error.errno != errno.EBUSY:
            raise
        return "unavailable"


def capture(arm, trial, manifest):
    directory = OUT / f"{arm}-{trial}"
    directory.mkdir()
    with (directory / "process.log").open("w") as log, (directory / "host.tsv").open("w") as trace:
        with subprocess.Popen([
            "../build/OloEngine/tests/OloEngine-Tests", "--olo-gl-backend=egl", "--olo-require-gpu",
            "--olo-perf-machine=selfhosted-amd-navi10-linux",
            f"--olo-capture-manifest={manifest.resolve()}", f"--olo-capture-out={directory}"
        ], stdout=log, stderr=subprocess.STDOUT) as proc:
            observed = shared = False
            peak_kib = 0
            print("timestamp", "pid", "busy", "peak_KiB", "clients", sep="\t", file=trace)
            while proc.poll() is None:
                clients = subprocess.run(["fuser", str(NODE)], capture_output=True, text=True)
                pids = set(clients.stdout.split())
                observed |= str(proc.pid) in pids
                shared |= bool(pids - {str(proc.pid)}) or clients.returncode not in (0, 1)
                try:
                    for line in Path(f"/proc/{proc.pid}/status").read_text().splitlines():
                        if line.startswith("VmHWM:"):
                            peak_kib = max(peak_kib, int(line.split()[1]))
                except (FileNotFoundError, ProcessLookupError):
                    break
                busy = utilisation()
                print(time.time(), proc.pid, busy, peak_kib, " ".join(pids), sep="\t", file=trace)
                time.sleep(0.25)
    if proc.returncode or not observed or shared or not peak_kib:
        print((directory / "process.log").read_text(errors="replace")[-5000:])
        raise RuntimeError(f"Failed or non-exclusive capture in {directory}")
    with (directory / "measurement.csv").open() as stream:
        samples = list(csv.DictReader(stream))
    data = {}
    for pose in sorted({s["camera"] for s in samples}):
        rows = [s for s in samples if s["camera"] == pose]
        frames = [float(s["gpuMs"]) for s in rows if s["gpuStatus"] == "valid"]
        if len(frames) < 100:
            raise RuntimeError(f"Only {len(frames)} valid GPU frames for {pose}")
        data[pose] = (statistics.median(frames), max(int(s["gpuResidentBytes"]) for s in rows))
        print(arm, trial, pose, len(frames), "valid GPU frames, median ms, peak tracked bytes", data[pose])
    if len(data) != 5:
        raise RuntimeError("Expected five camera poses")
    print("Peak RSS KiB", peak_kib)
    return data


def main():
    if (GPU / "vendor").read_text().strip() != "0x1002":
        raise RuntimeError("Requires the AMD render node")
    OUT.mkdir(parents=True, exist_ok=True)
    parser = argparse.ArgumentParser()
    parser.add_argument("--forest", action="store_true")
    args = parser.parse_args()
    full = ROOT / "mountain.yaml"
    scene = (ROOT / "Mountain.olo").read_text()
    prefix, marker, terrain = scene.partition("  - Entity: 173300000000003")
    if not marker or "TerrainComponent:" not in terrain or "TerrainComponent:" in prefix:
        raise RuntimeError("Control must remove only the terrain group")
    control = OUT / "control.yaml"
    empty = OUT / "control.olo"
    empty.write_text(prefix)
    manifest = full.read_text()
    if hashlib.sha256(Path("KestrelProject/Assets/Terrain/SliceValley/SliceValley_Height.png").read_bytes()).hexdigest() not in manifest:
        raise RuntimeError("The terrain does not match the manifest")
    control.write_text(manifest.replace("../../KestrelProject/Benchmarks/Mountain.olo", str(empty)))
    if str(empty) not in control.read_text():
        raise RuntimeError("Control scene was not selected")
    subject = "terrain"
    if args.forest:
        subject = "forest"
        trees = ROOT / "Forest.olo"
        if not trees.read_text().startswith(scene.rstrip() + "\n    FoliageComponent:\n"):
            raise RuntimeError("The forest must add only foliage to Mountain.olo")
        control = full
        full = OUT / "forest.yaml"
        full.write_text(manifest.replace("Benchmarks/Mountain.olo", "Benchmarks/Forest.olo"))
    for trial in range(3):
        pair = [("control", control), (subject, full)]
        results = {arm: capture(arm, trial, path) for arm, path in (pair[::-1] if trial == 1 else pair)}
        for pose, (gpu, memory) in results[subject].items():
            base, base_memory = results["control"][pose]
            print(f"Pair {trial} {pose}: {gpu-base:.3f} ms incremental, {(memory-base_memory)/2**20:.1f} MiB incremental")


if __name__ == "__main__":
    main()
