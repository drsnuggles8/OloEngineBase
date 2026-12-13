"""Staged publishing into the editor's watched project, shared by every KESTREL art generator.

The SandboxProject generators (DriftHarbourCrane/build_crane.py) established the convention:
write everything into a scratch directory, check it, then replace the destination's files in one
recorded transaction, rolling back on any failure, so the editor never sees half an asset. This
is that code, once, for all KESTREL generators (#1930). It needs only the standard library.
"""

from __future__ import annotations

import contextlib
import filecmp
import hashlib
import json
import os
import shutil
import sys
import tempfile
import time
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


RECOVERY = ".kestrel-publish"


@contextlib.contextmanager
def publish_lock(destination: Path, timeout: float = 120.0):
    """Hold the OS lock that makes one process the only publisher to `destination`.

    The lock is a byte-range lock (msvcrt.locking on Windows, fcntl.flock on POSIX) on one file
    per destination in the system temp directory, held until the block ends. The OS drops it
    when the holder dies, however it dies, so a run that gets the lock knows that any transaction
    directory it finds was left by a dead publisher. A second run waits up to `timeout` seconds,
    then fails naming the destination; it never touches the holder's files.
    """
    key = hashlib.sha1(str(destination.resolve()).lower().encode("utf-8")).hexdigest()[:16]
    path = Path(tempfile.gettempdir()) / f"kestrel-publish-{key}.lock"
    handle = open(path, "a+b")
    deadline = time.monotonic() + timeout
    try:
        while True:
            try:
                if os.name == "nt":
                    import msvcrt

                    handle.seek(0)
                    msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl

                    fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if time.monotonic() >= deadline:
                    raise RuntimeError(
                        f"another process is publishing to {destination} (lock {path}); run again once it ends"
                    ) from None
                time.sleep(0.1)
        try:
            yield
        finally:
            if os.name == "nt":
                import msvcrt

                handle.seek(0)
                msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                import fcntl

                fcntl.flock(handle.fileno(), fcntl.LOCK_UN)
    finally:
        handle.close()


def _recover_locked(destination: Path) -> list[str]:
    """recover(), for a caller that already holds publish_lock(destination)."""
    transaction = destination / RECOVERY
    if not transaction.is_dir():
        return []
    restored: list[str] = []
    plan = transaction / "transaction.plan"
    if plan.is_file():
        for name in reversed(json.loads(plan.read_text(encoding="utf-8"))):
            if (transaction / (name + ".pending")).exists():
                continue  # never replaced
            backup = transaction / (name + ".previous")
            if backup.exists():
                restoring = transaction / (name + ".restore")
                shutil.copy2(backup, restoring)
                os.replace(restoring, destination / name)
            else:
                (destination / name).unlink(missing_ok=True)
            restored.append(name)
    shutil.rmtree(transaction)
    print(
        f"recovered an interrupted publish in {destination}: "
        + (f"rolled back {', '.join(restored)}" if restored else "no file had been replaced"),
        file=sys.stderr,
    )
    return restored


def recover(destination: Path, timeout: float = 120.0) -> list[str]:
    """Undo a transaction a killed publisher left in `destination`; return the files restored.

    A hard kill (Blender crash, a killed process, power loss) skips publish()'s rollback and
    leaves `.kestrel-publish/` behind. Under the publish lock that directory can only be a dead
    publisher's. Without a plan no destination file had changed yet. With one, every planned file
    whose `.pending` copy is gone was already replaced: it gets its `.previous` copy back, or is
    deleted if it was new.
    """
    with publish_lock(destination, timeout):
        return _recover_locked(destination)


def publish(staged: Path, destination: Path, files: list[str] | None = None, timeout: float = 120.0) -> list[str]:
    """Replace `destination`'s copies of the staged files; return the names that changed.

    Files are published dependencies first: every non-descriptor, then the .gltf descriptors,
    so a watcher that reacts to a descriptor finds its buffers in place. Unchanged files are
    left alone (their timestamps too, so the editor does not reimport them). One publisher per
    destination: publish_lock() makes a second one wait, then fail; a transaction a killed
    publisher left behind is rolled back first.
    """
    names = sorted(files if files is not None else [p.name for p in staged.iterdir() if p.is_file()])
    for descriptor in [n for n in names if n.endswith(".gltf")]:
        check_gltf(staged / descriptor, destination)
    ordered = [n for n in names if not n.endswith(".gltf")] + [n for n in names if n.endswith(".gltf")]
    destination.mkdir(parents=True, exist_ok=True)
    with publish_lock(destination, timeout):
        _recover_locked(destination)
        return _publish_locked(staged, destination, ordered)


def _publish_locked(staged: Path, destination: Path, ordered: list[str]) -> list[str]:
    """publish()'s transaction, for a caller holding publish_lock(destination)."""
    recovery = destination / RECOVERY
    recovery.mkdir()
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
