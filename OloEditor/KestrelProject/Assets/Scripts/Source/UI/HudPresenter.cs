using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Kestrel.UI
{
    // Turns an IResortStateView into the strings and badges the widgets show.
    // Pure: no engine calls, no state writes, so the seam test drives it without
    // a scene. Everything a player reads in the HUD, the lift panel and the
    // notification feed is formatted here, in one place.

    /// <summary>The HUD indicators a player can switch on and off (U-04).</summary>
    [Flags]
    public enum HudIndicators
    {
        None = 0,
        Date = 1,
        Weather = 2,
        Money = 4,
        Guests = 8,
        Rating = 16,
        All = Date | Weather | Money | Guests | Rating
    }

    /// <summary>How serious a status is. The style maps it to a colour, but the
    /// glyph and the label carry the meaning on their own: status is never shown
    /// by colour alone (U-21, #1753 amendment of 2026-11-28).</summary>
    public enum BadgeTone
    {
        Neutral,
        Good,
        Caution,
        Alert
    }

    public readonly struct StatusBadge
    {
        public readonly string Glyph;
        public readonly string Label;
        public readonly BadgeTone Tone;

        public StatusBadge(string glyph, string label, BadgeTone tone)
        {
            Glyph = glyph;
            Label = label;
            Tone = tone;
        }
    }

    public static class HudFormat
    {
        private static readonly CultureInfo s_Culture = CultureInfo.InvariantCulture;
        private static readonly string[] s_Weekdays = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
        private static readonly string[] s_Months = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

        private static readonly string[] s_LongMonths = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };

        public static string MonthName(int month) => month >= 1 && month <= 12 ? s_LongMonths[month - 1] : "?";

        /// <summary>"17 October": for a sentence.</summary>
        public static string LongDay(ResortDate date) => $"{date.Day} {MonthName(date.Month)}";

        public static string Number(long value) => value.ToString("N0", s_Culture);

        public static string Time(ResortDate date) =>
            $"{date.MinuteOfDay / 60:00}:{date.MinuteOfDay % 60:00}";

        public static string Date(ResortDate date) =>
            date.Year == 0 ? "Date unavailable" : $"{Day(date)}  {Time(date)}";

        /// <summary>The date without its time: "Mon 2 Jan 1950".</summary>
        public static string Day(ResortDate date)
        {
            if (date.Year == 0)
                return "Date unavailable";
            int weekdayIndex = (int)(ResortDate.DayIndex(date.Year, date.Month, date.Day) % 7 + 7) % 7;
            string weekday = s_Weekdays[weekdayIndex];
            string month = date.Month >= 1 && date.Month <= 12 ? s_Months[date.Month - 1] : "?";
            return $"{weekday} {date.Day} {month} {date.Year}";
        }

        /// <summary>"1 Nov": for a message or an estimate of this year.</summary>
        public static string DayAndMonth(ResortDate date) =>
            $"{date.Day} {(date.Month >= 1 && date.Month <= 12 ? s_Months[date.Month - 1] : "?")}";

        /// <summary>How many guests to expect tomorrow and on the next Saturday, a line each; one line when tomorrow is
        /// a Saturday. <paramref name="today"/> is the date both count from.</summary>
        internal static string GuestsToExpect(ResortDate today, (ulong Low, ulong High) tomorrow, (ulong Low, ulong High) saturday)
        {
            const int saturdayIndex = 5; // of s_Weekdays
            long next = ResortDate.DayIndex(today.Year, today.Month, today.Day) + 1;
            long wait = ((saturdayIndex - next % 7) % 7 + 7) % 7;
            if (wait == 0)
                return $"Tomorrow, Saturday: {GuestRange(tomorrow.Low, tomorrow.High)}";
            ResortDate.FromDayIndex(next + wait, out int year, out int month, out int day);
            return $"Tomorrow: {GuestRange(tomorrow.Low, tomorrow.High)}\nSaturday {DayAndMonth(new ResortDate(year, month, day, 0))}: {GuestRange(saturday.Low, saturday.High)}";
        }

        // The forecast is a rough range; 0 to 0 means that nobody can come.
        private static string GuestRange(ulong low, ulong high)
        {
            if (high == 0)
                return "nobody can come";
            return low == 0 ? $"up to about {Number((long)high)} guests"
                : low == high ? $"about {Number((long)high)} guests"
                : $"about {Number((long)low)} to {Number((long)high)} guests";
        }

        public static string WeatherName(WeatherKind kind) => kind switch
        {
            WeatherKind.Clear => "Clear",
            WeatherKind.Cloudy => "Cloudy",
            WeatherKind.Snowfall => "Snowfall",
            WeatherKind.Fog => "Fog",
            WeatherKind.Rain => "Rain",
            WeatherKind.Sleet => "Sleet",
            _ => "Storm"
        };

        public static string Weather(WeatherView weather)
        {
            int degrees = (int)Math.Round(weather.TemperatureC);
            string current = $"{WeatherName(weather.Kind)} {degrees.ToString(s_Culture)} °C";
            if (weather.StrongWind)
                current += ", strong wind";
            if (weather.HasSnowDepth)
                current += $", snow {weather.SnowDepthCm.ToString(s_Culture)} cm";
            if (weather.Forecast is WeatherForecast tomorrow)
                current += $", tomorrow {tomorrow.WetProbability.ToString("P0", s_Culture)} wet, " +
                    $"{tomorrow.LowTemperatureC.ToString("0", s_Culture)} to {tomorrow.HighTemperatureC.ToString("0", s_Culture)} °C";
            return current;
        }

        /// <summary>Funds, or "Funds unavailable" when the ledger has not published
        /// the resort's book: a missing balance is never shown as 0.</summary>
        public static string Money(long? money) => money is long value ? $"Funds {KestrelMoney.FormatMoney(value)}" : "Funds unavailable";

        public static string Guests(int guests) => $"Guests {Number(guests)}";

        public static string Rating(float rating) =>
            $"Rating {ReputationText.Stars(float.IsNaN(rating) ? 0 : rating)} / 5";

        /// <summary>The rating after its caption: the stars, or why there are none.</summary>
        public static string RatingValue(IResortStateView view) =>
            view.Rating is float rating ? Rating(rating).Substring("Rating ".Length)
            : view is NativeResort native ? native.MissingRating : "unavailable";

        /// <summary>The configured indicators on one line, in a fixed order.</summary>
        public static string Indicators(IResortStateView view, HudIndicators shown)
        {
            var parts = new List<string>(5);
            if ((shown & HudIndicators.Date) != 0)
                parts.Add(view.ClockAvailable ? Date(view.Date) : "Date unavailable");
            if ((shown & HudIndicators.Weather) != 0)
                parts.Add(view.Weather is WeatherView weather ? Weather(weather) : "Weather unavailable");
            if ((shown & HudIndicators.Money) != 0)
                parts.Add(Money(view.Money));
            if ((shown & HudIndicators.Guests) != 0)
                parts.Add(view.Guests is int guests ? Guests(guests) : "Guests unavailable");
            if ((shown & HudIndicators.Rating) != 0)
                parts.Add("Rating " + RatingValue(view));
            return string.Join("   |   ", parts);
        }

        public static string SpeedButtonLabel(SimSpeed speed) =>
            speed == SimSpeed.Paused ? "||" : speed == SimSpeed.Watch ? "W" : ((int)speed).ToString(s_Culture);

        /// <summary>What the clock is doing, in words: the active speed is never
        /// told by the button highlight alone.</summary>
        public static string ClockState(IResortStateView view)
        {
            if (!view.ClockAvailable)
                return "Clock unavailable";
            if (view.Advancing)
                return view.Speed == SimSpeed.Paused ? "Advancing at maximum rate" : $"Advancing at speed {(int)view.Speed}";
            if (view.Speed == SimSpeed.Watch)
                return "Watch";
            if (view.Speed != SimSpeed.Paused)
                return $"Speed {(int)view.Speed}";
            return string.IsNullOrEmpty(view.StopReason) ? "Paused" : $"Stopped: {view.StopReason}";
        }

        /// <summary>Whether the buttons cannot tell the clock's state: they show the running speed and a pause, but
        /// not why the game stopped by itself, nor an advance.</summary>
        public static bool ClockStateIsNews(IResortStateView view) =>
            !view.ClockAvailable || view.Advancing || (view.Speed == SimSpeed.Paused && !string.IsNullOrEmpty(view.StopReason));

        public static string SpeedRefusal(IResortStateView view) =>
            string.IsNullOrEmpty(view.SpeedRefusal) ? null : $"Speed refused: {view.SpeedRefusal}";

        public static string AdvanceRefusal(IResortStateView view) =>
            string.IsNullOrEmpty(view.AdvanceRefusal) ? null : $"Advance refused: {view.AdvanceRefusal}";

        /// <summary>The resort's lifts in one line: how many run, how many riders
        /// they carry against their capacity, and the longest queue with its wait.
        /// </summary>
        public static string LiftOperations(IReadOnlyList<ILiftView> lifts)
        {
            if (lifts.Count == 0)
                return "No lifts built yet";
            int running = 0, riders = 0, capacity = 0;
            ILiftView longest = null;
            foreach (ILiftView lift in lifts)
            {
                // Riders and capacity of the same lifts: a stopped lift's last hour
                // is not today's service.
                if (lift.Status == LiftStatus.Running)
                {
                    ++running;
                    capacity += lift.CapacityPerHour;
                    riders += lift.RidersPerHour;
                }
                if (longest == null || lift.QueueLength > longest.QueueLength)
                    longest = lift;
            }
            string line = $"Lifts {Number(running)} of {Number(lifts.Count)} running, {Number(riders)}/{Number(capacity)} riders/h";
            if (longest.QueueLength > 0)
                line += $", longest queue {Number(longest.QueueLength)} at {longest.Name} ({Number(longest.WaitMinutes)} min)";
            else if (running == 0 && !string.IsNullOrEmpty(longest.StatusCause))
                line += $": {longest.StatusCause}";
            return line;
        }

        public static StatusBadge LiftBadge(LiftStatus status) => status switch
        {
            LiftStatus.Running => new StatusBadge(">", "Running", BadgeTone.Good),
            LiftStatus.Stopped => new StatusBadge("=", "Stopped", BadgeTone.Caution),
            LiftStatus.BrokenDown => new StatusBadge("!", "Broken down", BadgeTone.Alert),
            _ => new StatusBadge("-", "Closed", BadgeTone.Neutral)
        };

        public static string LiftKindName(LiftKind kind) => kind switch
        {
            LiftKind.TBar => "T-bar",
            LiftKind.Chairlift => "Chairlift",
            LiftKind.SurfaceLift => "Surface lift",
            _ => "Gondola"
        };

        /// <summary>The first thing a player looks for: is it running, how busy, how long the wait (U-05).</summary>
        public static string LiftSummary(ILiftView lift)
        {
            StatusBadge badge = LiftBadge(lift.Status);
            var text = new StringBuilder();
            text.Append(badge.Label);
            if (!string.IsNullOrEmpty(lift.StatusCause))
                text.Append(": ").Append(lift.StatusCause);
            text.Append('\n');
            text.Append($"Riders {Number(lift.RidersPerHour)} of {Number(lift.CapacityPerHour)} per hour\n");
            text.Append(lift.Status == LiftStatus.BrokenDown
                ? $"{Number(lift.QueueLength)} skiers waiting for evacuation"
                : $"Queue {Number(lift.QueueLength)}, wait {Number(lift.WaitMinutes)} min");
            return text.ToString();
        }

        /// <summary>A lift under the pointer: its name and state, then who waits and rides or why it stands
        /// still. A running one adds what else is wrong with it (<paramref name="trouble"/>, #2177).</summary>
        public static string LiftHover(ILiftView lift, string trouble = null)
        {
            string head = $"{lift.Name}   {LiftBadge(lift.Status).Label}";
            if (lift.Status == LiftStatus.Running || lift.QueueLength > 0)
                return $"{head}\n{Number(lift.QueueLength)} waiting, {Number(lift.WaitMinutes)} min   {Number(lift.RidersPerHour)} riders/h" +
                       (string.IsNullOrEmpty(trouble) ? "" : "\n" + trouble);
            string cause = string.IsNullOrEmpty(lift.StatusCause) ? trouble : lift.StatusCause;
            return string.IsNullOrEmpty(cause) ? head : $"{head}\n{cause}";
        }

        /// <summary>A piste's or building's name and state, as the first line of <see cref="LiftHover"/>.</summary>
        public static string ThingHead(IBuildingView row, IReadOnlyList<ResortProblem> about, bool closedForSnow, bool lift = false) =>
            $"{row.Name}   {(closedForSnow ? InfoPanel.ClosedForNow : InfoPanel.RouteBadge(row, about, lift ? LiftBadge(LiftStatus.Stopped).Label : null).Label)}";

        /// <summary>Operational and financial detail, shown on demand (U-05, U-09).</summary>
        public static string LiftDetail(ILiftView lift)
        {
            // A value the simulation does not produce yet is said, not shown as 0.
            var text = new StringBuilder();
            text.Append(lift.Condition is float wear
                ? $"Condition {((int)Math.Round(Math.Max(0, Math.Min(1, wear)) * 100)).ToString(s_Culture)} %\n"
                : "Condition unavailable\n");
            if (lift.RevenueToday is long revenue)
                text.Append($"Revenue today {Number(revenue)}\n");
            if (lift.RunningCostToday is long running)
                text.Append($"Running cost today {KestrelMoney.FormatMoney(running)}\n");
            if (lift.OperatingCostPerDay is long daily)
                text.Append($"Operating cost {KestrelMoney.FormatMoney(daily)} per day\n");
            text.Append(lift.Staff is int staff ? $"Staff {Number(staff)}\n" : "Staff unavailable\n");
            if (lift is IOperatorCoverage coverage)
            {
                if (coverage.FixtureStaffing)
                    text.Append("Test coverage, no wages\n");
                else
                {
                    text.Append($"An operator earns {KestrelMoney.FormatMoney(coverage.HourlyWage)} an hour\n");
                }
            }
            if (lift.PowerKilowatts is float power)
                text.Append($"Power {power.ToString(power < 10 ? "0.#" : "N0", s_Culture)} kW  |  ");
            text.Append($"Length {Number(lift.LengthM)} m, vertical {Number(lift.VerticalM)} m");
            return text.ToString();
        }

        public static string LiftSubtitle(ILiftView lift) =>
            $"{lift.TypeName ?? LiftKindName(lift.Kind)}, " +
            (lift.BuiltYear is int year ? $"built {year.ToString(s_Culture)}" : "build date unavailable");
    }

    /// <summary>The selected lift, building or named piste (U-06).</summary>
    public readonly struct InfoPanelContent
    {
        public readonly string Title;
        public readonly string Subtitle;
        public readonly StatusBadge Badge;
        public readonly string Summary;
        public readonly string Detail;

        public InfoPanelContent(string title, string subtitle, StatusBadge badge, string summary, string detail)
        {
            Title = title;
            Subtitle = subtitle;
            Badge = badge;
            Summary = summary;
            Detail = detail;
        }
    }

    public static class InfoPanel
    {
        public static InfoPanelContent ForLift(ILiftView lift) =>
            new InfoPanelContent(lift.Name, HudFormat.LiftSubtitle(lift), HudFormat.LiftBadge(lift.Status),
                                 HudFormat.LiftSummary(lift), HudFormat.LiftDetail(lift));

        internal static string TestStatus(ulong remaining, bool paused = false) => remaining == 0
            ? "The test is done: open it"
            : paused
                ? $"Test waits for the clock, {(remaining + 59) / 60} min left"
                : $"On its test run, {(remaining + 59) / 60} min left";

        /// <summary>What Construction_GetOperation answers for a bottom station guests cannot walk to.</summary>
        internal const uint TooFarForGuests = 2;
        // What Construction_GetOperation says about taking it away: an extension that gives its money back, and a piste
        // that goes by itself once the last people on it are down.
        internal const uint NewExtension = 2, Leaving = 3;

        /// <param name="about">What the lift or piste does not do now, in the module's words (#2177).</param>
        /// <param name="slower">Why a lift that runs goes slower than it could (#1864), or null.</param>
        internal static InfoPanelContent ForRoute(IBuildingView row, bool lift, IReadOnlyList<ResortProblem> about, ulong remaining, long testCost, ILiftView line, string slower = null, bool paused = false)
        {
            StatusBadge badge = RouteBadge(row, about, lift ? "Open, but stopped" : null);
            string state = row.Lifecycle == BuildingLifecycle.TestRun ? TestStatus(remaining, paused) : badge.Label;
            string action = row.Lifecycle == BuildingLifecycle.Closed ? (lift ? $"A test costs {KestrelMoney.FormatMoney(testCost)}" : null)
                : row.Lifecycle == BuildingLifecycle.TestRun ? (paused && remaining > 0 ? null : "It takes no guests during the test") : null;
            string service = ProblemList.PanelCause(about) ?? slower ?? (lift ? "Guests can ride it and get back" : "Guests can ski on it and get back");
            string queue = line == null ? null : $"{HudFormat.Number(line.QueueLength)} waiting, {line.WaitMinutes} min   {line.RidersPerHour} of {line.CapacityPerHour} riders an hour";
            string summary = ProblemList.PanelSummary($"{state}\n{service}", about, queue == null ? action : action == null ? queue : queue + "\n" + action);
            badge = ProblemList.PanelBadge(badge, about);
            string cost = $"Build cost {KestrelMoney.FormatMoney(row.BuildCost)}";
            if (line != null)
                return new InfoPanelContent(row.Name, $"Valley lift   {cost}", badge, summary, HudFormat.LiftDetail(line));
            string detail = $"{cost}\nUntil it opens for the first time you can undo it and get this back, but not what tests cost.";
            return new InfoPanelContent(row.Name, lift ? "Valley lift" : "Piste", badge, summary, detail);
        }

        public static InfoPanelContent ForBuilding(IBuildingView building)
        {
            StatusBadge badge = BuildingBadge(building.Lifecycle, building.Closures);
            string hours = building.OperatingHours is { } operatingHours
                ? $"hours {HudFormat.Time(new ResortDate(0, 1, 1, operatingHours.Opens))}-{HudFormat.Time(new ResortDate(0, 1, 1, operatingHours.Closes))}"
                : "hours unavailable";
            string built = building.Built is ResortDate date && date.Year != 0 ? $"Built {HudFormat.Date(date)}" : "Build date unavailable";
            string summary = $"{badge.Label}, {hours}\n{built}\nBuild cost {KestrelMoney.FormatMoney(building.BuildCost)}";
            string detail = $"Footprint {HudFormat.Number((long)Math.Round(building.Size.X))} x {HudFormat.Number((long)Math.Round(building.Size.Z))} m, " +
                            $"height {HudFormat.Number((long)Math.Round(building.Size.Y))} m";
            return new InfoPanelContent(building.Name, "Building", badge, summary, detail);
        }

        internal const string ClosedForNow = "Closed for now";

        /// <summary>The badge of a lift or piste: an open piste that still waits for its opening sweep is
        /// closed for now, too.</summary>
        /// <param name="stopped">What an open lift that stands still is called; null for anything but a lift.</param>
        internal static StatusBadge RouteBadge(IBuildingView row, IReadOnlyList<ResortProblem> about, string stopped)
        {
            StatusBadge badge = BuildingBadge(row.Lifecycle, row.Lifecycle == BuildingLifecycle.Open && ProblemList.IsHeld(about) ? row.Closures | BuildingClosures.Safety : row.Closures);
            return stopped != null && badge.Tone == BadgeTone.Good && ProblemList.StandsStill(about) ? new StatusBadge(badge.Glyph, stopped, badge.Tone) : badge;
        }

        /// <summary>The lifecycle (AUD-01) in words, never colour alone (U-21). Why an open one is closed
        /// for now is the module's sentence (Construction::DescribeClosures).</summary>
        public static StatusBadge BuildingBadge(BuildingLifecycle? lifecycle, BuildingClosures closures)
        {
            switch (lifecycle)
            {
                case BuildingLifecycle.Open when closures == BuildingClosures.None:
                    return new StatusBadge(">", "Open", BadgeTone.Good);
                case BuildingLifecycle.Open:
                    return new StatusBadge("=", ClosedForNow, BadgeTone.Caution);
                case BuildingLifecycle.TestRun:
                    return new StatusBadge("~", "Test run", BadgeTone.Caution);
                case BuildingLifecycle.Closed:
                    return new StatusBadge("-", "Closed", BadgeTone.Alert);
                default:
                    return new StatusBadge("?", "Status unavailable", BadgeTone.Neutral);
            }
        }
    }

    /// <summary>Which events the feed shows: newest first, dismissed ones gone, at most <see cref="Rows"/>.
    /// Every one leaves by itself in the end. Only the message goes: what is still wrong stays in the list of problems, and
    /// the sign that opens the list counts it in the worst one's colour (#2177). So a warning that can last must have a row there.</summary>
    public sealed class NotificationFeed
    {
        /// <summary>Real seconds an <see cref="NotificationKind.Info"/> or <see cref="NotificationKind.Good"/> row is shown.</summary>
        internal const float InfoSeconds = 20;
        /// <summary>And one that passes though it is a warning.</summary>
        internal const float PassingSeconds = 60;
        /// <summary>And a regular warning notice.</summary>
        internal const float WarningSeconds = 90;
        /// <summary>And a serious problem notice (the Problems list keeps it while active).</summary>
        internal const float ProblemSeconds = 120;

        private readonly HashSet<int> m_Dismissed = new HashSet<int>();
        private readonly Dictionary<int, float> m_Shown = new Dictionary<int, float>();
        private readonly List<ResortNotification> m_Visible = new List<ResortNotification>();
        private readonly List<ResortNotification> m_Scratch = new List<ResortNotification>();

        public int Rows { get; }
        public IReadOnlyList<ResortNotification> Visible => m_Visible;

        public NotificationFeed(int rows)
        {
            Rows = Math.Max(1, rows);
        }

        public void Dismiss(int notificationId) => m_Dismissed.Add(notificationId);

        public void DismissAll(IReadOnlyList<ResortNotification> all)
        {
            if (all != null)
            {
                for (int i = 0; i < all.Count; ++i)
                    m_Dismissed.Add(all[i].Id);
            }
            for (int i = 0; i < m_Visible.Count; ++i)
                m_Dismissed.Add(m_Visible[i].Id);
            m_Visible.Clear();
        }

        public int DismissedCount => m_Dismissed.Count;

        /// <summary>Once per frame, in real time: how long each visible row has been there.</summary>
        /// <param name="shown">How many of them have room on the screen: the others wait.</param>
        public void Tick(float seconds, int shown = int.MaxValue)
        {
            if (seconds <= 0)
                return;
            for (int i = 0; i < m_Visible.Count && i < shown; ++i)
            {
                ResortNotification row = m_Visible[i];
                float lifetime = row.Kind == NotificationKind.Info || row.Kind == NotificationKind.Good ? InfoSeconds
                    : row.Passes ? PassingSeconds
                    : row.Kind == NotificationKind.Problem ? ProblemSeconds
                    : WarningSeconds;
                m_Shown.TryGetValue(row.Id, out float there);
                m_Shown[row.Id] = there += seconds;
                if (there >= lifetime)
                    m_Dismissed.Add(row.Id);
            }
        }

        /// <summary>Recompute the visible rows; true when they changed.</summary>
        public bool Update(IReadOnlyList<ResortNotification> all)
        {
            m_Scratch.Clear();
            for (int i = all.Count - 1; i >= 0 && m_Scratch.Count < Rows; --i)
            {
                if (!m_Dismissed.Contains(all[i].Id))
                    m_Scratch.Add(all[i]);
            }
            bool changed = m_Scratch.Count != m_Visible.Count;
            for (int i = 0; !changed && i < m_Scratch.Count; ++i)
                changed = m_Scratch[i] != m_Visible[i]; // another one, or the same with another name in it (#2286)
            if (changed)
            {
                m_Visible.Clear();
                m_Visible.AddRange(m_Scratch);
            }
            return changed;
        }
    }

    /// <summary>Speed controls as commands. Every change goes out through
    /// IResortCommands; nothing here sets the speed.</summary>
    public static class SpeedControl
    {
        /// <summary>Pause, or resume at the level the simulation last ran at (it
        /// knows, even when a level was set and a stop condition fired in one tick).</summary>
        public static void TogglePause(IResortStateView view, IResortCommands commands)
        {
            if (!view.ClockAvailable)
                return;
            if (view.Speed == SimSpeed.Paused && !view.Advancing)
                commands.RequestSpeed(view.LastRunningSpeed == SimSpeed.Paused ? SimSpeed.Speed1 : view.LastRunningSpeed);
            else
                commands.RequestSpeed(SimSpeed.Paused);
        }

        /// <summary>Where a level stands on the speed track: pause, watch, then the numbers.</summary>
        public static int Slot(SimSpeed speed) => speed == SimSpeed.Paused ? 0 : speed == SimSpeed.Watch ? 1 : (int)speed + 1;

        /// <summary>The level at a place on the track: the inverse of <see cref="Slot"/>.</summary>
        public static SimSpeed At(int slot) => slot <= 0 ? SimSpeed.Paused : slot == 1 ? SimSpeed.Watch : (SimSpeed)(slot - 1);

        /// <summary>One level slower or faster, down to the watch speed. Paused (by the player or by a stop
        /// condition) stays paused: resuming is TogglePause's job, so neither key
        /// can clear a stop reason by accident.</summary>
        public static void Step(IResortStateView view, IResortCommands commands, int delta)
        {
            if (!view.ClockAvailable || view.Speed == SimSpeed.Paused)
                return;
            // The watch speed is the level below speed 1.
            int current = view.Speed == SimSpeed.Watch ? 0 : (int)view.Speed;
            int next = Math.Max(0, Math.Min((int)view.MaxSpeed, current + delta));
            if (next != current)
                commands.RequestSpeed(next == 0 ? SimSpeed.Watch : (SimSpeed)next);
        }
    }
}
