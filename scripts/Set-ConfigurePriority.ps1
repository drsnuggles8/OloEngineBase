<#
.SYNOPSIS
  Gives a CMake configure and the processes it starts their share of the CPU.

.DESCRIPTION
  vcpkg starts each of its children (7-Zip, cmake, git, the compiler probe) with
  IDLE_PRIORITY_CLASS. On a PC that is building or running a game, idle processes get next to no
  CPU: the same `vcpkg install --dry-run` took 238 s that way and 13 s without it (#2212).

  vcpkg has no switch for it, so the CMake process that called this script goes into a job object
  with a priority limit. Windows then ignores the class a child asks for, and children inherit the
  job. The job limits nothing else: it ends with its last process and kills nothing.

  Windows also keeps a normal-priority process without a window, so everything a background
  session starts, on the efficiency cores. Beside two builds a process got 35 to 57 % of one
  there, and all of a performance core after opting out. The CMake process opts out here, at the
  same priority. Its children do not inherit it. First configures took 72 to 117 s with it and
  101 to 198 s without, four each, alternating.

  Called by cmake/FirstConfigure.cmake, before vcpkg runs. The process it changes is its parent.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class OloConfigurePriority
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

    [StructLayout(LayoutKind.Sequential)]
    private struct PowerThrottling
    {
        public uint Version;
        public uint ControlMask;
        public uint StateMask;
    }

    private const int ProcessPowerThrottling = 4;
    private const uint PROCESS_POWER_THROTTLING_EXECUTION_SPEED = 1;

    [DllImport("kernel32", SetLastError = true)]
    private static extern bool SetProcessInformation(IntPtr process, int infoClass, ref PowerThrottling info, int size);

    public static void UseAllCores(IntPtr process)
    {
        var state = new PowerThrottling { Version = 1, ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED, StateMask = 0 };
        if (!SetProcessInformation(process, ProcessPowerThrottling, ref state, Marshal.SizeOf<PowerThrottling>()))
            throw new Win32Exception();
    }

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
[OloConfigurePriority]::Hold($configure.Handle, [uint32] $configure.PriorityClass)
[OloConfigurePriority]::UseAllCores($configure.Handle)
