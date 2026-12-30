using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    // The HUD's state view over the native module (#1976, #1989): every value comes
    // from a published state view, and a value no view holds is null, never a
    // default the game did not produce. Commands are the only way out.
    internal sealed class NativeResort : IResortStateView, IResortCommands, IResortProblems, IDemandView, IBusinessToday
    {
        private const string ClockView = "Kestrel.Clock";
        private const string WeatherStateView = "Kestrel.Weather";
        private const string SiteView = "Kestrel.ConstructionSite";
        private const string GuestsView = "Kestrel.Guests";
        private const string SkiSchoolStateView = "Kestrel.SkiSchool";
        private const string SetSpeedCommand = "Kestrel.SetSimulationSpeed";
        private const string AdvanceToCommand = "Kestrel.AdvanceTo";

        // Matches ClockStopReason in KestrelClockComponent.h.
        private enum ClockStopKind : uint
        {
            None,
            Target,
            Event,
            Cancelled,
            MonthCloseFailed
        }

        [StructLayout(LayoutKind.Sequential)]
        private readonly struct SetSpeedPayload
        {
            public readonly uint Speed;
            public readonly uint StopMask;
            public readonly uint Borrowed; // no: the player chose it

            public SetSpeedPayload(SimSpeed speed)
            {
                Speed = (uint)speed;
                // The season's end stops the clock once, for the page that says how it went (#2179).
                StopMask = ClockEvents.Bit(ClockEvent.SkiSeasonClose);
                Borrowed = 0;
            }
        }

        private sealed class PlacedBuilding : IBuildingView
        {
            public BuildingRecord Record;
            public NativeResort Owner;
            public ulong Id => Record.Id;
            public string Name => Record.Name;
            public long BuildCost => Record.Cost;
            public Vector3 Center => Record.Center;
            public Vector3 Size => Record.Size;
            public ResortDate? Built => Owner.Calendar?.DateOf(Record.BuiltAt);
            public BuildingLifecycle? Lifecycle =>
                Record.Lifecycle <= (uint)BuildingLifecycle.Open ? (BuildingLifecycle)Record.Lifecycle : (BuildingLifecycle?)null;
            public BuildingClosures Closures => (BuildingClosures)Record.Closures;
            public (int Opens, int Closes)? OperatingHours => null;
        }

        private readonly Func<long?> m_MoneyOverride;
        private readonly Func<ulong, CommandStatus> m_Status;
        private readonly Func<ulong, string> m_RefusalReason;
        private readonly KestrelLedgerBalances m_Ledger = new KestrelLedgerBalances();
        private readonly ConstructionView m_Construction = new ConstructionView();
        private readonly NativeLifts m_Lifts = new NativeLifts();
        private WeatherView? m_Weather;
        private readonly BuildToolCatalog m_Names = new BuildToolCatalog(
            () => GameContent.Revision,
            () => (BuildingCatalog.Load(out string problem), problem));
        private readonly List<(ulong Id, bool Advance)> m_Pending = new List<(ulong, bool)>();
        private readonly List<IBuildingView> m_Buildings = new List<IBuildingView>();
        private readonly Dictionary<ulong, PlacedBuilding> m_ById = new Dictionary<ulong, PlacedBuilding>();
        private ulong m_ViewVersion;
        private long m_ConstructionVersion = -1;
        private ulong m_SiteVersion = ulong.MaxValue;
        private (ulong Resort, ulong Owner)? m_Book;
        private ulong[] m_BookResort = new ulong[1], m_BookOwner = new ulong[1];
        private int[] m_SignedColumn = new int[1];
        private uint[] m_UnsignedColumn = new uint[1];
        private ulong m_GuestVersion = ulong.MaxValue;
        private ulong[] m_GuestTotal = new ulong[1];
        private uint[] m_GuestColumn = new uint[1];
        private long[] m_FoodIncome = new long[1];
        private ulong[] m_WideColumn = new ulong[1];
        private float[] m_WeatherColumn = new float[1];
        private ClockStopKind m_StopKind;
        private uint m_StopClass, m_StopCode;

        /// <param name="money">Replaces the ledger read, for seam tests that have no ledger.</param>
        internal NativeResort(Func<long?> money = null, Func<ulong, CommandStatus> status = null, Func<ulong, string> refusalReason = null)
        {
            m_MoneyOverride = money;
            m_Status = status ?? GameCommands.GetStatus;
            m_RefusalReason = refusalReason ?? GameCommands.GetRefusalReason;
            m_Names.Load();
        }

        public ResortDate Date { get; private set; }
        public bool ClockAvailable { get; private set; }
        public ulong Now { get; private set; }
        public ResortCalendar? Calendar { get; private set; }
        /// <summary>The day's weather; it names the wind only while that slows or stops a lift, as the day's gusts vary
        /// from place to place.</summary>
        public WeatherView? Weather => m_Weather?.With(m_Lifts.InStrongWind);
        public long? Money { get; private set; }
        public int? Guests { get; private set; }
        /// <summary>How today is going for its guests; null before the first one came.</summary>
        public GuestDay Today { get; private set; }
        /// <summary>What today's lessons did, or null before the first one (#1859).</summary>
        public string Lessons => SkiSchoolView.Feedback(ReadSchool("LessonsToday"), ReadSchool("LearnedToday"), ReadSchool("AverageGain"), ReadSchool("PromotedToday"));
        /// <summary>The ski patrol (#1857); unavailable in a resort without one.</summary>
        public PatrolView Patrol { get; } = new PatrolView();

        // Why nobody comes today (NobodyComes): the day's demand and the price of a day pass.
        private readonly KestrelDemand m_Demand = new KestrelDemand();
        private readonly KestrelPassProducts m_Passes = new KestrelPassProducts();
        private DemandToday? m_DemandToday;
        DemandToday? IDemandView.Demand => m_DemandToday;
        private ResortProblem? m_Nobody;
        ResortProblem? IDemandView.Nobody => m_Nobody;
        bool IDemandView.IsLift(ulong id) => m_Construction.IsLift(id);
        bool IDemandView.IsPiste(ulong id) => m_Construction.IsNamedTrail(id);
        ulong IDemandView.ClosedReturnOf(ulong lift) => InternalCalls.Construction_GetClosedReturn(lift);

        private bool RefreshNobody()
        {
            ResortProblem? before = m_Nobody;
            m_Nobody = NobodyComes.Today(this, this, this);
            return before?.Why != m_Nobody?.Why || before?.Advice != m_Nobody?.Advice || before?.Building != m_Nobody?.Building;
        }

        private void RefreshDemand()
        {
            m_Demand.RefreshIfStale();
            m_Passes.RefreshIfStale();
            long price = 0, usual = 0;
            for (int i = 0; i < m_Passes.Count; ++i)
            {
                PassProductViewRow pass = m_Passes.Row(i);
                if (pass.Kind != KestrelPassKind.Day)
                    continue;
                (price, usual) = (pass.EffectivePrice, pass.ReferencePrice);
                break;
            }
            DemandToday? today = m_Demand.Current is DemandViewSnapshot d && d.Present ? new DemandToday(d.CandidatesToday, d.VisitingToday, price, usual) : (DemandToday?)null;
            // The counts rise all morning; what the HUD says changes only here.
            bool changed = (today?.NobodyComes == true) != (m_DemandToday?.NobodyComes == true) || today?.Price != m_DemandToday?.Price;
            m_DemandToday = today;
            if (changed)
                ++Revision;
        }

        /// <summary>Meals sold today and what they brought in, at every kitchen; null without guests.</summary>
        internal ulong? MealsToday { get; private set; }

        private readonly KestrelOutlook m_Outlook = new KestrelOutlook();
        // What the HUD shows of it.
        private (bool, ulong, ulong, ulong, ulong, ulong, uint) Outlooked() =>
            (m_Outlook.Version != 0, m_Outlook.TomorrowLow, m_Outlook.TomorrowHigh, m_Outlook.SaturdayLow, m_Outlook.SaturdayHigh, m_Outlook.BottleneckLift, m_Outlook.BottleneckWaitSeconds);
        /// <summary>How many guests to expect tomorrow and on the next Saturday (#2293); null without the resort's demand or a calendar.</summary>
        internal string GuestsToExpect => m_DemandToday.HasValue && m_Outlook.Version != 0 && ClockAvailable
            ? HudFormat.GuestsToExpect(Date, (m_Outlook.TomorrowLow, m_Outlook.TomorrowHigh), (m_Outlook.SaturdayLow, m_Outlook.SaturdayHigh))
            : null;
        internal long? FoodIncomeToday { get; private set; }
        public float? Rating { get; private set; }
        private uint? m_RatingScore; // what Rating was read from
        /// <summary>The views behind the rating (#1860), which the rating panel shows.</summary>
        internal KestrelReputation Reputation { get; } = new KestrelReputation();
        internal string MissingRating { get; private set; } = "unavailable";
        public IReadOnlyList<ILiftView> Lifts => m_Lifts.Available ? m_Lifts.Rows : null;
        public IReadOnlyList<ResortNotification> Notifications => null; // #1864; ResortEvents names what the other views show
        public ILiftView FindLift(int id) => m_Lifts.ById.TryGetValue(id, out ILiftView lift) ? lift : null;
        public IReadOnlyList<IBuildingView> Buildings => m_Buildings;

        public IBuildingView FindBuilding(ulong id) => m_ById.TryGetValue(id, out PlacedBuilding building) ? building : null;

        public SimSpeed Speed { get; private set; }
        public SimSpeed LastRunningSpeed { get; private set; }
        public SimSpeed MaxSpeed { get; private set; }
        public bool Advancing { get; private set; }
        public string StopReason { get; private set; }
        public bool InSkiSeason { get; private set; } = true;
        public ClockEvent? StoppedBy => m_StopKind == ClockStopKind.Event ? (ClockEvent)m_StopClass : (ClockEvent?)null;
        public uint StopCode => m_StopCode;
        public string SpeedRefusal { get; private set; }
        public string AdvanceRefusal { get; private set; }
        public uint DefaultStopMask { get; private set; }
        public long Revision { get; private set; }
        internal long ConstructionVersion => m_ConstructionVersion;
        private readonly NativeProblems m_Problems = new NativeProblems();
        /// <summary>What does not work (#2177), once RefreshProblems has read it.</summary>
        public IReadOnlyList<ResortProblem> Problems => m_Problems.List;
        public IReadOnlyList<ResortProblem> About(ulong construction) =>
            ProblemList.Parse(InternalCalls.Problems_GetAbout(construction), m_Lifts.HudId);

        private const float ProblemSeconds = 1.0f;
        private float m_ProblemAge;
        private ulong m_ProblemsAt;
        private long m_ProblemsOf = -1;

        /// <summary>Whether the list read up to a second ago still stands for this one: never a day's list for the next
        /// day, nor for a clock that went back.</summary>
        internal static bool MayWait(ulong looked, ulong now, float age) =>
            now >= looked && age < ProblemSeconds && now / ResortCalendar.SecondsPerDay == looked / ResortCalendar.SecondsPerDay;

        /// <summary>Once per frame, after Refresh, by whoever shows the list. It is read about once a second: it waits for
        /// the player and need not follow every tick of a fast clock. At once when something was built, opened or closed,
        /// at midnight, when the day's guests are counted from nothing (the feed tells a trouble once a day), and when the
        /// clock went back: an earlier save was loaded, and the feed must not take what it holds for news.</summary>
        /// <returns>True when the list changed.</returns>
        internal bool RefreshProblems(float dt)
        {
            m_ProblemAge += dt;
            bool wait = m_Problems.List != null && m_ProblemsOf == m_ConstructionVersion && MayWait(m_ProblemsAt, Now, m_ProblemAge);
            (m_ProblemsAt, m_ProblemsOf) = (Now, m_ConstructionVersion);
            if (wait)
                return false;
            m_ProblemAge = 0;
            // Both, whatever the first says.
            if (!(m_Problems.Refresh(m_Lifts.HudId) | RefreshNobody()))
                return false;
            ++Revision;
            return true;
        }

        /// <summary>Whether the player has opened a piste, and whether one of those has the snow it needs, as of this frame's
        /// Refresh. The build mode's own copy is a frame older when its script runs after the HUD's.</summary>
        internal (bool Opened, bool Snow) Runs => m_Construction.Snow.Runs(m_Buildings);
        /// <summary>What the Advance panel says about where it leads: when the next piste usually opens and what it
        /// lacks, and what a day brought lately.</summary>
        internal AdvanceOutlook Outlook()
        {
            (bool opened, bool snow) = Runs;
            int? days = null, lacks = null;
            foreach (IBuildingView row in m_Buildings)
            {
                if (row.Lifecycle != BuildingLifecycle.Open || !(m_Construction.Snow.PisteOf(row.Id) is PisteService piste) || !piste.IsMeasured || !m_Construction.Snow.IsClosedForSnow(row))
                    continue;
                int need = Math.Max(1, (piste.OpensAt - piste.Millimetres + 9) / 10);
                // The one that opens first; one that rarely does this season comes last.
                bool sooner = lacks == null || (piste.OpensInDays > 0 && (days == null || piste.OpensInDays < days));
                if (!sooner)
                    continue;
                lacks = need;
                days = piste.OpensInDays > 0 ? piste.OpensInDays : (int?)null;
            }
            long sum = 0;
            int closed = 0;
            m_Days.RefreshIfStale();
            for (int i = m_Days.Count - 1; i >= 0 && closed < AdvanceOutlook.Days; --i)
            {
                if (!m_Days.Row(i).Closed)
                    continue;
                sum += m_Days.Row(i).Result;
                ++closed;
            }
            return new AdvanceOutlook(opened, snow, days, lacks, closed == 0 ? (long?)null : sum / closed);
        }

        /// <summary>The list as it is now, not as it was up to a second ago.</summary>
        internal IReadOnlyList<ResortProblem> ProblemsNow()
        {
            m_ProblemAge = ProblemSeconds;
            RefreshProblems(0);
            return ProblemList.Collect(this);
        }

        /// <summary>The best of the open pistes with enough snow. Asked of the module: the patrol's own view learns of
        /// a piste a tick after it opened.</summary>
        internal FirstRun BestRun
        {
            get
            {
                var best = FirstRun.Snow;
                foreach (IBuildingView row in m_Buildings)
                {
                    if (!m_Construction.Snow.HasOpenRun(row))
                        continue;
                    FirstRun run = StateOf(About(row.Id));
                    if (run == FirstRun.Open)
                        return run;
                    if (run > best)
                        best = run;
                }
                return best;
            }
        }

        /// <summary>What keeps guests off a run that has its snow.</summary>
        internal static FirstRun StateOf(IReadOnlyList<ResortProblem> about) =>
            ProblemList.IsCutOff(about) ? FirstRun.Snow : ProblemList.IsHeld(about) ? FirstRun.Held : ProblemList.IsWayHeld(about) ? FirstRun.WayHeld : FirstRun.Open;
        /// <summary>The book the construction site publishes, once the funds have been read.</summary>
        internal (ulong Resort, ulong Owner)? Book => m_Book;

        public void RequestSpeed(SimSpeed speed)
        {
            CommandReceipt receipt = GameCommands.Submit(SetSpeedCommand, new SetSpeedPayload(speed));
            if (receipt.Accepted)
            {
                m_Pending.Add((receipt.Id, false));
                SetRefusal(true, null); // a newer clock command makes an old advance refusal history
            }
            SetRefusal(false, receipt.Reason);
        }

        /// <summary>The goals of a new game's first weeks (#2285).</summary>
        internal GoalsState Goals { get; private set; } = GoalsState.None;

        internal void FoldGoals(bool folded) =>
            GameCommands.Submit(GoalsState.FoldCommand, new GoalsState.FoldPayload { Folded = folded ? 1u : 0u });

        public void RequestAdvance(AdvanceRequest request)
        {
            CommandReceipt receipt = GameCommands.Submit(AdvanceToCommand, request);
            if (receipt.Accepted)
            {
                m_Pending.Add((receipt.Id, true));
                SetRefusal(false, null);
            }
            SetRefusal(true, receipt.Reason);
        }

        public void Refresh()
        {
            RefreshClock();
            RefreshWeather();
            if (m_Lifts.Refresh(Calendar))
                ++Revision;
            for (int i = 0; i < m_Pending.Count;)
            {
                (ulong id, bool advance) = m_Pending[i];
                CommandStatus status = m_Status(id);
                if (status == CommandStatus.Queued)
                {
                    ++i;
                    continue;
                }
                if (status == CommandStatus.Refused)
                    SetRefusal(advance, m_RefusalReason(id));
                m_Pending.RemoveAt(i);
            }

            if (Patrol.Refresh())
                ++Revision;

            GoalsState goals = GoalsState.Read();
            if (!goals.Equals(Goals))
            {
                Goals = goals;
                ++Revision;
            }

            ulong guestVersion = GameState.GetVersion(GuestsView);
            if (guestVersion != m_GuestVersion)
            {
                m_GuestVersion = guestVersion;
                int? guests = ReadGuests();
                bool food = guests.HasValue && GameState.ReadColumn(GuestsView, "MealsToday", ref m_GuestTotal) == 1 &&
                            GameState.ReadColumn(GuestsView, "FoodRevenueToday", ref m_FoodIncome) == 1;
                ulong? meals = food ? m_GuestTotal[0] : (ulong?)null;
                long? income = food ? m_FoodIncome[0] : (long?)null;
                GuestDay today = guests.HasValue ? ReadToday(income) : null;
                if (Guests != guests || !Equals(Today, today) || MealsToday != meals || FoodIncomeToday != income)
                {
                    MealsToday = meals;
                    FoodIncomeToday = income;
                    Guests = guests;
                    Today = today;
                    ++Revision;
                }
            }

            long? money = m_MoneyOverride != null ? m_MoneyOverride() : ReadFunds();
            if (Money != money)
            {
                Money = money;
                ++Revision;
            }

            RefreshBusinessDay();
            if (Reputation.RefreshIfStale())
            {
                uint? score = Reputation.Rated ? Reputation.Score : (uint?)null;
                string missing = ReputationText.Missing(Reputation);
                if (m_RatingScore != score || MissingRating != missing)
                {
                    m_RatingScore = score;
                    Rating = score.HasValue ? Reputation.Stars : (float?)null;
                    MissingRating = missing;
                    ++Revision;
                }
            }

            RefreshDemand();
            var outlook = Outlooked();
            m_Outlook.RefreshIfStale();
            if (outlook != Outlooked())
            {
                // A paused clock publishes no lifts, and their panel names the one that holds everything up.
                m_Lifts.ForgetQueues();
                ++Revision;
            }
            m_Names.RefreshIfStale();
            m_Construction.Refresh(m_Names);
            if (m_Construction.Version != m_ConstructionVersion)
            {
                RefreshBuildings();
                m_ConstructionVersion = m_Construction.Version;
                ++Revision;
            }
        }

        private readonly KestrelBusinessDays m_Days = new KestrelBusinessDays();
        public BusinessDay? BusinessToday { get; private set; }

        // The day in progress is the last row of the view.
        private void RefreshBusinessDay()
        {
            if (GameState.GetVersion(KestrelBusinessDays.View) == m_Days.Version)
                return;
            m_Days.Refresh();
            BusinessDay? today = m_Days.Count > 0 && !m_Days.Row(m_Days.Count - 1).Closed ? m_Days.Row(m_Days.Count - 1) : (BusinessDay?)null;
            if (today?.Income == BusinessToday?.Income && today?.Costs == BusinessToday?.Costs && today?.Result == BusinessToday?.Result)
                return;
            BusinessToday = today;
            ++Revision;
        }

        // Cash of the book the construction site publishes. Null without a site, a
        // ledger publish or that book: the HUD then says "unavailable".
        private long? ReadFunds()
        {
            ulong siteVersion = GameState.GetVersion(SiteView);
            if (siteVersion != m_SiteVersion)
            {
                m_SiteVersion = siteVersion;
                m_Book = GameState.ReadColumn(SiteView, "ResortId", ref m_BookResort) == 1 &&
                         GameState.ReadColumn(SiteView, "OwnerId", ref m_BookOwner) == 1
                    ? (m_BookResort[0], m_BookOwner[0])
                    : ((ulong, ulong)?)null;
            }
            if (!(m_Book is { } book))
                return null;
            m_Ledger.RefreshIfStale();
            return m_Ledger.Complete ? m_Ledger.Balance(book.Resort, book.Owner, LedgerAccount.Cash) : null;
        }

        // One aggregate row. No individual skier crosses the script boundary.
        private GuestDay ReadToday(long? foodIncome)
        {
            if (GameState.ReadColumn(GuestsView, "ArrivedToday", ref m_GuestTotal) != 1 || m_GuestTotal[0] == 0)
                return null;
            ulong arrived = m_GuestTotal[0];
            if (GameState.ReadColumn(GuestsView, "Satisfaction", ref m_GuestColumn) != 1 ||
                GameState.ReadColumn(GuestsView, "MealsToday", ref m_GuestTotal) != 1)
                return null;
            var today = new GuestDay { Arrived = arrived, SatisfactionPercent = (int)((m_GuestColumn[0] + 5) / 10), Meals = m_GuestTotal[0], FoodIncome = foodIncome };
            for (int i = 0; i < GuestDay.Reasons.Length; ++i)
            {
                if (GameState.ReadColumn(GuestsView, GuestDay.Reasons[i].Column, ref m_GuestTotal) != 1)
                    return null;
                today.Complaints[i] = m_GuestTotal[0];
            }
            return today;
        }

        // 0 in a resort without a ski school.
        private uint ReadSchool(string column) => GameState.ReadColumn(SkiSchoolStateView, column, ref m_GuestColumn) == 1 ? m_GuestColumn[0] : 0;

        // The guests on the mountain (#1745), or null when no guest view is published.
        private int? ReadGuests()
        {
            if (GameState.GetVersion(GuestsView) == 0 || GameState.GetRowCount(GuestsView) != 1 ||
                GameState.ReadColumn(GuestsView, "Present", ref m_GuestColumn) != 1)
                return null;
            return (int)Math.Min(m_GuestColumn[0], (uint)int.MaxValue);
        }

        private void SetRefusal(bool advance, string reason)
        {
            if ((advance ? AdvanceRefusal : SpeedRefusal) == reason)
                return;
            if (advance)
                AdvanceRefusal = reason;
            else
                SpeedRefusal = reason;
            ++Revision;
        }

        private void RefreshClock()
        {
            ulong version = GameState.GetVersion(ClockView);
            if (version == m_ViewVersion)
                return;
            m_ViewVersion = version;
            if (version == 0 || GameState.GetRowCount(ClockView) != 1)
            {
                if (ClockAvailable)
                {
                    ClockAvailable = false;
                    Calendar = null;
                    ++Revision;
                }
                return;
            }

            GameState.ReadColumn(ClockView, "Year", ref m_SignedColumn);
            var date = new ResortDate(m_SignedColumn[0], (int)Read("Month"), (int)Read("Day"), (int)Read("SecondOfDay") / 60);
            GameState.ReadColumn(ClockView, "StartYear", ref m_SignedColumn);
            var calendar = new ResortCalendar(m_SignedColumn[0], (int)Read("StartMonth"), (int)Read("StartDay"), (int)Read("LiftsOpenSecond"),
                                              (int)Read("SeasonOpenMonth"), (int)Read("SeasonOpenDay"), (int)Read("SeasonCloseMonth"), (int)Read("SeasonCloseDay"));
            GameState.ReadColumn(ClockView, "Now", ref m_WideColumn);
            ulong now = m_WideColumn[0];
            bool advancing = Read("Advancing") != 0;
            var speed = (SimSpeed)Read(advancing ? "AdvanceSpeed" : "Speed");
            var last = (SimSpeed)Read("LastRunningSpeed");
            var max = (SimSpeed)Read("MaxSpeed");
            uint defaultStops = Read("DefaultStopMask");
            var stop = (ClockStopKind)Read("StopReason");
            uint stopClass = stop == ClockStopKind.Event ? Read("StopClass") : 0;
            uint stopCode = stop == ClockStopKind.Event ? Read("StopCode") : 0;
            if (ClockAvailable && Date.Year == date.Year && Date.Month == date.Month && Date.Day == date.Day &&
                Date.MinuteOfDay == date.MinuteOfDay && Now == now && Calendar is ResortCalendar known && known.Equals(calendar) &&
                Speed == speed && LastRunningSpeed == last && MaxSpeed == max && DefaultStopMask == defaultStops &&
                Advancing == advancing && m_StopKind == stop && m_StopClass == stopClass && m_StopCode == stopCode)
                return;

            ClockAvailable = true;
            Date = date;
            Now = now;
            Calendar = calendar;
            Speed = speed;
            LastRunningSpeed = last;
            MaxSpeed = max;
            DefaultStopMask = defaultStops;
            Advancing = advancing;
            m_StopKind = stop;
            m_StopClass = stopClass;
            m_StopCode = stopCode;
            InSkiSeason = Read("Phase") != 2; // OperatingPhase::OffSeason in KestrelCalendar.h
            StopReason = stop switch
            {
                ClockStopKind.Target => "target reached",
                ClockStopKind.Cancelled => null, // The player chose pause or a running speed.
                ClockStopKind.Event => ClockEvents.Cause(stopClass, stopCode),
                ClockStopKind.MonthCloseFailed => "month close failed",
                _ => null
            };
            ++Revision;
        }

        private uint Read(string column)
        {
            GameState.ReadColumn(ClockView, column, ref m_UnsignedColumn);
            return m_UnsignedColumn[0];
        }

        private void RefreshWeather()
        {
            // Compare the single row itself: cheaper to read than to version-track,
            // and an in-place restore updates a paused HUD either way.
            WeatherView? current = GameState.GetVersion(WeatherStateView) != 0 ? ReadWeather() : null;
            if (m_Weather?.Kind == current?.Kind && m_Weather?.TemperatureC == current?.TemperatureC &&
                m_Weather?.Forecast?.WetProbability == current?.Forecast?.WetProbability &&
                m_Weather?.Forecast?.LowTemperatureC == current?.Forecast?.LowTemperatureC &&
                m_Weather?.Forecast?.HighTemperatureC == current?.Forecast?.HighTemperatureC)
                return;
            m_Weather = current;
            ++Revision;
        }

        private WeatherView? ReadWeather()
        {
            if (GameState.GetRowCount(WeatherStateView) != 1 ||
                GameState.ReadColumn(WeatherStateView, "Kind", ref m_UnsignedColumn) != 1)
                return null;

            // Climate::Precipitation in Climate.h. A dry day can still be cloudy.
            uint phase = m_UnsignedColumn[0];
            if (!TryReadWeatherFloat("TemperatureC", out float temperature) ||
                !TryReadWeatherFloat("CloudFraction", out float cloud))
                return null;
            WeatherKind kind = phase switch
            {
                1 => WeatherKind.Rain,
                2 => WeatherKind.Sleet,
                3 => WeatherKind.Snowfall,
                _ => cloud >= 0.5f ? WeatherKind.Cloudy : WeatherKind.Clear
            };
            WeatherForecast? forecast = null;
            if (GameState.ReadColumn(WeatherStateView, "HasForecast", ref m_UnsignedColumn) == 1 && m_UnsignedColumn[0] != 0 &&
                TryReadWeatherFloat("TomorrowWetProbability", out float wet) &&
                TryReadWeatherFloat("TomorrowLowTemperatureC", out float low) &&
                TryReadWeatherFloat("TomorrowHighTemperatureC", out float high))
                forecast = new WeatherForecast(wet, low, high);
            return new WeatherView(kind, temperature, forecast);
        }

        private bool TryReadWeatherFloat(string column, out float value)
        {
            bool available = GameState.ReadColumn(WeatherStateView, column, ref m_WeatherColumn) == 1;
            value = available ? m_WeatherColumn[0] : 0.0f;
            return available;
        }

        private void RefreshBuildings()
        {
            m_Buildings.Clear();
            m_ById.Clear();
            foreach (BuildingRecord record in m_Construction.Records())
            {
                var building = new PlacedBuilding { Record = record, Owner = this };
                m_Buildings.Add(building);
                m_ById[record.Id] = building;
            }
        }
    }
}
