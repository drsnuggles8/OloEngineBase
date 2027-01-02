using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        // Kestrel::PisteReport: the cells of each surface, the guests on it and whether it was groomed.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Piste_GetSurface(ulong record, uint[] numbers);
        // Its measurements and its heights from top to bottom; "difficulty on the signs, measured one", or null.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Piste_GetShape(ulong record, float[] numbers, float[] heights);
    }
}

namespace Kestrel.UI
{
    /// <summary>What one skis on, and who does now (Kestrel::PisteReport::Surface).</summary>
    internal sealed class PisteSurface
    {
        /// <summary>In the order of the counts.</summary>
        public static readonly string[] Names = { "smooth", "bumpy", "icy", "wet", "bare" };

        public readonly int[] Percent;
        public readonly uint Guests;
        public readonly bool Groomed;

        public PisteSurface(int[] cells, uint guests, bool groomed)
        {
            Percent = LiftQueueCard.Percentages(cells);
            Guests = guests;
            Groomed = groomed;
        }

        public static PisteSurface Read(ulong piste)
        {
            var numbers = new uint[7];
            if (!InternalCalls.Piste_GetSurface(piste, numbers))
                return null;
            var cells = new int[Names.Length];
            for (int i = 0; i < cells.Length; ++i)
                cells[i] = (int)numbers[i];
            return new PisteSurface(cells, numbers[5], numbers[6] != 0);
        }

        /// <summary>False before the first measurement, and without a snowpack.</summary>
        public bool IsMeasured => Array.Exists(Percent, share => share > 0);
    }

    /// <summary>A piste on the ground (Kestrel::PisteReport::Shape). It changes only when the piste does.</summary>
    internal sealed class PisteShape
    {
        internal const int Points = 41; // PisteReport::kProfilePoints

        public float Length, Top, Bottom, Narrowest, Widest, Steepest, SteepestAt;
        public Vector4 Colour;
        public float[] Heights;
        public string Signed, Measured;

        public static PisteShape Read(ulong piste)
        {
            var numbers = new float[10];
            var heights = new float[Points];
            string[] names = InternalCalls.Piste_GetShape(piste, numbers, heights)?.Split('\t');
            if (names == null || names.Length != 2)
                return null;
            return new PisteShape
            {
                Length = numbers[0], Top = numbers[1], Bottom = numbers[2], Narrowest = numbers[3], Widest = numbers[4], Steepest = numbers[5], SteepestAt = numbers[6],
                Colour = new Vector4(numbers[7], numbers[8], numbers[9], 1), Heights = heights,
                Signed = OverlayDescription.Unescape(names[0]), Measured = OverlayDescription.Unescape(names[1])
            };
        }

        public string Drop => $"{HudFormat.Number((long)Math.Round(Math.Abs(Top - Bottom)))} m";
        public string Width => Math.Round(Narrowest) >= Math.Round(Widest) ? $"{Math.Round(Widest):0} m" : $"{Math.Round(Narrowest):0} to {Math.Round(Widest):0} m";
        public string Rated => $"Measured as {Measured.ToLowerInvariant()}: the steepest part is {Math.Round(Steepest):0} %.";
    }

    /// <summary>A piste's row of Kestrel.SnowOperations.</summary>
    internal struct PisteService
    {
        internal enum Order : uint { Natural, Normal, First }

        public Order Grooming;
        public uint Result; // of the last shift: ProblemText.Snow words it
        public long Cost;   // of the last shift
        public bool IsMeasured;
        public int Millimetres, OpensAt; // of packed snow where it is thinnest
        public int OpensInDays; // in the usual weather; 0: not this season

        public bool IsGroomed => Grooming != Order.Natural;

        /// <summary>The line under its switch: what the last shift did, in the module's words.</summary>
        public string Note(bool groomed) =>
            !IsGroomed ? "The snow stays as it falls and as guests leave it"
            : groomed ? Cost > 0 ? $"Groomed last night for {KestrelMoney.FormatMoney(Cost)}" : "Groomed last night"
            : ProblemList.Describe(ProblemText.Snow, Result).TrimEnd('.');
    }

    /// <summary>Whether guests can ski on it now, as its sign says.</summary>
    internal enum PisteSign
    {
        /// <summary>Green, with a tick.</summary>
        Open,
        /// <summary>Yellow: the player has opened it, and it waits for something.</summary>
        Waits,
        /// <summary>Yellow or red: open, and something about it does not work.</summary>
        Trouble,
        /// <summary>The player keeps it closed, or it is closed at this hour.</summary>
        Closed
    }

    /// <summary>The first thing the panel of a piste says: its state in a word or two, why, and what helps.</summary>
    internal readonly struct PisteStatus
    {
        public readonly PisteSign Sign;
        public readonly ProblemLevel Level;
        public readonly string Head, Why, Helps;
        public readonly MessageTopic Topic;
        public bool WaitsForSnow => Sign == PisteSign.Waits && Topic == MessageTopic.Snow;

        private PisteStatus(PisteSign sign, string head, string why, string helps = "", MessageTopic topic = MessageTopic.Piste, ProblemLevel level = ProblemLevel.Warning)
        {
            Sign = sign;
            Head = head;
            Why = why;
            Helps = helps;
            Topic = topic;
            Level = level;
        }

        /// <param name="about">What it does not do now, in the module's words, why it does not work first.</param>
        /// <param name="opens">When the patrol has checked it, or null when that is not known.</param>
        public static PisteStatus Of(IBuildingView row, IReadOnlyList<ResortProblem> about, uint guests, string opens)
        {
            // They come in the order the module looks at them, not the worst first (Problems::About).
            ResortProblem? first = null, worst = null;
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
            {
                // Said under the bar of its hours, not over it.
                if (problem.Cause == ProblemList.HoursTooLong)
                    continue;
                first ??= problem;
                if (worst == null || problem.Level > worst.Value.Level)
                    worst = problem;
            }
            if (row.Lifecycle != BuildingLifecycle.Open)
            {
                bool forgotten = ProblemList.Find(about, ProblemList.NotOpen)?.Level == ProblemLevel.Note;
                return new PisteStatus(PisteSign.Closed, forgotten ? "Not open yet" : "Closed", forgotten ? "It needs no test: open it when you like" : "You closed it");
            }
            if (row.Closures != BuildingClosures.None)
                return new PisteStatus(PisteSign.Waits, InfoPanel.ClosedForNow, Without(first?.Why ?? "", InfoPanel.ClosedForNow + ": "), first?.Helps ?? "");
            if (ProblemList.Find(about, ProblemList.NoSnow) is ResortProblem snow)
            {
                string when = snow.Outlook.Length > 0 ? Without(snow.Outlook, "It ") : snow.Why;
                // Something serious beside the snow keeps its red sign, and it and what helps are said.
                if (worst is ResortProblem beside && beside.Level == ProblemLevel.Serious && beside.Cause != ProblemList.NoSnow)
                    return new PisteStatus(PisteSign.Waits, "Waits for snow", $"{beside.Why} {when}", beside.Helps.Length > 0 ? beside.Helps : snow.Helps, MessageTopic.Snow, ProblemLevel.Serious);
                return new PisteStatus(PisteSign.Waits, "Waits for snow", when, snow.Helps, MessageTopic.Snow);
            }
            // Nobody starts down at this hour, whatever else there is; only something serious is said instead of who is on it.
            if (ProblemList.Find(about, ProblemList.OutsideHours) is ResortProblem hours)
                return worst?.Level == ProblemLevel.Serious
                    ? new PisteStatus(PisteSign.Trouble, hours.Why.TrimEnd('.'), worst.Value.Why, worst.Value.Helps, level: ProblemLevel.Serious)
                    : new PisteStatus(PisteSign.Closed, hours.Why.TrimEnd('.'), guests == 0 ? "Nobody is skiing here now" : guests == 1 ? "1 guest is still on the way down" : $"{HudFormat.Number(guests)} guests are still on the way down");
            if (ProblemList.Find(about, ProblemList.SweepPending) is ResortProblem held)
                return new PisteStatus(PisteSign.Waits, "Waits for the patrol", opens == null ? held.Why : $"It is being checked and opens at {opens}", opens == null ? held.Helps : "", MessageTopic.Patrol);
            if (!(worst?.Level >= ProblemLevel.Warning) && ProblemList.Find(about, ProblemList.WayHeld) is ResortProblem way)
                return new PisteStatus(PisteSign.Waits, "Waits for the patrol", way.Why, way.Helps, MessageTopic.Patrol);
            if (!(worst?.Level >= ProblemLevel.Warning) && ProblemList.Find(about, ProblemList.WayOutsideHours) is ResortProblem later)
                return new PisteStatus(PisteSign.Waits, "Out of reach now", later.Why, later.Helps);
            if ((worst?.Level >= ProblemLevel.Warning ? worst : first) is ResortProblem trouble)
                return trouble.Level >= ProblemLevel.Warning
                    ? new PisteStatus(PisteSign.Trouble, "Open", trouble.Why, trouble.Helps, level: trouble.Level)
                    : new PisteStatus(PisteSign.Open, "Open", trouble.Why, trouble.Level == ProblemLevel.Note ? trouble.Helps : "");
            return new PisteStatus(PisteSign.Open, "Open", guests == 0 ? "Nobody is skiing here now" : guests == 1 ? "1 guest is skiing here" : $"{HudFormat.Number(guests)} guests are skiing here");
        }

        // The sentence without the words the head has already, from a capital letter on.
        private static string Without(string sentence, string start)
        {
            if (!sentence.StartsWith(start, StringComparison.Ordinal) || sentence.Length <= start.Length)
                return sentence;
            return char.ToUpperInvariant(sentence[start.Length]) + sentence.Substring(start.Length + 1).TrimEnd('.');
        }
    }
}
