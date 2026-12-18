using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The top bar of the 2026-12 mockups (#2071): a clock icon, the date and the time in the
    // accent, a weather icon and the forecast, then FUNDS, GUESTS and RATING as small caps
    // over their values. The readouts are laid out left to right from their estimated widths,
    // and the bar grows to hold them. Indicators switched off on the HUD script are hidden
    // with their captions and icons (U-04).
    internal sealed class HudTopBar
    {
        private const float Inset = 8;
        private const float IconSize = 9;
        private const float IconGap = 4;
        private const float GroupGap = 11;
        private const float CaptionGap = 3;
        private const float MinWidth = 220;

        private readonly WidgetVisibility m_Visibility;
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        private readonly Entity m_Bar;
        private readonly Entity m_ClockIcon, m_WeatherIcon;
        private readonly UITextComponent m_Date, m_Time, m_Weather, m_FundsLabel, m_Funds, m_GuestsLabel, m_Guests, m_RatingLabel, m_Rating;

        public HudTopBar(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Bar = find("HUD Bar");
            m_ClockIcon = find("HUD Clock Icon");
            m_WeatherIcon = find("HUD Weather Icon");
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_Date = Text("HUD Date");
            m_Time = Text("HUD Time");
            m_Weather = Text("HUD Weather");
            m_FundsLabel = Text("HUD Funds Label");
            m_Funds = Text("HUD Funds");
            m_GuestsLabel = Text("HUD Guests Label");
            m_Guests = Text("HUD Guests");
            m_RatingLabel = Text("HUD Rating Label");
            m_Rating = Text("HUD Rating");
        }

        /// <summary>False in a scene authored before the segmented bar: the HUD keeps its one-line readout.</summary>
        public bool IsBound => m_Bar != null && m_Date != null;

        public void ApplyStyle()
        {
            KestrelChrome.Card(m_Bar?.GetComponent<UIPanelComponent>());
            KestrelChrome.Icon(m_ClockIcon?.GetComponent<UIImageComponent>(), "clock", KestrelStyle.TextMuted);
            KestrelChrome.Icon(m_WeatherIcon?.GetComponent<UIImageComponent>(), "snow", KestrelStyle.TextMuted);
            KestrelChrome.Strong(m_Date);
            KestrelChrome.Value(m_Time, accent: true);
            KestrelChrome.Strong(m_Weather);
            foreach (var caption in new[] { m_FundsLabel, m_GuestsLabel, m_RatingLabel })
                KestrelChrome.Caps(caption, accent: true);
            foreach (var value in new[] { m_Funds, m_Guests })
                KestrelChrome.Value(value);
            KestrelChrome.Small(m_Rating, muted: true);
        }

        public void Present(IResortStateView view, HudIndicators shown)
        {
            if (!IsBound)
                return;
            bool date = (shown & HudIndicators.Date) != 0;
            bool weather = (shown & HudIndicators.Weather) != 0;
            bool money = (shown & HudIndicators.Money) != 0;
            bool guests = (shown & HudIndicators.Guests) != 0;
            bool rating = (shown & HudIndicators.Rating) != 0;

            bool clock = view.ClockAvailable && view.Date.Year != 0;
            SetText(m_Date, clock ? HudFormat.Day(view.Date) : "Date unavailable");
            SetText(m_Time, clock ? HudFormat.Time(view.Date) : "");
            SetText(m_Weather, view.Weather is WeatherView w ? HudFormat.Weather(w) : "Weather unavailable");
            SetText(m_FundsLabel, "FUNDS");
            SetText(m_Funds, view.Money is long funds ? KestrelMoney.FormatMoney(funds) : "unavailable");
            SetText(m_GuestsLabel, "GUESTS");
            SetText(m_Guests, view.Guests is int count ? HudFormat.Number(count) : "unavailable");
            SetText(m_RatingLabel, "RATING");
            SetText(m_Rating, view.Rating is float score
                ? HudFormat.Rating(score).Substring("Rating ".Length)
                : "unavailable");

            float x = Inset;
            x = Place(m_ClockIcon, date, x, IconSize, icon: true);
            x = Place(m_Date?.Entity, date, x, Width(m_Date, display: true), gap: IconGap);
            x = Place(m_Time?.Entity, date && clock, x, Width(m_Time), gap: 5);
            x = Place(m_WeatherIcon, weather, x, IconSize, icon: true, gap: GroupGap);
            x = Place(m_Weather?.Entity, weather, x, Width(m_Weather, display: true), gap: IconGap);
            x = Place(m_FundsLabel?.Entity, money, x, Width(m_FundsLabel), gap: GroupGap);
            x = Place(m_Funds?.Entity, money, x, Width(m_Funds), gap: CaptionGap);
            x = Place(m_GuestsLabel?.Entity, guests, x, Width(m_GuestsLabel), gap: GroupGap);
            x = Place(m_Guests?.Entity, guests, x, Width(m_Guests), gap: CaptionGap);
            x = Place(m_RatingLabel?.Entity, rating, x, Width(m_RatingLabel), gap: GroupGap);
            x = Place(m_Rating?.Entity, rating, x, Width(m_Rating), gap: CaptionGap);

            var barRect = m_Bar.GetComponent<UIRectTransformComponent>();
            float width = Math.Max(MinWidth, x + Inset + 4);
            if (barRect != null && Math.Abs(barRect.SizeDelta.X - width) > 0.5f)
                barRect.SizeDelta = new Vector2(width, barRect.SizeDelta.Y);
        }

        /// <summary>The bar's right edge in canvas units, so the Research and Theme buttons follow it.</summary>
        public float Right
        {
            get
            {
                var rect = m_Bar?.GetComponent<UIRectTransformComponent>();
                return rect == null ? 0 : rect.AnchoredPosition.X + rect.SizeDelta.X;
            }
        }

        // The date and the forecast use the theme's display face, which can run wider than Open Sans.
        private static float Width(UITextComponent text, bool display = false)
        {
            if (text == null)
                return 0;
            float face = display ? KestrelChrome.DisplayFaceWidth : 1.0f;
            return KestrelChrome.EstimateWidth(text.Text, text.FontSize, text.Kerning) * face + 2;
        }

        private float Place(Entity entity, bool shown, float x, float width, bool icon = false, float gap = 0)
        {
            if (entity == null)
                return x;
            m_Visibility.SetShown(entity, shown);
            if (!shown)
                return x;
            x += x > Inset ? gap : 0;
            float barHeight = m_Bar.GetComponent<UIRectTransformComponent>()?.SizeDelta.Y ?? 31;
            m_Visibility.Place(entity, new Vector2(x, icon ? (barHeight - IconSize) * 0.5f : 0),
                               new Vector2(width, icon ? IconSize : barHeight));
            return x + width;
        }

        private void SetText(UITextComponent text, string value)
        {
            if (text == null)
                return;
            ulong key = text.Entity.ID;
            if (m_LastText.TryGetValue(key, out string last) && last == value)
                return;
            m_LastText[key] = value;
            text.Text = value;
        }
    }
}
