using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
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

    internal interface IDemandView
    {
        /// <summary>NobodyComes.Today, as the view last asked for it: it reads every open lift and piste.</summary>
        ResortProblem? Nobody { get; }
        DemandToday? Demand { get; }
        bool IsLift(ulong building);
        bool IsPiste(ulong building);
        /// <summary>The closed piste the player has to open next so that a lift has a way back, or 0.</summary>
        ulong ClosedReturnOf(ulong lift);
    }

    /// <summary>A day in the season on which nobody comes, and why: the row of the lift that is closest to serving
    /// guests, or of its piste, in the module's own words (ProblemList), so that the list never says one thing in
    /// two ways. Worded here is only what no row says: a dear pass, and a way opened too late in the day.</summary>
    internal static class NobodyComes
    {
        /// <summary>Beside the module's causes (ResortProblem.Cause).</summary>
        internal const uint Cause = 1000;
        internal const string What = "Nobody comes today";
        // Guests set out in the first three hours after the lifts open (Guests::Tuning::kArrivalWindowSeconds).
        private const long ArrivalSeconds = 3 * 3600;
        private const long FirstMinutes = 600;
        // Every morning begins with the patrol's round.
        private const long RoundSeconds = 3600;

        public static ResortProblem? Today(IResortStateView view, IResortProblems source, IDemandView game)
        {
            long since = view.Calendar is ResortCalendar calendar ? (long)(view.Now % ResortCalendar.SecondsPerDay) - calendar.LiftsOpenSecond : -1;
            // When an advance stops as the lifts open, the demand is still the day before's for a frame.
            if (!view.InSkiSeason || since < FirstMinutes || !(game.Demand is DemandToday demand) || !demand.NobodyComes)
                return null;

            IBuildingView lift = null;
            ResortProblem? lacks = null, stands = null, dry = null, held = null;
            int best = int.MaxValue;
            bool free = false; // a piste guests get to and can ski on
            bool parted = false, idle = false; // a piste without a round of running lifts, and a lift that stands still
            foreach (IBuildingView thing in view.Buildings ?? Array.Empty<IBuildingView>())
            {
                // One that is closed for now has a row of its own.
                if (thing.Lifecycle != BuildingLifecycle.Open || (thing.Closures & ~BuildingClosures.Daily) != BuildingClosures.None)
                    continue;
                if (game.IsPiste(thing.Id))
                {
                    IReadOnlyList<ResortProblem> run = source.About(thing.Id);
                    // One nobody gets to, or whose lift stands still, keeps no guest away and lets none in.
                    if (ProblemList.IsCutOff(run))
                    {
                        parted |= ProblemList.Find(run, ProblemList.LiftStopped) != null;
                        continue;
                    }
                    ResortProblem? snow = ProblemList.Find(run, ProblemList.NoSnow), sweep = ProblemList.Find(run, ProblemList.SweepPending);
                    // Expected: not measured yet. The one with the most of its snow speaks for them.
                    if (snow is ResortProblem bare && bare.Level > ProblemLevel.Expected && (dry == null || bare.Weight < dry.Value.Weight))
                        dry = snow;
                    held = held ?? sweep;
                    free |= snow == null && sweep == null && !ProblemList.IsWayHeld(run);
                }
                else if (game.IsLift(thing.Id))
                {
                    IReadOnlyList<ResortProblem> about = source.About(thing.Id);
                    ResortProblem? way = ProblemList.Find(about, ProblemList.ReturnClosed) ?? ProblemList.Find(about, ProblemList.NoReturn) ?? ProblemList.Find(about, ProblemList.NoAccess);
                    ResortProblem? still = ProblemList.Stopped(about);
                    idle |= still != null;
                    // Of two that serve them equally well, the one that runs.
                    int rank = 2 * (way is ResortProblem gap ? gap.Cause == ProblemList.ReturnClosed ? 1 : gap.Cause == ProblemList.NoReturn ? 2 : 3 : 0) + (still != null ? 1 : 0);
                    if (rank < best)
                        (best, lift, lacks, stands) = (rank, thing, way, still);
                }
            }
            if (lift == null)
                return null;

            bool closed = lacks?.Cause == ProblemList.ReturnClosed;
            if (lacks != null && !closed)
                return Because(lacks.Value);
            if (closed && game.ClosedReturnOf(lift.Id) is ulong next && next != 0 && source.About(next) is IReadOnlyList<ResortProblem> shut && shut.Count > 0)
                return Because(shut[0]);
            // Closed only for want of snow it is as expected. Closed for another reason it says so.
            if (closed && (lacks.Value.Level != ProblemLevel.Expected || dry == null))
                return Because(lacks.Value);
            if (closed)
                return stands == null ? ForSnow(source, dry.Value) : (ResortProblem?)null;
            // The way of this lift is open: what another piste lacks comes last.
            if (!free && held != null)
                return since < RoundSeconds ? (ResortProblem?)null : Because(held.Value);
            // This lift can run while the round it is part of waits for another one.
            bool stopped = stands != null || (!free && parted && idle);
            if (!free && dry != null)
                return !stopped ? ForSnow(source, dry.Value) : (ResortProblem?)null;
            // A lift that stands still has its own row.
            if (stopped)
                return null;
            if (demand.Price > demand.UsualPrice)
                return Row($"A day pass costs {KestrelMoney.FormatMoney(demand.Price)}, people here are used to {KestrelMoney.FormatMoney(demand.UsualPrice)}.",
                           "Lower the price in Finance.", "", 0);
            // Within the first hours they may be on their way.
            return since < ArrivalSeconds ? (ResortProblem?)null
                                          : Row("No way up and down was open this morning, when guests set out.", "",
                                                "They set out again tomorrow, in the first three hours after the lifts open.", lift.Id);
        }

        // Only the winter keeps them away, which is a warning as at the piste (owner, 2026-12-25). It takes the place of the
        // list's row for the snow (ProblemList.Collect), in that row's words: one cause, one row.
        private static ResortProblem ForSnow(IResortProblems source, ResortProblem dry)
        {
            foreach (ResortProblem row in source.Problems)
                if (row.Cause == ProblemList.NoSnow && Array.IndexOf(row.Things, dry.Building) >= 0)
                {
                    dry = new ResortProblem(row.Level, row.What, row.Why, row.Helps, building: dry.Building, things: row.Things, outlook: row.Outlook);
                    break;
                }
            string why = $"{dry.What}. {dry.Why}";
            return new ResortProblem(ProblemLevel.Warning, What, why, dry.Helps, building: dry.Building, cause: Cause, things: dry.Things, dailyEvent: $"{What}. {dry.What}.", outlook: dry.Outlook);
        }

        private static ResortProblem Because(ResortProblem reason) => Row(reason.What + ".", reason.Helps, reason.Outlook, reason.Building);

        private static ResortProblem Row(string why, string helps, string outlook, ulong place) =>
            new ResortProblem(ProblemLevel.Serious, What, why, helps, building: place, cause: Cause, dailyEvent: $"{What}. {why}", outlook: outlook);
    }

    /// <summary>What was built and never opened, for the feed: once in the season, on the first day after it was
    /// built. Nobody has to be told while they are still building.</summary>
    internal static class ForgottenThings
    {
        internal const uint Cause = 1001;

        public static (string Text, ulong Building)? InSeason(IResortStateView view, IReadOnlyList<ResortProblem> problems)
        {
            if (!view.InSkiSeason || view.Buildings == null)
                return null;
            int count = 0;
            (string, ulong) one = default;
            foreach (ResortProblem problem in problems ?? Array.Empty<ResortProblem>())
            {
                // A note only: one the player opened before and closed again is as they left it.
                if (problem.Level != ProblemLevel.Note || (problem.Cause != ProblemList.NotOpen && problem.Cause != ProblemList.TestRun))
                    continue;
                foreach (IBuildingView thing in view.Buildings)
                {
                    if (Array.IndexOf(problem.Things, thing.Id) < 0 || !(thing.Built is ResortDate built) || built.Year == 0 ||
                        ResortDate.DayIndex(built.Year, built.Month, built.Day) >= ResortDate.DayIndex(view.Date.Year, view.Date.Month, view.Date.Day))
                        continue;
                    ++count;
                    one = (problem.Things.Length == 1 ? $"{problem.What}. {problem.Helps}" : $"{thing.Name} {(problem.Cause == ProblemList.TestRun ? "is on its test run" : "is not open")}. {problem.Helps}", thing.Id);
                }
            }
            return count == 0 ? ((string, ulong)?)null
                : count == 1 ? one : ($"{HudFormat.Number(count)} things you built are not open yet. The list of problems names them.", one.Item2);
        }
    }
}
