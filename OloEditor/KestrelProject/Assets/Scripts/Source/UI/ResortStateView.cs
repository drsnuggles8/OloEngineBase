using System.Collections.Generic;

namespace Kestrel.UI
{
    // The one seam between the game UI and the simulation (#1753). The UI reads
    // an IResortStateView and sends IResortCommands; it never writes
    // authoritative state. Today a PlaceholderResort implements both. When the
    // native module's read-only state views and command interface land (#1731),
    // one adapter implementing these two interfaces replaces the placeholder and
    // no presenter or widget code changes.

    /// <summary>Pause plus numbered speed levels. A level changes only how much
    /// simulated time passes per real second, never the outcome (constitution
    /// principle 5, #1842).</summary>
    public enum SimSpeed
    {
        Paused = 0,
        Speed1 = 1,
        Speed2 = 2,
        Speed3 = 3,
        Speed4 = 4,
        Speed5 = 5
    }

    public enum WeatherKind
    {
        Clear,
        Cloudy,
        Snowfall,
        Fog,
        Storm
    }

    public enum LiftKind
    {
        TBar,
        Chairlift,
        Gondola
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
    }

    public readonly struct WeatherView
    {
        public readonly WeatherKind Kind;
        public readonly float TemperatureC;
        public readonly int SnowDepthCm;

        public WeatherView(WeatherKind kind, float temperatureC, int snowDepthCm)
        {
            Kind = kind;
            TemperatureC = temperatureC;
            SnowDepthCm = snowDepthCm;
        }
    }

    /// <summary>Read-only facts about one lift, as the simulation knows them.</summary>
    public interface ILiftView
    {
        int Id { get; }
        string Name { get; }
        LiftKind Kind { get; }
        int CapacityPerHour { get; }
        int LengthM { get; }
        int VerticalM { get; }
        int BuiltYear { get; }
        LiftStatus Status { get; }
        /// <summary>Why the lift is not running, in words, or null.</summary>
        string StatusCause { get; }
        int RidersPerHour { get; }
        int QueueLength { get; }
        int WaitMinutes { get; }
        /// <summary>Mechanical condition, 0-1.</summary>
        float Condition { get; }
        long RevenueToday { get; }
        long OperatingCostPerDay { get; }
        int Staff { get; }
    }

    /// <summary>A building as the build tools placed it, read only.</summary>
    public interface IBuildingView
    {
        ulong Id { get; }
        string Name { get; }
        long BuildCost { get; }
        ResortDate Built { get; }
        bool Open { get; }
        /// <summary>World-space centre and size, for picking and the panel's footprint line.</summary>
        OloEngine.Vector3 Center { get; }
        OloEngine.Vector3 Size { get; }
    }

    /// <summary>What a build tool reports about one placed building.</summary>
    public readonly struct BuildingRecord
    {
        public readonly ulong Id;
        public readonly string Name;
        public readonly long Cost;
        public readonly OloEngine.Vector3 Center;
        public readonly OloEngine.Vector3 Size;

        public BuildingRecord(ulong id, string name, long cost, OloEngine.Vector3 center, OloEngine.Vector3 size)
        {
            Id = id;
            Name = name;
            Cost = cost;
            Center = center;
            Size = size;
        }
    }

    public sealed class ResortNotification
    {
        public int Id { get; }
        public NotificationKind Kind { get; }
        public string Text { get; }
        public ResortDate When { get; }
        /// <summary>The lift this notification is about, or -1.</summary>
        public int SubjectLiftId { get; }

        public ResortNotification(int id, NotificationKind kind, string text, ResortDate when, int subjectLiftId)
        {
            Id = id;
            Kind = kind;
            Text = text;
            When = when;
            SubjectLiftId = subjectLiftId;
        }
    }

    public interface IResortStateView
    {
        ResortDate Date { get; }
        WeatherView Weather { get; }
        long Money { get; }
        int Guests { get; }
        /// <summary>Resort rating on a 0-5 scale.</summary>
        float Rating { get; }
        SimSpeed Speed { get; }
        /// <summary>The level the clock last ran at; resuming returns to it, whoever
        /// stopped the clock and however late in a tick the level was set.</summary>
        SimSpeed LastRunningSpeed { get; }
        /// <summary>Highest speed level the simulation offers.</summary>
        SimSpeed MaxSpeed { get; }
        /// <summary>Why the clock stopped by itself (a stop condition fired), or
        /// null while it runs or when the player paused it.</summary>
        string StopReason { get; }
        IReadOnlyList<ILiftView> Lifts { get; }
        /// <summary>Newest last. The view keeps them; the UI decides which to show.</summary>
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
    }
}
