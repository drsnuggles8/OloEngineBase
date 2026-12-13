#!/usr/bin/env python3
"""Fail if a KESTREL asset has no licence on the allowlist, or the register and credits disagree.

KESTREL is proprietary (PR #1919), so every file under OloEditor/KestrelProject/Assets/ must be
KESTREL's own work or third-party content under a licence that permits commercial distribution.
The register is part of Assets/Credits/Credits.yaml, the same file the playtest Credits page
reads, so an asset cannot be registered in one place and missing from the other (#1930):

- `Licences` is the allowlist. Each licence states Commercial: true; one whose Id names a
  non-commercial (NC) licence is refused.
- `Assets` maps every tracked file under Assets/ to a licence. Path is a file, or a directory
  ending in "/"; the longest matching Path wins.
- Under a `PerAssetRoots` directory (Models/) the matching entry must name the file or the folder
  that holds it; under a `PerFileRoots` directory (Materials/, one flat folder of shared maps) it
  must name the file. A catch-all never vouches for a dropped-in third-party asset.
- A third-party entry (any licence but KESTREL-Proprietary) names the Notice file beside the
  content, and, when its licence requires attribution, the Subjects of its Attributions entries
  (Credit). Every Attributions entry must be credited by at least one asset entry.

The check reads the INDEX (what gets committed), not the working tree. The engine's asset
validator (OloEngine/src/OloEngine/Asset/Validation) reads the same register with the same
longest-prefix rule. Runs its own negative-control fixtures first and fails if any is not caught.
See docs/guides/kestrel-art-pipeline.md.
"""

from __future__ import annotations

import subprocess
import sys

import yaml

PROJECT = "OloEditor/KestrelProject/"
ASSETS = PROJECT + "Assets/"
REGISTER = ASSETS + "Credits/Credits.yaml"
OWN_LICENCE = "KESTREL-Proprietary"


def staged_text(path: str) -> str | None:
    shown = subprocess.run(["git", "show", f":{path}"], capture_output=True)
    return shown.stdout.decode("utf-8") if shown.returncode == 0 else None


def tracked_assets() -> list[str]:
    out = subprocess.run(["git", "ls-files", "-z", "--", ASSETS], check=True, capture_output=True).stdout
    return [p[len(ASSETS) :] for p in out.decode("utf-8").split("\0") if p]


def as_list(value) -> list:
    if value is None:
        return []
    return value if isinstance(value, list) else [value]


def resolve(entries: list[dict], path: str) -> dict | None:
    """The entry with the longest Path that covers `path` (the engine uses the same rule)."""
    best = None
    for entry in entries:
        key = str(entry.get("Path", ""))
        covers = path.startswith(key) if key.endswith("/") else path == key
        if covers and (best is None or len(key) > len(str(best["Path"]))):
            best = entry
    return best


def check(register_text: str | None, assets: list[str]) -> list[str]:
    """Every problem with the register against the tracked asset paths (relative to Assets/)."""
    if register_text is None:
        return [f"{REGISTER} is missing"]
    try:
        data = yaml.safe_load(register_text) or {}
    except yaml.YAMLError as error:
        return [f"{REGISTER} does not parse: {error}"]
    problems: list[str] = []

    licences: dict[str, dict] = {}
    for licence in as_list(data.get("Licences")):
        ident = str(licence.get("Id", ""))
        if not ident:
            problems.append("a Licences entry has no Id")
            continue
        if ident in licences:
            problems.append(f"licence {ident} is listed twice")
        if licence.get("Commercial") is not True:
            problems.append(f"licence {ident} does not state Commercial: true, so KESTREL cannot ship under it")
        if "-NC" in ident.upper() or "NONCOMMERCIAL" in ident.upper().replace("-", ""):
            problems.append(f"licence {ident} is a non-commercial licence and cannot be on the allowlist")
        if not licence.get("Name") or not licence.get("Url"):
            problems.append(f"licence {ident} needs a Name and a Url")
        if not isinstance(licence.get("Attribution"), bool):
            problems.append(f"licence {ident} must say Attribution: true or false")
        licences[ident] = licence
    if OWN_LICENCE not in licences:
        problems.append(f"the allowlist lacks {OWN_LICENCE}, KESTREL's own licence")

    subjects = [str(a.get("Subject", "")) for a in as_list(data.get("Attributions"))]
    credited: set[str] = set()
    entries = as_list(data.get("Assets"))
    seen_paths: set[str] = set()
    for entry in entries:
        key = str(entry.get("Path", ""))
        name = key or "<no Path>"
        if not key or key.startswith("/") or ".." in key.split("/"):
            problems.append(f"register entry {name}: Path must be relative to Assets/")
        if key in seen_paths:
            problems.append(f"register entry {name} is listed twice")
        seen_paths.add(key)
        ident = str(entry.get("Licence", ""))
        licence = licences.get(ident)
        if licence is None:
            problems.append(f"register entry {name}: licence '{ident}' is not on the allowlist")
            continue
        if ident == OWN_LICENCE:
            continue
        notice = entry.get("Notice")
        if not notice:
            problems.append(f"register entry {name}: third-party content needs a Notice file beside it")
        elif str(notice) not in assets:
            problems.append(f"register entry {name}: Notice {notice} is not a tracked file under Assets/")
        credits = [str(c) for c in as_list(entry.get("Credit"))]
        if licence.get("Attribution") and not credits:
            problems.append(f"register entry {name}: {ident} requires attribution, so it needs a Credit")
        for credit in credits:
            if credit not in subjects:
                problems.append(f"register entry {name}: Credit '{credit}' is not an Attributions Subject")
            credited.add(credit)

    for subject in subjects:
        if subject not in credited:
            problems.append(f"Attributions entry '{subject}' is credited by no register entry")

    def root_list(key: str) -> list[str]:
        value = data.get(key) or []
        if not isinstance(value, list) or not all(isinstance(r, str) and r.endswith("/") for r in value):
            problems.append(f"{key} must be a list of directories ending in '/'")
            return []
        return value

    roots = root_list("PerAssetRoots")
    file_roots = root_list("PerFileRoots")
    for path in assets:
        entry = resolve(entries, path)
        if entry is None:
            problems.append(f"Assets/{path} has no licence entry in {REGISTER}")
            continue
        file_root = next((r for r in file_roots if path.startswith(r)), None)
        if file_root is not None and str(entry["Path"]) != path:
            problems.append(
                f"Assets/{path} is covered only by the register entry {entry['Path']}; a file under {file_root} needs an entry naming it"
            )
            continue
        folder = path.rsplit("/", 1)[0] + "/" if "/" in path else ""
        root = next((r for r in roots if path.startswith(r)), None)
        if root is not None and str(entry["Path"]) not in (path, folder):
            problems.append(
                f"Assets/{path} is covered only by the register entry {entry['Path']}; a file under {root} needs an "
                f"entry for itself or its asset folder {folder}"
            )
    return problems


def self_test() -> list[str]:
    """Negative controls: each broken register must be caught, the clean one must pass."""
    clean = """
Attributions:
  - Subject: Scan
    Notice: "scan notice"
Licences:
  - {Id: KESTREL-Proprietary, Name: own, Url: LICENSE, Commercial: true, Attribution: false}
  - {Id: CC-BY-4.0, Name: by, Url: u, Commercial: true, Attribution: true}
PerAssetRoots: [Models/]
PerFileRoots: [Materials/]
Assets:
  - {Path: Materials/Snow.png, Licence: KESTREL-Proprietary}
  - {Path: Models/Hut/, Licence: KESTREL-Proprietary}
  - {Path: Models/Scan/, Licence: CC-BY-4.0, Notice: Models/Scan/NOTICE.txt, Credit: Scan}
"""
    files = ["Models/Hut/Hut.gltf", "Models/Scan/Scan.png", "Models/Scan/NOTICE.txt", "Materials/Snow.png"]
    failures = []
    if check(clean, files):
        failures.append(f"clean fixture reported {check(clean, files)}")
    controls = {
        "an unregistered file": (clean, files + ["Textures/Rock.png"]),
        "a map under a per-file root covered only by its folder's entry": (
            clean.replace("  - {Path: Materials/Snow.png,", "  - {Path: Materials/, Licence: KESTREL-Proprietary}\n  - {Path: Materials/Snow.png,"),
            files + ["Materials/Downloaded.png"],
        ),
        "a new asset folder under a per-asset root covered only by a catch-all": (
            clean.replace("  - {Path: Models/Hut/,", "  - {Path: Models/, Licence: KESTREL-Proprietary}\n  - {Path: Models/Hut/,"),
            files + ["Models/Bench/Bench.glb"],
        ),
        "a licence not on the allowlist": (clean.replace("Licence: CC-BY-4.0,", "Licence: CC-BY-NC-4.0,"), files),
        "a non-commercial licence on the allowlist": (
            clean.replace("Id: CC-BY-4.0, Name: by", "Id: CC-BY-NC-4.0, Name: by").replace(
                "Licence: CC-BY-4.0,", "Licence: CC-BY-NC-4.0,"
            ),
            files,
        ),
        "a licence without Commercial: true": (clean.replace("Url: u, Commercial: true", "Url: u, Commercial: false"), files),
        "a third-party entry without a Notice": (clean.replace(" Notice: Models/Scan/NOTICE.txt,", ""), files),
        "an attribution licence without a Credit": (clean.replace(", Credit: Scan}", "}"), files),
        "a Credit that is not an Attributions Subject": (clean.replace("Credit: Scan}", "Credit: Other}"), files),
        "an Attributions entry nobody credits": (clean.replace("Subject: Scan", "Subject: Scan\n  - Subject: Orphan"), files),
        "a missing register": (None, files),
    }
    for name, (text, paths) in controls.items():
        if not check(text, paths):
            failures.append(f"negative control not caught: {name}")
    return failures


def main() -> int:
    broken = self_test()
    if broken:
        print("check_kestrel_licence_register.py is broken:\n  " + "\n  ".join(broken))
        return 1
    problems = check(staged_text(REGISTER), tracked_assets())
    if problems:
        print("\n".join(problems))
        print(
            f"\n{len(problems)} licence register problem{'' if len(problems) == 1 else 's'}. Every file under "
            f"{ASSETS} needs an entry under Assets: in {REGISTER} with a licence from its Licences: "
            "allowlist; see docs/guides/kestrel-art-pipeline.md#the-licence-register."
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
