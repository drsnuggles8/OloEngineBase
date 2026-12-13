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
import sys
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
OWNER = "owner.json"


def _process_started(pid: int) -> str | None:
    """When process `pid` started, as the OS reports it, or None when no such process runs.

    The start time tells a publisher apart from an unrelated process that later got its PID.
    Never signals the process (os.kill(pid, 0) is Ctrl+C on Windows).
    """
    if pid <= 0:
        return None
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        kernel32 = ctypes.windll.kernel32
        kernel32.OpenProcess.restype = wintypes.HANDLE
        handle = kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return None
        try:
            code = wintypes.DWORD()
            if not kernel32.GetExitCodeProcess(handle, ctypes.byref(code)) or code.value != 259:  # STILL_ACTIVE
                return None
            created, exited, kernel, user = (wintypes.FILETIME() for _ in range(4))
            if not kernel32.GetProcessTimes(handle, *(ctypes.byref(t) for t in (created, exited, kernel, user))):
                return None
            return str((created.dwHighDateTime << 32) | created.dwLowDateTime)
        finally:
            kernel32.CloseHandle(handle)
    stat = Path(f"/proc/{pid}/stat")
    if stat.is_file():
        try:
            # Field 22 (starttime) follows the parenthesised command name.
            return stat.read_text().rsplit(")", 1)[1].split()[19]
        except (OSError, IndexError):
            return None
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return None
    except PermissionError:
        pass
    return "running"  # no start time on this OS: a live PID is taken as the owner


def _owner_running(directory: Path) -> int | None:
    """The PID of the live publisher that owns `directory`, or None."""
    try:
        owner = json.loads((directory / OWNER).read_text(encoding="utf-8"))
        pid, started = int(owner["pid"]), str(owner["started"])
    except (OSError, ValueError, KeyError, TypeError):
        return None  # ownership is written before the directory appears, so none means no owner
    return pid if started == _process_started(pid) else None


def _claim(directory: Path) -> Path:
    """A fresh directory beside `directory`, holding this process's owner record."""
    pid = os.getpid()
    claimed = directory.with_name(f"{directory.name}.{pid}.new")
    shutil.rmtree(claimed, ignore_errors=True)
    claimed.mkdir()
    (claimed / OWNER).write_text(json.dumps({"pid": pid, "started": _process_started(pid)}), encoding="utf-8")
    return claimed


def _roll_back(destination: Path, transaction: Path) -> list[str]:
    """Undo the replacements `transaction` records in `destination`, then delete it."""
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
    return restored


def recover(destination: Path) -> list[str]:
    """Undo a transaction a killed publisher left in `destination`; return the files restored.

    A hard kill (Blender crash, a killed process, power loss) skips publish()'s rollback and
    leaves `.kestrel-publish/` behind. Without a plan no destination file had changed yet. With
    one, every planned file whose `.pending` copy is gone was already replaced: it gets its
    `.previous` copy back, or is deleted if it was new. A directory whose recorded publisher is
    still running (same PID, same start time) is not touched: that publisher owns it. The dead
    transaction is first renamed to a private name, so two runs never roll it back together.
    """
    for leftover in destination.glob(f"{RECOVERY}.*.new"):
        if _owner_running(leftover) is None:
            shutil.rmtree(leftover, ignore_errors=True)  # a claim that never became the transaction
    recovery = destination / RECOVERY
    restored: list[str] = []
    # A rollback a killed run had begun: finish it.
    for unfinished in sorted(destination.glob(f"{RECOVERY}.*.recovering")):
        pid = int(unfinished.name.split(".")[-2]) if unfinished.name.split(".")[-2].isdigit() else 0
        if pid != os.getpid() and _process_started(pid) is None:
            restored += _roll_back(destination, unfinished)
    if recovery.is_dir():
        owner = _owner_running(recovery)
        if owner is not None and owner != os.getpid():
            raise RuntimeError(f"{recovery} belongs to a publisher that is still running (pid {owner}); wait for it, or stop it and run again")
        rolling = recovery.with_name(f"{RECOVERY}.{os.getpid()}.recovering")
        shutil.rmtree(rolling, ignore_errors=True)
        try:
            os.rename(recovery, rolling)
        except OSError:
            rolling = None  # another run claimed it first
        if rolling is not None:
            restored += _roll_back(destination, rolling)
    else:
        if not restored:
            return []
    print(
        f"recovered an interrupted publish in {destination}: "
        + (f"rolled back {', '.join(restored)}" if restored else "no file had been replaced"),
        file=sys.stderr,
    )
    return restored


def publish(staged: Path, destination: Path, files: list[str] | None = None) -> list[str]:
    """Replace `destination`'s copies of the staged files; return the names that changed.

    Files are published dependencies first: every non-descriptor, then the .gltf descriptors,
    so a watcher that reacts to a descriptor finds its buffers in place. Unchanged files are
    left alone (their timestamps too, so the editor does not reimport them). One publisher per
    destination: a second one finds the recovery directory of a running publisher and stops; one
    left by a killed publisher is rolled back first (recover()).
    """
    names = sorted(files if files is not None else [p.name for p in staged.iterdir() if p.is_file()])
    for descriptor in [n for n in names if n.endswith(".gltf")]:
        check_gltf(staged / descriptor, destination)
    ordered = [n for n in names if not n.endswith(".gltf")] + [n for n in names if n.endswith(".gltf")]
    destination.mkdir(parents=True, exist_ok=True)
    recover(destination)
    recovery = destination / RECOVERY
    claimed = _claim(recovery)
    try:
        # Atomic: the transaction directory never exists without its owner record.
        os.rename(claimed, recovery)
    except OSError:
        shutil.rmtree(claimed, ignore_errors=True)
        raise RuntimeError(f"{recovery} appeared while publishing: another publisher started; run again once it ends") from None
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
