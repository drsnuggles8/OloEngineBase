using System;
using OloEngine;

namespace Kestrel
{
    /// <summary>What a resort is known for (#1860). Mirrors Kestrel::Reputation::Category.</summary>
    public enum ReputationCategory : uint
    {
        Snow,
        Pistes,
        Lifts,
        Comfort,
        Value,
        Safety
    }

    /// <summary>What costs a category its reputation. Mirrors Kestrel::Reputation::Cause.</summary>
    public enum ReputationCause : uint
    {
        BareRuns,
        IcyRuns,
        CrudRuns,
        SoftRuns,
        TooHardRuns,
        CrowdedRuns,
        NothingToSki,
        LongWaits,
        Hunger,
        Cold,
        Fatigue,
        DearPass,
        Crashes,
        Injuries,
        SlowRescue,
        Stranded,
        PistesEarly
    }

    /// <summary>One row of Kestrel.ReputationCategories. Scores are stars, 0 to 5; null without evidence.</summary>
    public readonly struct CategoryReputation
    {
        public readonly ReputationCategory Category;
        public readonly uint WeightPercent;
        public readonly float? Stars, Today;
        public readonly float Change;

        public CategoryReputation(ReputationCategory category, uint weightPercent, float? stars, float change, float? today)
        {
            Category = category;
            WeightPercent = weightPercent;
            Stars = stars;
            Change = change;
            Today = today;
        }
    }

    /// <summary>One row of Kestrel.ReputationCauses.</summary>
    public readonly struct CauseReputation
    {
        public readonly ReputationCause Cause;
        public readonly ReputationCategory Category;
        /// <summary>The shares are of runs, not of guests.</summary>
        public readonly bool OfRuns;
        /// <summary>0 to 1.</summary>
        public readonly float Share, TodayShare;
        /// <summary>What it takes from the rating, in stars.</summary>
        public readonly float StarsLost;

        public CauseReputation(ReputationCause cause, ReputationCategory category, bool ofRuns, float share, float todayShare, float starsLost)
        {
            Cause = cause;
            Category = category;
            OfRuns = ofRuns;
            Share = share;
            TodayShare = todayShare;
            StarsLost = starsLost;
        }
    }

    /// <summary>Typed reader for the three reputation views. Every figure is native.</summary>
    public sealed class KestrelReputation
    {
        public const string View = "Kestrel.Reputation", CategoriesView = "Kestrel.ReputationCategories", CausesView = "Kestrel.ReputationCauses";

        private static readonly CategoryReputation[] s_NoCategories = new CategoryReputation[0];
        private static readonly CauseReputation[] s_NoCauses = new CauseReputation[0];
        private uint[] m_A = new uint[1], m_B = new uint[1], m_C = new uint[1], m_D = new uint[1], m_E = new uint[1], m_F = new uint[1];
        private int[] m_Signed = new int[1];
        private ulong[] m_Wide = new ulong[1];

        /// <summary>False in a world without reputation: it is switched off, not bad.</summary>
        public bool Available { get; private set; }
        /// <summary>Enough guests have been here to say anything.</summary>
        public bool Rated { get; private set; }
        /// <summary>The module's own figure, 0 to 1000; meaningful while Rated.</summary>
        public uint Score { get; private set; }
        /// <summary>Score as 0 to 5 stars.</summary>
        public float Stars => StarsOf(Score);
        /// <summary>Against ChangeDays days with guests ago; 0 days: nothing earlier to compare with.</summary>
        public float Change { get; private set; }
        public uint ChangeDays { get; private set; }
        public ulong GuestsRated { get; private set; }
        public ulong GuestsNeeded { get; private set; }
        public ulong GuestsToday { get; private set; }
        /// <summary>Today's guests alone, so far; null before the first one.</summary>
        public float? Today { get; private set; }
        public CategoryReputation[] Categories { get; private set; } = s_NoCategories;
        public CauseReputation[] Causes { get; private set; } = s_NoCauses;
        public ulong Version { get; private set; } = ulong.MaxValue;

        private static float StarsOf(uint score) => score / 200.0f;

        /// <summary>True when something was read.</summary>
        public bool RefreshIfStale()
        {
            ulong version = GameState.GetVersion(View);
            if (version == Version)
                return false;
            Version = version;
            Available = version != 0 && GameState.GetRowCount(View) == 1 && ReadSummary() && ReadCategories() && ReadCauses();
            if (!Available)
            {
                Rated = false;
                Today = null;
                Categories = s_NoCategories;
                Causes = s_NoCauses;
            }
            return true;
        }

        private bool ReadSummary()
        {
            bool read = GameState.ReadColumn(View, "Rated", ref m_A) == 1;
            read &= GameState.ReadColumn(View, "Rating", ref m_B) == 1;
            read &= GameState.ReadColumn(View, "ChangeDays", ref m_C) == 1;
            read &= GameState.ReadColumn(View, "TodayKnown", ref m_D) == 1;
            read &= GameState.ReadColumn(View, "TodayRating", ref m_E) == 1;
            read &= GameState.ReadColumn(View, "Change", ref m_Signed) == 1;
            if (!read)
                return false;
            Rated = m_A[0] != 0;
            Score = m_B[0];
            ChangeDays = m_C[0];
            Today = m_D[0] != 0 ? StarsOf(m_E[0]) : (float?)null;
            Change = m_Signed[0] / 200.0f;
            GuestsRated = ReadWide("GuestsRated", ref read);
            GuestsNeeded = ReadWide("GuestsNeeded", ref read);
            GuestsToday = ReadWide("GuestsToday", ref read);
            return read;
        }

        private ulong ReadWide(string column, ref bool read)
        {
            read &= GameState.ReadColumn(View, column, ref m_Wide) == 1;
            return m_Wide[0];
        }

        private bool ReadCategories()
        {
            int rows = GameState.ReadColumn(CategoriesView, "Category", ref m_A);
            if (rows <= 0 || GameState.ReadColumn(CategoriesView, "WeightPercent", ref m_B) != rows ||
                GameState.ReadColumn(CategoriesView, "Known", ref m_C) != rows || GameState.ReadColumn(CategoriesView, "Score", ref m_D) != rows ||
                GameState.ReadColumn(CategoriesView, "TodayKnown", ref m_E) != rows || GameState.ReadColumn(CategoriesView, "TodayScore", ref m_F) != rows ||
                GameState.ReadColumn(CategoriesView, "Change", ref m_Signed) != rows)
                return false;
            var categories = new CategoryReputation[rows];
            for (int i = 0; i < rows; ++i)
                categories[i] = new CategoryReputation((ReputationCategory)m_A[i], m_B[i], m_C[i] != 0 ? StarsOf(m_D[i]) : (float?)null,
                                                       m_Signed[i] / 200.0f, m_E[i] != 0 ? StarsOf(m_F[i]) : (float?)null);
            Categories = categories;
            return true;
        }

        private bool ReadCauses()
        {
            int rows = GameState.ReadColumn(CausesView, "Cause", ref m_A);
            if (rows <= 0 || GameState.ReadColumn(CausesView, "Category", ref m_B) != rows || GameState.ReadColumn(CausesView, "OfRuns", ref m_C) != rows ||
                GameState.ReadColumn(CausesView, "SharePerMillion", ref m_D) != rows || GameState.ReadColumn(CausesView, "RatingHundredths", ref m_E) != rows ||
                GameState.ReadColumn(CausesView, "TodaySharePerMillion", ref m_F) != rows)
                return false;
            var causes = new CauseReputation[rows];
            for (int i = 0; i < rows; ++i)
                causes[i] = new CauseReputation((ReputationCause)m_A[i], (ReputationCategory)m_B[i], m_C[i] != 0, m_D[i] / 1_000_000.0f,
                                                m_F[i] / 1_000_000.0f, m_E[i] / 20_000.0f);
            Causes = causes;
            return true;
        }
    }
}
