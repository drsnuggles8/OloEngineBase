using System;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel
{
    /// <summary>Mirrors Kestrel::Economy::PassKind value for value (#1751, E-03).</summary>
    public enum KestrelPassKind : uint
    {
        Day = 0,
        Season = 1,
    }

    /// <summary>Mirrors Kestrel::Economy::DistressMode value for value (#1751, AUD-11).</summary>
    public enum KestrelDistressMode : uint
    {
        Off = 0,
        Soft = 1,
    }

    /// <summary>Mirrors Kestrel::Economy::DistressStage value for value (#1751, AUD-11).</summary>
    public enum KestrelDistressStage : uint
    {
        Healthy = 0,
        Illiquid = 1,
        Restructuring = 2,
    }

    public static class KestrelEconomyViews
    {
        public const string PassProducts = "Kestrel.PassProducts";
        public const string Demand = "Kestrel.Demand";
        public const string Loans = "Kestrel.Loans";
        public const string Outlook = "Kestrel.GuestOutlook";
    }

    public static class KestrelEconomyCommands
    {
        public const string SetPassPrice = "Kestrel.SetPassPrice";
        public const string DrawLoan = "Kestrel.DrawLoan";
        public const string RepayLoan = "Kestrel.RepayLoan";
        public const string SetDistressMode = "Kestrel.SetDistressMode";

        [StructLayout(LayoutKind.Sequential)]
        public readonly struct SetPassPricePayload
        {
            public readonly ulong ProductKey;
            public readonly long Price;

            public SetPassPricePayload(ulong productKey, long priceMinorUnits)
            {
                ProductKey = productKey;
                Price = priceMinorUnits;
            }
        }

        [StructLayout(LayoutKind.Sequential)]
        public readonly struct DrawLoanPayload
        {
            public readonly ulong ProductKey;
            public readonly long Principal;

            public DrawLoanPayload(ulong productKey, long principalMinorUnits)
            {
                ProductKey = productKey;
                Principal = principalMinorUnits;
            }
        }

        [StructLayout(LayoutKind.Sequential)]
        public readonly struct RepayLoanPayload
        {
            public readonly ulong LoanId;
            public readonly long Amount;

            public RepayLoanPayload(ulong loanId, long amountMinorUnits)
            {
                LoanId = loanId;
                Amount = amountMinorUnits;
            }
        }

        [StructLayout(LayoutKind.Sequential)]
        public readonly struct SetDistressModePayload
        {
            public readonly uint Mode;
            public readonly uint Reserved;

            public SetDistressModePayload(KestrelDistressMode mode)
            {
                Mode = (uint)mode;
                Reserved = 0;
            }
        }

        public static CommandReceipt SubmitPassPrice(ulong productKey, long priceMinorUnits) =>
            GameCommands.Submit(SetPassPrice, new SetPassPricePayload(productKey, priceMinorUnits));

        public static CommandReceipt SubmitDrawLoan(ulong productKey, long principalMinorUnits) =>
            GameCommands.Submit(DrawLoan, new DrawLoanPayload(productKey, principalMinorUnits));

        public static CommandReceipt SubmitRepayLoan(ulong loanId, long amountMinorUnits) =>
            GameCommands.Submit(RepayLoan, new RepayLoanPayload(loanId, amountMinorUnits));

        public static CommandReceipt SubmitDistressMode(KestrelDistressMode mode) =>
            GameCommands.Submit(SetDistressMode, new SetDistressModePayload(mode));
    }

    public readonly struct PassProductViewRow
    {
        public readonly ulong ProductKey;
        public readonly KestrelPassKind Kind;
        public readonly long DefaultPrice;
        public readonly long ReferencePrice;
        public readonly long EffectivePrice;
        public readonly bool HasCustomPrice;
        public readonly uint ExpectedVisitsPerSeason;
        public readonly uint ElasticityBasisPoints;
        public readonly ulong SoldToday;
        public readonly long RevenueToday;

        public PassProductViewRow(
            ulong productKey,
            KestrelPassKind kind,
            long defaultPrice,
            long referencePrice,
            long effectivePrice,
            bool hasCustomPrice,
            uint expectedVisitsPerSeason,
            uint elasticityBasisPoints,
            ulong soldToday,
            long revenueToday)
        {
            ProductKey = productKey;
            Kind = kind;
            DefaultPrice = defaultPrice;
            ReferencePrice = referencePrice;
            EffectivePrice = effectivePrice;
            HasCustomPrice = hasCustomPrice;
            ExpectedVisitsPerSeason = expectedVisitsPerSeason;
            ElasticityBasisPoints = elasticityBasisPoints;
            SoldToday = soldToday;
            RevenueToday = revenueToday;
        }
    }

    public sealed class KestrelPassProducts
    {
        private ulong[] m_Keys;
        private uint[] m_Kinds;
        private long[] m_Defaults;
        private long[] m_References;
        private long[] m_Effective;
        private uint[] m_Custom;
        private uint[] m_Visits;
        private uint[] m_Elasticity;
        private ulong[] m_Sold;
        private long[] m_Revenue;

        public int Count { get; private set; }
        public ulong Version { get; private set; }

        public void RefreshIfStale()
        {
            if (GameState.GetVersion(KestrelEconomyViews.PassProducts) != Version)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelEconomyViews.PassProducts);
            int rows = GameState.ReadColumn(KestrelEconomyViews.PassProducts, "ProductKey", ref m_Keys);
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "Kind", ref m_Kinds));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "DefaultPrice", ref m_Defaults));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "ReferencePrice", ref m_References));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "EffectivePrice", ref m_Effective));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "HasCustomPrice", ref m_Custom));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "ExpectedVisitsPerSeason", ref m_Visits));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "ElasticityBasisPoints", ref m_Elasticity));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "SoldToday", ref m_Sold));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.PassProducts, "RevenueToday", ref m_Revenue));
            Count = Math.Max(0, rows);
        }

        public PassProductViewRow Row(int index)
        {
            if ((uint)index >= (uint)Count)
                throw new ArgumentOutOfRangeException(nameof(index));
            return new PassProductViewRow(
                m_Keys[index],
                (KestrelPassKind)m_Kinds[index],
                m_Defaults[index],
                m_References[index],
                m_Effective[index],
                m_Custom[index] != 0,
                m_Visits[index],
                m_Elasticity[index],
                m_Sold[index],
                m_Revenue[index]);
        }
    }

    public readonly struct DemandViewSnapshot
    {
        public readonly bool Present;
        public readonly ulong CandidatesToday;
        public readonly ulong VisitingToday;
        public readonly ulong ChoseNotToVisitToday;
        public readonly ulong ReturningPool;
        public readonly ulong ReturningVisitorsToday;
        public readonly ulong ActiveSeasonPassHolders;
        public readonly ulong SeasonPassVisitorsToday;
        /// <summary>Today's candidates who would have to buy a day pass.</summary>
        public readonly ulong DayPassAskedToday;
        public readonly int SnowModifierPoints;
        public readonly int WeatherModifierPoints;
        public readonly uint WeekdayBasisPoints;
        public readonly uint SeasonBasisPoints;
        public readonly KestrelDistressMode DistressMode;
        public readonly KestrelDistressStage DistressStage;
        public readonly uint ConsecutiveDistressMonths;
        public readonly long DistressAssistanceUsed;
        public readonly long DistressAssistanceRemaining;
        public readonly long UnpostedSeasonRevenue;

        public DemandViewSnapshot(
            bool present,
            ulong candidatesToday,
            ulong visitingToday,
            ulong choseNotToVisitToday,
            ulong returningPool,
            ulong returningVisitorsToday,
            ulong activeSeasonPassHolders,
            ulong seasonPassVisitorsToday,
            ulong dayPassAskedToday,
            int snowModifierPoints,
            int weatherModifierPoints,
            uint weekdayBasisPoints,
            uint seasonBasisPoints,
            KestrelDistressMode distressMode,
            KestrelDistressStage distressStage,
            uint consecutiveDistressMonths,
            long distressAssistanceUsed,
            long distressAssistanceRemaining,
            long unpostedSeasonRevenue)
        {
            Present = present;
            CandidatesToday = candidatesToday;
            VisitingToday = visitingToday;
            ChoseNotToVisitToday = choseNotToVisitToday;
            ReturningPool = returningPool;
            ReturningVisitorsToday = returningVisitorsToday;
            ActiveSeasonPassHolders = activeSeasonPassHolders;
            SeasonPassVisitorsToday = seasonPassVisitorsToday;
            DayPassAskedToday = dayPassAskedToday;
            SnowModifierPoints = snowModifierPoints;
            WeatherModifierPoints = weatherModifierPoints;
            WeekdayBasisPoints = weekdayBasisPoints;
            SeasonBasisPoints = seasonBasisPoints;
            DistressMode = distressMode;
            DistressStage = distressStage;
            ConsecutiveDistressMonths = consecutiveDistressMonths;
            DistressAssistanceUsed = distressAssistanceUsed;
            DistressAssistanceRemaining = distressAssistanceRemaining;
            UnpostedSeasonRevenue = unpostedSeasonRevenue;
        }
    }

    /// <summary>What the player can plan by (#2293): roughly how many guests to expect (0 when nobody can
    /// come), how many the open lifts keep moving in a day without a long queue, the lift where they wait
    /// longest (0 for none), and word of mouth: the share of the region that thinks of coming, and where
    /// what the last day's guests told moves it.</summary>
    public sealed class KestrelOutlook
    {
        private ulong[] m_Value;
        private uint[] m_Small;
        private int[] m_Signed;

        public ulong Version { get; private set; }
        public ulong TomorrowLow { get; private set; }
        public ulong TomorrowHigh { get; private set; }
        public ulong SaturdayLow { get; private set; }
        public ulong SaturdayHigh { get; private set; }
        public ulong GuestsADay { get; private set; }
        public ulong BottleneckLift { get; private set; }
        public uint BottleneckWaitSeconds { get; private set; }
        public uint KnownBasisPoints { get; private set; }
        public uint ToldBasisPoints { get; private set; }
        public int KnownChange { get; private set; }
        public GuestComplaint TopComplaint { get; private set; }
        public ulong TopComplaintGuests { get; private set; }
        public ulong GuestsWhoTold { get; private set; }

        public void RefreshIfStale()
        {
            ulong version = GameState.GetVersion(KestrelEconomyViews.Outlook);
            if (version == Version)
                return;
            Version = version;
            TomorrowLow = Read("TomorrowLow");
            TomorrowHigh = Read("TomorrowHigh");
            SaturdayLow = Read("SaturdayLow");
            SaturdayHigh = Read("SaturdayHigh");
            GuestsADay = Read("GuestsADay");
            BottleneckLift = Read("BottleneckLift");
            BottleneckWaitSeconds = ReadSmall("BottleneckWaitSeconds");
            KnownBasisPoints = ReadSmall("KnownBasisPoints");
            ToldBasisPoints = ReadSmall("ToldBasisPoints");
            KnownChange = GameState.ReadColumn(KestrelEconomyViews.Outlook, "KnownChange", ref m_Signed) == 1 ? m_Signed[0] : 0;
            TopComplaint = (GuestComplaint)ReadSmall("TopComplaint");
            TopComplaintGuests = Read("TopComplaintGuests");
            GuestsWhoTold = Read("GuestsWhoTold");
        }

        private uint ReadSmall(string column) =>
            GameState.ReadColumn(KestrelEconomyViews.Outlook, column, ref m_Small) == 1 ? m_Small[0] : 0;

        private ulong Read(string column) =>
            GameState.ReadColumn(KestrelEconomyViews.Outlook, column, ref m_Value) == 1 ? m_Value[0] : 0;
    }

    public sealed class KestrelDemand
    {
        private uint[] m_Present;
        private ulong[] m_Candidates;
        private ulong[] m_Visiting;
        private ulong[] m_NotVisiting;
        private ulong[] m_ReturningPool;
        private ulong[] m_ReturningToday;
        private ulong[] m_SeasonHolders;
        private ulong[] m_SeasonToday;
        private ulong[] m_AskedToday;
        private int[] m_Snow;
        private int[] m_Weather;
        private uint[] m_Weekday;
        private uint[] m_Season;
        private uint[] m_DistressMode;
        private uint[] m_DistressStage;
        private uint[] m_DistressMonths;
        private long[] m_AssistanceUsed;
        private long[] m_AssistanceRemaining;
        private long[] m_UnpostedSeason;

        public ulong Version { get; private set; }
        public DemandViewSnapshot? Current { get; private set; }

        public void RefreshIfStale()
        {
            if (GameState.GetVersion(KestrelEconomyViews.Demand) != Version)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelEconomyViews.Demand);
            if (GameState.ReadColumn(KestrelEconomyViews.Demand, "Present", ref m_Present) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "CandidatesToday", ref m_Candidates) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "VisitingToday", ref m_Visiting) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "ChoseNotToVisitToday", ref m_NotVisiting) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "ReturningPool", ref m_ReturningPool) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "ReturningVisitorsToday", ref m_ReturningToday) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "ActiveSeasonPassHolders", ref m_SeasonHolders) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "SeasonPassVisitorsToday", ref m_SeasonToday) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "DayPassAskedToday", ref m_AskedToday) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "SnowModifierPoints", ref m_Snow) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "WeatherModifierPoints", ref m_Weather) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "WeekdayBasisPoints", ref m_Weekday) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "SeasonBasisPoints", ref m_Season) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "DistressMode", ref m_DistressMode) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "DistressStage", ref m_DistressStage) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "ConsecutiveDistressMonths", ref m_DistressMonths) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "DistressAssistanceUsed", ref m_AssistanceUsed) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "DistressAssistanceRemaining", ref m_AssistanceRemaining) != 1 ||
                GameState.ReadColumn(KestrelEconomyViews.Demand, "UnpostedSeasonRevenue", ref m_UnpostedSeason) != 1)
            {
                Current = null;
                return;
            }
            Current = new DemandViewSnapshot(
                m_Present[0] != 0,
                m_Candidates[0],
                m_Visiting[0],
                m_NotVisiting[0],
                m_ReturningPool[0],
                m_ReturningToday[0],
                m_SeasonHolders[0],
                m_SeasonToday[0],
                m_AskedToday[0],
                m_Snow[0],
                m_Weather[0],
                m_Weekday[0],
                m_Season[0],
                (KestrelDistressMode)m_DistressMode[0],
                (KestrelDistressStage)m_DistressStage[0],
                m_DistressMonths[0],
                m_AssistanceUsed[0],
                m_AssistanceRemaining[0],
                m_UnpostedSeason[0]);
        }
    }

    public readonly struct LoanViewRow
    {
        public readonly ulong LoanId;
        public readonly ulong ProductKey;
        public readonly long Principal;
        public readonly long OriginalPrincipal;
        public readonly uint AnnualInterestBasisPoints;
        public readonly uint TermMonths;
        public readonly uint MonthsElapsed;
        public readonly int OriginatedYear;
        public readonly uint OriginatedMonth;
        public readonly bool DistressFacility;

        public LoanViewRow(
            ulong loanId,
            ulong productKey,
            long principal,
            long originalPrincipal,
            uint annualInterestBasisPoints,
            uint termMonths,
            uint monthsElapsed,
            int originatedYear,
            uint originatedMonth,
            bool distressFacility)
        {
            LoanId = loanId;
            ProductKey = productKey;
            Principal = principal;
            OriginalPrincipal = originalPrincipal;
            AnnualInterestBasisPoints = annualInterestBasisPoints;
            TermMonths = termMonths;
            MonthsElapsed = monthsElapsed;
            OriginatedYear = originatedYear;
            OriginatedMonth = originatedMonth;
            DistressFacility = distressFacility;
        }
    }

    public sealed class KestrelLoans
    {
        private ulong[] m_LoanIds;
        private ulong[] m_Products;
        private long[] m_Principals;
        private long[] m_Originals;
        private uint[] m_Rates;
        private uint[] m_Terms;
        private uint[] m_Elapsed;
        private int[] m_Years;
        private uint[] m_Months;
        private uint[] m_Distress;

        public int Count { get; private set; }
        public ulong Version { get; private set; }

        public void RefreshIfStale()
        {
            if (GameState.GetVersion(KestrelEconomyViews.Loans) != Version)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(KestrelEconomyViews.Loans);
            int rows = GameState.ReadColumn(KestrelEconomyViews.Loans, "LoanId", ref m_LoanIds);
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "ProductKey", ref m_Products));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "Principal", ref m_Principals));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "OriginalPrincipal", ref m_Originals));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "AnnualInterestBasisPoints", ref m_Rates));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "TermMonths", ref m_Terms));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "MonthsElapsed", ref m_Elapsed));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "OriginatedYear", ref m_Years));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "OriginatedMonth", ref m_Months));
            rows = Math.Min(rows, GameState.ReadColumn(KestrelEconomyViews.Loans, "DistressFacility", ref m_Distress));
            Count = Math.Max(0, rows);
        }

        public LoanViewRow Row(int index)
        {
            if ((uint)index >= (uint)Count)
                throw new ArgumentOutOfRangeException(nameof(index));
            return new LoanViewRow(
                m_LoanIds[index],
                m_Products[index],
                m_Principals[index],
                m_Originals[index],
                m_Rates[index],
                m_Terms[index],
                m_Elapsed[index],
                m_Years[index],
                m_Months[index],
                m_Distress[index] != 0);
        }
    }

    /// <summary>
    /// Diagnostic script attachable in OloEditor (#1751) to inspect the resort's
    /// published finance, pass, demand and loan state views through the typed C#
    /// readers without performing any accounting in C#.
    /// </summary>
    public sealed class EconomyLiveProbe : Entity
    {
        private const ulong ResortId = 1;
        private const ulong OwnerId = 1;

        private readonly KestrelLedgerBalances m_Balances = new KestrelLedgerBalances();
        private readonly KestrelLedgerAccounts m_Accounts = new KestrelLedgerAccounts();
        private readonly KestrelLedgerPeriods m_Periods = new KestrelLedgerPeriods();
        private readonly KestrelPassProducts m_Passes = new KestrelPassProducts();
        private readonly KestrelDemand m_Demand = new KestrelDemand();
        private readonly KestrelLoans m_Loans = new KestrelLoans();
        private string m_LastLogged;

        void OnUpdate(float ts)
        {
            m_Balances.RefreshIfStale();
            m_Accounts.RefreshIfStale();
            m_Periods.RefreshIfStale();
            m_Passes.RefreshIfStale();
            m_Demand.RefreshIfStale();
            m_Loans.RefreshIfStale();

            long cash = m_Balances.Balance(ResortId, OwnerId, LedgerAccount.Cash) ?? 0;
            long loans = m_Balances.Balance(ResortId, OwnerId, LedgerAccount.Loans) ?? 0;
            LedgerAccountMetadata? passMeta = m_Accounts.Metadata(LedgerAccount.PassSales);
            LedgerAccountMetadata? interestMeta = m_Accounts.Metadata(LedgerAccount.Interest);

            long dayPrice = -1;
            ulong daySold = 0;
            long seasonPrice = -1;
            ulong seasonSold = 0;
            for (int i = 0; i < m_Passes.Count; ++i)
            {
                PassProductViewRow row = m_Passes.Row(i);
                if (row.Kind == KestrelPassKind.Day && dayPrice < 0)
                {
                    dayPrice = row.EffectivePrice;
                    daySold = row.SoldToday;
                }
                else if (row.Kind == KestrelPassKind.Season && seasonPrice < 0)
                {
                    seasonPrice = row.EffectivePrice;
                    seasonSold = row.SoldToday;
                }
            }

            LedgerPeriodSummary? latestYear = null;
            LedgerPeriodSummary? latestMonth = null;
            for (int i = 0; i < m_Periods.Count; ++i)
            {
                LedgerPeriodSummary row = m_Periods.Row(i);
                if (row.ResortId != ResortId || row.OwnerId != OwnerId)
                    continue;
                if (row.Kind == LedgerPeriodKind.FinancialYear)
                    latestYear = row;
                else if (row.Kind == LedgerPeriodKind.Month)
                    latestMonth = row;
            }

            DemandViewSnapshot? d = m_Demand.Current;
            string line =
                $"[Kestrel.LiveFinance] Accounts={m_Accounts.Count} PassSalesClass={passMeta?.Class} InterestOperating={interestMeta?.Operating} " +
                $"Periods={m_Periods.Count} Cash={cash} ({KestrelMoney.FormatMoney(cash)}) Loans={loans} LoanRows={m_Loans.Count} " +
                $"LatestMonth={latestMonth?.Year ?? 0}-{latestMonth?.Month ?? 0}[Rev={latestMonth?.Revenue ?? 0} OpExp={latestMonth?.OperatingExpenses ?? 0} Int={latestMonth?.Interest ?? 0} NetProfit={latestMonth?.NetProfit ?? 0} NetCash={latestMonth?.NetCashFlow ?? 0} Drawn={latestMonth?.LoanDrawn ?? 0}] " +
                $"LatestFY={latestYear?.Year ?? 0}[Rev={latestYear?.Revenue ?? 0} OpExp={latestYear?.OperatingExpenses ?? 0} Int={latestYear?.Interest ?? 0} NetProfit={latestYear?.NetProfit ?? 0} NetCash={latestYear?.NetCashFlow ?? 0}] " +
                $"DayPass={dayPrice}(sold={daySold}) SeasonPass={seasonPrice}(sold={seasonSold}) " +
                $"Candidates={d?.CandidatesToday ?? 0} Visiting={d?.VisitingToday ?? 0} NoVisit={d?.ChoseNotToVisitToday ?? 0} ReturningPool={d?.ReturningPool ?? 0} Distress={d?.DistressMode}:{d?.DistressStage}";
            if (line != m_LastLogged)
            {
                m_LastLogged = line;
                Debug.Log(line);
            }
        }
    }
}
