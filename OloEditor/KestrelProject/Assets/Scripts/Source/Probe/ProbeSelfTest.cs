using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// The probe's C# self-test (issue #1731), and the smallest complete example of how a
    /// script talks to the native game module: it submits commands and reads a state view,
    /// and never writes module state. Attach it to an entity that has a KestrelProbeComponent.
    ///
    /// On create it asks for an invalid rate (and records that the module refused it, with a
    /// reason) and then for <see cref="RequestedRate"/>. Every update it reads the
    /// Kestrel.Probes view and records what it saw for its own entity. The public fields are
    /// the results: the editor shows them and Kestrel-Tests asserts on them.
    /// </summary>
    public class ProbeSelfTest : Entity
    {
        public float RequestedRate = 5.0f;

        // What the generated, read-only component class reported at create.
        public bool HasProbe;
        public float AuthoredRate;

        // The two submissions made at create.
        public bool InvalidRefused;
        public bool InvalidRefusalExplained;
        public bool ValidAccepted;

        // What the state view said for this entity at the latest update.
        public int SeenRows;
        public bool SeenSelf;
        public float SeenRate;
        public float SeenAccumulated;
        public int SeenTicks;
        // 0 Unknown, 1 Queued, 2 Applied, 3 Refused: where the valid command stands.
        public int ValidStatus;

        private readonly KestrelProbeSnapshot m_Probes = new KestrelProbeSnapshot();
        private ulong m_ValidCommandId;
        private int m_Updates;
        private bool m_Reported;

        void OnCreate()
        {
            HasProbe = HasComponent<KestrelProbeComponent>();
            if (HasProbe)
                AuthoredRate = GetComponent<KestrelProbeComponent>().Rate;

            CommandReceipt invalid = KestrelProbes.SetRate(ID, -1.0f);
            InvalidRefused = !invalid.Accepted;
            InvalidRefusalExplained = !string.IsNullOrEmpty(invalid.Reason) && invalid.Reason.Contains("between");

            CommandReceipt valid = KestrelProbes.SetRate(ID, RequestedRate);
            ValidAccepted = valid.Accepted;
            m_ValidCommandId = valid.Id;
        }

        void OnUpdate(float ts)
        {
            ValidStatus = (int)GameCommands.GetStatus(m_ValidCommandId);

            m_Probes.Refresh();
            SeenRows = m_Probes.Count;
            int row = m_Probes.Find(ID);
            SeenSelf = row >= 0;
            if (!SeenSelf)
            {
                Report();
                return;
            }
            SeenRate = m_Probes.RateAt(row);
            SeenAccumulated = m_Probes.AccumulatedAt(row);
            SeenTicks = (int)m_Probes.TicksAt(row);
            Report();
        }

        // One line in the log when the round trip is complete, so a run of the editor,
        // the runtime or the server shows the module working; one warning if it never is.
        private void Report()
        {
            if (m_Reported)
                return;
            bool complete = InvalidRefused && InvalidRefusalExplained && ValidStatus == (int)CommandStatus.Applied &&
                            SeenSelf && SeenTicks > 0 && System.Math.Abs(SeenRate - RequestedRate) < 1.0e-4f;
            if (complete)
            {
                m_Reported = true;
                Debug.Log($"[ProbeSelfTest] OK: invalid rate refused with a reason, rate {SeenRate} applied by the module, " +
                          $"view read back {SeenRows} row(s), ticks {SeenTicks}, accumulated {SeenAccumulated}");
            }
            else if (++m_Updates == 120)
            {
                m_Reported = true;
                Debug.LogWarning($"[ProbeSelfTest] INCOMPLETE after 120 updates: refused={InvalidRefused} " +
                                 $"explained={InvalidRefusalExplained} status={ValidStatus} seen={SeenSelf} ticks={SeenTicks} rate={SeenRate}");
            }
        }
    }
}
