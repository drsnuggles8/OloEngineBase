using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    // The HUD's state view over the native module (#1976, #1989): every value comes
    // from a published state view, and a value no view holds is null, never a
    // default the game did not produce. Commands are the only way out.
    internal sealed class NativeResort : IResortStateView, IResortCommands, IResortProblems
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
            public readonly uint Reserved;

            public SetSpeedPayload(SimSpeed speed)
            {
                Speed = (uint)speed;
                Reserved = 0;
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
        private uint m_StopClass;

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
        public WeatherView? Weather { get; private set; }
        public long? Money { get; private set; }
        public int? Guests { get; private set; }
        public string GuestFeedback { get; private set; }
        /// <summary>The ski patrol (#1857); unavailable in a resort without one.</summary>
        public PatrolView Patrol { get; } = new PatrolView();
        /// <summary>Meals sold today and what they brought in, at every kitchen; null without guests.</summary>
        internal ulong? MealsToday { get; private set; }
        internal long? FoodIncomeToday { get; private set; }
        public float? Rating { get; private set; }
        private uint? m_RatingScore; // what Rating was read from
        /// <summary>The views behind the rating (#1860), which the rating panel shows.</summary>
        internal KestrelReputation Reputation { get; } = new KestrelReputation();
        internal string MissingRating { get; private set; } = "unavailable";
        public IReadOnlyList<ILiftView> Lifts => m_Lifts.Available ? m_Lifts.Rows : null;
        public IReadOnlyList<ResortNotification> Notifications => null; // #1864 supplies the first lift disruption alerts.
        public ILiftView FindLift(int id) => m_Lifts.ById.TryGetValue(id, out ILiftView lift) ? lift : null;
        public IReadOnlyList<IBuildingView> Buildings => m_Buildings;

        public IBuildingView FindBuilding(ulong id) => m_ById.TryGetValue(id, out PlacedBuilding building) ? building : null;

        public SimSpeed Speed { get; private set; }
        public SimSpeed LastRunningSpeed { get; private set; }
        public SimSpeed MaxSpeed { get; private set; }
        public bool Advancing { get; private set; }
        public string StopReason { get; private set; }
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

        /// <summary>Once per frame, after Refresh, by whoever shows the list.</summary>
        /// <returns>True when the list changed.</returns>
        internal bool RefreshProblems(float dt)
        {
            if (!m_Problems.Refresh(dt, m_Lifts.HudId))
                return false;
            ++Revision;
            return true;
        }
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

            ulong guestVersion = GameState.GetVersion(GuestsView);
            if (guestVersion != m_GuestVersion)
            {
                m_GuestVersion = guestVersion;
                int? guests = ReadGuests();
                string feedback = guests.HasValue ? ReadGuestFeedback() : null;
                bool food = guests.HasValue && GameState.ReadColumn(GuestsView, "MealsToday", ref m_GuestTotal) == 1 &&
                            GameState.ReadColumn(GuestsView, "FoodRevenueToday", ref m_FoodIncome) == 1;
                ulong? meals = food ? m_GuestTotal[0] : (ulong?)null;
                long? income = food ? m_FoodIncome[0] : (long?)null;
                if (Guests != guests || GuestFeedback != feedback || MealsToday != meals || FoodIncomeToday != income)
                {
                    MealsToday = meals;
                    FoodIncomeToday = income;
                    Guests = guests;
                    GuestFeedback = feedback;
                    ++Revision;
                }
            }

            long? money = m_MoneyOverride != null ? m_MoneyOverride() : ReadFunds();
            if (Money != money)
            {
                Money = money;
                ++Revision;
            }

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

            m_Names.RefreshIfStale();
            m_Construction.Refresh(m_Names);
            if (m_Construction.Version != m_ConstructionVersion)
            {
                RefreshBuildings();
                m_ConstructionVersion = m_Construction.Version;
                ++Revision;
            }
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

        private static readonly (string Column, string Label)[] s_Complaints =
        {
            ("QueueComplaints", "Queues"), ("RunComplaints", "Runs"), ("CrowdingComplaints", "Crowds"),
            ("CrashComplaints", "Crashes"), ("PriceComplaints", "Prices"), ("WeatherComplaints", "Weather"),
            ("HungerComplaints", "Hunger"), ("ColdComplaints", "Cold"), ("FatigueComplaints", "Fatigue")
        };

        // One aggregate row. No individual skier crosses the script boundary.
        private string ReadGuestFeedback()
        {
            if (GameState.ReadColumn(GuestsView, "ArrivedToday", ref m_GuestTotal) != 1 || m_GuestTotal[0] == 0 ||
                GameState.ReadColumn(GuestsView, "Satisfaction", ref m_GuestColumn) != 1 ||
                GameState.ReadColumn(GuestsView, "MealsToday", ref m_GuestTotal) != 1)
                return null;
            uint score = m_GuestColumn[0];
            ulong meals = m_GuestTotal[0];
            ulong most = 0;
            string cause = null;
            foreach (var reason in s_Complaints)
            {
                if (GameState.ReadColumn(GuestsView, reason.Column, ref m_GuestTotal) != 1)
                    return null;
                if (m_GuestTotal[0] > most)
                {
                    most = m_GuestTotal[0];
                    cause = reason.Label;
                }
            }
            string line = $"Satisfaction {(score + 5) / 10}%   |   Meals {meals}";
            // Only once a ski school (#1859) has a pupil today.
            if (SkiSchoolView.Feedback(ReadSchool("LessonsToday"), ReadSchool("LearnedToday"), ReadSchool("AverageGain"), ReadSchool("PromotedToday")) is string lessons)
                line += $"   |   {lessons}";
            return cause == null ? line : $"{line}   |   {cause} ({most})";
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
            var calendar = new ResortCalendar(m_SignedColumn[0], (int)Read("StartMonth"), (int)Read("StartDay"), (int)Read("LiftsOpenSecond"));
            GameState.ReadColumn(ClockView, "Now", ref m_WideColumn);
            ulong now = m_WideColumn[0];
            bool advancing = Read("Advancing") != 0;
            var speed = (SimSpeed)Read(advancing ? "AdvanceSpeed" : "Speed");
            var last = (SimSpeed)Read("LastRunningSpeed");
            var max = (SimSpeed)Read("MaxSpeed");
            uint defaultStops = Read("DefaultStopMask");
            var stop = (ClockStopKind)Read("StopReason");
            uint stopClass = stop == ClockStopKind.Event ? Read("StopClass") : 0;
            if (ClockAvailable && Date.Year == date.Year && Date.Month == date.Month && Date.Day == date.Day &&
                Date.MinuteOfDay == date.MinuteOfDay && Now == now && Calendar is ResortCalendar known && known.Equals(calendar) &&
                Speed == speed && LastRunningSpeed == last && MaxSpeed == max && DefaultStopMask == defaultStops &&
                Advancing == advancing && m_StopKind == stop && m_StopClass == stopClass)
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
            StopReason = stop switch
            {
                ClockStopKind.Target => "target reached",
                ClockStopKind.Cancelled => null, // The player chose pause or a running speed.
                ClockStopKind.Event => ClockEvents.Cause(stopClass),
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
            if (Weather?.Kind == current?.Kind && Weather?.TemperatureC == current?.TemperatureC &&
                Weather?.Forecast?.WetProbability == current?.Forecast?.WetProbability &&
                Weather?.Forecast?.LowTemperatureC == current?.Forecast?.LowTemperatureC &&
                Weather?.Forecast?.HighTemperatureC == current?.Forecast?.HighTemperatureC)
                return;
            Weather = current;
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
