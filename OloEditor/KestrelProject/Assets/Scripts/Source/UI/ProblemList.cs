using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
    public enum ProblemLevel
    {
        /// <summary>Worth knowing: it will not fix itself.</summary>
        Note = 1,
        /// <summary>Costs guests' patience or money now.</summary>
        Warning = 2,
        /// <summary>Something does not work at all.</summary>
        Serious = 3
    }

    /// <summary>Something in the resort that does not work: what, why, and what helps when the game
    /// knows it (#2177). The words are the ones the thing's own panel shows.</summary>
    public readonly struct ResortProblem
    {
        public readonly ProblemLevel Level;
        public readonly string What;
        public readonly string Why;
        /// <summary>Empty when the game names no remedy yet.</summary>
        public readonly string Helps;
        /// <summary>The lift or the placed thing to show: -1 and 0 for a problem of the whole resort.</summary>
        public readonly int Lift;
        public readonly ulong Building;
        /// <summary>How bad it is within its level: the longest wait first.</summary>
        internal readonly long Weight;
        /// <summary>What the feed says of it, once a day, or null: then it says <see cref="What"/> whenever it comes back.</summary>
        internal readonly string DailyEvent;
        /// <summary>What the feed says of it when it begins, for a minute, instead of <see cref="What"/>; a note is told only with one.</summary>
        internal readonly string Told;
        /// <summary>One subject for the feed, though the row's place and words change with the days.</summary>
        internal readonly string Topic;

        public ResortProblem(ProblemLevel level, string what, string why, string helps, int lift = -1, ulong building = 0, long weight = 0, string dailyEvent = null,
                             string told = null, string topic = null)
        {
            Told = told;
            Topic = topic;
            Level = level;
            What = what;
            Why = why;
            Helps = helps ?? "";
            Lift = lift;
            Building = building;
            Weight = weight;
            DailyEvent = dailyEvent;
        }

        /// <summary>The same row with another text for the feed, or none.</summary>
        internal ResortProblem ToldAs(string text) => new ResortProblem(Level, What, Why, Helps, Lift, Building, Weight, DailyEvent, text, Topic);
        internal ResortProblem Quietly() => ToldAs(null);

        public bool HasPlace => Lift >= 0 || Building != 0;
    }

    internal interface IRescueView
    {
        /// <summary>Somebody hurt with nobody there yet, or null.</summary>
        ResortProblem? Casualty { get; }
    }

    internal interface IReachView
    {
        /// <summary>False for an open lift that no guest gets to from the coach stop, on foot or by a run (#2209).</summary>
        bool GuestsReach(ulong lift);
        /// <summary>There are open lifts, and no guest gets to any of them.</summary>
        bool NobodyReachesALift { get; }
    }

    internal interface IGuestDayView
    {
        /// <summary>How today is going for its guests, or null before the first one came.</summary>
        GuestDay Today { get; }
    }

    /// <summary>Collects the resort's problems from what the state views publish today, the worst first
    /// (#2095 gives the list its place; #2177 completes it). Read only: opening the list changes nothing.
    ///
    /// Covered: lifts that do not run and why, open lifts no guest can get to (#2209), queues past the wait guests accept, buildings and pistes
    /// that are closed for now, money below zero, a hurt skier nobody has reached (#1857), guests
    /// who find nowhere to eat or warm up, and what is built but serves nobody (<see cref="ResortNeeds"/>): runs
    /// without snow, a day nobody comes and why, things never opened. Not covered, because no view publishes it
    /// yet: idle crews, what else makes guests unhappy (the rating's panel names what costs stars, #1860), a loan that was declined,
    /// and why a building cannot stand where it was placed.</summary>
    public static class ProblemList
    {
        internal const string HungryEvent = "Guests go home hungry. Build a hut or restaurant where they pass.";
        internal const string ColdEvent = "Guests go home cold. A hut or restaurant on the way warms them up.";

        public static List<ResortProblem> Collect(IResortStateView view)
        {
            var problems = new List<ResortProblem>();
            if (view == null)
                return problems;
            if (view.Money is long cash && cash < 0)
                problems.Add(new ResortProblem(ProblemLevel.Serious, "The resort owes money",
                                               $"Cash is {KestrelMoney.FormatMoney(cash)}.", "Finance shows what costs most and which loans are open."));
            if (view is IRescueView rescue && rescue.Casualty is ResortProblem hurt)
                problems.Add(hurt);
            // Two problems, though a hut or restaurant helps with both (Guests' Serve): frost sends guests home sooner.
            if (view is IGuestDayView guests && guests.Today is GuestDay day)
            {
                bool served = day.Meals > 0;
                if (day.IsMany(day.Hungry))
                    problems.Add(new ResortProblem(ProblemLevel.Warning, $"{HudFormat.Number((long)day.Hungry)} guests went home hungry",
                                                   served ? "They found no place to eat in time." : "They had nowhere to eat.",
                                                   "Build a hut or restaurant where they pass.", dailyEvent: HungryEvent));
                if (day.IsMany(day.Cold))
                    problems.Add(new ResortProblem(ProblemLevel.Warning, $"{HudFormat.Number((long)day.Cold)} guests went home cold",
                                                   served ? "They found no place to warm up in time." : "They had nowhere to warm up.",
                                                   "A hut or restaurant on the way warms them up.", dailyEvent: ColdEvent));
            }
            var shown = new HashSet<ulong>();
            foreach (ILiftView lift in view.Lifts ?? Array.Empty<ILiftView>())
            {
                ulong place = lift is IOperatorCoverage line ? line.ConstructionObject : 0;
                ResortProblem? found = OfLift(view, lift, place);
                if (found == null && place != 0 && view is IReachView reach && !reach.GuestsReach(place))
                    found = new ResortProblem(ProblemLevel.Serious, $"{lift.Name}: no guest gets here", "It is too far to walk from the coach, and no run leads here.",
                                              "Start a lift near the coach stop, or bring a run down to this one.", lift.Id, place);
                if (found is ResortProblem problem)
                {
                    problems.Add(problem);
                    if (place != 0)
                        shown.Add(place);
                }
            }
            foreach (IBuildingView building in view.Buildings ?? Array.Empty<IBuildingView>())
            {
                // A daily closing time is no problem; a lift's own row says more than its record's.
                BuildingClosures closures = building.Closures & ~BuildingClosures.Daily;
                if (building.Lifecycle != BuildingLifecycle.Open || closures == BuildingClosures.None || shown.Contains(building.Id))
                    continue;
                StatusBadge badge = InfoPanel.BuildingBadge(building.Lifecycle, closures);
                problems.Add(new ResortProblem(ProblemLevel.Warning, building.Name, badge.Label + ".", "", building: building.Id));
            }
            if (view is IReadinessView ready)
                ResortNeeds.Add(problems, view, ready);
            // Stable: equal problems keep the resort's own order.
            var order = new List<(ResortProblem Problem, int Index)>();
            for (int i = 0; i < problems.Count; ++i)
                order.Add((problems[i], i));
            order.Sort((a, b) => a.Problem.Level != b.Problem.Level ? b.Problem.Level.CompareTo(a.Problem.Level)
                                 : a.Problem.Weight != b.Problem.Weight ? b.Problem.Weight.CompareTo(a.Problem.Weight)
                                                                        : a.Index.CompareTo(b.Index));
            for (int i = 0; i < order.Count; ++i)
                problems[i] = order[i].Problem;
            return problems;
        }

        // A lift the player closed, or one still being tested, is as they left it.
        private static ResortProblem? OfLift(IResortStateView view, ILiftView lift, ulong place)
        {
            BuildingLifecycle? lifecycle = place != 0 ? view.FindBuilding(place)?.Lifecycle : BuildingLifecycle.Open;
            string cause = lift.StatusCause ?? "";
            switch (lift.Status)
            {
                case LiftStatus.BrokenDown:
                    return new ResortProblem(ProblemLevel.Serious, $"{lift.Name} is broken down", Sentence(cause, "It does not run."), "", lift.Id, place, lift.QueueLength);
                case LiftStatus.Stopped when lifecycle == BuildingLifecycle.Open:
                    return new ResortProblem(ProblemLevel.Serious, $"{lift.Name} has stopped", Sentence(cause, "It does not run."), "", lift.Id, place, lift.QueueLength);
                // Out of its hours or its season it is closed as it should be; for any other reason it is not.
                case LiftStatus.Closed when lifecycle == BuildingLifecycle.Open && cause.Length > 0 &&
                                            cause != LiftCauses.Describe(LiftCause.AfterHours) && cause != LiftCauses.Describe(LiftCause.OutOfSeason):
                    return new ResortProblem(ProblemLevel.Serious, $"{lift.Name} does not run", Sentence(cause, ""), "", lift.Id, place, lift.QueueLength);
                case LiftStatus.Running when lift is ILiftQueueView queue && !string.IsNullOrEmpty(queue.QueueRemedy):
                    return new ResortProblem(ProblemLevel.Warning, $"{lift.Name}: {HudFormat.Number(lift.QueueLength)} waiting, {HudFormat.Number(lift.WaitMinutes)} min",
                                             queue.QueueCause, queue.QueueRemedy, lift.Id, place, lift.WaitMinutes);
                default:
                    return null;
            }
        }

        private static string Sentence(string cause, string fallback) =>
            string.IsNullOrEmpty(cause) ? fallback : cause.EndsWith(".", StringComparison.Ordinal) ? cause : cause + ".";

        /// <summary>What a level is called beside its sign.</summary>
        public static string LevelName(ProblemLevel level) => level switch
        {
            ProblemLevel.Serious => "Serious",
            ProblemLevel.Warning => "Warning",
            _ => "Note"
        };
    }
}
