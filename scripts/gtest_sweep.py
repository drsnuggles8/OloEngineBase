#!/usr/bin/env python3
"""Run a googletest program over all its suites, split into processes, a few at a time.

    python scripts/gtest_sweep.py <program> --cwd OloEditor --out build-cached/sweep/gl \\
        --single "Vulkan|GpuPathTracerDevice" --weights build-cached/sweep/last/results.json
    python scripts/gtest_sweep.py <program> --cwd OloEditor --out build-cached/sweep/vk --per-suite \\
        --filter-file OloEngine/tests/vulkan_scene_filter.txt -- --olo-rhi=vulkan --olo-require-vulkan

A crash costs one case, not the run: the crashed case runs again alone, up to twice, and the rest of
its process goes back into the queue. A process that ends badly outside a case (a suite's or the
program's teardown) has no case to repeat: it fails the sweep, and its log is named at the end.
results.json holds every case with its time; give it as --weights to balance the next run, or as
--failed to repeat only what failed (--repeat 3). --olo-require-vulkan counts for the whole sweep: a
suite that needs no device may run in a process of its own, as long as another process used Vulkan.

--single runs one case per process. Suites that create a Vulkan device per case need it: the NVIDIA
driver crashes in a process that creates many (#2122). Claim the GPU first (docs/process/task-loop.md,
2c) and use at most three workers. Tests with a wall-clock limit fail beside a compile: repeat a
failure alone on a quiet PC before you believe it.
"""

from __future__ import annotations

import argparse
import collections
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

RESULT = re.compile(r"\[( {7}OK |  FAILED  |  SKIPPED )\] (\S+?)(?:,.*)? \((\d+) ms\)")
SUITE = re.compile(r"^[A-Za-z_][\w/]*\.(\s+#.*)?$")
BAD = ("FAILED", "CRASH", "TIMEOUT")
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
UNKNOWN_SECONDS = 0.3
# --olo-require-vulkan and exit 3: no case of this process used Vulkan (OloEngineTest.cpp).
WITHOUT_VULKAN = "no device-gated Vulkan test executed"


def parse_listing(text: str) -> dict[str, list[str]]:
    """Suite -> its enabled cases, from --gtest_list_tests."""
    suites: dict[str, list[str]] = {}
    suite = None
    for line in text.splitlines():
        if SUITE.match(line):
            suite = line.split("#")[0].strip()
            suites[suite] = []
        elif line.startswith("  ") and suite:
            case = suite + line.split("#")[0].strip()
            if "DISABLED_" not in case:
                suites[suite].append(case)
    return {suite: cases for suite, cases in suites.items() if cases}


def plan(suites, seconds, *, chunk=60.0, split=240.0, most=250, per_suite=False, single=None, first=None, last=None):
    """The cases of each process, in the order they start: `first`, the rest, `last`; slow ones early."""

    def rank(suite: str) -> int:
        return 0 if first and re.search(first, suite) else 2 if last and re.search(last, suite) else 1

    def cost(cases) -> float:
        return sum(seconds.get(case, UNKNOWN_SECONDS) for case in cases)

    chunks, alone, current, current_rank = [], [], [], None

    def flush() -> None:
        nonlocal current
        if current:
            chunks.append((current_rank, current))
        current = []

    for suite, cases in sorted(suites.items(), key=lambda item: (rank(item[0]), -cost(item[1]))):
        if single and re.search(single, suite):
            alone += [(rank(suite), [case]) for case in cases]
        elif per_suite:
            chunks.append((rank(suite), cases))
        elif cost(cases) > split:
            part: list[str] = []
            for case in cases:
                if part and cost(part) + cost([case]) > split:
                    chunks.append((rank(suite), part))
                    part = []
                part.append(case)
            chunks.append((rank(suite), part))
        else:
            if rank(suite) != current_rank or cost(current) + cost(cases) > chunk or len(current) + len(cases) > most:
                flush()
            current_rank = rank(suite)
            current = current + cases
    flush()
    return [cases for _, cases in sorted(chunks + alone, key=lambda item: item[0])]


class Sweep:
    def __init__(self, options, extra: list[str]):
        self.options, self.extra = options, extra
        self.program = str(Path(options.program).resolve())
        self.out = Path(options.out).resolve()
        self.out.mkdir(parents=True, exist_ok=True)
        self.lock = threading.Lock()
        self.queue: collections.deque[tuple[int, list[str]]] = collections.deque()
        self.cases: dict[str, dict] = {}
        self.events: list[str] = []
        self.tries: collections.Counter[str] = collections.Counter()
        self.bad_exits = self.without_vulkan = self.completed = 0
        self.total = self.next_tag = self.runs = 0
        self.began = time.monotonic()

    def flags(self, name: str, pattern: str) -> str:
        """A filter file: the command line is too short for a long list."""
        file = self.out / f"{name}.flags"
        file.write_text(f"--gtest_filter={pattern}\n", encoding="utf-8", newline="\n")
        return f"--gtest_flagfile={file}"

    def add(self, cases: list[str]) -> None:
        self.queue.append((self.next_tag, cases))
        self.next_tag += 1

    def list_suites(self) -> dict[str, list[str]]:
        pattern = Path(self.options.filter_file).read_text().strip() if self.options.filter_file else self.options.filter
        command = [self.program, "--gtest_list_tests", self.flags("list", pattern)]
        listing = subprocess.run(
            command, cwd=self.options.cwd, capture_output=True, text=True, errors="replace", creationflags=NO_WINDOW
        )
        if listing.returncode:
            sys.exit(f"{self.program} could not list its tests ({listing.returncode}): {listing.stderr[-600:]}")
        return parse_listing(listing.stdout)

    def fill(self) -> None:
        if self.options.failed:
            before = json.loads(Path(self.options.failed).read_text(encoding="utf-8"))["cases"]
            # A repeated case is stored once per try, as Suite.Case#p0001.
            bad = dict.fromkeys(case.split("#")[0] for case, result in before.items() if result["status"] in BAD)
            chunks = [[case] for case in bad for _ in range(self.options.repeat)]
        else:
            seconds = {}
            if self.options.weights:
                known = json.loads(Path(self.options.weights).read_text(encoding="utf-8"))["cases"]
                seconds = {case: result["ms"] / 1000 for case, result in known.items()}
            o = self.options
            chunks = plan(
                self.list_suites(), seconds, chunk=o.chunk, per_suite=o.per_suite, single=o.single, first=o.first, last=o.last
            )
        for cases in chunks:
            self.add(cases)
        self.total = sum(map(len, chunks))
        if not self.total and not self.options.failed:
            sys.exit("the filter matches no enabled test")

    def execute(self, tag: str, cases: list[str], temp: str) -> tuple[int, bool, float, str]:
        # A short temporary folder: some tests build paths that pass Windows' 260 characters.
        env = {**os.environ, "TEMP": temp, "TMP": temp, "OLO_LOG_FILE": str(self.out / f"{tag}.engine.log")}
        log = self.out / f"{tag}.log"
        began, late = time.monotonic(), False
        with log.open("wb") as output:
            # Normal priority: a below-normal process gets no CPU at all beside a build.
            process = subprocess.Popen(
                [self.program, self.flags(tag, ":".join(cases)), *self.extra],
                cwd=self.options.cwd, env=env, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                creationflags=NO_WINDOW,
            )  # fmt: skip
            try:
                process.wait(self.options.timeout)
            except subprocess.TimeoutExpired:
                late = True
                process.kill()
                process.wait()
        return process.returncode, late, time.monotonic() - began, log.read_text(encoding="utf-8", errors="replace")

    def record(self, tag: str, cases: list[str], outcome: tuple[int, bool, float, str]) -> None:
        code, late, seconds, text = outcome
        results = {
            m.group(2): {"status": m.group(1).strip(), "ms": int(m.group(3)), "log": tag} for m in RESULT.finditer(text)
        }
        left = [case for case in cases if case not in results]
        self.completed += not left
        kind = "TIMEOUT" if late else "CRASH"
        if left:
            started = re.findall(r"\[ RUN      \] (\S+)", text)
            running = started[-1] if started and started[-1] in left else None
            self.events.append(f"{kind} {tag} exit {code & 0xFFFFFFFF:#x} in {running}; {len(left)} cases without a result")
            if running:
                left.remove(running)
                self.tries[running] += 1
                if self.tries[running] <= 2 and self.options.repeat == 1:
                    self.add([running])
                else:
                    results[running] = {"status": kind, "ms": int(seconds * 1000), "log": tag}
            elif len(left) < len(cases):
                self.bad_exits += 1  # between two cases: every finished one says OK
            if left and (running or len(left) < len(cases)):
                self.add(left)
            else:
                # Nothing ran at all: trying the same again would never end.
                results |= {case: {"status": kind, "ms": 0, "log": tag} for case in left}
        elif code == 3 and WITHOUT_VULKAN in text and all(result["status"] not in BAD for result in results.values()):
            # A suite that needs no device, or skipped, in a process of its own. The sweep keeps the promise, not each process.
            self.without_vulkan += 1
            skipped = sum(result["status"] == "SKIPPED" for result in results.values())
            suites = ", ".join(sorted({case.split(".")[0] for case in cases}))
            self.events.append(f"{tag} used no Vulkan: {suites}" + (f" ({skipped} of {len(cases)} skipped)" if skipped else ""))
        elif code and all(result["status"] not in BAD for result in results.values()):
            self.bad_exits += 1
            self.events.append(f"{tag} exit {code & 0xFFFFFFFF:#x} although no case failed")
        for case, result in results.items():
            self.cases[f"{case}#{tag}" if self.options.repeat > 1 else case] = result
            if result["status"] in BAD:
                print(f"  {result['status']} {case} ({tag})", flush=True)
        self.runs += 1
        if self.runs % 10 == 0:
            print(f"{time.strftime('%H:%M:%S')} {len(self.cases)}/{self.total} {dict(self.counts())}", flush=True)
        self.save()

    def counts(self) -> collections.Counter:
        return collections.Counter(result["status"] for result in self.cases.values())

    def save(self) -> None:
        minutes = round((time.monotonic() - self.began) / 60, 1)
        state = {"program": self.program, "arguments": self.extra, "total": self.total, "minutes": minutes}
        state |= {"counts": self.counts(), "events": self.events, "cases": self.cases}
        (self.out / "results.json").write_text(json.dumps(state, indent=0), encoding="utf-8")

    def work(self) -> None:
        with tempfile.TemporaryDirectory(prefix="gs", ignore_cleanup_errors=True) as temp:
            while True:
                with self.lock:
                    if not self.queue:
                        return
                    number, cases = self.queue.popleft()
                tag = f"p{number:04d}"
                outcome = self.execute(tag, cases, temp)
                with self.lock:
                    self.record(tag, cases, outcome)

    def run(self) -> int:
        self.fill()
        print(f"{self.total} cases in {len(self.queue)} processes, {self.options.workers} at a time", flush=True)
        workers = [threading.Thread(target=self.work) for _ in range(self.options.workers)]
        for worker in workers:
            worker.start()
        for worker in workers:
            worker.join()
        # A worker that found the queue empty may have left before another put cases back.
        self.work()
        self.save()
        counts, missing = self.counts(), self.total - len(self.cases)
        print(f"DONE {len(self.cases)}/{self.total}: {dict(counts)}, {missing} without a result")
        for event in self.events:
            print(f"  {event}")
        # A crashed process proves nothing either way: only finished ones are compared.
        # With nothing to repeat no process ran at all, and that is no proof either.
        asked = self.without_vulkan > 0 or "--olo-require-vulkan" in self.extra
        nothing_on_vulkan = asked and self.without_vulkan == self.completed
        if nothing_on_vulkan:
            print("  no process of this sweep used Vulkan, and --olo-require-vulkan asks for it")
        return 1 if missing or self.bad_exits or nothing_on_vulkan or any(counts[status] for status in BAD) else 0


def main(arguments: list[str]) -> int:
    extra: list[str] = []
    if "--" in arguments:
        at = arguments.index("--")
        arguments, extra = arguments[:at], arguments[at + 1 :]
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("program")
    parser.add_argument("--cwd", default=".")
    parser.add_argument("--out", required=True)
    parser.add_argument("--workers", type=int, default=3)
    parser.add_argument("--filter", default="*")
    parser.add_argument("--filter-file")
    parser.add_argument("--per-suite", action="store_true", help="one process per suite")
    parser.add_argument("--single", help="regular expression: suites that run one case per process")
    parser.add_argument("--first", help="regular expression: suites that run first")
    parser.add_argument("--last", help="regular expression: suites that run last")
    parser.add_argument("--chunk", type=float, default=60, help="seconds of tests per process")
    parser.add_argument("--timeout", type=int, default=3600, help="seconds one process may take")
    parser.add_argument("--weights", help="results.json of an earlier run, for the times")
    parser.add_argument("--failed", help="results.json of an earlier run: only its failures, one per process")
    parser.add_argument("--repeat", type=int, default=1)
    return Sweep(parser.parse_args(arguments), extra).run()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
