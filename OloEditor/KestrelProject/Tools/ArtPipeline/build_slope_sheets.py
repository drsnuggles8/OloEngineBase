"""Rebuild the slopes' trim sheets into Assets/Materials/Library/ (#2147 part 2).

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py [--check] [--stage DIR] [<Set> ...]

The same tool as build_scans.py, for the sheets of kestrel_slope_sheets.py. They use scans that are
already pinned in scan_pins.json and listed in Assets/Materials/Library/NOTICE.txt.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import build_scans  # noqa: E402
import kestrel_modern_sheets  # noqa: E402,F401  (adds TrimModern)
import kestrel_nineties_sheets  # noqa: E402,F401  (adds TrimNineties)
import kestrel_seventies_ski_sheets  # noqa: E402,F401  (adds TrimSkiSeventies)
import kestrel_slope_sheets as sheets  # noqa: E402

if __name__ == "__main__":
    args = sys.argv[1:]
    stage = args[args.index("--stage") + 1] if "--stage" in args else None
    if not [a for a in args if not a.startswith("--") and a != stage]:
        sys.argv += list(sheets.SETS)
    sys.exit(build_scans.main())
