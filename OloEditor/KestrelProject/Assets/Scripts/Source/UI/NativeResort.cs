using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    internal sealed class NativeResort : IResortStateView, IResortCommands
    {
        private const string ClockView = "Kestrel.Clock";
        private const string WeatherStateView = "Kestrel.Weather";
        private const string SetSpeedCommand = "Kestrel.SetSimulationSpeed";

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
            public ResortDate Built { get; set; }
            public ulong Id => Record.Id;
            public string Name => Record.Name;
            public long BuildCost => Record.Cost;
            public Vector3 Center => Record.Center;
            public Vector3 Size => Record.Size;
            public bool? Open => null;
            public (int Opens, int Closes)? OperatingHours => null;
        }

        private readonly Func<long> m_Balance;
        private readonly Func<long> m_PlacementVersion;
        private readonly Func<IEnumerable<BuildingRecord>> m_Placements;
        private readonly Func<ulong, CommandStatus> m_Status;
        private readonly Func<ulong, string> m_RefusalReason;
        private readonly List<ulong> m_Pending = new List<ulong>();
        private readonly Dictionary<ulong, PlacedBuilding> m_KnownBuildings = new Dictionary<ulong, PlacedBuilding>();
        private readonly List<IBuildingView> m_Buildings = new List<IBuildingView>();
        private ulong m_ViewVersion;
        private long m_LastPlacementVersion;
        private int[] m_SignedColumn = new int[1];
        private uint[] m_UnsignedColumn = new uint[1];
        private float[] m_WeatherColumn = new float[1];
        private ClockStopKind m_StopKind;
        private uint m_StopClass;

        internal NativeResort(Func<long> balance, Func<long> placementVersion, Func<IEnumerable<BuildingRecord>> placements,
                              Func<ulong, CommandStatus> status = null, Func<ulong, string> refusalReason = null)
        {
            m_Balance = balance;
            m_PlacementVersion = placementVersion;
            m_Placements = placements;
            m_Status = status ?? GameCommands.GetStatus;
            m_RefusalReason = refusalReason ?? GameCommands.GetRefusalReason;
        }

        public ResortDate Date { get; private set; }
        public bool ClockAvailable { get; private set; }
        public WeatherView? Weather { get; private set; }
        public long Money { get; private set; }
        public int? Guests => null; // #1745
        public float? Rating => null; // #1860
        public IReadOnlyList<ILiftView> Lifts => null; // #1743
        public IReadOnlyList<ResortNotification> Notifications => null; // #1864 supplies the first lift disruption alerts.
        public ILiftView FindLift(int id) => null;
        public IReadOnlyList<IBuildingView> Buildings => m_Buildings;

        public IBuildingView FindBuilding(ulong id)
        {
            foreach (IBuildingView building in m_Buildings)
                if (building.Id == id)
                    return building;
            return null;
        }

        public SimSpeed Speed { get; private set; }
        public SimSpeed LastRunningSpeed { get; private set; }
        public SimSpeed MaxSpeed { get; private set; }
        public bool Advancing { get; private set; }
        public string StopReason { get; private set; }
        public string SpeedRefusal { get; private set; }
        public long Revision { get; private set; }

        public void RequestSpeed(SimSpeed speed)
        {
            CommandReceipt receipt = GameCommands.Submit(SetSpeedCommand, new SetSpeedPayload(speed));
            if (receipt.Accepted)
                m_Pending.Add(receipt.Id);
            SetRefusal(receipt.Reason);
        }

        public void Refresh()
        {
            RefreshClock();
            RefreshWeather();
            for (int i = 0; i < m_Pending.Count;)
            {
                ulong id = m_Pending[i];
                CommandStatus status = m_Status(id);
                if (status == CommandStatus.Queued)
                {
                    ++i;
                    continue;
                }
                if (status == CommandStatus.Refused)
                    SetRefusal(m_RefusalReason(id));
                m_Pending.RemoveAt(i);
            }

            long balance = m_Balance();
            if (Money != balance)
            {
                Money = balance;
                ++Revision;
            }

            long version = m_PlacementVersion();
            if (version != m_LastPlacementVersion)
            {
                RefreshBuildings();
                m_LastPlacementVersion = version;
                ++Revision;
            }
        }

        private void SetRefusal(string reason)
        {
            if (SpeedRefusal == reason)
                return;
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
                    ++Revision;
                }
                return;
            }

            GameState.ReadColumn(ClockView, "Year", ref m_SignedColumn);
            var date = new ResortDate(m_SignedColumn[0], (int)Read("Month"), (int)Read("Day"), (int)Read("SecondOfDay") / 60);
            bool advancing = Read("Advancing") != 0;
            var speed = (SimSpeed)Read(advancing ? "AdvanceSpeed" : "Speed");
            var last = (SimSpeed)Read("LastRunningSpeed");
            var max = (SimSpeed)Read("MaxSpeed");
            var stop = (ClockStopKind)Read("StopReason");
            if (stop == ClockStopKind.Cancelled)
                stop = ClockStopKind.None;
            uint stopClass = stop == ClockStopKind.Event ? Read("StopClass") : 0;
            if (ClockAvailable && Date.Year == date.Year && Date.Month == date.Month && Date.Day == date.Day &&
                Date.MinuteOfDay == date.MinuteOfDay && Speed == speed && LastRunningSpeed == last && MaxSpeed == max &&
                Advancing == advancing && m_StopKind == stop && m_StopClass == stopClass)
                return;

            ClockAvailable = true;
            Date = date;
            Speed = speed;
            LastRunningSpeed = last;
            MaxSpeed = max;
            Advancing = advancing;
            m_StopKind = stop;
            m_StopClass = stopClass;
            StopReason = stop switch
            {
                ClockStopKind.Target => "target reached",
                ClockStopKind.Event => EventReason(stopClass),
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
            // A checkpoint restarts the view's version. Compare the single row
            // itself so an in-place restore also updates a paused HUD.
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

        // The indices follow ClockEventClass in KestrelClock.h.
        private static string EventReason(uint eventClass) => eventClass switch
        {
            0 => "new year",
            1 => "new season",
            2 => "new month",
            3 => "new day",
            4 => "ski season closed",
            5 => "ski season opened",
            6 => "lifts opened",
            7 => "lifts closed",
            8 => "scheduled event",
            9 => "resort alert",
            10 => "month end",
            _ => "clock event"
        };

        private void RefreshBuildings()
        {
            m_Buildings.Clear();
            foreach (BuildingRecord record in m_Placements())
            {
                if (!m_KnownBuildings.TryGetValue(record.Id, out PlacedBuilding building))
                {
                    building = new PlacedBuilding { Built = ClockAvailable ? Date : default };
                    m_KnownBuildings.Add(record.Id, building);
                }
                building.Record = record;
                m_Buildings.Add(building);
            }
        }
    }
}
