"""Staged publishing into the editor's watched project, shared by every KESTREL art generator.

The SandboxProject generators (DriftHarbourCrane/build_crane.py) established the convention:
write everything into a scratch directory, check it, then replace the destination's files in one
recorded transaction, rolling back on any failure, so the editor never sees half an asset. This
is that code, once, for all KESTREL generators (#1930). It needs only the standard library.
"""

from __future__ import annotations

import filecmp
import json
import os
import shutil
from pathlib import Path


# Text the generators write with LF; a Windows checkout may hold it with CRLF (core.autocrlf).
TEXT_SUFFIXES = {".gltf", ".oloimport", ".oloassetspec", ".yaml", ".md", ".py"}


def same_content(a: Path, b: Path) -> bool:
    """Byte equality, except that text files compare with their line endings normalised."""
    if a.suffix.lower() in TEXT_SUFFIXES:
        return a.read_bytes().replace(b"\r\n", b"\n") == b.read_bytes().replace(b"\r\n", b"\n")
    return filecmp.cmp(a, b, shallow=False)


def check_gltf(descriptor: Path, destination: Path | None = None) -> list[str]:
    """The descriptor's buffers and images (relative URIs), raising if one is partial or missing.

    An image is looked up beside the descriptor, then relative to `destination` (where the
    descriptor will be published): shared library maps are referenced as ../../../Materials/...
    """
    doc = json.loads(descriptor.read_text(encoding="utf-8"))
    names = []
    for buffer in doc.get("buffers", []):
        path = descriptor.parent / buffer["uri"]
        if path.stat().st_size != buffer["byteLength"]:
            raise ValueError(f"Partial buffer: {path}")
        names.append(buffer["uri"])
    for image in doc.get("images", []):
        if not (descriptor.parent / image["uri"]).is_file() and not (destination and (destination / image["uri"]).is_file()):
            raise ValueError(f"Missing texture: {image['uri']} (from {descriptor.name})")
        names.append(image["uri"])
    return names


def publish(staged: Path, destination: Path, files: list[str] | None = None) -> list[str]:
    """Replace `destination`'s copies of the staged files; return the names that changed.

    Files are published dependencies first: every non-descriptor, then the .gltf descriptors,
    so a watcher that reacts to a descriptor finds its buffers in place. Unchanged files are
    left alone (their timestamps too, so the editor does not reimport them). One publisher per
    destination: a second one finds the recovery directory and stops.
    """
    names = sorted(files if files is not None else [p.name for p in staged.iterdir() if p.is_file()])
    for descriptor in [n for n in names if n.endswith(".gltf")]:
        check_gltf(staged / descriptor, destination)
    ordered = [n for n in names if not n.endswith(".gltf")] + [n for n in names if n.endswith(".gltf")]
    destination.mkdir(parents=True, exist_ok=True)
    recovery = destination / ".kestrel-publish"
    recovery.mkdir()  # raises if another publisher is mid-transaction
    changes: list[str] = []
    replaced: list[str] = []
    try:
        for name in ordered:
            src, dst = staged / name, destination / name
            if dst.is_symlink() or (dst.exists() and not dst.is_file()):
                raise ValueError(f"Expected a regular output file: {dst}")
            if dst.is_file():
                if same_content(src, dst):
                    continue
                shutil.copy2(dst, recovery / (name + ".previous"))
            shutil.copyfile(src, recovery / (name + ".pending"))
            changes.append(name)
        # The plan is complete before any destination file changes.
        (recovery / "plan.pending").write_text(json.dumps(changes), encoding="utf-8")
        os.replace(recovery / "plan.pending", recovery / "transaction.plan")
        for name in changes:
            os.replace(recovery / (name + ".pending"), destination / name)
            replaced.append(name)
    except BaseException:
        for name in reversed(replaced):
            backup = recovery / (name + ".previous")
            if backup.exists():
                restored = recovery / (name + ".restore")
                shutil.copy2(backup, restored)
                os.replace(restored, destination / name)
            else:
                (destination / name).unlink(missing_ok=True)
        (recovery / "transaction.plan").unlink(missing_ok=True)
        shutil.rmtree(recovery)
        raise
    (recovery / "transaction.plan").unlink()
    shutil.rmtree(recovery)
    return changes
