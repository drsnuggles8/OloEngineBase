using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
    /// <summary>What a run is short of: the packed snow at its thinnest place, the depth it opens at, and in
    /// how many days the usual weather brings that; 0 when it rarely does this season.</summary>
    internal readonly struct SnowNeed
    {
        public readonly int Millimetres, OpensAt, OpensInDays;

        public SnowNeed(int millimetres, int opensAt, int opensInDays)
        {
            Millimetres = millimetres;
            OpensAt = opensAt;
            OpensInDays = opensInDays;
        }

        public string Depth => $"{Millimetres / 10} of {OpensAt / 10} cm of packed snow at the thinnest place";
        public string Usually => OpensInDays <= 0 ? "Rarely opens this season" : OpensInDays <= 3 ? "Usually opens in a few days" : $"Usually opens in about {Round(OpensInDays)} days";

        // An estimate from average weather: beyond ten days to the nearest five.
        private static int Round(int days) => days <= 10 ? days : (days + 2) / 5 * 5;
        internal bool SoonerThan(SnowNeed other) => OpensInDays > 0 && (other.OpensInDays <= 0 || OpensInDays < other.OpensInDays);
    }

    internal enum BuiltKind { Lift, Piste, Building }

    /// <summary>How far one built thing is from serving guests.</summary>
    internal struct Readiness
    {
        public BuiltKind Kind;
        public bool EverOpened;
        public bool TestDone;
        /// <summary>What Construction_GetOperation answers: 0 connected, 1 no piste back, 2 too far from the guests, 3 the piste back is closed.</summary>
        public uint Link;
        /// <summary>For a run the snow keeps closed.</summary>
        public SnowNeed? Snow;
        /// <summary>The patrol keeps guests off until it has checked it.</summary>
        public bool AwaitsPatrol;
    }

    /// <summary>Who thought about coming today, and what a day pass costs against what the region is used to.</summary>
    internal readonly struct DemandToday
    {
        public readonly ulong Asked, Came;
        public readonly long Price, UsualPrice;

        public DemandToday(ulong asked, ulong came, long price, long usualPrice)
        {
            Asked = asked;
            Came = came;
            Price = price;
            UsualPrice = usualPrice;
        }

        /// <summary>From this many on it is no accident that none of them came.</summary>
        internal const ulong Enough = 20;
        public bool NobodyComes => Came == 0 && Asked >= Enough;
    }

    internal interface IReadinessView
    {
        /// <summary>Null for a grading or a clearing, which nobody opens.</summary>
        Readiness? ReadinessOf(ulong building);
        /// <summary>The closed piste the player has to open next so that a lift has a way back, or 0.</summary>
        ulong ClosedReturnOf(ulong lift);
        DemandToday? Demand { get; }
        bool HasPatrollers { get; }
    }

    /// <summary>What is built and does not serve guests: runs without snow, a resort nobody comes to, things that
    /// were never opened. Three rows of the list of problems, and one entry in the feed for each.</summary>
    internal static class ResortNeeds
    {
        internal const string SnowTopic = "snow", NobodyTopic = "nobody", UnopenedTopic = "unopened";
        // Guests set out in the first three hours after the lifts open (Guests::Tuning::kArrivalWindowSeconds).
        private const long ArrivalSeconds = 3 * 3600;
        private const long FirstMinutes = 600;

        public static void Add(List<ResortProblem> problems, IResortStateView view, IReadinessView game)
        {
            IBuildingView dry = null, way = null;
            SnowNeed need = default;
            Readiness wayIs = default;
            int dryRuns = 0, waiting = 0;
            bool awaitsPatrol = false;
            var unopened = new List<ResortProblem>();
            foreach (IBuildingView building in view.Buildings ?? Array.Empty<IBuildingView>())
            {
                if (!(game.ReadinessOf(building.Id) is Readiness it))
                    continue;
                if (building.Lifecycle != BuildingLifecycle.Open)
                {
                    // One the player has closed again is as they left it.
                    if (it.EverOpened || !(Unopened(building, it) is ResortProblem row))
                        continue;
                    // Nobody has to be told while they are still building it.
                    bool old = view.InSkiSeason && building.Built is ResortDate built && built.Year != 0 &&
                               ResortDate.DayIndex(built.Year, built.Month, built.Day) < ResortDate.DayIndex(view.Date.Year, view.Date.Month, view.Date.Day);
                    if (old && waiting++ > 0)
                        old = false;
                    unopened.Add(old ? row : row.Quietly());
                    continue;
                }
                if ((building.Closures & ~BuildingClosures.Daily) != BuildingClosures.None)
                    continue; // has its own row
                // Of two that serve them equally well, the one that runs.
                if (it.Kind == BuiltKind.Lift && (way == null || Rank(it.Link) < Rank(wayIs.Link) ||
                                                  (Rank(it.Link) == Rank(wayIs.Link) && StandsStill(problems, way.Id) && !StandsStill(problems, building.Id))))
                {
                    way = building;
                    wayIs = it;
                }
                awaitsPatrol |= it.AwaitsPatrol;
                // Out of season a run waits for the next winter, which is no problem before the snow can come.
                if (it.Snow is SnowNeed snow && (view.InSkiSeason || snow.OpensInDays > 0))
                {
                    ++dryRuns;
                    if (dry == null || snow.SoonerThan(need))
                    {
                        dry = building;
                        need = snow;
                    }
                }
            }

            if (way != null && Nobody(problems, view, game, way, wayIs, dry, need, awaitsPatrol) is ResortProblem nobody)
                problems.Add(nobody);
            if (dry != null)
            {
                string what = dryRuns == 1 ? $"{dry.Name} is closed: not enough snow" : $"{HudFormat.Number(dryRuns)} pistes are closed: not enough snow";
                problems.Add(new ResortProblem(view.InSkiSeason ? ProblemLevel.Warning : ProblemLevel.Note, what,
                                               $"{(dryRuns == 1 ? "" : $"{dry.Name} is the first to open: ")}{need.Depth}.\n{need.Usually}.", "", building: dry.Id,
                                               topic: SnowTopic, told: dryRuns == 1 ? $"{what}. {need.Usually}." : $"{what}. {dry.Name}: {Lower(need.Usually)}."));
            }
            for (int i = 0; i < unopened.Count; ++i)
                problems.Add(unopened[i].Told != null && waiting > 1 ? unopened[i].ToldAs($"{HudFormat.Number(waiting)} things you built are not open yet. The list of problems names them.") : unopened[i]);
        }

        // Seconds since the lifts opened today; negative before.
        private static long SinceOpening(IResortStateView view) =>
            view.Calendar is ResortCalendar calendar ? (long)(view.Now % ResortCalendar.SecondsPerDay) - calendar.LiftsOpenSecond : -1;

        private static string Lower(string sentence) => char.ToLowerInvariant(sentence[0]) + sentence.Substring(1);

        // The lift closest to serving guests speaks for the resort.
        private static int Rank(uint link) => link switch
        {
            0 => 0,
            3 => 1,
            1 => 2,
            _ => 3
        };

        // It has a row of its own already.
        private static bool StandsStill(List<ResortProblem> problems, ulong lift) =>
            problems.Exists(problem => problem.Level == ProblemLevel.Serious && problem.Building == lift);

        private static ResortProblem? Unopened(IBuildingView building, Readiness it)
        {
            string what, helps;
            if (it.Kind == BuiltKind.Piste)
                (what, helps) = ($"{building.Name} is built but not open", "Select it and press Open.");
            else if (building.Lifecycle == BuildingLifecycle.Closed)
                (what, helps) = ($"{building.Name} is built but not tested", "Select it and press Test, then Open.");
            else if (building.Lifecycle == BuildingLifecycle.TestRun && it.TestDone)
                (what, helps) = ($"{building.Name} has passed its test but is not open", "Select it and press Open.");
            else
                return null;
            return new ResortProblem(ProblemLevel.Note, what, "Guests cannot use it yet.", helps, building: building.Id, topic: UnopenedTopic, told: $"{what}. {helps}");
        }

        private static ResortProblem? Nobody(List<ResortProblem> problems, IResortStateView view, IReadinessView game, IBuildingView lift, Readiness it,
                                             IBuildingView dry, SnowNeed need, bool awaitsPatrol)
        {
            // When an advance stops as the lifts open, the demand is still the day before's for a frame.
            if (!view.InSkiSeason || SinceOpening(view) < FirstMinutes || !(game.Demand is DemandToday demand) || !demand.NobodyComes)
                return null;
            ulong place = lift.Id;
            // What is so, what is to be expected, and what the player can do. The feed says the first.
            string why, then = "", helps = "";
            switch (it.Link)
            {
                case 2:
                    why = $"{lift.Name} starts too far from where guests arrive.";
                    helps = "Start a lift in the clearing they come to.";
                    break;
                case 1:
                    why = $"No piste leads from the top of {lift.Name} back to its lower end.";
                    helps = "Build that piste and open it.";
                    break;
                case 3 when game.ClosedReturnOf(lift.Id) is ulong next && next != 0:
                    why = $"{view.FindBuilding(next)?.Name ?? "The piste back"} is not open, so nobody gets back to {lift.Name}.";
                    helps = "Select it and press Open.";
                    place = next;
                    break;
                // Every morning begins with the patrol's round.
                case 3 when awaitsPatrol && game.HasPatrollers && SinceOpening(view) < 3600:
                    return null;
                case 3 when dry != null:
                    why = $"{dry.Name} is closed: not enough snow.";
                    then = $"{need.Usually}.";
                    place = dry.Id;
                    break;
                case 3 when awaitsPatrol:
                    why = "The patrol has not checked the piste yet.";
                    if (game.HasPatrollers)
                        then = "It opens as soon as they have been there.";
                    else
                        helps = "Hire a ski patrol: Page Up in a piste's details.";
                    break;
                case 3:
                    why = $"The piste back to {lift.Name} is closed.";
                    break;
                default:
                    // A lift that stands still has its own row.
                    if (StandsStill(problems, lift.Id))
                        return null;
                    if (demand.Price > demand.UsualPrice)
                    {
                        why = $"A day pass costs {KestrelMoney.FormatMoney(demand.Price)}, people here are used to {KestrelMoney.FormatMoney(demand.UsualPrice)}.";
                        helps = "Lower the price in Finance.";
                        place = 0;
                        break;
                    }
                    // Within the first hours they may be on their way.
                    if (SinceOpening(view) < ArrivalSeconds)
                        return null;
                    why = "No way up and down was open this morning, when guests set out.";
                    then = "They set out again tomorrow, in the first three hours after the lifts open.";
                    break;
            }
            return new ResortProblem(ProblemLevel.Serious, "Nobody comes today", then.Length > 0 ? $"{why}\n{then}" : why, helps, building: place, dailyEvent: $"Nobody comes today. {why}", topic: NobodyTopic);
        }
    }
}
