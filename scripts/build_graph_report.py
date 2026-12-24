#!/usr/bin/env python3
"""What the build graph costs: engine archive references, and rebuilds per header.

Reads an existing Ninja build tree and changes nothing in it, so it can point at another
worktree's `build-cached` while that one is idle. Method and the numbers it gave on
2026-12-22: docs/analysis/build-layers-and-rebuilds-1574.md.

  python scripts/build_graph_report.py archives --build-dir <tree>/build-cached
      The references between the engine archives, the largest cycle between their objects,
      and how much of the engine each test object needs (llvm-nm, llvm-ar on PATH).

  python scripts/build_graph_report.py headers --build-dir <tree>/build-cached --since 2026-11-08
      What the commits since that date rebuilt, per header, and which #include in a header
      would have saved most. `--without A.h:B.h` prices a cut: it drops the #include of B.h
      from A.h (paths from the repository root, or any unique suffix) and compares.
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

ARCHIVES = {"OloEngine": "core", "OloEngineRenderer": "renderer", "OloEngineContent": "content"}
SOURCE_ROOTS = ("OloEngine/src", "OloEngine/tests", "OloEditor/src", "OloCtl")
INCLUDE_ROOTS = ("OloEngine/src", "OloEngine/tests", "OloEngine/tests/Rendering", "OloEditor/src",
                 "OloEditor/src/Panels/ContentBrowser", ".")
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]', re.M)
NM_LINE = re.compile(r"\.obj: (?:[0-9a-fA-F]+)?\s+([A-Za-z?-]) (.*)$")


# --- Ninja's files -------------------------------------------------------------------------------

def read_ninja_log(path: Path) -> dict[str, float]:
    """Output path -> seconds its last run took."""
    seconds: dict[str, float] = {}
    with open(path, encoding="utf-8", errors="replace") as log:
        next(log, None)
        for line in log:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 5:
                seconds[fields[3].replace("\\", "/")] = (int(fields[1]) - int(fields[0])) / 1000.0
    return seconds


def read_ninja_deps(path: Path) -> dict[str, list[str]]:
    """Object path -> the files its last compile read (.ninja_deps versions 3 and 4)."""
    data = path.read_bytes()
    offset = data.index(b"\n") + 1
    version, = struct.unpack_from("<i", data, offset)
    if version not in (3, 4):
        raise SystemExit(f"{path}: .ninja_deps version {version} is not supported")
    offset += 4
    head = 12 if version == 4 else 8
    paths: list[str] = []
    deps: dict[int, tuple[int, ...]] = {}
    while offset + 4 <= len(data):
        size, = struct.unpack_from("<I", data, offset)
        offset += 4
        is_deps, size = size >> 31, size & 0x7FFFFFFF
        if offset + size > len(data):
            break  # a build is writing the last record
        if is_deps:
            out, = struct.unpack_from("<i", data, offset)
            deps[out] = struct.unpack_from(f"<{(size - head) // 4}i", data, offset + head)
        else:
            name = data[offset:offset + size - 4].rstrip(b"\0").decode("utf-8", "replace")
            paths.append(name.replace("\\", "/"))
        offset += size
    return {paths[out]: [paths[i] for i in ids] for out, ids in deps.items()}


def read_ninja_edges(build: Path, config: str) -> dict[str, list[str]]:
    """Output path -> its explicit inputs, as the tree is configured now. The files on disk and
    .ninja_deps also keep the objects of sources that were removed or moved to another target."""
    edges: dict[str, list[str]] = {}
    with open(build / "CMakeFiles" / f"impl-{config}.ninja", encoding="utf-8") as graph:
        for line in graph:
            if not line.startswith("build "):
                continue
            # A path escapes ':', ' ' and '$' with a '$'; the rule name comes first after the ':'.
            left, right = [[re.sub(r"\$(.)", r"\1", token).replace("\\", "/")
                            for token in re.findall(r"(?:\$.|[^\s$])+", side)]
                           for side in re.split(r"(?<!\$):", line[len("build "):], maxsplit=1)]
            inputs = right[1:]
            inputs = inputs[:next((i for i, name in enumerate(inputs) if name in ("|", "||", "|@")), len(inputs))]
            for output in left:
                edges[output] = inputs
    return edges


# --- Graphs --------------------------------------------------------------------------------------

def reachable(roots, edges) -> set:
    seen, stack = set(roots), list(roots)
    while stack:
        for node in edges.get(stack.pop(), ()):
            if node not in seen:
                seen.add(node)
                stack.append(node)
    return seen


def cycles(nodes, edges) -> list[list]:
    """Strongly connected components, largest first (Tarjan, iterative)."""
    index: dict = {}
    low: dict = {}
    stack: list = []
    on_stack: set = set()
    found: list[list] = []
    for root in nodes:
        if root in index:
            continue
        index[root] = low[root] = len(index)
        stack.append(root)
        on_stack.add(root)
        work = [(root, iter(edges.get(root, ())))]
        while work:
            node, children = work[-1]
            for child in children:
                if child not in index:
                    index[child] = low[child] = len(index)
                    stack.append(child)
                    on_stack.add(child)
                    work.append((child, iter(edges.get(child, ()))))
                    break
                if child in on_stack:
                    low[node] = min(low[node], index[child])
            else:
                work.pop()
                if work:
                    low[work[-1][0]] = min(low[work[-1][0]], low[node])
                if low[node] == index[node]:
                    component = []
                    while True:
                        member = stack.pop()
                        on_stack.discard(member)
                        component.append(member)
                        if member == node:
                            break
                    found.append(component)
    return sorted(found, key=len, reverse=True)


# --- archives ------------------------------------------------------------------------------------

def tool(*arguments: str) -> str:
    return subprocess.run(arguments, capture_output=True, text=True, errors="replace", check=True).stdout


def object_name(member: str, config: str) -> str:
    return member.replace("\\", "/").split(f".dir/{config}/", 1)[-1].removesuffix(".obj")


def report_archives(arguments) -> None:
    config, build = arguments.config, arguments.build_dir
    defined = collections.defaultdict(set)   # symbol -> objects that define it
    needed: dict[str, set[str]] = {}         # object -> undefined symbols
    part: dict[str, str] = {}
    size: dict[str, int] = {}
    for archive, short in ARCHIVES.items():
        library = build / "lib" / config / archive / f"{archive}.lib"
        for line in tool("llvm-ar", "tv", str(library)).splitlines():
            match = re.match(r"\S+\s+\S+\s+(\d+)\s.*?\s(\S+\.obj)$", line)
            if match:
                size[object_name(match.group(2), config)] = int(match.group(1))
        for line in tool("llvm-nm", "-g", "-A", "--no-demangle", str(library)).splitlines():
            match = NM_LINE.search(line)
            if not match:
                continue
            name = object_name(line[:match.start() + 4].split(".lib:", 1)[-1], config)
            part[name] = short
            symbols = needed.setdefault(name, set())
            if match.group(1) in "Uwv":
                symbols.add(match.group(2))
            else:
                defined[match.group(2)].add(name)

    # An inline function or template is defined by every object that uses it, so only a symbol
    # that the source archive does not define itself is a reference to another archive.
    symbols_between = collections.defaultdict(set)
    objects_between = collections.defaultdict(set)
    edges: dict[str, set[str]] = collections.defaultdict(set)
    for name, symbols in needed.items():
        for symbol in symbols:
            owners = defined.get(symbol, ())
            parts = {part[owner] for owner in owners}
            if parts and part[name] not in parts:
                for target in parts:
                    symbols_between[part[name], target].add(symbol)
                    objects_between[part[name], target].add(name)
            if len(owners) == 1 and name not in owners:
                edges[name].update(owners)
    print("| from | to | symbols | objects |\n|---|---|---:|---:|")
    for source, target in sorted(symbols_between):
        key = source, target
        print(f"| {source} | {target} | {len(symbols_between[key])} | {len(objects_between[key])} |")

    def mib(names) -> float:
        return sum(size.get(name, 0) for name in names) / 2**20

    cycle = cycles(part, edges)[0]
    print(f"\n{len(part)} objects, {mib(part):.0f} MiB. Largest cycle: {len(cycle)} objects, {mib(cycle):.0f} MiB.")

    links = [inputs for output, inputs in read_ninja_edges(build, config).items()
             if output.endswith("/OloEngine-Tests.exe")]
    if len(links) != 1:
        raise SystemExit(f"{build} has {len(links)} link steps for OloEngine-Tests.exe in {config}")
    files = sorted(str(build / name) for name in links[0] if name.endswith(".obj"))
    missing = [name for name in files if not os.path.exists(name)]
    if missing:
        raise SystemExit(f"{len(missing)} objects of OloEngine-Tests are not built, for example {missing[0]}")
    counts = []
    for start in range(0, len(files), 60):
        roots: dict[str, set[str]] = {name: set() for name in files[start:start + 60]}
        for line in tool("llvm-nm", "-u", "-A", "--no-demangle", *roots).splitlines():
            match = NM_LINE.search(line)
            if match and len(defined.get(match.group(2), ())) == 1:
                roots[line[:match.start() + 4]].update(defined[match.group(2)])
        counts += [len(reachable(root, edges)) for root in roots.values()]
    if counts:
        light = sum(count < 60 for count in counts)
        print(f"{len(counts)} test objects: {light} need fewer than 60 engine objects, "
              f"{sum(count >= 700 for count in counts)} need 700 or more.")


# --- headers -------------------------------------------------------------------------------------

def read_includes(root: Path) -> dict[str, list[str]]:
    """Source file -> the repository files it includes. Ignores #if, so it can only add edges."""
    names = [path.relative_to(root).as_posix() for base in SOURCE_ROOTS for path in (root / base).rglob("*")
             if path.suffix in (".h", ".hpp", ".cpp", ".inl")]
    known = {name.lower(): name for name in names}
    includes = {}
    for name in names:
        text = re.sub(r"/\*.*?\*/", "", (root / name).read_text(encoding="utf-8", errors="replace"), flags=re.S)
        found = []
        for include in INCLUDE.findall(text):
            for base in (os.path.dirname(name), *INCLUDE_ROOTS):
                target = known.get(os.path.normpath(os.path.join(base, include)).replace("\\", "/").lower())
                if target:
                    if target != name and target not in found:
                        found.append(target)
                    break
        includes[name] = found
    return includes


def header_bits(includes, header_index) -> dict[str, int]:
    """File -> bit set of the headers in header_index it reaches, itself included."""
    bits = {name: 1 << header_index[name] if name in header_index else 0 for name in includes}
    order, seen = [], set()
    for root in includes:
        if root in seen:
            continue
        seen.add(root)
        work = [(root, iter(includes[root]))]
        while work:
            node, children = work[-1]
            for child in children:
                if child not in seen:
                    seen.add(child)
                    work.append((child, iter(includes[child])))
                    break
            else:
                order.append(node)
                work.pop()
    changed = True
    while changed:  # more than one pass only where headers include each other
        changed = False
        for name in order:
            value = bits[name]
            for child in includes[name]:
                value |= bits[child]
            changed |= value != bits[name]
            bits[name] = value
    return bits


class Rebuilds:
    """What a list of commits compiled again, given an include graph. `weights` has the compile
    seconds of each object of a source: a source of two targets is two objects."""

    def __init__(self, weights: dict[str, list[float]], commits: list[set[str]], headers: set[str]):
        self.weights = weights
        commits = [commit for commit in commits if commit & headers or commit & weights.keys()]
        touched = sorted({name for commit in commits for name in commit if name in headers})
        self.header_index = {name: i for i, name in enumerate(touched)}
        self.commits = [(sum(1 << self.header_index[name] for name in commit if name in self.header_index), commit)
                        for commit in commits]
        self.uses = collections.Counter(name for commit in commits for name in commit if name in headers)

    def bits(self, includes) -> dict[str, int]:
        return header_bits(includes, self.header_index)

    def count(self, bits) -> tuple[int, float]:
        """(objects compiled, their seconds), summed over the commits."""
        return self.lost(bits, dict.fromkeys(bits, 0), sources=True)

    def lost(self, before, after, sources=False) -> tuple[int, float]:
        """What the commits no longer compile when `before` becomes `after`. With `sources`, also
        what a commit compiles because it changed the .cpp itself."""
        groups: dict[tuple[int, int], list] = collections.defaultdict(lambda: [0, 0.0])
        for name, seconds in self.weights.items():
            pair = before.get(name, 0), after.get(name, 0)
            if pair[0] != pair[1]:
                groups[pair][0] += len(seconds)
                groups[pair][1] += sum(seconds)
        objects, total = 0, 0.0
        for mask, commit in self.commits:
            for (old, new), (number, seconds) in groups.items():
                if old & mask and not new & mask:
                    objects += number
                    total += seconds
            for name in commit & self.weights.keys():
                through_header = before.get(name, 0) & mask
                if sources and not through_header:
                    objects += len(self.weights[name])
                    total += sum(self.weights[name])
                elif not sources and through_header and not after.get(name, 0) & mask:
                    objects -= len(self.weights[name])  # still compiled: the commit changed the file itself
                    total -= sum(self.weights[name])
        return objects, total


def without(includes, cuts):
    result = dict(includes)
    for source, target in cuts:
        result[source] = [name for name in result[source] if name != target]
    return result


def resolve(name: str, names) -> str:
    matches = [candidate for candidate in names if candidate == name or candidate.endswith("/" + name)]
    if len(matches) != 1:
        raise SystemExit(f"'{name}' matches {len(matches)} files: {', '.join(matches[:4])}")
    return matches[0]


def git_commits(root: Path, since: str, revision: str) -> list[set[str]]:
    log = subprocess.run(["git", "-C", str(root), "log", "--no-merges", f"--since={since}", "--name-only",
                          "--format=%x00", revision], capture_output=True, text=True, encoding="utf-8", check=True)
    return [{line for line in block.splitlines() if line} for block in log.stdout.split("\0")]


def source_root(build: Path) -> str:
    """The checkout a build tree was configured from."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    return re.search(r"^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$", cache, re.M).group(1)


def object_seconds(edges, built, seconds, root: str, names: dict[str, str]) -> dict[str, list[float]]:
    """Source file -> the compile seconds of each object built from it. `names` maps a lower-case
    path in the repository to its real spelling."""
    weights = collections.defaultdict(list)
    prefix = root.lower().rstrip("/") + "/"
    for output, inputs in edges.items():
        # The edge names the source. The object's own path spells a parent directory as '__'.
        if output in built and output.endswith(".obj") and inputs and inputs[0].lower().startswith(prefix):
            name = names.get(inputs[0].lower()[len(prefix):])
            if name:
                weights[name].append(seconds.get(output, 0.0))
    return weights


def report_headers(arguments) -> None:
    root = arguments.source_dir.resolve()
    includes = read_includes(root)
    lower = {name.lower(): name for name in includes}
    seconds = read_ninja_log(arguments.build_dir / ".ninja_log")
    weights = object_seconds(read_ninja_edges(arguments.build_dir, arguments.config),
                             read_ninja_deps(arguments.build_dir / ".ninja_deps").keys(), seconds,
                             source_root(arguments.build_dir), lower)
    if not weights:
        raise SystemExit(f"{arguments.build_dir} has no {arguments.config} objects of this repository")

    headers = {name for name in includes if not name.endswith(".cpp")}
    rebuilds = Rebuilds(weights, git_commits(root, arguments.since, arguments.revision), headers)
    bits = rebuilds.bits(includes)
    objects, total = rebuilds.count(bits)
    print(f"{len(rebuilds.commits)} commits since {arguments.since} compiled {objects} objects, "
          f"{total / 3600:.0f} h of compile time ({sum(map(len, weights.values()))} objects in the tree).")

    if arguments.without:
        cuts = []
        for cut in arguments.without:
            source, _, target = cut.partition(":")
            pair = resolve(source, headers), resolve(target, headers)
            if pair[1] not in includes[pair[0]]:
                raise SystemExit(f"{pair[0]} does not include {pair[1]}")
            cuts.append(pair)
        saved, saved_total = rebuilds.lost(bits, rebuilds.bits(without(includes, cuts)))
        print(f"Without {', '.join(arguments.without)}: {saved} objects fewer ({100 * saved / objects:.1f} %), "
              f"{saved_total / 3600:.0f} h less ({100 * saved_total / max(total, 1e-9):.1f} %).")
        return

    rows = []
    for header, uses in rebuilds.uses.items():
        bit = 1 << rebuilds.header_index[header]
        users = sum(len(objects) for name, objects in weights.items() if bits.get(name, 0) & bit)
        rows.append((uses * users, uses, users, header))
    print("\n| objects rebuilt | commits | objects that include it | header |\n|---:|---:|---:|---|")
    for rebuilt, uses, users, header in sorted(rows, reverse=True)[:arguments.limit]:
        print(f"| {rebuilt} | {uses} | {users} | `{header.removeprefix('OloEngine/src/OloEngine/')}` |")

    # Only an #include through which a changed header is reached can save anything.
    candidates = [(source, target) for source in headers for target in includes[source] if bits[target]]
    saved = []
    for cut in candidates:
        number, _ = rebuilds.lost(bits, rebuilds.bits(without(includes, [cut])))
        if number > 0:
            saved.append((number, *cut))
    print("\n| objects saved | #include in | of |\n|---:|---|---|")
    for number, source, target in sorted(saved, reverse=True)[:arguments.limit]:
        print(f"| {number} | `{source.removeprefix('OloEngine/src/OloEngine/')}` "
              f"| `{target.removeprefix('OloEngine/src/OloEngine/')}` |")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for name, function in (("archives", report_archives), ("headers", report_headers)):
        command = commands.add_parser(name)
        command.add_argument("--build-dir", type=Path, required=True)
        command.add_argument("--config", default="Debug")
        command.set_defaults(function=function)
    command.add_argument("--since", required=True, help="first commit date to count, for example 2026-11-08")
    command.add_argument("--revision", default="origin/master")
    command.add_argument("--source-dir", type=Path, default=Path(__file__).resolve().parents[1],
                         help="the checkout whose #include lines are read (default: this one)")
    command.add_argument("--without", action="append", metavar="A.h:B.h")
    command.add_argument("--limit", type=int, default=25)
    arguments = parser.parse_args()
    arguments.function(arguments)
    return 0


if __name__ == "__main__":
    sys.exit(main())
