"""Rebuild the vehicles' paints and trim sheet into Assets/Materials/Library/ (#2147 part 2).

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_vehicle_sheets.py [--check] [--stage DIR] [Paint] [TrimVehicle]

Like build_scans.py, for the sheets of kestrel_vehicle_sheets.py: publishes in one transaction, --check fails if a published
file differs from what the script makes, --stage writes into DIR and publishes nothing. The two scans used are already
pinned in scan_pins.json and listed in Assets/Materials/Library/NOTICE.txt.
"""

from __future__ import annotations

import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import kestrel_scans as scans  # noqa: E402
import kestrel_vehicle_sheets as sheets  # noqa: E402
from kestrel_process import stay_in_background  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

LIBRARY_DIR = HERE.parent.parent / "Assets" / "Materials" / "Library"


def main() -> int:
    stay_in_background()
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    wanted = [a for a in args if a in ("Paint", "TrimVehicle")] or ["Paint", "TrimVehicle"]
    with tempfile.TemporaryDirectory(prefix="kestrel-vehicles-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        for name in wanted:
            started = time.perf_counter()
            names += sheets.bake_paints(stage) if name == "Paint" else scans.bake(name, stage)
            print(f"{name}: {time.perf_counter() - started:.1f} s", flush=True)
        if staged:
            return 0
        if "--check" in args:
            stale = [n for n in names if not (LIBRARY_DIR / n).is_file() or not same_content(stage / n, LIBRARY_DIR / n)]
            for n in stale:
                print(f"stale: Assets/Materials/Library/{n}")
            return 1 if stale else 0
        changed = publish(stage, LIBRARY_DIR, names)
        print(f"vehicle sheets: {len(names)} files, {len(changed)} changed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
