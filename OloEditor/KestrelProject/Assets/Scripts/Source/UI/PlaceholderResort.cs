using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
    // HudSeamChecks fixture for the presenters and input controls.
    internal sealed class PlaceholderResort : IResortStateView, IResortCommands
    {
        private sealed class PlaceholderBuilding : IBuildingView
        {
            public ulong Id { get; set; }
            public string Name { get; set; }
            public long BuildCost { get; set; }
            public ResortDate Built { get; set; }
            ResortDate? IBuildingView.Built => Built;
            public bool Open { get; set; }
            BuildingLifecycle? IBuildingView.Lifecycle => BuildingLifecycle.Open;
            BuildingClosures IBuildingView.Closures => Open ? BuildingClosures.None : BuildingClosures.Daily;
            public (int Opens, int Closes)? OperatingHours => (OpeningMinute, ClosingMinute);
            public OloEngine.Vector3 Center { get; set; }
            public OloEngine.Vector3 Size { get; set; }
            public bool Seen { get; set; }
        }

        private sealed class PlaceholderLift : ILiftView
        {
            public int Id { get; set; }
            public string Name { get; set; }
            public string TypeName => null;
            public LiftKind Kind { get; set; }
            public int CapacityPerHour { get; set; }
            public int LengthM { get; set; }
            public int VerticalM { get; set; }
            public int? BuiltYear { get; set; }
            public LiftStatus Status { get; set; }
            public string StatusCause { get; set; }
            public int RidersPerHour { get; set; }
            public int QueueLength { get; set; }
            public int WaitMinutes { get; set; }
            public float Condition { get; set; }
            public long RevenueToday { get; set; }
            public long OperatingCostPerDay { get; set; }
            public int Staff { get; set; }
            float? ILiftView.Condition => Condition;
            long? ILiftView.RevenueToday => RevenueToday;
            long? ILiftView.RunningCostToday => null;
            long? ILiftView.OperatingCostPerDay => OperatingCostPerDay;
            int? ILiftView.Staff => Staff;
            float? ILiftView.PowerKilowatts => null;
            public float Popularity { get; set; }
            public double RevenueAccumulator { get; set; }
        }

        /// <summary>Simulated minutes per real second at speed level 1; level n runs n times faster.</summary>
        public const float MinutesPerSecondAtSpeed1 = 2.0f;
        public const int OpeningMinute = 8 * 60 + 30;
        public const int ClosingMinute = 16 * 60 + 30;
        /// <summary>Simulated minute of the first day at which the T-bar breaks down.</summary>
        public const int BreakdownMinute = 9 * 60 + 40;
        public const int TBarId = 1;
        public const int ChairId = 2;

        private readonly List<PlaceholderLift> m_Lifts = new List<PlaceholderLift>();
        private readonly List<ILiftView> m_LiftViews = new List<ILiftView>();
        private readonly List<ResortNotification> m_Notifications = new List<ResortNotification>();
        private readonly Func<long> m_Money;
        private readonly Func<IEnumerable<BuildingRecord>> m_BuildingSource;
        private readonly Func<long> m_BuildingVersion;
        private long m_SyncedBuildingVersion = long.MinValue;
        private readonly Dictionary<ulong, PlaceholderBuilding> m_BuildingsById = new Dictionary<ulong, PlaceholderBuilding>();
        private readonly Dictionary<ulong, ResortDate> m_BuiltDates = new Dictionary<ulong, ResortDate>();
        private readonly List<PlaceholderBuilding> m_Buildings = new List<PlaceholderBuilding>();
        private readonly List<IBuildingView> m_BuildingViews = new List<IBuildingView>();
        private readonly Queue<SimSpeed> m_SpeedRequests = new Queue<SimSpeed>();
        private double m_Minutes; // simulated minutes since the start date's midnight
        private int m_NextNotificationId = 1;
        private bool m_BrokeDown;
        private bool m_Reopened;
        private int m_StartDayIndex;
        private int m_RevenueDay;
        private double m_SnowDepthCm = 85;
        private long m_Signature;
        /// <summary>Fare share per ride: a placeholder, not tuning.</summary>
        private const double RevenuePerRide = 0.35;
        /// <summary>Snow added per simulated day of snowfall: a placeholder.</summary>
        private const double SnowfallCmPerDay = 6;

        public ResortDate Date { get; private set; }
        public WeatherView Weather { get; private set; }
        public long? Money => m_Money();
        public ulong Now => (ulong)Math.Round(m_Minutes * 60);
        public ResortCalendar? Calendar => new ResortCalendar(1950, 12, 16, OpeningMinute * 60);
        public uint DefaultStopMask => ClockEvents.Bit(ClockEvent.Alert);
        public string AdvanceRefusal => null;
        /// <summary>The advance requests the seam test sent; the placeholder never runs them.</summary>
        public List<AdvanceRequest> AdvanceRequests { get; } = new List<AdvanceRequest>();
        public int Guests { get; private set; }
        public float Rating { get; private set; }
        public SimSpeed Speed { get; private set; } = SimSpeed.Speed1;
        public SimSpeed LastRunningSpeed { get; private set; } = SimSpeed.Speed1;
        private WeatherKind m_LastWeatherKind = WeatherKind.Snowfall;
        public SimSpeed MaxSpeed => SimSpeed.Speed5;
        public string StopReason { get; private set; }
        public bool InSkiSeason => true;
        public ClockEvent? StoppedBy => null;
        public uint StopCode => 0;
        public bool ClockAvailable => true;
        public bool Advancing => false;
        public string SpeedRefusal => null;
        WeatherView? IResortStateView.Weather => Weather;
        int? IResortStateView.Guests => Guests;
        float? IResortStateView.Rating => Rating;
        public IReadOnlyList<ILiftView> Lifts => m_LiftViews;
        public IReadOnlyList<ResortNotification> Notifications => m_Notifications;
        /// <summary>How many speed requests the tick has applied; the seam test reads it.</summary>
        public int AppliedSpeedRequests { get; private set; }

        /// <param name="money">Where the money figure comes from. The HUD shows the
        /// same balance the build mode spends, so the two can never disagree.</param>
        /// <param name="buildingVersion">Changes when the build tools place or remove a
        /// building; the placeholder re-reads <paramref name="buildings"/> only then.
        /// Null re-reads every tick.</param>
        public PlaceholderResort(Func<long> money, Func<IEnumerable<BuildingRecord>> buildings = null,
                                 Func<long> buildingVersion = null)
        {
            m_Money = money ?? (() => 0);
            m_BuildingSource = buildings;
            m_BuildingVersion = buildingVersion;
            m_StartDayIndex = (int)ResortDate.DayIndex(1950, 12, 16);
            m_Minutes = OpeningMinute - 10;
            AddLift(TBarId, "Weisshorn T-bar", LiftKind.TBar, 900, 1150, 310, 1946, 0.62f, 0.55f);
            AddLift(ChairId, "Alp Grüm double chair", LiftKind.Chairlift, 600, 1840, 520, 1950, 0.38f, 0.93f);
            Refresh(0);
        }

        public long Revision { get; private set; }
        public IReadOnlyList<IBuildingView> Buildings => m_BuildingViews;

        public IBuildingView FindBuilding(ulong id) => m_BuildingsById.TryGetValue(id, out var building) ? building : null;

        // Mirror the build tools' placements: a new one is "built" today, an undone
        // one disappears. Status follows opening hours like the lifts.
        private void SyncBuildings(bool open)
        {
            long version = m_BuildingVersion?.Invoke() ?? long.MaxValue - 1;
            bool changed = m_BuildingVersion == null || version != m_SyncedBuildingVersion;
            if (!changed)
            {
                foreach (var building in m_Buildings)
                    building.Open = open;
                return;
            }
            m_SyncedBuildingVersion = version;
            foreach (var building in m_Buildings)
                building.Seen = false;
            if (m_BuildingSource != null)
            {
                foreach (BuildingRecord record in m_BuildingSource())
                {
                    if (record.Id == 0)
                        continue;
                    if (!m_BuildingsById.TryGetValue(record.Id, out var building))
                    {
                        // An undone and redone building keeps its entity ID and its date.
                        if (!m_BuiltDates.TryGetValue(record.Id, out ResortDate built))
                        {
                            built = Date;
                            m_BuiltDates[record.Id] = built;
                        }
                        building = new PlaceholderBuilding { Id = record.Id, Built = built };
                        m_Buildings.Add(building);
                        m_BuildingViews.Add(building);
                        m_BuildingsById[record.Id] = building;
                    }
                    building.Name = record.Name;
                    building.BuildCost = record.Cost;
                    building.Center = record.Center;
                    building.Size = record.Size;
                    building.Seen = true;
                }
            }
            for (int i = m_Buildings.Count - 1; i >= 0; --i)
            {
                if (!m_Buildings[i].Seen)
                {
                    m_BuildingsById.Remove(m_Buildings[i].Id);
                    m_Buildings.RemoveAt(i);
                    m_BuildingViews.RemoveAt(i);
                }
                else
                {
                    m_Buildings[i].Open = open;
                }
            }
        }

        public ILiftView FindLift(int id)
        {
            foreach (var lift in m_Lifts)
            {
                if (lift.Id == id)
                    return lift;
            }
            return null;
        }

        public void RequestSpeed(SimSpeed speed)
        {
            m_SpeedRequests.Enqueue(speed);
        }

        public void RequestAdvance(AdvanceRequest request) => AdvanceRequests.Add(request);

        /// <summary>The simulation tick: apply queued commands, then advance the
        /// clock by real seconds times the speed level.</summary>
        public void Advance(float realSeconds)
        {
            while (m_SpeedRequests.Count > 0)
            {
                SimSpeed requested = m_SpeedRequests.Dequeue();
                if (requested < SimSpeed.Paused || (requested > MaxSpeed && requested != SimSpeed.Watch))
                    continue;
                Speed = requested;
                if (requested != SimSpeed.Paused)
                    LastRunningSpeed = requested;
                StopReason = null;
                ++AppliedSpeedRequests;
            }

            if (Speed == SimSpeed.Paused || !(realSeconds > 0) || float.IsInfinity(realSeconds))
            {
                Refresh(0);
                return;
            }
            double target = m_Minutes + realSeconds * (Speed == SimSpeed.Watch ? 1.0 / 60.0 : MinutesPerSecondAtSpeed1 * (int)Speed);
            // The scripted breakdown is a stop condition: the clock stops at the
            // event, whatever the speed, so no speed skips past it.
            bool stop = !m_BrokeDown && target >= BreakdownMinute;
            if (stop)
                target = BreakdownMinute;
            // Step at most one simulated minute at a time, so snow and revenue are
            // credited to the day and the opening hours each minute belongs to.
            // Step on whole simulated-minute boundaries and credit revenue and snow
            // once per completed minute, at that minute's rates: every frame size and
            // speed performs the same additions, so totals match exactly.
            while (m_Minutes < target)
            {
                double boundary = Math.Floor(m_Minutes) + 1.0;
                if (boundary <= target)
                {
                    AccrueMinute();
                    m_Minutes = boundary;
                }
                else
                {
                    m_Minutes = target;
                }
                Refresh(0);
            }
            if (stop)
            {
                BreakDown();
                Refresh(0);
            }
        }

        private void BreakDown()
        {
            m_BrokeDown = true;
            var lift = m_Lifts[0];
            lift.Status = LiftStatus.BrokenDown;
            lift.StatusCause = "Drive bullwheel bearing failed";
            Speed = SimSpeed.Paused;
            StopReason = $"The {lift.Name} has broken down";
            Notify(NotificationKind.Problem, $"The {lift.Name} has broken down. Riders are being evacuated.", lift.Id);
        }

        private void Notify(NotificationKind kind, string text, int liftId)
        {
            m_Notifications.Add(new ResortNotification(m_NextNotificationId++, kind, text, Date, liftId, topic: MessageTopic.Lift));
        }

        private void AddLift(int id, string name, LiftKind kind, int capacity, int length, int vertical, int built,
                             float popularity, float condition)
        {
            var lift = new PlaceholderLift
            {
                Id = id,
                Name = name,
                Kind = kind,
                CapacityPerHour = capacity,
                LengthM = length,
                VerticalM = vertical,
                BuiltYear = built,
                Popularity = popularity,
                Condition = condition,
                Staff = kind == LiftKind.TBar ? 3 : 5,
                OperatingCostPerDay = kind == LiftKind.TBar ? 18_000 : 34_000,
                Status = LiftStatus.Closed
            };
            m_Lifts.Add(lift);
            m_LiftViews.Add(lift);
        }

        // Credit one completed simulated minute at its rates (the state the last Refresh
        // left): riders times the fare share, and snow while it falls.
        private void AccrueMinute()
        {
            if (m_LastWeatherKind == WeatherKind.Snowfall)
                m_SnowDepthCm += SnowfallCmPerDay / 1440.0;
            foreach (var lift in m_Lifts)
            {
                lift.RevenueAccumulator += lift.RidersPerHour / 60.0 * RevenuePerRide;
                long whole = (long)lift.RevenueAccumulator;
                lift.RevenueToday += whole;
                lift.RevenueAccumulator -= whole;
            }
        }

        private void Refresh(double elapsedMinutes)
        {
            int day = (int)Math.Floor(m_Minutes / 1440.0);
            int minuteOfDay = (int)(m_Minutes - day * 1440.0);
            ResortDate.FromDayIndex(m_StartDayIndex + day, out int year, out int month, out int dayOfMonth);
            Date = new ResortDate(year, month, dayOfMonth, minuteOfDay);

            bool open = minuteOfDay >= OpeningMinute && minuteOfDay < ClosingMinute;
            SyncBuildings(open);
            // A smooth daily curve: arrivals in the morning, a midday peak, departures.
            double dayFraction = open ? (minuteOfDay - OpeningMinute) / (double)(ClosingMinute - OpeningMinute) : 0;
            Guests = open ? (int)(1240 * Math.Sin(Math.PI * Math.Min(1.0, dayFraction * 1.15))) : 0;
            if (Guests < 0)
                Guests = 0;

            WeatherKind kind = (day % 3) switch { 0 => WeatherKind.Snowfall, 1 => WeatherKind.Clear, _ => WeatherKind.Cloudy };
            float temperature = -9.0f + 6.0f * (float)Math.Sin(Math.PI * minuteOfDay / 1440.0);
            m_LastWeatherKind = kind;
            Weather = new WeatherView(kind, temperature, (int)m_SnowDepthCm);
            if (day != m_RevenueDay)
            {
                m_RevenueDay = day;
                foreach (var lift in m_Lifts)
                    lift.RevenueToday = 0;
            }

            if (m_BrokeDown && !m_Reopened && day >= 1)
            {
                // Overnight repair: the lift reopens next morning, and the player hears it.
                m_Reopened = true;
                m_Lifts[0].Status = LiftStatus.Closed;
                m_Lifts[0].StatusCause = null;
                m_Lifts[0].Condition = 0.8f;
                Notify(NotificationKind.Info, $"The {m_Lifts[0].Name} has been repaired.", m_Lifts[0].Id);
            }

            int brokenCapacity = 0;
            foreach (var lift in m_Lifts)
            {
                if (lift.Status != LiftStatus.BrokenDown)
                    lift.Status = open ? LiftStatus.Running : LiftStatus.Closed;
                if (lift.Status == LiftStatus.BrokenDown)
                    brokenCapacity += lift.CapacityPerHour;
            }

            foreach (var lift in m_Lifts)
            {
                int demand = (int)(Guests * lift.Popularity * 1.6f);
                if (lift.Status == LiftStatus.Running)
                {
                    // Skiers from a broken lift crowd the ones still running.
                    demand += (int)(brokenCapacity * 0.25f * (Guests / 1240.0f));
                    lift.RidersPerHour = Math.Min(demand, lift.CapacityPerHour);
                    lift.QueueLength = Math.Max(0, demand - lift.CapacityPerHour) / 4;
                    lift.WaitMinutes = lift.CapacityPerHour > 0 ? lift.QueueLength * 60 / lift.CapacityPerHour : 0;
                }
                else
                {
                    lift.RidersPerHour = 0;
                    lift.QueueLength = lift.Status == LiftStatus.BrokenDown ? demand / 6 : 0;
                    lift.WaitMinutes = 0;
                }
            }

            float waitPenalty = 0;
            foreach (var lift in m_Lifts)
                waitPenalty += Math.Min(1.0f, lift.WaitMinutes / 30.0f);
            Rating = Math.Max(0.0f, Math.Min(5.0f, 3.9f - waitPenalty * 0.6f - (m_BrokeDown && !m_Reopened ? 0.4f : 0.0f)));

            long signature = Signature();
            if (signature != m_Signature || Revision == 0)
            {
                m_Signature = signature;
                ++Revision;
            }
        }

        // Everything the view shows, folded into one number: the revision moves when it does.
        private long Signature()
        {
            unchecked
            {
                long h = 17;
                void Mix(long v) => h = h * 31 + v;
                Mix(Date.Day + Date.Month * 32 + Date.Year * 512L);
                Mix(Date.MinuteOfDay);
                Mix(Money ?? long.MinValue);
                Mix(Guests);
                Mix((long)Math.Round(Rating * 10));
                Mix((int)Speed);
                Mix(StopReason == null ? 0 : StopReason.GetHashCode());
                Mix((int)Weather.Kind);
                Mix((long)Math.Round(Weather.TemperatureC));
                Mix(Weather.SnowDepthCm);
                Mix(m_Notifications.Count);
                foreach (var building in m_Buildings)
                {
                    Mix((long)building.Id);
                    Mix(building.Open ? 1 : 0);
                }
                foreach (var lift in m_Lifts)
                {
                    Mix((int)lift.Status);
                    Mix(lift.RidersPerHour);
                    Mix(lift.QueueLength);
                    Mix(lift.WaitMinutes);
                    Mix((long)Math.Round(lift.Condition * 100));
                    Mix(lift.RevenueToday);
                }
                return h;
            }
        }

    }
}
