using OloEngine;

namespace Kestrel.UI
{
    // KestrelLiftsHud drives a real script through the same command and view as
    // the player. Wait for each published result before changing the limit.
    public sealed class OperatorCoverageChecks : Entity
    {
        public int Step;
        public long Paid;
        private readonly NativeLifts m_Lifts = new NativeLifts();
        private readonly KestrelLedgerBalances m_Balances = new KestrelLedgerBalances();

        private void OnUpdate(float dt)
        {
            m_Lifts.Refresh(null);
            if (m_Lifts.Rows.Count != 1 || !(m_Lifts.Rows[0] is IOperatorCoverage policy) || policy.FixtureStaffing)
                return;
            ILiftView lift = m_Lifts.Rows[0];
            string detail = HudFormat.LiftDetail(lift);
            m_Balances.Refresh();
            Paid = m_Balances.Balance(1, 1, LedgerAccount.Wages) ?? -1;
            // Seven detail lines fit between the HUD bar and the build dock.
            // Check every publish, including the stop and both recoveries.
            int lines = 1;
            foreach (char c in detail)
                if (c == '\n' && ++lines > 7)
                    return;
            if (Step == 0 && lift.Staff == 1 && policy.OnDuty == 1 && policy.Hired == 1 &&
                policy.OperatorLimit == NativeLifts.Automatic && policy.HourlyWage == Paid &&
                detail.Contains("Staff 1") && detail.Contains("Resort limit auto") &&
                detail.Contains($"Wage {KestrelMoney.FormatMoney(Paid)}/hour") &&
                !KestrelHud.ApplyOperatorKey(lift, KeyCode.PageUp) &&
                KestrelHud.ApplyOperatorKey(lift, KeyCode.PageDown))
                Step = 1;
            else if (Step == 1 && policy.OperatorLimit == 0 && lift.Staff == 0 && policy.OnDuty == 0 &&
                     lift.Status == LiftStatus.Stopped && lift.StatusCause == LiftCauses.Describe(LiftCause.NoOperators) &&
                     detail.Contains("Resort limit 0") && detail.Contains("Home auto") &&
                     !KestrelHud.ApplyOperatorKey(lift, KeyCode.PageDown) &&
                     KestrelHud.ApplyOperatorKey(lift, KeyCode.PageUp))
                Step = 2;
            else if (Step == 2 && policy.OperatorLimit == 1 && lift.Staff == 1 && policy.OnDuty == 1 &&
                     KestrelHud.ApplyOperatorKey(lift, KeyCode.Home))
                Step = 3;
            else if (Step == 3 && policy.OperatorLimit == NativeLifts.Automatic && lift.Staff == 1 && policy.OnDuty == 1)
                Step = 4;
        }
    }
}
