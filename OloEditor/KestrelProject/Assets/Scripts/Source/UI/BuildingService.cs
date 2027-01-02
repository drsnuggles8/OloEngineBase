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
        internal static extern bool Guests_GetFoodSpot(float x, float floor, float z, float heading, out uint sunHours, out uint view, out ulong passes);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Guests_GetSeating(ulong building, out uint insideTaken, out uint inside,
                                                      out uint terraceTaken, out uint terrace, out uint outdoors,
                                                      out uint meals, out long income);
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

    /// <summary>What a spot offers a restaurant or hut before it is built (Kestrel::Guests::LookAtSpot).</summary>
    internal readonly struct FoodSpot
    {
        /// <summary>The hours of Kestrel::Guests::kSpotFrom to kSpotUntil.</summary>
        private const uint Hours = 7;
        public readonly bool Known;
        public readonly uint SunHours, View;
        public readonly ulong Passes;

        public FoodSpot(bool known, uint sunHours, uint view, ulong passes)
        {
            Known = known;
            SunHours = sunHours;
            View = view;
            Passes = passes;
        }

        /// <param name="floor">The middle of the levelled ground it would stand on.</param>
        /// <param name="heading">How far it is turned, radians.</param>
        public static FoodSpot At(Vector3 floor, float heading)
        {
            bool known = InternalCalls.Guests_GetFoodSpot(floor.X, floor.Y, floor.Z, heading, out uint sunHours, out uint view, out ulong passes);
            return new FoodSpot(known, sunHours, view, passes);
        }

        /// <summary>The same as rows of the building tool's card; none where the ground is not known.</summary>
        public void AddTo(BuildFacts facts)
        {
            if (!Known)
                return;
            facts.Add("Terrace", $"Sun for {SunHours} of {Hours} h today");
            facts.Add("View", View >= 70 ? "Wide" : View >= 40 ? "Some" : "Little");
            facts.Add("Guests", Passes > 0 ? $"Come by {HudFormat.Number((long)Passes)} times a day" : "None have come by yet");
        }

        /// <summary>One line, null where the ground is not known.</summary>
        public string Summary()
        {
            if (!Known)
                return null;
            string view = View >= 70 ? "wide view" : View >= 40 ? "some view" : "little view";
            string passes = Passes > 0 ? $"guests come by {HudFormat.Number((long)Passes)} times a day" : "no guests have come by yet";
            return $"Sun on the terrace {SunHours} of {Hours} h today   ·   {view}   ·   {passes}";
        }
    }

    /// <summary>The seats of a restaurant or hut, how many are taken now and what it served today (Kestrel::Guests::SeatingOf).</summary>
    internal readonly struct Seating
    {
        public readonly uint InsideTaken, Inside, TerraceTaken, Terrace, Meals;
        public readonly long Income;
        public readonly TerraceState Outdoors;

        public Seating(uint insideTaken, uint inside, uint terraceTaken, uint terrace, TerraceState outdoors,
                       uint meals = 0, long income = 0)
        {
            InsideTaken = insideTaken;
            Inside = inside;
            TerraceTaken = terraceTaken;
            Terrace = terrace;
            Outdoors = outdoors;
            Meals = meals;
            Income = income;
        }

        /// <summary>Null for a building that has no seats.</summary>
        public static Seating? Of(ulong building) =>
            InternalCalls.Guests_GetSeating(building, out uint insideTaken, out uint inside, out uint terraceTaken,
                                            out uint terrace, out uint outdoors, out uint meals, out long income)
                ? new Seating(insideTaken, inside, terraceTaken, terrace, (TerraceState)outdoors, meals, income)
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
                TerraceState.Windy => "wind",
                TerraceState.Cold => "cold",
                TerraceState.NoSun => "clouds or shade",
                _ => null
            };
            // Whoever sat down before the weather turned finishes the meal.
            string outside = why == null || TerraceTaken > 0 ? $"{TerraceTaken} of {Terrace} seats taken" : $"{Terrace} seats, closed by {why}";
            return $"{inside}\nTerrace: {outside}";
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

        public const string TicketOffice = "kestrel.building.ticket_office";

        /// <summary>One line on where the guests would come from, or why none come: the module's words.</summary>
        public static string Reach(FoodStop stop) => ProblemList.Describe(ProblemText.FoodStop, (uint)stop.State, stop.Metres);

        /// <summary>The build tool's verdict on a valid site, before the player pays.</summary>
        public static string SiteHint(FoodStop stop) =>
            (stop.State == FoodStop.Reach.Open || stop.State == FoodStop.Reach.Closed ? "Valid. " : "Valid, but no guests. ") + Reach(stop);

        /// <summary>The panel of a building that is neither a lift, a piste nor snow plant.
        /// <paramref name="stop"/> is null for a building that serves no food.</summary>
        public static InfoPanelContent Describe(IBuildingView building, InfoPanelContent original,
                                                FoodStop? stop, Seating? seating = null)
        {
            string state = original.Badge.Label;
            string cost = $"Build cost {KestrelMoney.FormatMoney(building.BuildCost)}";
            if (!(stop is FoodStop reach))
                return new InfoPanelContent(original.Title, original.Subtitle, original.Badge, $"{state}\n{cost}", original.Detail);
            string trade = building.Lifecycle == BuildingLifecycle.Open && seating is Seating served
                ? $"Meals today {HudFormat.Number((long)served.Meals)}, income {KestrelMoney.FormatMoney(served.Income)}"
                : "Lunch and shelter from the cold";
            if (building.Lifecycle == BuildingLifecycle.Open && seating is Seating seats)
                state = seats.Lines();
            return new InfoPanelContent(original.Title, $"Food and shelter   {cost}", original.Badge, $"{state}\n{Reach(reach)}\n{trade}",
                                        "Guests look for lunch after three hours outside.\nThey sit outside in the sun, not in wind or snow.\nCold or tired guests rest for free.\nMore sun and a wider view: they stay longer and like it more.");
        }
    }
}
