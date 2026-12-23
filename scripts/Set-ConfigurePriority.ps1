<#
.SYNOPSIS
  Makes every process a CMake configure starts run at the configure's own priority.

.DESCRIPTION
  vcpkg starts each of its children (7-Zip, cmake, git, the compiler probe) with
  IDLE_PRIORITY_CLASS. On a PC that is building or running a game, idle processes get next to no
  CPU: the same `vcpkg install --dry-run` took 238 s that way and 13 s without it (#2212).

  vcpkg has no switch for it, so the CMake process that called this script goes into a job object
  with a priority limit. Windows then ignores the class a child asks for, and children inherit the
  job. The job limits nothing else: it ends with its last process and kills nothing.

  Called by cmake/FirstConfigure.cmake, before vcpkg runs. The process it changes is its parent.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class OloPriorityJob
{
    [StructLayout(LayoutKind.Sequential)]
    private struct BasicLimits
    {
        public long PerProcessUserTimeLimit;
        public long PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize;
        public UIntPtr MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass;
        public uint SchedulingClass;
    }

    private const int JobObjectBasicLimitInformation = 2;
    private const uint JOB_OBJECT_LIMIT_PRIORITY_CLASS = 0x20;

    [DllImport("kernel32", SetLastError = true)]
    private static extern IntPtr CreateJobObjectW(IntPtr attributes, IntPtr name);
    [DllImport("kernel32", SetLastError = true)]
    private static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref BasicLimits info, int size);
    [DllImport("kernel32", SetLastError = true)]
    private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);

    public static void Hold(IntPtr process, uint priorityClass)
    {
        // The handle is left to this process's exit; the job lives on in its members.
        IntPtr job = CreateJobObjectW(IntPtr.Zero, IntPtr.Zero);
        if (job == IntPtr.Zero)
            throw new Win32Exception();
        var limits = new BasicLimits { LimitFlags = JOB_OBJECT_LIMIT_PRIORITY_CLASS, PriorityClass = priorityClass };
        if (!SetInformationJobObject(job, JobObjectBasicLimitInformation, ref limits, Marshal.SizeOf<BasicLimits>()))
            throw new Win32Exception();
        if (!AssignProcessToJobObject(job, process))
            throw new Win32Exception();
    }
}
'@

$configure = (Get-Process -Id $PID).Parent
if (-not $configure) { throw 'the process that started this script is gone' }
[OloPriorityJob]::Hold($configure.Handle, [uint32] $configure.PriorityClass)
