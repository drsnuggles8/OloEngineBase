using System;
using System.Collections.Generic;
using System.Text;

namespace Kestrel.UI
{
    /// <summary>How today is going for the guests who came: totals from the Kestrel.Guests row.</summary>
    internal sealed class GuestDay : IEquatable<GuestDay>
    {
        /// <summary>What a complaint is about, in the order of the row's columns.</summary>
        public static readonly (string Column, string About)[] Reasons =
        {
            ("QueueComplaints", "queues"), ("RunComplaints", "the runs"), ("CrowdingComplaints", "crowds"), ("CrashComplaints", "crashes"),
            ("PriceComplaints", "prices"), ("WeatherComplaints", "the weather"), ("HungerComplaints", "hunger"), ("ColdComplaints", "the cold"),
            ("FatigueComplaints", "tiredness")
        };

        public int SatisfactionPercent;
        public ulong Meals;
        public long? FoodIncome;
        public readonly ulong[] Complaints = new ulong[Reasons.Length];
        public ulong Arrived;

        /// <summary>Who went home because they found nowhere to eat, and nowhere to warm up. Somebody who was both at
        /// the same moment is in both.</summary>
        public ulong Hungry => Complaints[6];
        public ulong Cold => Complaints[7];

        /// <summary>From this many on, and from this share of the day's guests, it is a problem of the resort: with a
        /// restaurant that serves them a few still go home hungry.</summary>
        internal const ulong Many = 20, ShareOfMany = 20; // one guest in twenty
        public bool IsMany(ulong guests) => guests >= Many && guests * ShareOfMany >= Arrived;

        /// <summary>"12 about the weather, 3 about queues", the most common first.</summary>
        public string ComplaintLine()
        {
            var order = new List<int>();
            for (int i = 0; i < Complaints.Length; ++i)
                if (Complaints[i] > 0)
                    order.Add(i);
            if (order.Count == 0)
                return "None";
            order.Sort((a, b) => Complaints[a] != Complaints[b] ? Complaints[b].CompareTo(Complaints[a]) : a.CompareTo(b));
            var text = new StringBuilder();
            foreach (int i in order)
                text.Append(text.Length == 0 ? "" : ", ").Append(HudFormat.Number((long)Math.Min(Complaints[i], long.MaxValue))).Append(" about ").Append(Reasons[i].About);
            return text.ToString();
        }

        public string MealLine() =>
            FoodIncome is long income ? $"{HudFormat.Number((long)Meals)} sold for {KestrelMoney.FormatMoney(income)}" : $"{HudFormat.Number((long)Meals)} sold";

        public bool Equals(GuestDay other)
        {
            if (other == null || Arrived != other.Arrived || SatisfactionPercent != other.SatisfactionPercent || Meals != other.Meals || FoodIncome != other.FoodIncome)
                return false;
            for (int i = 0; i < Complaints.Length; ++i)
                if (Complaints[i] != other.Complaints[i])
                    return false;
            return true;
        }

        public override bool Equals(object other) => Equals(other as GuestDay);
        public override int GetHashCode() => SatisfactionPercent * 397 ^ Meals.GetHashCode();
    }
}
