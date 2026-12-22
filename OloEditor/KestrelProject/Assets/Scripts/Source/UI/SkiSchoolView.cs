using System;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// The ski schools for the building panel (#1859): one row per standing school and one for the
    /// resort, read once per publish, and the two things the player sets: the lesson price of the
    /// resort and the instructors of each school. The rules are the module's
    /// (Kestrel/SkiSchool/KestrelSkiSchool.h); this file only words them.
    /// </summary>
    internal sealed class SkiSchoolView
    {
        public const string Building = "kestrel.building.ski_school";
        private const string Resort = "Kestrel.SkiSchool";
        private const string Schools = "Kestrel.SkiSchools";

        /// <summary>Mirrors Kestrel::SkiSchool::Status value for value.</summary>
        internal enum Status : uint { Teaching, NotOpen, NoInstructors, NoSnow, AfterHours }

        /// <summary>What a school's panel says, apart from the building itself.</summary>
        internal struct Row
        {
            public Status State;
            public uint Instructors, Places, Learning, Lessons, NoPlace, Promoted;
            public long Income;
        }

        /// <summary>What holds at every school.</summary>
        internal struct Terms
        {
            public long Price, Wage;
            public uint Minutes, Group, MaxInstructors;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct PriceCommand
        {
            public long Price;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct InstructorsCommand
        {
            public ulong Building;
            public uint Instructors;
            public uint Reserved;
        }

        // Whole currency units the price button steps through.
        private static readonly long[] s_Prices = { 1, 2, 3, 4, 5, 6, 8, 10 };
        private const long MinorPerWhole = 100;

        private ulong[] m_Ids;
        private uint[] m_Column;
        private long[] m_Money;
        private Row[] m_Rows = Array.Empty<Row>();
        private Terms m_Terms;
        private int m_Count;
        private ulong m_ResortVersion, m_SchoolsVersion;
        private int m_Shown;

        /// <summary>Reads what was published since the last call. True when a figure the panel shows
        /// changed: the module publishes on every tick a school stands, mostly the same figures.</summary>
        public bool Refresh()
        {
            ulong resort = GameState.GetVersion(Resort), schools = GameState.GetVersion(Schools);
            if (resort == m_ResortVersion && schools == m_SchoolsVersion)
                return false;
            m_ResortVersion = resort;
            m_SchoolsVersion = schools;

            m_Terms = default;
            bool rules = Money(Resort, "LessonPrice", 1) && Set(ref m_Terms.Price, m_Money) &&
                         Money(Resort, "HourlyWage", 1) && Set(ref m_Terms.Wage, m_Money) &&
                         Column(Resort, "LessonMinutes", 1) && Set(ref m_Terms.Minutes, m_Column) &&
                         Column(Resort, "GroupSize", 1) && Set(ref m_Terms.Group, m_Column) &&
                         Column(Resort, "MaxInstructors", 1) && Set(ref m_Terms.MaxInstructors, m_Column);
            m_Count = rules ? GameState.ReadColumn(Schools, "Id", ref m_Ids) : 0;
            if (m_Rows.Length < m_Count)
                m_Rows = new Row[m_Count];
            Fill("State", (ref Row row, uint value) => row.State = (Status)value);
            Fill("Instructors", (ref Row row, uint value) => row.Instructors = value);
            Fill("Places", (ref Row row, uint value) => row.Places = value);
            Fill("Learning", (ref Row row, uint value) => row.Learning = value);
            Fill("LessonsToday", (ref Row row, uint value) => row.Lessons = value);
            Fill("NoPlaceToday", (ref Row row, uint value) => row.NoPlace = value);
            Fill("PromotedToday", (ref Row row, uint value) => row.Promoted = value);
            if (Money(Schools, "IncomeToday", m_Count))
                for (int i = 0; i < m_Count; ++i)
                    m_Rows[i].Income = m_Money[i];

            int shown = (m_Terms.Price, m_Terms.Wage, m_Count).GetHashCode();
            for (int i = 0; i < m_Count; ++i)
            {
                Row row = m_Rows[i];
                shown = (shown, m_Ids[i], row.State, row.Instructors, row.Learning, row.Lessons, row.NoPlace, row.Promoted).GetHashCode();
            }
            if (shown == m_Shown)
                return false;
            m_Shown = shown;
            return true;
        }

        private delegate void Setter(ref Row row, uint value);

        private void Fill(string column, Setter set)
        {
            if (!Column(Schools, column, m_Count))
                return;
            for (int i = 0; i < m_Count; ++i)
                set(ref m_Rows[i], m_Column[i]);
        }

        private bool Column(string view, string name, int rows) => GameState.ReadColumn(view, name, ref m_Column) == rows && rows > 0;
        private bool Money(string view, string name, int rows) => GameState.ReadColumn(view, name, ref m_Money) == rows && rows > 0;

        private static bool Set<T>(ref T field, T[] column)
        {
            field = column[0];
            return true;
        }

        private int IndexOf(ulong id) => m_Count == 0 ? -1 : Array.BinarySearch(m_Ids, 0, m_Count, id);
        public bool Has(ulong id) => IndexOf(id) >= 0;

        // ── The two controls ────────────────────────────────────────────────

        /// <summary>The next price the button sets, minor units: the step above, then round to the lowest.</summary>
        internal static long NextPrice(long price)
        {
            foreach (long whole in s_Prices)
                if (whole * MinorPerWhole > price)
                    return whole * MinorPerWhole;
            return s_Prices[0] * MinorPerWhole;
        }

        /// <summary>One more instructor, and after the most a school employs back to one: closing the
        /// building is how a school stops altogether.</summary>
        internal static uint NextInstructors(uint now, uint most) => now < most ? now + 1 : Math.Min(1, most);

        internal static string PriceLabel(long price) =>
            $"Lesson {KestrelMoney.FormatMoney(price)}   /   Set {KestrelMoney.FormatMoney(NextPrice(price))}";

        internal static string InstructorsLabel(uint now, uint most)
        {
            uint next = NextInstructors(now, most);
            return next > now ? $"{Count(now, "instructor")}   /   Hire one" : $"{Count(now, "instructor")}   /   Keep {next}";
        }

        public string PriceLabel() => PriceLabel(m_Terms.Price);
        public string InstructorsLabel(ulong id) => InstructorsLabel(m_Rows[IndexOf(id)].Instructors, m_Terms.MaxInstructors);

        public CommandReceipt StepPrice() =>
            GameCommands.Submit("Kestrel.SetLessonPrice", new PriceCommand { Price = NextPrice(m_Terms.Price) });

        public CommandReceipt StepInstructors(ulong id) =>
            GameCommands.Submit("Kestrel.SetSkiSchoolInstructors", new InstructorsCommand
            {
                Building = id,
                Instructors = NextInstructors(m_Rows[IndexOf(id)].Instructors, m_Terms.MaxInstructors)
            });

        // ── The panel ───────────────────────────────────────────────────────

        public InfoPanelContent Describe(IBuildingView building, InfoPanelContent original, ulong remaining, long testCost, FoodStop stop) =>
            Describe(building, original, remaining, testCost, stop, m_Rows[IndexOf(building.Id)], m_Terms);

        internal static InfoPanelContent Describe(IBuildingView building, InfoPanelContent original, ulong remaining, long testCost,
                                                  FoodStop stop, Row school, Terms terms)
        {
            string state = building.Lifecycle switch
            {
                BuildingLifecycle.Closed => $"Test for {KestrelMoney.FormatMoney(testCost)}, then open",
                BuildingLifecycle.TestRun => InfoPanel.TestStatus(remaining),
                _ => school.State switch
                {
                    Status.Teaching => $"{school.Learning} of {school.Places} places taken",
                    Status.NoInstructors => "No instructors: nobody can teach",
                    Status.NoSnow => "No snow here: no lessons",
                    Status.AfterHours => "Lessons start when the lifts open",
                    _ => original.Badge.Label
                }
            };
            bool reached = Reached(stop);
            string trade = reached ? $"Lessons today {HudFormat.Number(school.Lessons)}, income {KestrelMoney.FormatMoney(school.Income)}"
                                   : BuildingService.Reach(stop);
            // The one thing worth knowing next: a class that is too small, else what the lessons did.
            string more = school.Instructors < terms.MaxInstructors ? "hire an instructor" : "build another school";
            string news = school.NoPlace > 0 ? $"{HudFormat.Number((long)school.NoPlace)} found no place: {more}"
                : school.Promoted > 0 ? $"{Count(school.Promoted, "pupil")} can now ski harder runs"
                : "Beginners come here to learn";
            return new InfoPanelContent(original.Title, $"Ski lessons   Build cost {KestrelMoney.FormatMoney(building.BuildCost)}", original.Badge,
                                        $"{state}\n{trade}\n{news}",
                                        $"A lesson lasts {terms.Minutes} minutes.\n" +
                                        $"An instructor teaches {terms.Group} guests at once\nand costs {KestrelMoney.FormatMoney(terms.Wage)} an hour.\n" +
                                        "Good snow teaches better than ice or slush.\nBetter skiers choose harder runs.");
        }

        /// <summary>What today's lessons did, for the guests' line; null before the first one. Skill is
        /// on the module's scale of 0 to 1000.</summary>
        internal static string Feedback(uint lessons, uint learned, uint averageGain, uint promoted)
        {
            if (lessons == 0)
                return null;
            string line = $"Lessons {HudFormat.Number((long)lessons)}";
            if (learned > 0)
                line += $", skill +{averageGain}";
            return promoted > 0 ? $"{line}, {HudFormat.Number((long)promoted)} ready for harder runs" : line;
        }

        /// <summary>Whether pupils can come. A stop another kitchen serves is no hindrance to a school.</summary>
        internal static bool Reached(FoodStop stop) => stop.State == FoodStop.Reach.Open || stop.State == FoodStop.Reach.Served;

        /// <summary>The build tool's verdict on a valid site for a school, before the player pays.</summary>
        internal static string SiteHint(FoodStop stop) =>
            BuildingService.SiteHint(Reached(stop) ? new FoodStop(FoodStop.Reach.Open, stop.Metres, stop.Walk) : stop);

        private static string Count(uint count, string what) => $"{HudFormat.Number((long)count)} {what}{(count == 1 ? "" : "s")}";
    }
}
