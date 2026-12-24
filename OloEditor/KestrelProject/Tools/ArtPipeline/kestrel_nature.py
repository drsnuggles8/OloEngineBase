"""Licensed scans for KESTREL's trees, rock and ground (#2166): download once, check the pinned hash.

The scans are Poly Haven's (https://polyhaven.com, CC0-1.0). They stay in a cache outside the
repository; the repository holds only what the generators make of them. `nature_pins.json` maps
"<asset>/<map>/<resolution>" to its URL and SHA-256.
"""

from __future__ import annotations

import hashlib
import json
import os
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
PINS = HERE / "nature_pins.json"


def cache_dir() -> Path:
    root = os.environ.get("KESTREL_SCAN_CACHE")
    path = Path(root) if root else Path.home() / ".cache" / "kestrel-scans"
    path.mkdir(parents=True, exist_ok=True)
    return path


def _get(url: str) -> bytes:
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "kestrel-art/1.0"}), timeout=600) as r:
        return r.read()


def scan_file(asset: str, kind: str, resolution: str = "2k", form: str | None = None, pin: bool = False) -> Path:
    """The cached file of one map (or of one file of a model's glTF: kind = "gltf:<relative path>").

    `pin` records the hash of a scan that is not pinned yet: only after checking its licence.
    """
    key = f"{asset}/{kind}/{resolution}"
    pins = json.loads(PINS.read_text(encoding="utf-8")) if PINS.is_file() else {}
    if key not in pins:
        if not pin:
            raise KeyError(f"{key} is not pinned in {PINS.name}; check its licence, then pin it")
        files = json.loads(_get(f"https://api.polyhaven.com/files/{asset}"))
        if kind == "gltf":
            entry = files["gltf"][resolution]["gltf"]
        elif kind.startswith("gltf:"):
            entry = files["gltf"][resolution]["gltf"]["include"][kind[5:]]
        else:
            entry = files[kind][resolution][form or ("png" if kind.startswith(("nor", "Disp")) else "jpg")]
        pins[key] = {"url": entry["url"], "sha256": hashlib.sha256(_get(entry["url"])).hexdigest()}
        PINS.write_text(json.dumps(dict(sorted(pins.items())), indent=1) + "\n", encoding="utf-8", newline="\n")
    want = pins[key]
    path = cache_dir() / Path(want["url"]).name
    if not path.is_file():
        path.write_bytes(_get(want["url"]))
    if hashlib.sha256(path.read_bytes()).hexdigest() != want["sha256"]:
        raise SystemExit(f"{path}: not the pinned scan {key}; delete it to download again")
    return path
