using System;
using System.Runtime.CompilerServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern uint Guests_GetFoodStop(float x, float z, out float metres, out uint walk);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Guests_GetSeating(ulong building, out uint insideTaken, out uint inside, out uint terraceTaken, out uint terrace, out uint outdoors);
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
            NoWayHome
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

        public static FoodStop At(Vector3 absolute)
        {
            uint state = InternalCalls.Guests_GetFoodStop(absolute.X, absolute.Z, out float metres, out uint walk);
            return new FoodStop((Reach)state, metres, walk);
        }
    }

    /// <summary>Whether guests sit outside now, or what keeps them in: Kestrel::Guests::TerraceState value for value.</summary>
    internal enum TerraceState : uint
    {
        Open,
        Wet,
        Windy,
        Cold,
        NoSun
    }

    /// <summary>The seats of a restaurant or hut and how many are taken now (Kestrel::Guests::SeatingOf).</summary>
    internal readonly struct Seating
    {
        public readonly uint InsideTaken, Inside, TerraceTaken, Terrace;
        public readonly TerraceState Outdoors;

        public Seating(uint insideTaken, uint inside, uint terraceTaken, uint terrace, TerraceState outdoors)
        {
            InsideTaken = insideTaken;
            Inside = inside;
            TerraceTaken = terraceTaken;
            Terrace = terrace;
            Outdoors = outdoors;
        }

        /// <summary>Null for a building that has no seats.</summary>
        public static Seating? Of(ulong building) =>
            InternalCalls.Guests_GetSeating(building, out uint insideTaken, out uint inside, out uint terraceTaken, out uint terrace, out uint outdoors)
                ? new Seating(insideTaken, inside, terraceTaken, terrace, (TerraceState)outdoors)
                : (Seating?)null;

        /// <summary>One line inside, one for the terrace.</summary>
        public string Lines()
        {
            string inside = $"Inside: {InsideTaken} of {Inside} seats taken";
            if (Terrace == 0)
                return inside;
            string why = Outdoors switch
            {
                TerraceState.Wet => "snow or rain",
                TerraceState.Windy => "too windy",
                TerraceState.Cold => "too cold",
                TerraceState.NoSun => "no sun",
                _ => null
            };
            // Whoever sat down before the weather turned finishes the meal.
            string outside = why == null || TerraceTaken > 0 ? $"{TerraceTaken} of {Terrace} seats taken" : $"{Terrace} seats, empty";
            return $"{inside}\nTerrace: {outside}{(why == null ? "" : ", " + why)}";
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

        /// <summary>One line on where the guests would come from, or why none come: the module's words.</summary>
        public static string Reach(FoodStop stop) => ProblemList.Describe(ProblemText.FoodStop, (uint)stop.State, stop.Metres);

        /// <summary>The build tool's verdict on a valid site, before the player pays.</summary>
        public static string SiteHint(FoodStop stop) =>
            (stop.State == FoodStop.Reach.Open || stop.State == FoodStop.Reach.Closed ? "Valid. " : "Valid, but no guests. ") + Reach(stop);

        /// <summary>The panel of a building that is neither a lift, a piste nor snow plant.
        /// <paramref name="stop"/> is null for a building that serves no food.</summary>
        public static InfoPanelContent Describe(IBuildingView building, InfoPanelContent original, ulong remaining, long testCost,
                                                FoodStop? stop, ulong? meals, long? income, Seating? seating = null)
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
            if (building.Lifecycle == BuildingLifecycle.Open && seating is Seating seats)
                state = seats.Lines();
            return new InfoPanelContent(original.Title, $"Food and shelter   {cost}", original.Badge, $"{state}\n{Reach(reach)}\n{trade}",
                                        "Guests look for lunch after three hours outside.\nThey sit outside in the sun, not in wind or snow.\nCold or tired guests rest for free.\nFirst opening ends the refund.");
        }
    }
}
