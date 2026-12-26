#!/usr/bin/env python3
"""Run a windowed program on its own Win32 desktop that nobody sees.

    python scripts/steam/hidden_desktop.py --report r.json --log out.txt [--timeout S] [--steps JSON] -- program args

For checks of the packaged game while the owner uses the PC. The desktop is never switched to, so its
windows cannot appear on the screen or take the focus. That is watched, not assumed: a window or the
focus on the visible desktop that belongs to the started programs ends them and the run (exit 90).
Each focus change is recorded with the time since the last mouse or key input, which tells the
owner's own from one that the run might have caused. The programs live in a job object, so none is
left behind. Exit code: the program's; 90 as above; 91 after the timeout; 92 when the program ended
well but a step was not done or a picture failed (the report says which).

It does not make a program behave: start games windowed. Full screen, a display mode or vertical
sync still reach the owner's screen (docs/ops/shipping.md says what may run).

--steps drives the first window whose title starts with KESTREL or holds OloEngine. Times are
seconds since it appeared: [[14, "key", 40, 336], [15, "text", "name"], [16, "wheel", -5],
[17, "shot", "a.png"], [18, "close"]]. A key is a virtual key and a scan code (0x100 added for the
arrow keys). A picture works on Vulkan. On OpenGL the window keeps showing its first splash there.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import json
import os
import struct
import subprocess
import sys
import threading
import time
import zlib

EXIT_SEEN = 90
EXIT_TIMEOUT = 91
EXIT_STEPS = 92
STEP_VALUES = {"key": 2, "text": 1, "wheel": 1, "shot": 1, "close": 0}

if sys.platform == "win32":
    import msvcrt

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)

    WindowCallback = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    class StartupInfo(ctypes.Structure):
        _fields_ = [
            ("cb", wt.DWORD),
            ("reserved", wt.LPWSTR),
            ("desktop", wt.LPWSTR),
            ("title", wt.LPWSTR),
            *((name, wt.DWORD) for name in ("x", "y", "width", "height", "columns", "rows", "fill", "flags")),
            ("show", wt.WORD),
            ("reserved2_size", wt.WORD),
            ("reserved2", ctypes.c_void_p),
            ("stdin", wt.HANDLE),
            ("stdout", wt.HANDLE),
            ("stderr", wt.HANDLE),
        ]

    class ProcessInformation(ctypes.Structure):
        _fields_ = [("process", wt.HANDLE), ("thread", wt.HANDLE), ("pid", wt.DWORD), ("tid", wt.DWORD)]

    class LastInputInfo(ctypes.Structure):
        _fields_ = [("cb", wt.UINT), ("time", wt.DWORD)]

    def declare(library, name, result, *arguments):
        function = getattr(library, name)
        function.restype = result
        function.argtypes = list(arguments)

    H, P = wt.HANDLE, ctypes.c_void_p
    declare(user32, "CreateDesktopW", H, wt.LPCWSTR, wt.LPCWSTR, P, wt.DWORD, wt.DWORD, P)
    declare(user32, "OpenInputDesktop", H, wt.DWORD, wt.BOOL, wt.DWORD)
    declare(user32, "SetThreadDesktop", wt.BOOL, H)
    declare(user32, "CloseDesktop", wt.BOOL, H)
    declare(user32, "EnumDesktopWindows", wt.BOOL, H, WindowCallback, wt.LPARAM)
    declare(user32, "GetForegroundWindow", wt.HWND)
    declare(user32, "PostMessageW", wt.BOOL, wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM)
    declare(user32, "PrintWindow", wt.BOOL, wt.HWND, wt.HDC, wt.UINT)
    declare(user32, "GetDC", wt.HDC, wt.HWND)
    declare(user32, "ReleaseDC", ctypes.c_int, wt.HWND, wt.HDC)
    declare(user32, "SetProcessDpiAwarenessContext", wt.BOOL, P)
    declare(gdi32, "CreateCompatibleDC", wt.HDC, wt.HDC)
    declare(gdi32, "CreateCompatibleBitmap", wt.HBITMAP, wt.HDC, ctypes.c_int, ctypes.c_int)
    declare(gdi32, "SelectObject", wt.HGDIOBJ, wt.HDC, wt.HGDIOBJ)
    declare(gdi32, "GetDIBits", ctypes.c_int, wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, P, P, wt.UINT)
    declare(gdi32, "DeleteObject", wt.BOOL, wt.HGDIOBJ)
    declare(gdi32, "DeleteDC", wt.BOOL, wt.HDC)
    declare(kernel32, "CreateJobObjectW", H, P, wt.LPCWSTR)
    declare(kernel32, "SetInformationJobObject", wt.BOOL, H, ctypes.c_int, P, wt.DWORD)
    declare(kernel32, "QueryInformationJobObject", wt.BOOL, H, ctypes.c_int, P, wt.DWORD, P)
    declare(kernel32, "AssignProcessToJobObject", wt.BOOL, H, H)
    declare(kernel32, "TerminateJobObject", wt.BOOL, H, wt.UINT)
    declare(kernel32, "TerminateProcess", wt.BOOL, H, wt.UINT)
    declare(kernel32, "ResumeThread", wt.DWORD, H)
    declare(kernel32, "WaitForSingleObject", wt.DWORD, H, wt.DWORD)
    declare(kernel32, "GetExitCodeProcess", wt.BOOL, H, ctypes.POINTER(wt.DWORD))
    declare(kernel32, "CloseHandle", wt.BOOL, H)
    declare(kernel32, "GetTickCount", wt.DWORD)
    declare(
        kernel32, "CreateProcessW", wt.BOOL, wt.LPCWSTR, wt.LPWSTR, P, P, wt.BOOL, wt.DWORD, P, wt.LPCWSTR,
        ctypes.POINTER(StartupInfo), ctypes.POINTER(ProcessInformation),
    )  # fmt: skip


def checked(result):
    if not result:
        raise ctypes.WinError(ctypes.get_last_error())
    return result


def owner(window) -> int:
    pid = wt.DWORD()
    user32.GetWindowThreadProcessId(wt.HWND(window), ctypes.byref(pid))
    return pid.value


def title(window) -> str:
    text = ctypes.create_unicode_buffer(300)
    user32.GetWindowTextW(wt.HWND(window), text, 300)
    return text.value


def visible_windows(desktop) -> list[dict]:
    found = []

    def add(window, _):
        if user32.IsWindowVisible(wt.HWND(window)):
            area = wt.RECT()
            user32.GetWindowRect(wt.HWND(window), ctypes.byref(area))
            place = [area.left, area.top, area.right, area.bottom]
            found.append({"window": window, "pid": owner(window), "title": title(window), "rect": place})
        return True

    user32.EnumDesktopWindows(desktop, WindowCallback(add), 0)
    return found


def milliseconds_since_input() -> int:
    last = LastInputInfo(ctypes.sizeof(LastInputInfo), 0)
    user32.GetLastInputInfo(ctypes.byref(last))
    return (kernel32.GetTickCount() - last.time) & 0xFFFFFFFF


def write_png(path: str, width: int, height: int, bgra: bytes) -> None:
    rows = bytearray()
    for y in range(height):
        row = bgra[y * width * 4 : (y + 1) * width * 4]
        rgb = bytearray(width * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = row[2::4], row[1::4], row[0::4]
        rows += b"\0" + rgb

    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    with open(path, "wb") as file:
        file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        file.write(chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))


def has_picture(bgra: bytes) -> bool:
    """Whether any pixel is not black, whatever its alpha says."""
    return any(bgra[channel::4].strip(b"\0") for channel in range(3))


def photograph(window, path: str, stop: threading.Event) -> dict:
    area = wt.RECT()
    user32.GetClientRect(wt.HWND(window), ctypes.byref(area))
    width, height = area.right, area.bottom
    if width < 1 or height < 1:
        return {"path": path, "error": "the window has no client area"}
    screen = user32.GetDC(window)
    memory = gdi32.CreateCompatibleDC(screen)
    bitmap = gdi32.CreateCompatibleBitmap(screen, width, height)
    previous = gdi32.SelectObject(memory, bitmap)
    drawn = user32.PrintWindow(window, memory, 1 | 2)  # client area, full content
    gdi32.SelectObject(memory, previous)
    header = ctypes.create_string_buffer(struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0) + bytes(16))
    pixels = ctypes.create_string_buffer(width * height * 4)
    gdi32.GetDIBits(memory, bitmap, 0, height, pixels, header, 0)
    gdi32.DeleteObject(bitmap)
    gdi32.DeleteDC(memory)
    user32.ReleaseDC(window, screen)
    if stop.is_set():  # it waited for a window that no longer answered, and is of one that is gone
        return {"path": path, "error": "the run ended before the window gave a picture"}
    if not drawn or not has_picture(pixels.raw):
        return {"path": path, "error": "the window gave no picture"}
    write_png(path, width, height, pixels.raw)
    return {"path": path, "size": [width, height]}


class Run:
    """One command on a hidden desktop, in a job object that ends with this process."""

    def __init__(self, command: list[str], cwd: str | None, log: str):
        name = f"OloHidden{os.getpid()}"
        self.desktop = checked(user32.CreateDesktopW(name, None, None, 0, 0x10000000, None))
        self.job = checked(kernel32.CreateJobObjectW(None, None))
        limits = ctypes.create_string_buffer(144)
        struct.pack_into("<I", limits, 16, 0x2000)  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        checked(kernel32.SetInformationJobObject(self.job, 9, limits, 144))
        with open(log, "wb") as output, open("NUL", "rb") as nothing:
            handles = [msvcrt.get_osfhandle(file.fileno()) for file in (nothing, output)]
            for handle in handles:
                os.set_handle_inheritable(handle, True)
            start = StartupInfo(cb=ctypes.sizeof(StartupInfo), desktop="WinSta0\\" + name, flags=0x100)
            start.stdin, start.stdout, start.stderr = handles[0], handles[1], handles[1]
            self.started = ProcessInformation()
            line = ctypes.create_unicode_buffer(subprocess.list2cmdline(command))
            flags = 0x4 | 0x08000000  # suspended until it is in the job, no console window
            checked(
                kernel32.CreateProcessW(
                    None, line, None, None, True, flags, None, cwd, ctypes.byref(start), ctypes.byref(self.started)
                )
            )
        if not kernel32.AssignProcessToJobObject(self.job, self.started.process):
            error = ctypes.get_last_error()  # TerminateProcess overwrites it
            kernel32.TerminateProcess(self.started.process, 1)
            raise ctypes.WinError(error)
        kernel32.ResumeThread(self.started.thread)

    def pids(self) -> set[int]:
        data = ctypes.create_string_buffer(8 + 8 * 512)
        kernel32.QueryInformationJobObject(self.job, 3, data, len(data), None)
        (count,) = struct.unpack_from("<I", data, 4)
        return {self.started.pid, *struct.unpack_from(f"<{count}Q", data, 8)}

    def exit_code(self, wait_ms: int) -> int | None:
        if kernel32.WaitForSingleObject(self.started.process, wait_ms) != 0:
            return None
        code = wt.DWORD()
        kernel32.GetExitCodeProcess(self.started.process, ctypes.byref(code))
        return code.value

    def stop(self) -> None:
        kernel32.TerminateJobObject(self.job, EXIT_TIMEOUT)

    def end(self) -> bool:
        for handle in (self.started.process, self.started.thread, self.job):
            kernel32.CloseHandle(handle)
        time.sleep(0.5)  # its windows are gone a moment after the processes
        return bool(user32.CloseDesktop(self.desktop))


def read_steps(text: str) -> list[list]:
    """The steps, checked before anything starts."""
    steps = json.loads(text)
    for step in steps:
        if len(step) < 2 or STEP_VALUES.get(step[1]) != len(step) - 2:
            raise ValueError(f"not a step: {step}")
    return steps


def drive(run: Run, steps: list[list], report: dict, stop: threading.Event) -> None:
    """Keys, text, wheel and pictures for the game's window. Its own thread: it lives on that desktop."""
    if not user32.SetThreadDesktop(run.desktop):
        report["drive_error"] = str(ctypes.WinError(ctypes.get_last_error()))
        return
    try:
        follow(run, steps, report, stop)
    except Exception as error:  # a thread's exception would only reach stderr
        report["drive_error"] = repr(error)


def follow(run: Run, steps: list[list], report: dict, stop: threading.Event) -> None:
    first = None
    while not stop.wait(0.1):
        games = [w for w in visible_windows(run.desktop) if w["title"].startswith("KESTREL") or "OloEngine" in w["title"]]
        if not games:
            continue
        window = games[0]["window"]
        first = first or time.monotonic()
        if games[0]["title"] not in report["titles"]:
            report["titles"].append(games[0]["title"])
        while steps and not stop.is_set() and time.monotonic() - first >= steps[0][0]:
            _, action, *values = steps.pop(0)
            if action == "shot":
                report["pictures"].append(photograph(window, values[0], stop))
            elif action == "key":
                key, scan = values
                user32.PostMessageW(window, 0x100, key, 1 | scan << 16)
                time.sleep(0.12)
                user32.PostMessageW(window, 0x101, key, 0xC0000001 | scan << 16)
            elif action == "text":
                for character in values[0]:
                    user32.PostMessageW(window, 0x102, ord(character), 1)
                    time.sleep(0.03)
            elif action == "wheel":
                for _ in range(abs(values[0])):
                    user32.PostMessageW(window, 0x20A, ((120 if values[0] > 0 else -120) & 0xFFFF) << 16, 0)
                    time.sleep(0.05)
            elif action == "close":
                user32.PostMessageW(window, 0x10, 0, 0)


def watch(run: Run, screen, timeout: float, report: dict) -> int:
    """Waits for the command and watches the visible desktop. Returns the exit code."""
    began, focus = time.monotonic(), user32.GetForegroundWindow()
    while True:
        mine = run.pids()
        report["seen"] = [w for w in visible_windows(screen) if w["pid"] in mine]
        now = user32.GetForegroundWindow()
        if now != focus:
            focus, pid = now, owner(now)
            change = {"after_s": round(time.monotonic() - began, 1), "pid": pid, "title": title(now)[:60]}
            report["focus_changes"].append({**change, "ours": pid in mine, "ms_since_input": milliseconds_since_input()})
            if pid in mine:
                report["seen"].append({"pid": pid, "focus": True})
        if report["seen"]:
            return EXIT_SEEN
        code = run.exit_code(wait_ms=15)
        if code is not None:
            return code
        if time.monotonic() - began > timeout:
            return EXIT_TIMEOUT


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--report", required=True, help="JSON file for what was seen")
    parser.add_argument("--log", required=True, help="file for the program's output")
    parser.add_argument("--cwd")
    parser.add_argument("--timeout", type=float, default=900)
    parser.add_argument("--steps", default="[]", help="what to do with the game's window, as JSON")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    options = parser.parse_args()
    command = options.command[1:] if options.command[:1] == ["--"] else options.command
    if not command:
        parser.error("no program given")
    if sys.platform != "win32":
        parser.error("needs Windows")
    try:
        steps = read_steps(options.steps)
    except (ValueError, TypeError) as error:
        parser.error(f"--steps: {error}")

    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # pictures in real pixels
    screen = checked(user32.OpenInputDesktop(0, False, 0x0001 | 0x0040))  # read and enumerate only
    before = {w["window"] for w in visible_windows(screen)}
    report = {"command": command, "ms_since_input": milliseconds_since_input(), "seen": [], "focus_changes": []}
    report |= {"titles": [], "pictures": []}
    run = Run(command, options.cwd, options.log)
    stop, began = threading.Event(), time.monotonic()
    driver = threading.Thread(target=drive, args=(run, steps, report, stop), daemon=True)
    driver.start()
    try:
        code = watch(run, screen, options.timeout, report)
    finally:
        stop.set()
        # First the programs: a picture of a window that no longer answers returns only when the window is gone.
        run.stop()
        driver.join(30)
        if driver.is_alive():
            report["drive_error"] = "the steps did not end with the programs"
        report["desktop_closed"] = run.end()
    report["steps_left"] = steps
    if code == 0 and (steps or "drive_error" in report or any("error" in picture for picture in report["pictures"])):
        code = EXIT_STEPS
    report["new_windows"] = [w for w in visible_windows(screen) if w["window"] not in before]
    report |= {"seconds": round(time.monotonic() - began, 1), "exit": code}
    with open(options.report, "w", encoding="utf-8") as file:
        json.dump(report, file, indent=1)
    if code == EXIT_SEEN:
        print(f"STOPPED: the run was visible: {report['seen']}")
    return code


if __name__ == "__main__":
    sys.exit(main())
