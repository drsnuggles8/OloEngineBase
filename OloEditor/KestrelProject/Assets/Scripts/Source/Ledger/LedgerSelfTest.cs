using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// The resort ledger's C# self-test (issues #1844, #1751): reads Kestrel.LedgerBalances,
    /// Kestrel.LedgerPeriods and Kestrel.LedgerAccounts every update and records what it saw
    /// for one book. The public fields are the results; Kestrel-Tests asserts on them.
    /// It reads only; it never moves money or derives accounting totals in C#.
    /// </summary>
    public class LedgerSelfTest : Entity
    {
        public ulong Resort = 7;
        public ulong Owner = 1;
        public int TargetFinancialYear = 1950;
        public int TargetMonthYear = 1951;
        public uint TargetMonth = 1;

        public int AccountCount = (int)LedgerAccount.Count;
        public int SeenRows;
        public bool SeenBook;
        public long SeenCash;
        public long SeenWages;
        public long SeenLoans;

        public int SeenMetadataRows;
        public bool PassSalesIsOperatingRevenue;
        public bool InterestIsNonOperatingExpense;
        public bool AccumulatedDepreciationIsCreditNormalAsset;

        public int SeenPeriodRows;
        public bool SeenYearSummary;
        public long YearRevenue;
        public long YearOperatingExpenses;
        public long YearOperatingProfit;
        public long YearInterest;
        public long YearDepreciation;
        public long YearNetProfit;
        public long YearNetCashFlow;
        public long YearCapex;
        public long YearLoanDrawn;
        public long YearLoanRepaid;
        public uint SeenFinancialYearStartMonth;

        public bool SeenMonthSummary;
        public long MonthRevenue;
        public long MonthNetProfit;
        public long MonthNetCashFlow;

        private readonly KestrelLedgerBalances m_Balances = new KestrelLedgerBalances();
        private readonly KestrelLedgerAccounts m_Accounts = new KestrelLedgerAccounts();
        private readonly KestrelLedgerPeriods m_Periods = new KestrelLedgerPeriods();

        void OnUpdate(float ts)
        {
            m_Balances.Refresh();
            SeenRows = m_Balances.Count;
            long? cash = m_Balances.Balance(Resort, Owner, LedgerAccount.Cash);
            SeenBook = cash.HasValue;
            SeenCash = cash ?? 0;
            SeenWages = m_Balances.Balance(Resort, Owner, LedgerAccount.Wages) ?? 0;
            SeenLoans = m_Balances.Balance(Resort, Owner, LedgerAccount.Loans) ?? 0;

            m_Accounts.RefreshIfStale();
            SeenMetadataRows = m_Accounts.Count;
            LedgerAccountMetadata? passMeta = m_Accounts.Metadata(LedgerAccount.PassSales);
            PassSalesIsOperatingRevenue = passMeta.HasValue &&
                                          passMeta.Value.Class == LedgerAccountClass.Revenue &&
                                          !passMeta.Value.DebitNormal &&
                                          passMeta.Value.Operating;
            LedgerAccountMetadata? interestMeta = m_Accounts.Metadata(LedgerAccount.Interest);
            InterestIsNonOperatingExpense = interestMeta.HasValue &&
                                            interestMeta.Value.Class == LedgerAccountClass.Expense &&
                                            interestMeta.Value.DebitNormal &&
                                            !interestMeta.Value.Operating;
            LedgerAccountMetadata? accumDepMeta = m_Accounts.Metadata(LedgerAccount.AccumulatedDepreciation);
            AccumulatedDepreciationIsCreditNormalAsset = accumDepMeta.HasValue &&
                                                         accumDepMeta.Value.Class == LedgerAccountClass.Asset &&
                                                         !accumDepMeta.Value.DebitNormal &&
                                                         !accumDepMeta.Value.Operating;

            m_Periods.Refresh();
            SeenPeriodRows = m_Periods.Count;
            LedgerPeriodSummary? year = m_Periods.YearSummary(Resort, Owner, TargetFinancialYear);
            SeenYearSummary = year.HasValue;
            if (year.HasValue)
            {
                YearRevenue = year.Value.Revenue;
                YearOperatingExpenses = year.Value.OperatingExpenses;
                YearOperatingProfit = year.Value.OperatingProfit;
                YearInterest = year.Value.Interest;
                YearDepreciation = year.Value.Depreciation;
                YearNetProfit = year.Value.NetProfit;
                YearNetCashFlow = year.Value.NetCashFlow;
                YearCapex = year.Value.Capex;
                YearLoanDrawn = year.Value.LoanDrawn;
                YearLoanRepaid = year.Value.LoanRepaid;
                SeenFinancialYearStartMonth = year.Value.FinancialYearStartMonth;
            }
            else
            {
                YearRevenue = 0;
                YearOperatingExpenses = 0;
                YearOperatingProfit = 0;
                YearInterest = 0;
                YearDepreciation = 0;
                YearNetProfit = 0;
                YearNetCashFlow = 0;
                YearCapex = 0;
                YearLoanDrawn = 0;
                YearLoanRepaid = 0;
                SeenFinancialYearStartMonth = 0;
            }

            LedgerPeriodSummary? month = m_Periods.MonthSummary(Resort, Owner, TargetMonthYear, TargetMonth);
            SeenMonthSummary = month.HasValue;
            MonthRevenue = month?.Revenue ?? 0;
            MonthNetProfit = month?.NetProfit ?? 0;
            MonthNetCashFlow = month?.NetCashFlow ?? 0;
        }
    }
}
