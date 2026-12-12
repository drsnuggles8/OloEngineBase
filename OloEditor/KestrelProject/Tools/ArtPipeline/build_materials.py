"""Rebuild KESTREL's material library into Assets/Materials/Library/ (#1930).

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_materials.py [--check]

--check rebuilds into a scratch directory and fails if any published file differs, so a
reviewer can confirm the committed maps are this script's output.
"""

from __future__ import annotations

import filecmp
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from kestrel_materials import bake_set, map_sets  # noqa: E402
from kestrel_publish import publish  # noqa: E402

LIBRARY_DIR = HERE.parent.parent / "Assets" / "Materials" / "Library"


def main() -> int:
    check = "--check" in sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="kestrel-materials-") as scratch:
        stage = Path(scratch)
        names = []
        for name, size in sorted(map_sets().items()):
            names += bake_set(name, size, stage)
        if check:
            stale = [n for n in names if not (LIBRARY_DIR / n).is_file() or not filecmp.cmp(stage / n, LIBRARY_DIR / n, shallow=False)]
            for n in stale:
                print(f"stale: Assets/Materials/Library/{n}")
            return 1 if stale else 0
        changed = publish(stage, LIBRARY_DIR, names)
        print(f"material library: {len(names)} files, {len(changed)} changed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
