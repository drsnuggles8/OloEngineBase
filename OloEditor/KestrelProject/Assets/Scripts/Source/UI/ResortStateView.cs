using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
    // The one seam between the game UI and the simulation (#1753). The UI reads
    // an IResortStateView and sends IResortCommands; it never writes
    // authoritative state. NativeResort implements both over the module boundary.

    /// <summary>Pause, numbered speed levels, and below them the watch speed at the pace of
    /// life (#2182; an ID, not an order: SpeedControl.Slot orders them). A level changes only
    /// how much simulated time passes per real second, never the outcome (constitution
    /// principle 5, #1842).</summary>
    public enum SimSpeed
    {
        Paused = 0,
        Speed1 = 1,
        Speed2 = 2,
        Speed3 = 3,
        Speed4 = 4,
        Speed5 = 5,
        Watch = 6
    }

    public enum WeatherKind
    {
        Clear,
        Cloudy,
        Snowfall,
        Fog,
        Storm,
        Rain,
        Sleet
    }

    public enum LiftKind
    {
        TBar,
        Chairlift,
        Gondola,
        /// <summary>A surface lift whose kind the content does not narrow further
        /// (rope tows and T-bars are both LiftType Kind Surface).</summary>
        SurfaceLift
    }

    public enum LiftStatus
    {
        Running,
        Stopped,
        BrokenDown,
        Closed
    }

    public enum NotificationKind
    {
        Info,
        /// <summary>Something the player did or waited for has come true. It leaves by itself, as Info does.</summary>
        Good,
        Warning,
        Problem
    }

    /// <summary>Simulated calendar time, in whole minutes of the day.</summary>
    public readonly struct ResortDate
    {
        public readonly int Year;
        public readonly int Month; // 1-12
        public readonly int Day;   // 1-31
        public readonly int MinuteOfDay;

        public ResortDate(int year, int month, int day, int minuteOfDay)
        {
            Year = year;
            Month = month;
            Day = day;
            MinuteOfDay = minuteOfDay;
        }

        // Proleptic Gregorian day number. The native calendar can advance past
        // year 9999, beyond System.DateTime's range.
        internal static long DayIndex(int year, int month, int day)
        {
            long a = (14 - month) / 12;
            long y = (long)year + 4800 - a;
            long m = month + 12 * a - 3;
            return day + (153 * m + 2) / 5 + 365 * y + y / 4 - y / 100 + y / 400 - 32045;
        }

        /// <summary>The date of a proleptic Gregorian day number (the inverse of DayIndex).</summary>
        internal static void FromDayIndex(long index, out int year, out int month, out int day)
        {
            long a = index + 32044;
            long b = (4 * a + 3) / 146097;
            long c = a - 146097 * b / 4;
            long d = (4 * c + 3) / 1461;
            long e = c - 1461 * d / 4;
            long m = (5 * e + 2) / 153;
            day = (int)(e - (153 * m + 2) / 5 + 1);
            month = (int)(m + 3 - 12 * (m / 10));
            year = (int)(100 * b + d - 4800 + m / 10);
        }

        internal static int DaysInMonth(int year, int month) =>
            (int)(DayIndex(month == 12 ? year + 1 : year, month == 12 ? 1 : month + 1, 1) - DayIndex(year, month, 1));
    }

    /// <summary>The clock's calendar, as the native clock publishes it: 00:00 on the
    /// start date is simulated second 0, and the calendar is one continuous
    /// Gregorian calendar (Kestrel::Calendar). Converts simulated seconds to dates
    /// and back the way Calendar::DateOf and Calendar::SecondsOf do.</summary>
    public readonly struct ResortCalendar
    {
        public const ulong SecondsPerDay = 86_400;
        public readonly int StartYear;
        public readonly int StartMonth;
        public readonly int StartDay;
        /// <summary>Second of the day the lifts open: what "morning" means to the advance targets.</summary>
        public readonly int LiftsOpenSecond;

        /// <summary>The first day of the ski season, and the first one after it.</summary>
        public readonly int SeasonOpenMonth, SeasonOpenDay, SeasonCloseMonth, SeasonCloseDay;

        public ResortCalendar(int startYear, int startMonth, int startDay, int liftsOpenSecond, int seasonOpenMonth = 12, int seasonOpenDay = 15, int seasonCloseMonth = 4, int seasonCloseDay = 15)
        {
            SeasonOpenMonth = seasonOpenMonth;
            SeasonOpenDay = seasonOpenDay;
            SeasonCloseMonth = seasonCloseMonth;
            SeasonCloseDay = seasonCloseDay;
            StartYear = startYear;
            StartMonth = startMonth;
            StartDay = startDay;
            LiftsOpenSecond = liftsOpenSecond;
        }

        private long StartDayIndex => ResortDate.DayIndex(StartYear, StartMonth, StartDay);

        public ResortDate DateOf(ulong seconds)
        {
            ResortDate.FromDayIndex(StartDayIndex + (long)(seconds / SecondsPerDay), out int year, out int month, out int day);
            return new ResortDate(year, month, day, (int)(seconds % SecondsPerDay / 60));
        }

        /// <summary>The simulated second of <paramref name="secondOfDay"/> on the date, or
        /// null for a date before the start date (no simulated second is that early).</summary>
        public ulong? SecondsOf(int year, int month, int day, int secondOfDay)
        {
            long days = ResortDate.DayIndex(year, month, day) - StartDayIndex;
            if (days < 0)
                return null;
            return (ulong)days * SecondsPerDay + (ulong)secondOfDay;
        }

        /// <summary>The morning of the next day with this month and day, as the lifts open.</summary>
        public ulong NextMorningOf(int month, int day, ulong now)
        {
            int year = DateOf(now).Year;
            ulong? at = SecondsOf(year, month, day, LiftsOpenSecond);
            return at > now ? at.Value : SecondsOf(year + 1, month, day, LiftsOpenSecond) ?? now;
        }

        /// <summary>The month a new game starts in: enough time to build before the snow. Where a summer is skipped to (#2179).</summary>
        public const int AutumnMonth = 11;
        /// <summary>The first snow in the valley is looked for from the first of this month on; earlier flakes melt.</summary>
        public const int FirstSnowMonth = 10;

        /// <summary>The midnight after the season's last day, after <paramref name="now"/>.</summary>
        public ulong SeasonEndAfter(ulong now)
        {
            int year = DateOf(now).Year;
            ulong? at = SecondsOf(year, SeasonCloseMonth, SeasonCloseDay, 0);
            return at > now ? at.Value : SecondsOf(year + 1, SeasonCloseMonth, SeasonCloseDay, 0) ?? now;
        }

        /// <summary>The next morning on which the first snow is looked for.</summary>
        public ulong FirstSnowLook(ulong now)
        {
            ulong opening = NextMorningOf(SeasonOpenMonth, SeasonOpenDay, now), from = NextMorningOf(FirstSnowMonth, 1, now);
            if (from < opening)
                return from;
            ulong morning = now / SecondsPerDay * SecondsPerDay + (ulong)LiftsOpenSecond;
            return morning > now ? morning : morning + SecondsPerDay;
        }

        public bool Equals(ResortCalendar other) =>
            SeasonOpenMonth == other.SeasonOpenMonth && SeasonOpenDay == other.SeasonOpenDay && SeasonCloseMonth == other.SeasonCloseMonth && SeasonCloseDay == other.SeasonCloseDay &&
            StartYear == other.StartYear && StartMonth == other.StartMonth && StartDay == other.StartDay &&
            LiftsOpenSecond == other.LiftsOpenSecond;
    }

    public readonly struct WeatherForecast
    {
        public readonly float WetProbability;
        public readonly float LowTemperatureC;
        public readonly float HighTemperatureC;

        public WeatherForecast(float wetProbability, float lowTemperatureC, float highTemperatureC)
        {
            WetProbability = wetProbability;
            LowTemperatureC = lowTemperatureC;
            HighTemperatureC = highTemperatureC;
        }
    }

    public readonly struct WeatherView
    {
        public readonly WeatherKind Kind;
        public readonly float TemperatureC;
        public readonly int SnowDepthCm;
        public readonly bool HasSnowDepth;
        public readonly WeatherForecast? Forecast;
        /// <summary>Gusts slow or stop a lift.</summary>
        public readonly bool StrongWind;

        private WeatherView(WeatherView weather, bool strongWind)
        {
            this = weather;
            StrongWind = strongWind;
        }

        public WeatherView With(bool strongWind) => new WeatherView(this, strongWind);

        public WeatherView(WeatherKind kind, float temperatureC, int snowDepthCm)
        {
            StrongWind = false;
            Kind = kind;
            TemperatureC = temperatureC;
            SnowDepthCm = snowDepthCm;
            HasSnowDepth = true;
            Forecast = null;
        }

        public WeatherView(WeatherKind kind, float temperatureC, WeatherForecast? forecast)
        {
            StrongWind = false;
            Kind = kind;
            TemperatureC = temperatureC;
            SnowDepthCm = 0;
            HasSnowDepth = false;
            Forecast = forecast;
        }
    }

    /// <summary>The native resort policy shared by all operated lifts.</summary>
    internal interface IOperatorCoverage
    {
        ulong ConstructionObject { get; }
        uint OperatorLimit { get; }
        uint Hired { get; }
        uint OnDuty { get; }
        long HourlyWage { get; }
        bool FixtureStaffing { get; }
    }

    /// <summary>Read-only facts about one lift, as the simulation knows them. A
    /// value the simulation does not produce yet is null, never a made-up default.</summary>
    public interface ILiftView
    {
        int Id { get; }
        string Name { get; }
        /// <summary>The lift type's name from the content ("T-bar"), or null to name the Kind.</summary>
        string TypeName { get; }
        LiftKind Kind { get; }
        int CapacityPerHour { get; }
        int LengthM { get; }
        int VerticalM { get; }
        /// <summary>Null when the build date or the calendar is unavailable.</summary>
        int? BuiltYear { get; }
        LiftStatus Status { get; }
        /// <summary>Why the lift is not running, in words, or null.</summary>
        string StatusCause { get; }
        int RidersPerHour { get; }
        int QueueLength { get; }
        /// <summary>For a rider joining now; while the lift closes, for the last rider in its queue.</summary>
        int WaitMinutes { get; }
        /// <summary>Mechanical condition, 0-1; null until lifts wear (#1864).</summary>
        float? Condition { get; }
        /// <summary>Null where the game earns no revenue per lift (passes are sold
        /// for the domain, #1751).</summary>
        long? RevenueToday { get; }
        /// <summary>Running cost so far today, in minor units, or null.</summary>
        long? RunningCostToday { get; }
        long? OperatingCostPerDay { get; }
        /// <summary>Operators assigned to this lift. Zero for an uncovered or fixture lift.</summary>
        int? Staff { get; }
        /// <summary>The drive's power in kilowatts, or null when the lift's machine is unknown.</summary>
        float? PowerKilowatts { get; }
    }

    /// <summary>Who waits at a lift, who is coming and why (#1861).</summary>
    public interface ILiftQueueView
    {
        /// <summary>The lift's segment in the piste network: its ID in the native module.</summary>
        ulong LineId { get; }
        int Beginners { get; }
        int Intermediates { get; }
        int Experts { get; }
        /// <summary>Guests who chose this lift and have not joined its queue yet.</summary>
        int OnTheirWay { get; }
        /// <summary>Why the queue is what it is, and whether the lift holds everything up today, in the module's words.</summary>
        string QueueCause { get; }
        /// <summary>What helps against either, or empty when nothing needs to.</summary>
        string QueueRemedy { get; }
        /// <summary>Whether the queue is longer now than guests accept, and not getting shorter.</summary>
        bool QueueTooLong { get; }
    }

    /// <summary>A building's operating lifecycle, value for value Construction::Lifecycle:
    /// red, yellow and green (AUD-01), named so they never rely on colour.</summary>
    public enum BuildingLifecycle : uint
    {
        Closed,
        TestRun,
        Open
    }

    /// <summary>Temporary closures of an open building, bit for bit Construction::Closure.</summary>
    [System.Flags]
    public enum BuildingClosures : uint
    {
        None = 0,
        Daily = 1,
        Weather = 2,
        Safety = 4
    }

    /// <summary>A placed building as the native construction module publishes it, read only.</summary>
    public interface IBuildingView
    {
        ulong Id { get; }
        string Name { get; }
        long BuildCost { get; }
        /// <summary>When it was built, or null when the clock's calendar is unavailable.</summary>
        ResortDate? Built { get; }
        /// <summary>Null when the lifecycle is unavailable.</summary>
        BuildingLifecycle? Lifecycle { get; }
        BuildingClosures Closures { get; }
        (int Opens, int Closes)? OperatingHours { get; }
        /// <summary>World-space centre and size, for picking and the panel's footprint line.</summary>
        OloEngine.Vector3 Center { get; }
        OloEngine.Vector3 Size { get; }
    }

    /// <summary>One row of the Kestrel.ConstructionRecords view: a building, or another record kind named by its kind.</summary>
    public readonly struct BuildingRecord
    {
        public readonly ulong Id;
        public readonly string Name;
        public readonly long Cost;
        public readonly OloEngine.Vector3 Center;
        public readonly OloEngine.Vector3 Size;
        /// <summary>The published Lifecycle column: a BuildingLifecycle value.</summary>
        public readonly uint Lifecycle;
        public readonly uint Closures;
        /// <summary>Simulated second it was built.</summary>
        public readonly ulong BuiltAt;

        public BuildingRecord(ulong id, string name, long cost, OloEngine.Vector3 center, OloEngine.Vector3 size,
                              uint lifecycle = 0, uint closures = 0, ulong builtAt = 0)
        {
            Id = id;
            Name = name;
            Cost = cost;
            Center = center;
            Size = size;
            Lifecycle = lifecycle;
            Closures = closures;
            BuiltAt = builtAt;
        }
    }

    public sealed class ResortNotification
    {
        public int Id { get; }
        public NotificationKind Kind { get; }
        /// <summary>All of it: the line, then what an open message adds.</summary>
        public string Text { get; }
        public MessageTopic Topic { get; }
        /// <summary>The one short line that is always shown.</summary>
        public string Head { get; }
        /// <summary>What the message says once it is opened, or empty.</summary>
        public string More { get; }
        public ResortDate When { get; }
        /// <summary>The lift this notification is about, or -1.</summary>
        public int SubjectLiftId { get; }
        /// <summary>The placed thing it is about, or 0.</summary>
        public ulong SubjectBuilding { get; }
        /// <summary>Whether a click on it goes somewhere.</summary>
        public bool HasPlace => SubjectLiftId >= 0 || SubjectBuilding != 0;
        /// <summary>A click opens something: its place, or for new technology the research page.</summary>
        public bool Opens => HasPlace || Topic == MessageTopic.Research;
        /// <summary>It leaves by itself: the list of problems keeps saying it.</summary>
        public bool Passes { get; set; }
        /// <summary>The other placed things that began with it: one row, and each click goes to the next of them.</summary>
        internal IReadOnlyList<ulong> Others { get; set; } = Array.Empty<ulong>();
        private int m_Visited;
        /// <summary>Every placed thing its words name.</summary>
        internal IReadOnlyList<ulong> Named { get; set; } = Array.Empty<ulong>();

        /// <summary>The same message after one of the things it names was given another name (#2286).</summary>
        internal ResortNotification Renamed(string from, string to, IReadOnlyList<string> names) =>
            new ResortNotification(Id, Kind, MessageText.Renamed(Text, from, to), When, SubjectLiftId, SubjectBuilding, Topic, MessageText.Renamed(More, from, to), names)
            {
                Passes = Passes, Others = Others, Named = Named, m_Visited = m_Visited
            };

        /// <summary>Where this click goes: to the subject, then to each of <see cref="Others"/>.</summary>
        /// <param name="last">Nothing is left to show: the row can go.</param>
        internal (int Lift, ulong Building) Visit(out bool last)
        {
            int at = m_Visited++;
            last = at >= Others.Count;
            return at == 0 || at > Others.Count ? (SubjectLiftId, SubjectBuilding) : (-1, Others[at - 1]);
        }

        public ResortNotification(int id, NotificationKind kind, string text, ResortDate when, int subjectLiftId, ulong subjectBuilding = 0,
                                  MessageTopic topic = MessageTopic.Lift, string more = null, IReadOnlyList<string> names = null)
        {
            Id = id;
            Kind = kind;
            Text = text;
            Topic = topic;
            Head = MessageText.Head(text, names);
            More = more ?? MessageText.Rest(text, names);
            When = when;
            SubjectLiftId = subjectLiftId;
            SubjectBuilding = subjectBuilding;
        }
    }

    /// <summary>A state view that knows how the day in progress goes as a business.</summary>
    public interface IBusinessToday
    {
        /// <summary>The Finance page's row "Today" (Kestrel.BusinessDays), or null in a world without an economy.</summary>
        BusinessDay? BusinessToday { get; }
    }

    public interface IResortStateView
    {
        ResortDate Date { get; }
        bool ClockAvailable { get; }
        /// <summary>The clock's simulated second (meaningful while ClockAvailable).</summary>
        ulong Now { get; }
        /// <summary>The clock's calendar, or null while the clock is unavailable.</summary>
        ResortCalendar? Calendar { get; }
        WeatherView? Weather { get; }
        /// <summary>Cash of the resort's book in ledger hundredths, or null when there is
        /// no book or the ledger's views are not one complete publish.</summary>
        long? Money { get; }
        int? Guests { get; }
        /// <summary>Resort rating on a 0-5 scale.</summary>
        float? Rating { get; }
        SimSpeed Speed { get; }
        bool Advancing { get; }
        /// <summary>The level the clock last ran at; resuming returns to it, whoever
        /// stopped the clock and however late in a tick the level was set.</summary>
        SimSpeed LastRunningSpeed { get; }
        /// <summary>Highest numbered speed level the simulation offers.</summary>
        SimSpeed MaxSpeed { get; }
        /// <summary>Whether the lifts can run today: a day of the ski season.</summary>
        bool InSkiSeason { get; }
        /// <summary>The clock's event that ended the last advance, or null.</summary>
        ClockEvent? StoppedBy { get; }
        /// <summary>That event's own code: which alert it was.</summary>
        uint StopCode { get; }
        /// <summary>Why the clock stopped by itself (a stop condition fired), or
        /// null while it runs or when the player paused it.</summary>
        string StopReason { get; }
        string SpeedRefusal { get; }
        /// <summary>Why the last advance-to request was refused, in words, or null.</summary>
        string AdvanceRefusal { get; }
        /// <summary>The stop conditions an advance is offered with (a ClockEvent bit mask).</summary>
        uint DefaultStopMask { get; }
        /// <summary>Null until a native lift view is available.</summary>
        IReadOnlyList<ILiftView> Lifts { get; }
        /// <summary>What the simulation itself reports, newest last, or null until a native view is
        /// available. ResortEvents adds them to what it derives from the other views.</summary>
        IReadOnlyList<ResortNotification> Notifications { get; }
        ILiftView FindLift(int id);
        IReadOnlyList<IBuildingView> Buildings { get; }
        IBuildingView FindBuilding(ulong id);
        /// <summary>Changes whenever any value above changes, so the UI rebuilds its
        /// text only then.</summary>
        long Revision { get; }
    }

    /// <summary>Requests the UI may make. The simulation applies them on its own
    /// tick and may refuse them; the UI shows the result through the view.</summary>
    public interface IResortCommands
    {
        void RequestSpeed(SimSpeed speed);
        /// <summary>Kestrel.AdvanceTo: run to the target, or until a stop condition fires.</summary>
        void RequestAdvance(AdvanceRequest request);
    }

    /// <summary>The Kestrel.AdvanceTo payload, field for field AdvanceToCommand.</summary>
    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
    public readonly struct AdvanceRequest
    {
        /// <summary>Simulated second to stop at, or 0 for no target date.</summary>
        public readonly ulong Target;
        /// <summary>ClockEvent bits: stop when an event of one of these classes is delivered.</summary>
        public readonly uint StopMask;
        /// <summary>1-5, or 0 for as fast as the step budgets allow.</summary>
        public readonly uint Speed;

        public AdvanceRequest(ulong target, uint stopMask, uint speed = 0)
        {
            Target = target;
            StopMask = stopMask;
            Speed = speed;
        }
    }
}
