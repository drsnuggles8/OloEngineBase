using System;
using System.Globalization;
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

    public static class KestrelMoney
    {
        /// <summary>Formats ledger hundredths as whole currency units for player-facing labels.</summary>
        public static string FormatMoney(long minorUnits) =>
            Math.Round(minorUnits / 100m, MidpointRounding.AwayFromZero).ToString("N0", CultureInfo.InvariantCulture);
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

        internal long ReadSliceCash()
        {
            if (GameState.GetVersion(KestrelLedgerViews.Balances) != Version)
                Refresh();
            return Balance(1, 1, LedgerAccount.Cash) ?? 0;
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelLedgerViews.Balances);
            int resorts = GameState.ReadColumn(KestrelLedgerViews.Balances, "ResortId", ref m_Resorts);
            int owners = GameState.ReadColumn(KestrelLedgerViews.Balances, "OwnerId", ref m_Owners);
            int accounts = GameState.ReadColumn(KestrelLedgerViews.Balances, "Account", ref m_Accounts);
            int balances = GameState.ReadColumn(KestrelLedgerViews.Balances, "Balance", ref m_Balances);
            // Only whole books every column holds: a column read short (republished
            // between reads) must not leave rows that index past it.
            int rows = Math.Min(Math.Min(resorts, owners), Math.Min(accounts, balances));
            Count = rows - rows % (int)LedgerAccount.Count;
        }

        /// <summary>
        /// The balance of one account of one book, or null when no such book is open. Rows come
        /// in whole books, every account in enum order, so a book is found by stepping over books.
        /// </summary>
        public long? Balance(ulong resort, ulong owner, LedgerAccount account)
        {
            if ((uint)account >= (uint)LedgerAccount.Count)
                throw new ArgumentOutOfRangeException(nameof(account), account, "not an account of the ledger's chart");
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
