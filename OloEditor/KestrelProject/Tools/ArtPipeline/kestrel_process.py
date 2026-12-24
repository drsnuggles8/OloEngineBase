"""Running the art tools on a machine other sessions build and play on (#2147)."""

from __future__ import annotations

import os


def stay_in_background() -> None:
    """Keep this process below normal priority without Windows parking it on the busy efficiency cores.

    A below-normal process without a window counts as background work there and may get a hundredth of the machine
    while the performance cores idle; switching power throttling off for this process is enough. No effect elsewhere.
    """
    if os.name != "nt":
        return
    import ctypes

    class Throttling(ctypes.Structure):
        _fields_ = [("version", ctypes.c_ulong), ("control", ctypes.c_ulong), ("state", ctypes.c_ulong)]

    kernel = ctypes.windll.kernel32
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.SetProcessInformation.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_ulong]
    kernel.SetPriorityClass.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    process, off = kernel.GetCurrentProcess(), Throttling(1, 1, 0)
    kernel.SetPriorityClass(process, 0x4000)  # below normal
    kernel.SetProcessInformation(process, 4, ctypes.byref(off), ctypes.sizeof(off))
