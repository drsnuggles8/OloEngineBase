using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// The resort ledger's C# self-test (issue #1844): reads the Kestrel.LedgerBalances view
    /// every update and records what it saw for one book. The public fields are the results;
    /// Kestrel-Tests asserts on them. It reads only; it never moves money.
    /// </summary>
    public class LedgerSelfTest : Entity
    {
        public ulong Resort = 7;
        public ulong Owner = 1;

        public int AccountCount = (int)LedgerAccount.Count;
        public int SeenRows;
        public bool SeenBook;
        public long SeenCash;
        public long SeenLoans;

        private readonly KestrelLedgerBalances m_Balances = new KestrelLedgerBalances();

        void OnUpdate(float ts)
        {
            m_Balances.Refresh();
            SeenRows = m_Balances.Count;
            long? cash = m_Balances.Balance(Resort, Owner, LedgerAccount.Cash);
            SeenBook = cash.HasValue;
            SeenCash = cash ?? 0;
            SeenLoans = m_Balances.Balance(Resort, Owner, LedgerAccount.Loans) ?? 0;
        }
    }
}
