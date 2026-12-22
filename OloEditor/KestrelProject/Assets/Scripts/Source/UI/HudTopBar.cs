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
        private const float RowHeight = 31;
        // Room left of Finance, Research, Theme and the speed panel on the 1280-wide canvas: past it
        // the readouts wrap to a second row instead of running under those controls.
        private const float MaxWidth = 745;
        private int m_Row;
        private float m_RowHeight = RowHeight;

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
            SetText(m_Rating, HudFormat.RatingValue(view));

            // Rows grow with the player's UI text scale, as the labels do.
            m_RowHeight = Math.Max(RowHeight, KestrelChrome.RenderedFontSize(KestrelChrome.ValueType) * 2.2f);
            m_Row = 0;
            float right = 0;
            float x = Inset;
            x = Place(m_ClockIcon, date, x, IconSize, ref right, icon: true);
            x = Place(m_Date?.Entity, date, x, Width(m_Date, display: true), ref right, gap: IconGap);
            x = Place(m_Time?.Entity, date && clock, x, Width(m_Time), ref right, gap: 5);
            x = Place(m_WeatherIcon, weather, x, IconSize, ref right, icon: true, gap: GroupGap);
            x = Place(m_Weather?.Entity, weather, x, Width(m_Weather, display: true), ref right, gap: IconGap);
            x = Place(m_FundsLabel?.Entity, money, x, Width(m_FundsLabel), ref right, gap: GroupGap);
            x = Place(m_Funds?.Entity, money, x, Width(m_Funds), ref right, gap: CaptionGap);
            x = Place(m_GuestsLabel?.Entity, guests, x, Width(m_GuestsLabel), ref right, gap: GroupGap);
            x = Place(m_Guests?.Entity, guests, x, Width(m_Guests), ref right, gap: CaptionGap);
            x = Place(m_RatingLabel?.Entity, rating, x, Width(m_RatingLabel), ref right, gap: GroupGap);
            int captionRow = m_Row;
            float ratingStart = x - Width(m_RatingLabel);
            x = Place(m_Rating?.Entity, rating, x, Width(m_Rating), ref right, gap: CaptionGap);
            // Around the caption and its value, or the value alone when it wrapped to the next row.
            if (captionRow != m_Row)
                ratingStart = Inset;
            RatingPosition = new Vector2(ratingStart - 4, m_Row * m_RowHeight + 5);
            RatingSize = new Vector2(x - ratingStart + 8, m_RowHeight - 10);

            var barRect = m_Bar.GetComponent<UIRectTransformComponent>();
            var size = new Vector2(Math.Max(MinWidth, right + Inset + 4), (m_Row + 1) * m_RowHeight);
            if (barRect != null && (Math.Abs(barRect.SizeDelta.X - size.X) > 0.5f || Math.Abs(barRect.SizeDelta.Y - size.Y) > 0.5f))
                barRect.SizeDelta = size;
        }

        /// <summary>Where the RATING readout was laid out, in the bar's own units, for the button under it (#1860).</summary>
        public Vector2 RatingPosition { get; private set; }
        public Vector2 RatingSize { get; private set; }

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
        // At the size the renderer draws it (the player's UI text scale included). The date and the
        // forecast use the theme's display face, which can run wider than Open Sans.
        private static float Width(UITextComponent text, bool display = false)
        {
            if (text == null)
                return 0;
            float face = display ? KestrelChrome.DisplayFaceWidth : 1.0f;
            return KestrelChrome.EstimateWidth(text.Text, KestrelChrome.RenderedFontSize(text.FontSize), text.Kerning) * face + 2;
        }

        // Left to right; a readout that would pass MaxWidth starts the next row.
        private float Place(Entity entity, bool shown, float x, float width, ref float right, bool icon = false, float gap = 0)
        {
            if (entity == null)
                return x;
            m_Visibility.SetShown(entity, shown);
            if (!shown)
                return x;
            x += x > Inset ? gap : 0;
            // One label wider than a row (a long forecast at a large text scale) is clamped to the
            // row, so the bar, and Research and Theme after it, never pass MaxWidth (#2097: the rest
            // of the HUD does not follow the text scale yet).
            width = Math.Min(width, MaxWidth - Inset);
            if (x > Inset && x + width > MaxWidth)
            {
                ++m_Row;
                x = Inset;
            }
            float top = m_Row * m_RowHeight;
            m_Visibility.Place(entity, new Vector2(x, icon ? top + (m_RowHeight - IconSize) * 0.5f : top),
                               new Vector2(width, icon ? IconSize : m_RowHeight));
            right = Math.Max(right, x + width);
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
