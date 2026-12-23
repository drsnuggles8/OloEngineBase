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
        Research,
        OtherExpense,
        Interest,
        Depreciation,
        LossOnDisposal,
        Count,
    }

    /// <summary>Mirrors Kestrel::Ledger::AccountClass value for value (#1751).</summary>
    public enum LedgerAccountClass : uint
    {
        Asset = 0,
        Liability = 1,
        Equity = 2,
        Revenue = 3,
        Expense = 4,
    }

    /// <summary>Mirrors Kestrel::Ledger::PeriodKind value for value (#1751).</summary>
    public enum LedgerPeriodKind : uint
    {
        Month = 0,
        FinancialYear = 1,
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
        public const string Periods = "Kestrel.LedgerPeriods";
        public const string Accounts = "Kestrel.LedgerAccounts";
        /// <summary>One row, Serial: set only while the views above are one complete publish.</summary>
        public const string Publish = "Kestrel.LedgerPublish";
    }

    /// <summary>One row of Kestrel.LedgerAccounts: static chart-of-accounts metadata from native kAccounts (#1751).</summary>
    public readonly struct LedgerAccountMetadata
    {
        public readonly LedgerAccount Account;
        public readonly LedgerAccountClass Class;
        public readonly bool DebitNormal;
        public readonly bool Operating;

        public LedgerAccountMetadata(LedgerAccount account, LedgerAccountClass accountClass, bool debitNormal, bool operating)
        {
            Account = account;
            Class = accountClass;
            DebitNormal = debitNormal;
            Operating = operating;
        }
    }

    /// <summary>
    /// Typed reader for Kestrel.LedgerAccounts (#1751): reads native account classification,
    /// normal balance side and operating flag without duplicating chart rules in C#.
    /// </summary>
    public sealed class KestrelLedgerAccounts
    {
        private uint[] m_Accounts;
        private uint[] m_Classes;
        private uint[] m_DebitNormal;
        private uint[] m_Operating;

        public int Count { get; private set; }
        public ulong Version { get; private set; }
        public bool Available => Count == (int)LedgerAccount.Count;

        public void RefreshIfStale()
        {
            if (Count == 0 || GameState.GetVersion(KestrelLedgerViews.Accounts) != Version)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelLedgerViews.Accounts);
            int accounts = GameState.ReadColumn(KestrelLedgerViews.Accounts, "Account", ref m_Accounts);
            int classes = GameState.ReadColumn(KestrelLedgerViews.Accounts, "Class", ref m_Classes);
            int debitNormal = GameState.ReadColumn(KestrelLedgerViews.Accounts, "DebitNormal", ref m_DebitNormal);
            int operating = GameState.ReadColumn(KestrelLedgerViews.Accounts, "Operating", ref m_Operating);
            int rows = Math.Min(Math.Min(accounts, classes), Math.Min(debitNormal, operating));
            Count = rows == (int)LedgerAccount.Count ? rows : 0;
        }

        public LedgerAccountMetadata? Metadata(LedgerAccount account)
        {
            if ((uint)account >= (uint)LedgerAccount.Count)
                throw new ArgumentOutOfRangeException(nameof(account), account, "not an account of the ledger's chart");
            int index = (int)account;
            if (index >= Count || m_Accounts[index] != (uint)account)
                return null;
            return new LedgerAccountMetadata(
                account,
                (LedgerAccountClass)m_Classes[index],
                m_DebitNormal[index] != 0,
                m_Operating[index] != 0);
        }
    }

    /// <summary>
    /// One row of Kestrel.LedgerPeriods (#1751, #1753): a monthly or financial-year
    /// summary derived natively by Kestrel::Ledger::Derive. C# performs zero accounting.
    /// </summary>
    public readonly struct LedgerPeriodSummary
    {
        public readonly ulong ResortId;
        public readonly ulong OwnerId;
        public readonly LedgerPeriodKind Kind;
        public readonly int Year;
        public readonly uint Month;
        public readonly uint FinancialYearStartMonth;
        public readonly ulong PostingCount;
        public readonly long Revenue;
        public readonly long OtherIncome;
        public readonly long OperatingExpenses;
        public readonly long Interest;
        public readonly long Depreciation;
        public readonly long LossOnDisposal;
        public readonly long OperatingProfit;
        public readonly long NetProfit;
        public readonly long CashIn;
        public readonly long CashOut;
        public readonly long NetCashFlow;
        public readonly long Capex;
        public readonly long LoanDrawn;
        public readonly long LoanRepaid;
        public readonly long OwnerContributions;
        public readonly bool Clamped;
        /// <summary>Revenue and OperatingExpenses by line, and what else moved the cash (#1866).</summary>
        public readonly LedgerPeriodLines Lines;

        public LedgerPeriodSummary(
            ulong resortId,
            ulong ownerId,
            LedgerPeriodKind kind,
            int year,
            uint month,
            uint financialYearStartMonth,
            ulong postingCount,
            long revenue,
            long otherIncome,
            long operatingExpenses,
            long interest,
            long depreciation,
            long lossOnDisposal,
            long operatingProfit,
            long netProfit,
            long cashIn,
            long cashOut,
            long netCashFlow,
            long capex,
            long loanDrawn,
            long loanRepaid,
            long ownerContributions,
            bool clamped,
            LedgerPeriodLines lines = default)
        {
            ResortId = resortId;
            OwnerId = ownerId;
            Kind = kind;
            Year = year;
            Month = month;
            FinancialYearStartMonth = financialYearStartMonth;
            PostingCount = postingCount;
            Revenue = revenue;
            OtherIncome = otherIncome;
            OperatingExpenses = operatingExpenses;
            Interest = interest;
            Depreciation = depreciation;
            LossOnDisposal = lossOnDisposal;
            OperatingProfit = operatingProfit;
            NetProfit = netProfit;
            CashIn = cashIn;
            CashOut = cashOut;
            NetCashFlow = netCashFlow;
            Capex = capex;
            LoanDrawn = loanDrawn;
            LoanRepaid = loanRepaid;
            OwnerContributions = ownerContributions;
            Clamped = clamped;
            Lines = lines;
        }
    }

    /// <summary>
    /// A period's operating lines and cash bridge, grouped natively (Kestrel::Ledger::OperatingLines).
    /// The three income lines add up to Revenue, the four cost lines to OperatingExpenses, and
    /// OperatingProfit - Interest + BuildingCash + NetBorrowing + OwnerContributions is NetCashFlow.
    /// </summary>
    public readonly struct LedgerPeriodLines
    {
        public readonly long Passes, Food, OtherRevenue;
        public readonly long Wages, LiftCosts, SnowCosts, OtherCosts;
        /// <summary>Gains less losses on demolitions and sales.</summary>
        public readonly long Disposals;
        public readonly long NetBorrowing;
        /// <summary>Negative when more was paid for building than came back.</summary>
        public readonly long BuildingCash;

        public LedgerPeriodLines(long passes, long food, long otherRevenue, long wages, long liftCosts, long snowCosts, long otherCosts,
                                 long disposals, long netBorrowing, long buildingCash)
        {
            Passes = passes;
            Food = food;
            OtherRevenue = otherRevenue;
            Wages = wages;
            LiftCosts = liftCosts;
            SnowCosts = snowCosts;
            OtherCosts = otherCosts;
            Disposals = disposals;
            NetBorrowing = netBorrowing;
            BuildingCash = buildingCash;
        }
    }

    /// <summary>
    /// Typed reader for Kestrel.LedgerPeriods (#1751, #1753). Reads native PeriodSummary rows
    /// guarded by Kestrel.LedgerPublish's atomic serial; never sums, nets or derives accounts in C#.
    /// </summary>
    public sealed class KestrelLedgerPeriods
    {
        private ulong[] m_Resorts;
        private ulong[] m_Owners;
        private uint[] m_Kinds;
        private int[] m_Years;
        private uint[] m_Months;
        private uint[] m_FyStartMonths;
        private ulong[] m_PostingCounts;
        private long[] m_Revenues;
        private long[] m_OtherIncomes;
        private long[] m_OperatingExpenses;
        private long[] m_Interests;
        private long[] m_Depreciations;
        private long[] m_LossesOnDisposal;
        private long[] m_OperatingProfits;
        private long[] m_NetProfits;
        private long[] m_CashIns;
        private long[] m_CashOuts;
        private long[] m_NetCashFlows;
        private long[] m_Capexes;
        private long[] m_LoansDrawn;
        private long[] m_LoansRepaid;
        private long[] m_OwnerContributions;
        private uint[] m_Clamped;
        private static readonly string[] s_LineColumns =
        {
            "Passes", "Food", "OtherRevenue", "Wages", "LiftCosts", "SnowCosts", "OtherCosts", "Disposals", "NetBorrowing", "BuildingCash"
        };
        private readonly long[][] m_Lines = new long[s_LineColumns.Length][];
        private ulong[] m_Serial;
        private ulong m_ReadSerial = TornRead;
        private const ulong TornRead = ulong.MaxValue;

        public int Count { get; private set; }
        public ulong Version { get; private set; }
        public bool Complete { get; private set; }

        public void RefreshIfStale()
        {
            if (m_ReadSerial == TornRead || GameState.GetVersion(KestrelLedgerViews.Periods) != Version || ReadSerial() != m_ReadSerial)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelLedgerViews.Periods);
            ulong serial = ReadSerial();
            int rows = GameState.ReadColumn(KestrelLedgerViews.Periods, "ResortId", ref m_Resorts);
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "OwnerId", ref m_Owners));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "PeriodKind", ref m_Kinds));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Year", ref m_Years));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Month", ref m_Months));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "FinancialYearStartMonth", ref m_FyStartMonths));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "PostingCount", ref m_PostingCounts));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Revenue", ref m_Revenues));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "OtherIncome", ref m_OtherIncomes));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "OperatingExpenses", ref m_OperatingExpenses));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Interest", ref m_Interests));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Depreciation", ref m_Depreciations));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "LossOnDisposal", ref m_LossesOnDisposal));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "OperatingProfit", ref m_OperatingProfits));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "NetProfit", ref m_NetProfits));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "CashIn", ref m_CashIns));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "CashOut", ref m_CashOuts));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "NetCashFlow", ref m_NetCashFlows));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Capex", ref m_Capexes));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "LoanDrawn", ref m_LoansDrawn));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "LoanRepaid", ref m_LoansRepaid));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "OwnerContributions", ref m_OwnerContributions));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, "Clamped", ref m_Clamped));
            for (int i = 0; i < s_LineColumns.Length; ++i)
                rows = Math.Min(rows, GameState.ReadColumn(KestrelLedgerViews.Periods, s_LineColumns[i], ref m_Lines[i]));

            Complete = serial != 0 && ReadSerial() == serial;
            m_ReadSerial = Complete || serial == 0 ? serial : TornRead;
            Count = Complete ? Math.Max(0, rows) : 0;
        }

        private ulong ReadSerial() =>
            GameState.ReadColumn(KestrelLedgerViews.Publish, "Serial", ref m_Serial) == 1 ? m_Serial[0] : 0;

        public LedgerPeriodSummary Row(int index)
        {
            if ((uint)index >= (uint)Count)
                throw new ArgumentOutOfRangeException(nameof(index));
            return new LedgerPeriodSummary(
                m_Resorts[index],
                m_Owners[index],
                (LedgerPeriodKind)m_Kinds[index],
                m_Years[index],
                m_Months[index],
                m_FyStartMonths[index],
                m_PostingCounts[index],
                m_Revenues[index],
                m_OtherIncomes[index],
                m_OperatingExpenses[index],
                m_Interests[index],
                m_Depreciations[index],
                m_LossesOnDisposal[index],
                m_OperatingProfits[index],
                m_NetProfits[index],
                m_CashIns[index],
                m_CashOuts[index],
                m_NetCashFlows[index],
                m_Capexes[index],
                m_LoansDrawn[index],
                m_LoansRepaid[index],
                m_OwnerContributions[index],
                m_Clamped[index] != 0,
                new LedgerPeriodLines(m_Lines[0][index], m_Lines[1][index], m_Lines[2][index], m_Lines[3][index], m_Lines[4][index],
                                      m_Lines[5][index], m_Lines[6][index], m_Lines[7][index], m_Lines[8][index], m_Lines[9][index]));
        }

        public LedgerPeriodSummary? MonthSummary(ulong resort, ulong owner, int year, uint month)
        {
            for (int i = 0; i < Count; ++i)
            {
                if (m_Resorts[i] == resort && m_Owners[i] == owner &&
                    m_Kinds[i] == (uint)LedgerPeriodKind.Month && m_Years[i] == year && m_Months[i] == month)
                    return Row(i);
            }
            return null;
        }

        public LedgerPeriodSummary? YearSummary(ulong resort, ulong owner, int financialYear)
        {
            for (int i = 0; i < Count; ++i)
            {
                if (m_Resorts[i] == resort && m_Owners[i] == owner &&
                    m_Kinds[i] == (uint)LedgerPeriodKind.FinancialYear && m_Years[i] == financialYear)
                    return Row(i);
            }
            return null;
        }
    }

    /// <summary>
    /// One read of the Kestrel.LedgerBalances view: every account of every book, in its
    /// natural sign, in minor units of the one currency. Six calls however many books there
    /// are. Keep one instance and call <see cref="Refresh"/> when <see cref="GameState.GetVersion"/>
    /// changes. Nothing here can change a balance; money moves only through module commands.
    /// </summary>
    public sealed class KestrelLedgerBalances
    {
        private ulong[] m_Resorts;
        private ulong[] m_Owners;
        private uint[] m_Accounts;
        private long[] m_Balances;
        private ulong[] m_Serial;
        // The serial the last read saw: the complete publish it holds, 0 when there
        // was none, or TornRead when the publish changed during the read.
        private ulong m_ReadSerial = TornRead;
        private const ulong TornRead = ulong.MaxValue;

        public int Count { get; private set; }
        public ulong Version { get; private set; }
        /// <summary>True when the last read was one complete publish (its
        /// Kestrel.LedgerPublish serial was set, and the same before and after the read).</summary>
        public bool Complete { get; private set; }

        /// <summary>Read again when the balances view or its publish serial changed, or
        /// when the last read caught a publish half-way. Two native calls otherwise.</summary>
        public void RefreshIfStale()
        {
            if (m_ReadSerial == TornRead || GameState.GetVersion(KestrelLedgerViews.Balances) != Version || ReadSerial() != m_ReadSerial)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelLedgerViews.Balances);
            ulong serial = ReadSerial();
            int resorts = GameState.ReadColumn(KestrelLedgerViews.Balances, "ResortId", ref m_Resorts);
            int owners = GameState.ReadColumn(KestrelLedgerViews.Balances, "OwnerId", ref m_Owners);
            int accounts = GameState.ReadColumn(KestrelLedgerViews.Balances, "Account", ref m_Accounts);
            int balances = GameState.ReadColumn(KestrelLedgerViews.Balances, "Balance", ref m_Balances);
            // A publish that the store refused in part, or one that replaced these
            // views between the reads above, is not a set of balances: hold none.
            Complete = serial != 0 && ReadSerial() == serial;
            m_ReadSerial = Complete || serial == 0 ? serial : TornRead;
            // Only whole books every column holds: a column read short (republished
            // between reads) must not leave rows that index past it.
            int rows = Complete ? Math.Min(Math.Min(resorts, owners), Math.Min(accounts, balances)) : 0;
            Count = rows - rows % (int)LedgerAccount.Count;
        }

        private ulong ReadSerial() =>
            GameState.ReadColumn(KestrelLedgerViews.Publish, "Serial", ref m_Serial) == 1 ? m_Serial[0] : 0;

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
