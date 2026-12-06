using System;
using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// The resort ledger's accounts (issue #1844). Mirrors Kestrel::Ledger::Account in
    /// Source/Kestrel/Ledger/KestrelLedgerTypes.h value for value; the Account column of every
    /// ledger view holds these values. Kestrel-Tests checks that <see cref="Count"/> matches.
    /// </summary>
    public enum LedgerAccount : uint
    {
        Cash,
        FixedAssets,
        AccumulatedDepreciation,
        Loans,
        OwnerCapital,
        PassSales,
        FoodAndBeverage,
        Rental,
        Lodging,
        SkiSchool,
        Concessions,
        OtherRevenue,
        GainOnDisposal,
        Wages,
        Energy,
        Maintenance,
        Snowmaking,
        Grooming,
        Marketing,
        Administration,
        OtherExpense,
        Interest,
        Depreciation,
        LossOnDisposal,
        Count,
    }

    /// <summary>The names of the ledger's state views and their columns.</summary>
    public static class KestrelLedgerViews
    {
        public const string Balances = "Kestrel.LedgerBalances";
        public const string Months = "Kestrel.LedgerMonths";
        public const string Years = "Kestrel.LedgerYears";
    }

    /// <summary>
    /// One read of the Kestrel.LedgerBalances view: every account of every book, in its
    /// natural sign, in minor units of the one currency. Four calls however many books there
    /// are. Keep one instance and call <see cref="Refresh"/> when <see cref="GameState.GetVersion"/>
    /// changes. Nothing here can change a balance; money moves only through module commands.
    /// </summary>
    public sealed class KestrelLedgerBalances
    {
        private ulong[] m_Resorts;
        private ulong[] m_Owners;
        private uint[] m_Accounts;
        private long[] m_Balances;

        public int Count { get; private set; }
        public ulong Version { get; private set; }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelLedgerViews.Balances);
            Count = GameState.ReadColumn(KestrelLedgerViews.Balances, "ResortId", ref m_Resorts);
            GameState.ReadColumn(KestrelLedgerViews.Balances, "OwnerId", ref m_Owners);
            GameState.ReadColumn(KestrelLedgerViews.Balances, "Account", ref m_Accounts);
            GameState.ReadColumn(KestrelLedgerViews.Balances, "Balance", ref m_Balances);
        }

        /// <summary>
        /// The balance of one account of one book, or null when no such book is open. Rows come
        /// in whole books, every account in enum order, so a book is found by stepping over books.
        /// </summary>
        public long? Balance(ulong resort, ulong owner, LedgerAccount account)
        {
            int accounts = (int)LedgerAccount.Count;
            for (int book = 0; book + accounts <= Count; book += accounts)
            {
                if (m_Resorts[book] == resort && m_Owners[book] == owner)
                    return m_Balances[book + (int)account];
            }
            return null;
        }
    }
}
