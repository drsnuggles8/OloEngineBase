"""Rebuild KESTREL's scan-based material sets into Assets/Materials/Library/ (#2147).

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_scans.py [--check] [--stage DIR] [--pin] [<Set> ...]

Needs numpy, scipy and Pillow. The CC0 scans are downloaded once into ~/.cache/kestrel-scans (or
KESTREL_SCAN_CACHE) and must match the hashes in scan_pins.json. --pin records the hash of a scan
that is not pinned yet: use it only after checking the scan's licence, and list the scan in
Assets/Materials/Library/NOTICE.txt. --stage writes into DIR and publishes nothing; --check fails if
a published file differs from this script's output.
"""

from __future__ import annotations

import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import kestrel_scans as scans  # noqa: E402
from kestrel_process import stay_in_background  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

LIBRARY_DIR = HERE.parent.parent / "Assets" / "Materials" / "Library"


def main() -> int:
    stay_in_background()
    args = sys.argv[1:]
    check = "--check" in args
    if "--pin" in args:
        read = scans.scan
        scans.scan = lambda asset: read(asset, pin=True)
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    wanted = [a for a in args if not a.startswith("--") and (staged is None or Path(a).resolve() != staged)] or list(scans.SETS)
    with tempfile.TemporaryDirectory(prefix="kestrel-scans-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        for name in wanted:
            started = time.perf_counter()
            names += scans.bake(name, stage)
            print(f"{name}: {time.perf_counter() - started:.1f} s", flush=True)
        if staged:
            return 0
        if check:
            stale = [n for n in names if not (LIBRARY_DIR / n).is_file() or not same_content(stage / n, LIBRARY_DIR / n)]
            for n in stale:
                print(f"stale: Assets/Materials/Library/{n}")
            return 1 if stale else 0
        changed = publish(stage, LIBRARY_DIR, names)
        print(f"scan sets: {len(names)} files, {len(changed)} changed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
