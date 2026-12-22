using System;
using OloEngine;

namespace Kestrel
{
    /// <summary>What a visitor complained about most. Mirrors Kestrel::Guests::Reason plus one: 0 is nothing.</summary>
    public enum GuestComplaint : uint
    {
        None,
        Queue,
        Run,
        Crowding,
        Crash,
        Price,
        Weather,
        Hunger,
        Cold,
        Fatigue
    }

    /// <summary>One row of Kestrel.BusinessDays (#1866): a day of the resort as a business. Every
    /// figure is native, the result included.</summary>
    public readonly struct BusinessDay
    {
        /// <summary>False for the day in progress.</summary>
        public readonly bool Closed;
        /// <summary>Simulated second of the day's midnight.</summary>
        public readonly ulong DayStart;
        public readonly ulong Candidates, Visitors, StayedHome, Meals;
        /// <summary>0 to 1000; meaningless on a day without visitors.</summary>
        public readonly uint Satisfaction;
        public readonly GuestComplaint TopComplaint;
        public readonly ulong TopComplaintGuests;
        public readonly long DayPassPrice, Income, Costs, Result;

        public BusinessDay(bool closed, ulong dayStart, ulong candidates, ulong visitors, ulong stayedHome, ulong meals, uint satisfaction,
                           GuestComplaint topComplaint, ulong topComplaintGuests, long dayPassPrice, long income, long costs, long result)
        {
            Closed = closed;
            DayStart = dayStart;
            Candidates = candidates;
            Visitors = visitors;
            StayedHome = stayedHome;
            Meals = meals;
            Satisfaction = satisfaction;
            TopComplaint = topComplaint;
            TopComplaintGuests = topComplaintGuests;
            DayPassPrice = dayPassPrice;
            Income = income;
            Costs = costs;
            Result = result;
        }
    }

    /// <summary>Typed reader for Kestrel.BusinessDays, oldest day first and the day in progress last.</summary>
    public sealed class KestrelBusinessDays
    {
        public const string View = "Kestrel.BusinessDays";
        private uint[] m_Closed, m_Satisfaction, m_Complaint;
        private ulong[] m_DayStart, m_Candidates, m_Visitors, m_StayedHome, m_Meals, m_ComplaintGuests;
        private long[] m_Price, m_Income, m_Costs, m_Result;

        public int Count { get; private set; }
        public ulong Version { get; private set; }

        public void RefreshIfStale()
        {
            if (GameState.GetVersion(View) != Version)
                Refresh();
        }

        public void Refresh()
        {
            Version = GameState.GetVersion(View);
            int rows = GameState.ReadColumn(View, "Closed", ref m_Closed);
            rows = Math.Min(rows, GameState.ReadColumn(View, "DayStart", ref m_DayStart));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Candidates", ref m_Candidates));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Visitors", ref m_Visitors));
            rows = Math.Min(rows, GameState.ReadColumn(View, "StayedHome", ref m_StayedHome));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Meals", ref m_Meals));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Satisfaction", ref m_Satisfaction));
            rows = Math.Min(rows, GameState.ReadColumn(View, "TopComplaint", ref m_Complaint));
            rows = Math.Min(rows, GameState.ReadColumn(View, "TopComplaintGuests", ref m_ComplaintGuests));
            rows = Math.Min(rows, GameState.ReadColumn(View, "DayPassPrice", ref m_Price));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Income", ref m_Income));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Costs", ref m_Costs));
            rows = Math.Min(rows, GameState.ReadColumn(View, "Result", ref m_Result));
            Count = Math.Max(0, rows);
        }

        public BusinessDay Row(int index)
        {
            if ((uint)index >= (uint)Count)
                throw new ArgumentOutOfRangeException(nameof(index));
            return new BusinessDay(m_Closed[index] != 0, m_DayStart[index], m_Candidates[index], m_Visitors[index], m_StayedHome[index],
                                   m_Meals[index], m_Satisfaction[index], (GuestComplaint)m_Complaint[index], m_ComplaintGuests[index],
                                   m_Price[index], m_Income[index], m_Costs[index], m_Result[index]);
        }
    }
}
