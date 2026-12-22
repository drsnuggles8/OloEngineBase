using System;
using System.Runtime.CompilerServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern uint Guests_GetFoodStop(float x, float z, ulong building, out float metres, out uint walk);
    }
}

namespace Kestrel.UI
{
    /// <summary>Whether guests can walk to a point from a station or a piste end they come past, as their
    /// own routing decides it (Kestrel::Guests::FindFoodStop).</summary>
    internal readonly struct FoodStop
    {
        /// <summary>Mirrors Kestrel::Guests::FoodStopState value for value.</summary>
        public enum Reach : uint
        {
            None,
            Open,
            Closed,
            NoWayThere,
            NoWayHome,
            Served
        }

        public readonly Reach State;
        public readonly float Metres;
        /// <summary>How far guests walk for a meal.</summary>
        public readonly uint Walk;

        public FoodStop(Reach state, float metres, uint walk)
        {
            State = state;
            Metres = metres;
            Walk = walk;
        }

        /// <param name="building">The placed building that asks, or 0 for a site nothing stands on yet.</param>
        public static FoodStop At(Vector3 absolute, ulong building = 0)
        {
            uint state = InternalCalls.Guests_GetFoodStop(absolute.X, absolute.Z, building, out float metres, out uint walk);
            return new FoodStop((Reach)state, metres, walk);
        }
    }

    /// <summary>
    /// What a placed building does and how to put it to work (#1866), in the words of the building
    /// panel. A restaurant or hut says whether guests can reach it, because one out of their reach
    /// opens, costs money and serves nobody.
    /// </summary>
    internal static class BuildingService
    {
        public static bool ServesFood(string definitionId) =>
            definitionId == "kestrel.building.restaurant" || definitionId == "kestrel.building.hut";

        /// <summary>One line on where the guests would come from.</summary>
        public static string Reach(FoodStop stop) => stop.State switch
        {
            FoodStop.Reach.Open => $"Guests walk {(int)Math.Round(stop.Metres)} m from an open stop",
            FoodStop.Reach.Closed => $"The stop {(int)Math.Round(stop.Metres)} m away is closed",
            FoodStop.Reach.NoWayThere => $"No open way to the stop {(int)Math.Round(stop.Metres)} m away",
            FoodStop.Reach.NoWayHome => $"No way home from the stop {(int)Math.Round(stop.Metres)} m away",
            FoodStop.Reach.Served => $"The stop {(int)Math.Round(stop.Metres)} m away is already served",
            _ => $"No station or piste end within {stop.Walk} m"
        };

        /// <summary>The build tool's verdict on a valid site, before the player pays.</summary>
        public static string SiteHint(FoodStop stop) => stop.State switch
        {
            FoodStop.Reach.Open => "Valid. " + Reach(stop),
            FoodStop.Reach.Closed => "Valid. " + Reach(stop),
            FoodStop.Reach.NoWayThere => $"Valid, but no guests: no open way to the stop {(int)Math.Round(stop.Metres)} m away",
            FoodStop.Reach.NoWayHome => $"Valid, but no guests: no way home from the stop {(int)Math.Round(stop.Metres)} m away",
            FoodStop.Reach.Served => $"Valid, but no guests: the stop {(int)Math.Round(stop.Metres)} m away is already served",
            _ => $"Valid, but no guests: no station or piste end within {stop.Walk} m"
        };

        /// <summary>The panel of a building that is neither a lift, a piste nor snow plant.
        /// <paramref name="stop"/> is null for a building that serves no food.</summary>
        public static InfoPanelContent Describe(IBuildingView building, InfoPanelContent original, ulong remaining, long testCost,
                                                FoodStop? stop, ulong? meals, long? income)
        {
            string state = building.Lifecycle switch
            {
                BuildingLifecycle.Closed => $"Test for {KestrelMoney.FormatMoney(testCost)}, then open",
                BuildingLifecycle.TestRun => InfoPanel.TestStatus(remaining),
                _ => original.Badge.Label
            };
            string cost = $"Build cost {KestrelMoney.FormatMoney(building.BuildCost)}";
            if (!(stop is FoodStop reach))
                return new InfoPanelContent(original.Title, original.Subtitle, original.Badge, $"{state}\n{cost}", original.Detail);
            string trade = building.Lifecycle == BuildingLifecycle.Open && meals is ulong served && income is long taken
                ? $"Meals in the resort today {HudFormat.Number((long)served)}, income {KestrelMoney.FormatMoney(taken)}"
                : "Lunch and shelter from the cold";
            return new InfoPanelContent(original.Title, $"Food and shelter   {cost}", original.Badge, $"{state}\n{Reach(reach)}\n{trade}",
                                        "Guests look for lunch after three hours outside.\nCold or tired guests rest for free.\nFirst opening ends the refund.");
        }
    }
}
