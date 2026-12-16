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
            m_Balances.Refresh();
            Paid = m_Balances.Balance(1, 1, LedgerAccount.Wages) ?? -1;
            if (Step == 0 && lift.Staff == 1 && policy.OnDuty == 1 && policy.Hired == 1 &&
                policy.OperatorLimit == NativeLifts.Automatic && policy.HourlyWage == Paid &&
                HudFormat.LiftDetail(lift).Contains("Staff 1") && NativeLifts.SetOperatorLimit(0).Accepted)
                Step = 1;
            else if (Step == 1 && policy.OperatorLimit == 0 && lift.Staff == 0 && policy.OnDuty == 0 &&
                     lift.Status == LiftStatus.Stopped && lift.StatusCause == LiftCauses.Describe(LiftCause.NoOperators) &&
                     NativeLifts.SetOperatorLimit(NativeLifts.Automatic).Accepted)
                Step = 2;
            else if (Step == 2 && policy.OperatorLimit == NativeLifts.Automatic && lift.Staff == 1 && policy.OnDuty == 1)
                Step = 3;
        }
    }
}
