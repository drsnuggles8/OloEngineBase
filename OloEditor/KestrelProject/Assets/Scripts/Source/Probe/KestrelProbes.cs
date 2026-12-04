using System;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel
{
    // Payload of the Kestrel.SetProbeRate command. Mirrors Kestrel::SetProbeRateCommand in
    // Source/Kestrel/Probe/KestrelProbeSystem.h field for field; the module refuses a
    // payload of another size instead of reading the wrong fields.
    [StructLayout(LayoutKind.Sequential)]
    internal struct SetProbeRatePayload
    {
        public ulong Entity;
        public float Rate;
        public uint Reserved;
    }

    /// <summary>
    /// The C# side of the module's probe (issue #1731): the typed command that is the only
    /// way to change a probe, and a reader for the state view that is the only way to see
    /// one. Nothing here writes module state; <see cref="SetRate"/> asks the module to.
    /// </summary>
    public static class KestrelProbes
    {
        public const string SetRateCommand = "Kestrel.SetProbeRate";
        public const string View = "Kestrel.Probes";

        /// <summary>Ask the module to set a probe's rate. The receipt says whether it accepted, and why not.</summary>
        public static CommandReceipt SetRate(ulong probeEntityId, float rate)
        {
            return GameCommands.Submit(SetRateCommand, new SetProbeRatePayload { Entity = probeEntityId, Rate = rate });
        }
    }

    /// <summary>
    /// One read of the Kestrel.Probes view: four column buffers, refreshed with four calls
    /// however many probes there are. Keep one instance and call <see cref="Refresh"/> once
    /// per frame.
    /// </summary>
    // Top level, not nested in KestrelProbes: the engine's script class discovery cannot
    // resolve a nested type yet and aborts Mono on one (fixed by #1945).
    public sealed class KestrelProbeSnapshot
    {
        private ulong[] m_EntityIds;
        private float[] m_Rates;
        private float[] m_Accumulated;
        private uint[] m_Ticks;

        public int Count { get; private set; }
        public ulong Version { get; private set; }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelProbes.View);
            Count = GameState.ReadColumn(KestrelProbes.View, "EntityId", ref m_EntityIds);
            GameState.ReadColumn(KestrelProbes.View, "Rate", ref m_Rates);
            GameState.ReadColumn(KestrelProbes.View, "Accumulated", ref m_Accumulated);
            GameState.ReadColumn(KestrelProbes.View, "Ticks", ref m_Ticks);
        }

        /// <summary>The row of a probe, or -1. Rows are ordered by entity id, so this is a binary search.</summary>
        public int Find(ulong entityId)
        {
            int row = Count > 0 ? Array.BinarySearch(m_EntityIds, 0, Count, entityId) : -1;
            return row >= 0 ? row : -1;
        }

        public ulong EntityIdAt(int row) => m_EntityIds[row];
        public float RateAt(int row) => m_Rates[row];
        public float AccumulatedAt(int row) => m_Accumulated[row];
        public uint TicksAt(int row) => m_Ticks[row];
    }
}
