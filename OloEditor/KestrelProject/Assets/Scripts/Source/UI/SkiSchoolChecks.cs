using System;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>The ski school panel's sentences and buttons (#1859), run by Kestrel-Tests through
    /// Mono. No scene; the causes' words are the module's. Throws on the first broken expectation.</summary>
    public static class SkiSchoolChecks
    {
        private static void Require(bool good, string description)
        {
            if (!good)
                throw new InvalidOperationException("Ski school check failed: " + description);
        }

        private sealed class Building : IBuildingView
        {
            public ulong Id => 7;
            public string Name => "Ski school";
            public long BuildCost => 80_000;
            public OloEngine.Vector3 Center => new OloEngine.Vector3(0);
            public OloEngine.Vector3 Size => new OloEngine.Vector3(1);
            public ResortDate? Built => null;
            public BuildingLifecycle? Lifecycle { get; set; } = BuildingLifecycle.Open;
            public BuildingClosures Closures => BuildingClosures.None;
            public (int Opens, int Closes)? OperatingHours => null;
        }

        public static void Words()
        {
            var terms = new SkiSchoolView.Terms { Price = 300, Wage = 600, Minutes = 60, Group = 8, MaxInstructors = 6 };
            var stop = new FoodStop(FoodStop.Reach.Open, 34.6f, 80);
            var building = new Building();
            string Summary(SkiSchoolView.Row row, FoodStop at) =>
                SkiSchoolView.Describe(building, InfoPanel.ForBuilding(building), 0, 1_000, at, row, terms).Summary;
            var row = new SkiSchoolView.Row { State = SkiSchoolView.Status.Teaching, Instructors = 2, Places = 16, Learning = 12, Lessons = 43, Income = 12_900 };

            // The three things a player asks: is it running, does it pay, what next.
            string busy = Summary(row, stop);
            Require(busy.Contains("12 of 16 places taken") && busy.Contains("Lessons today 43, income 129"), busy);
            row.Promoted = 1;
            Require(Summary(row, stop).Contains("1 pupil can now ski harder runs"), Summary(row, stop));
            row.NoPlace = 7;
            Require(Summary(row, stop).Contains("7 found no place: hire an instructor"), Summary(row, stop));
            row.Instructors = terms.MaxInstructors;
            Require(Summary(row, stop).Contains("7 found no place: build another school"), "a full staff is not told to hire: " + Summary(row, stop));
            row.Instructors = 2;

            // Why it teaches nobody, each in its own words.
            foreach (var (state, words) in new[]
                     {
                         (SkiSchoolView.Status.NoInstructors, "It has no instructors"), (SkiSchoolView.Status.NoSnow, "There is no snow here"),
                         (SkiSchoolView.Status.AfterHours, "when the lifts open")
                     })
            {
                row.State = state;
                Require(Summary(row, stop).Contains(words), Summary(row, stop));
            }
            var far = new FoodStop(FoodStop.Reach.None, 0, 80);
            Require(Summary(row, far).Contains("No station or piste end is within 80 m."), "a school out of reach says so");
            building.Lifecycle = BuildingLifecycle.Closed;
            Require(Summary(row, stop).Contains("Test for 10, then open"), "an untested school says what to do first");

            // A restaurant on the same stop does not hinder a school.
            Require(SkiSchoolView.SiteHint(new FoodStop(FoodStop.Reach.Served, 12, 80)).StartsWith("Valid. Guests walk 12 m"), "a served stop still brings pupils");
            Require(SkiSchoolView.SiteHint(far).StartsWith("Valid, but no guests"), "the build tool warns before the player pays");

            // The guests' line in the feed says what the lessons changed.
            Require(SkiSchoolView.Feedback(0, 0, 0, 0) == null && SkiSchoolView.Feedback(12, 0, 0, 0) == "Lessons 12", "no change before a lesson ends");
            Require(SkiSchoolView.Feedback(43, 30, 96, 0) == "Lessons 43, skill +96", SkiSchoolView.Feedback(43, 30, 96, 0));
            Require(SkiSchoolView.Feedback(43, 30, 96, 5) == "Lessons 43, skill +96, 5 ready for harder runs", SkiSchoolView.Feedback(43, 30, 96, 5));

            // The two buttons say what is set and what a click sets.
            Require(SkiSchoolView.PriceLabel(300) == "Lesson 3   /   Set 4", SkiSchoolView.PriceLabel(300));
            Require(SkiSchoolView.NextPrice(1_000) == 100 && SkiSchoolView.NextPrice(0) == 100 && SkiSchoolView.NextPrice(350) == 400, "prices step up, then start again");
            Require(SkiSchoolView.InstructorsLabel(1, 6) == "1 instructor   /   Hire one", SkiSchoolView.InstructorsLabel(1, 6));
            Require(SkiSchoolView.InstructorsLabel(6, 6) == "6 instructors   /   Keep 1", SkiSchoolView.InstructorsLabel(6, 6));
        }
    }
}
