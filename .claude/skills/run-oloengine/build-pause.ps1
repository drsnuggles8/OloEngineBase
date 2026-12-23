<#
.SYNOPSIS
  Freezes and resumes the process tree of ONE build: the one the calling build-lock.ps1 started.

.DESCRIPTION
  Dot-sourced by build-lock.ps1 (#2158). A GPU timing run needs a quiet CPU, and a build can take
  40 minutes, so the lock freezes its own build while the run measures and resumes it afterwards.
  Nothing is killed, and nothing outside the build is touched.

  WHICH PROCESSES. The lock puts ITSELF into a job object before it starts the build, so every
  process the build ever creates is a member, whatever happens to the parents in between. Membership
  is checked by the kernel on the opened handle, so a recycled pid can never be mistaken for a
  member. A walk over parent pids has neither property.

  WHY A FROZEN BUILD CANNOT BE LEFT BEHIND. Suspending uses a process state change object
  (NtCreateProcessStateChange, Windows 11 / Server 2022 and later): the suspension belongs to the
  HANDLE, and the kernel lifts it when the last handle closes. So however this process ends (killed,
  crashed, signed out), its build runs on. For a lock script that is alive but stuck there is the
  lease: a timer on its own thread resumes the build unless Renew() was called in time.

  NOT FROZEN: processes that serve other programs too (see SharedServers). They fall idle by
  themselves once this build stops asking.
#>

if (-not ('OloBuildPause' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

public sealed class OloBuildPause : IDisposable
{
    [StructLayout(LayoutKind.Sequential)]
    struct UnicodeString { public ushort Length, MaximumLength; public IntPtr Buffer; }

    [StructLayout(LayoutKind.Sequential)]
    struct MemoryStatus
    {
        public uint Length, Load;
        public ulong TotalPhys, AvailPhys, TotalPageFile, AvailPageFile, TotalVirtual, AvailVirtual, AvailExtended;
    }

    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObjectW(IntPtr attributes, string name);
    [DllImport("kernel32", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32", SetLastError = true)] static extern bool IsProcessInJob(IntPtr process, IntPtr job, out bool result);
    [DllImport("kernel32", SetLastError = true)] static extern bool QueryInformationJobObject(IntPtr job, int infoClass, IntPtr info, int length, IntPtr returned);
    [DllImport("kernel32")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool QueryFullProcessImageNameW(IntPtr process, uint flags, char[] name, ref uint size);
    [DllImport("kernel32")] static extern bool GlobalMemoryStatusEx(ref MemoryStatus status);
    [DllImport("ntdll")] static extern int NtCreateProcessStateChange(out IntPtr change, uint access, IntPtr attributes, IntPtr process, ulong reserved);
    [DllImport("ntdll")] static extern int NtChangeProcessState(IntPtr change, IntPtr process, int type, IntPtr info, IntPtr length, ulong reserved);
    [DllImport("ntdll")] static extern int NtQueryInformationProcess(IntPtr process, int infoClass, IntPtr info, int length, out int returned);

    const uint SetInformation = 0x0200, SuspendResume = 0x0800, QueryLimited = 0x1000, GenericAll = 0x10000000;

    // Processes a build starts or talks to that other programs use as well: the PDB server, the C#
    // compiler server, git (its fsmonitor daemon answers the session's own git), a compiler-cache
    // server, console hosts. Freezing one would hang its other clients.
    static readonly HashSet<string> SharedServers = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        { "mspdbsrv", "VBCSCompiler", "git", "sccache", "conhost", "OpenConsole" };

    // A step that talks to the network: a server drops the connection long before a timing run ends.
    static readonly HashSet<string> NetworkSteps = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        { "vcpkg", "git-remote-https", "git-remote-http", "curl", "aria2c", "nuget" };

    sealed class Frozen { public IntPtr Process, Change; public string Name; }

    readonly object gate = new object();
    readonly IntPtr job;
    readonly Dictionary<int, Frozen> frozen = new Dictionary<int, Frozen>();
    readonly int self = Environment.ProcessId;
    Timer timer;
    long leaseEnd;
    string leaseFile;
    string revoke;      // the record of a pause whose lease ended, until it is deleted

    public bool LeaseExpired { get; private set; }
    public int Count { get { lock (gate) { return frozen.Count; } } }

    public OloBuildPause()
    {
        // Prove the primitive on this Windows before a claim relies on it: on an older one the
        // entry point is missing and this throws.
        IntPtr change;
        int status = NtCreateProcessStateChange(out change, GenericAll, IntPtr.Zero, GetCurrentProcess(), 0);
        if (status != 0) throw new InvalidOperationException(string.Format("NtCreateProcessStateChange failed (0x{0:x8})", status));
        CloseHandle(change);
        job = CreateJobObjectW(IntPtr.Zero, null);
        if (job == IntPtr.Zero) throw new InvalidOperationException("CreateJobObject failed: " + Marshal.GetLastWin32Error());
        if (!AssignProcessToJobObject(job, GetCurrentProcess()))
        {
            int error = Marshal.GetLastWin32Error();
            CloseHandle(job);
            throw new InvalidOperationException("AssignProcessToJobObject failed: " + error);
        }
    }

    public static double FreeMemoryGB()
    {
        var status = new MemoryStatus();
        status.Length = (uint)Marshal.SizeOf(typeof(MemoryStatus));
        return GlobalMemoryStatusEx(ref status) ? Math.Round(status.AvailPhys / 1073741824.0, 1) : -1;
    }

    int[] Members()
    {
        for (int capacity = 256; ; capacity *= 2)
        {
            int length = 8 + capacity * IntPtr.Size;
            IntPtr buffer = Marshal.AllocHGlobal(length);
            try
            {
                if (!QueryInformationJobObject(job, 3, buffer, length, IntPtr.Zero))
                {
                    int error = Marshal.GetLastWin32Error();
                    if (error == 234 && capacity < 65536) continue;   // ERROR_MORE_DATA
                    throw new InvalidOperationException("cannot list the build's processes: " + error);
                }
                int count = Marshal.ReadInt32(buffer, 4);
                var pids = new int[count];
                for (int i = 0; i < count; i++) pids[i] = (int)Marshal.ReadIntPtr(buffer, 8 + i * IntPtr.Size);
                return pids;
            }
            finally { Marshal.FreeHGlobal(buffer); }
        }
    }

    static string ImageName(IntPtr process)
    {
        var name = new char[1024];
        uint size = (uint)name.Length;
        return QueryFullProcessImageNameW(process, 0, name, ref size) ? Path.GetFileNameWithoutExtension(new string(name, 0, (int)size)) : "";
    }

    static string CommandLine(IntPtr process)
    {
        int length;
        NtQueryInformationProcess(process, 60, IntPtr.Zero, 0, out length);
        if (length <= 0) return "";
        IntPtr buffer = Marshal.AllocHGlobal(length);
        try
        {
            if (NtQueryInformationProcess(process, 60, buffer, length, out length) != 0) return "";
            var text = (UnicodeString)Marshal.PtrToStructure(buffer, typeof(UnicodeString));
            return text.Length == 0 ? "" : Marshal.PtrToStringUni(text.Buffer, text.Length / 2);
        }
        finally { Marshal.FreeHGlobal(buffer); }
    }

    static bool IsShared(string name, IntPtr process)
    {
        // The .NET SDK can host the compiler server as `dotnet exec ...VBCSCompiler.dll`.
        return SharedServers.Contains(name) ||
               (name.Equals("dotnet", StringComparison.OrdinalIgnoreCase) && CommandLine(process).IndexOf("VBCSCompiler", StringComparison.OrdinalIgnoreCase) >= 0);
    }

    // Why the build cannot be frozen at this moment, or null. Some steps run against a wall clock that
    // keeps going while they are frozen, so they are left to finish: a network transfer, a CMake
    // regenerate (file(DOWNLOAD) runs inside cmake.exe), and CTest's test discovery, whose `cmake -P`
    // kills the test binary and fails the build after DISCOVERY_TIMEOUT.
    static string TimedStep(string name, IntPtr process)
    {
        if (NetworkSteps.Contains(name)) return "a network step (" + name + ")";
        if (name.Equals("cmake", StringComparison.OrdinalIgnoreCase))
        {
            // `cmake -P <target>_discovery.cmake` (CMake 4), OloSuiteDiscovery.cmake, or an older
            // CMake's GoogleTestAddTests.cmake with -D TEST_DISCOVERY_TIMEOUT.
            string line = CommandLine(process);
            if (line.IndexOf("discovery.cmake", StringComparison.OrdinalIgnoreCase) >= 0 || line.IndexOf("DISCOVERY_TIMEOUT", StringComparison.OrdinalIgnoreCase) >= 0)
                return "test discovery (it has a timeout)";
            if (line.IndexOf("--regenerate-during-build", StringComparison.OrdinalIgnoreCase) >= 0)
                return "a CMake regenerate (it may download)";
        }
        return null;
    }

    // "pid:name" of every live member except this process, for the trial and the tests.
    public string[] List()
    {
        var names = new List<string>();
        foreach (int pid in Members())
        {
            if (pid == self) continue;
            IntPtr process = OpenProcess(QueryLimited, false, pid);
            if (process == IntPtr.Zero) continue;
            names.Add(pid + ":" + ImageName(process));
            CloseHandle(process);
        }
        return names.ToArray();
    }

    // Freezes every member that is not frozen yet, until a whole pass finds none: a process that
    // starts another while the pass runs is caught by the next one. All or nothing: when one member
    // cannot be frozen, or a timed step started meanwhile, every member is resumed and this throws.
    // Called again while frozen it renews the lease and catches a newcomer. Returns the count.
    public int Freeze(int leaseSeconds, string deleteWhenLeaseEnds)
    {
        lock (gate)
        {
            LeaseExpired = false;
            leaseFile = deleteWhenLeaseEnds;
            revoke = null;
            leaseEnd = Environment.TickCount64 + leaseSeconds * 1000L;
            if (timer == null) timer = new Timer(_ => CheckLease(), null, 1000, 1000);
            try
            {
                for (int pass = 0, quiet = 0; quiet < 2; pass++)
                {
                    if (pass > 200) throw new InvalidOperationException("the build keeps starting processes");
                    if (FreezePass() == 0) { quiet++; if (quiet < 2) Thread.Sleep(50); } else quiet = 0;
                }
            }
            catch { ThawLocked(); throw; }
            return frozen.Count;
        }
    }

    int FreezePass()
    {
        int added = 0;
        foreach (int pid in Members())
        {
            if (pid == self) continue;
            Frozen known;
            if (frozen.TryGetValue(pid, out known))
            {
                uint code;
                if (GetExitCodeProcess(known.Process, out code) && code == 259) continue;
                Release(known);     // it ended (killed from outside); its pid may belong to a new member
                frozen.Remove(pid);
            }
            IntPtr process = OpenProcess(SetInformation | SuspendResume | QueryLimited, false, pid);
            if (process == IntPtr.Zero)
            {
                int error = Marshal.GetLastWin32Error();
                if (error == 87) continue;      // ERROR_INVALID_PARAMETER: it has ended
                throw new InvalidOperationException("cannot open build process " + pid + ": " + error);
            }
            bool member;
            string name = ImageName(process);
            if (!IsProcessInJob(process, job, out member) || !member || IsShared(name, process)) { CloseHandle(process); continue; }
            string step = TimedStep(name, process);
            if (step != null) { CloseHandle(process); throw new InvalidOperationException(step); }
            IntPtr change;
            int status = NtCreateProcessStateChange(out change, GenericAll, IntPtr.Zero, process, 0);
            if (status == 0)
            {
                status = NtChangeProcessState(change, process, 0, IntPtr.Zero, IntPtr.Zero, 0);
                if (status != 0) CloseHandle(change);
            }
            if (status != 0)
            {
                uint code;
                bool ended = !GetExitCodeProcess(process, out code) || code != 259 || status == unchecked((int)0xC000010A);  // STATUS_PROCESS_IS_TERMINATING
                CloseHandle(process);
                if (ended) continue;
                throw new InvalidOperationException(string.Format("cannot suspend build process {0} ({1}): 0x{2:x8}", pid, name, status));
            }
            frozen[pid] = new Frozen { Process = process, Change = change, Name = name };
            added++;
        }
        return added;
    }

    static void Release(Frozen f)
    {
        NtChangeProcessState(f.Change, f.Process, 1, IntPtr.Zero, IntPtr.Zero, 0);
        CloseHandle(f.Change);      // the close alone resumes too
        CloseHandle(f.Process);
    }

    void ThawLocked()
    {
        foreach (var f in frozen.Values) Release(f);
        frozen.Clear();
        leaseEnd = 0;
        revoke = null;      // the lock script is here, and publishes the state itself
    }

    public void Thaw() { lock (gate) { ThawLocked(); } }

    void CheckLease()
    {
        lock (gate)
        {
            if (leaseEnd != 0 && Environment.TickCount64 >= leaseEnd)
            {
                ThawLocked();
                LeaseExpired = true;
                revoke = leaseFile;
            }
            // The published "paused" record must not outlive the pause: `gpu start` would take the
            // running build for a frozen one. Another program can have the file open, so every tick
            // tries again until it is gone. Nothing may escape a timer thread: it would end the lock script.
            if (string.IsNullOrEmpty(revoke)) return;
            try { File.Delete(revoke); revoke = null; } catch (Exception) { }
        }
    }

    public void Dispose()
    {
        lock (gate)
        {
            ThawLocked();
            if (timer != null) { timer.Dispose(); timer = null; }
        }
        CloseHandle(job);
    }
}
'@
}
