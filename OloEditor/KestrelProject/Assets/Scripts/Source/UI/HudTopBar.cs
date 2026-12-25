using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The readouts at the top left: the date and time, the weather with the forecast, funds, guests
    // and rating. In Glacier Instrument they share one card with small caps beside their values
    // (the 2026-12 mockups, #2071). A theme with a form (#2095) puts each on its own plate, with a
    // clock beside the first. Laid out from the labels' measured widths at the player's text size;
    // what does not fit a row starts the next (#2097). Indicators switched off on the HUD script
    // are hidden with their captions and plates (U-04).
    internal sealed class HudTopBar
    {
        private const float Inset = 8;
        private const float IconSize = 9;
        private const float IconGap = 4;
        private const float GroupGap = 11;
        private const float CaptionGap = 3;
        private const float MinWidth = 220;
        private const float RowHeight = 31;
        private const int Plates = 4, ClockTicks = 12, GaugeTicks = 5, GaugeLabels = 3;
        private static readonly HudIndicators[] s_Figures = { HudIndicators.Money, HudIndicators.Guests, HudIndicators.Rating };
        private int m_Row;
        private float m_RowHeight = RowHeight;
        private float m_MaxWidth = 745;

        private readonly WidgetVisibility m_Visibility;
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        private readonly Entity m_Bar;
        private readonly Entity m_ClockIcon, m_WeatherIcon;
        private readonly UITextComponent m_Date, m_Time, m_Weather;
        // Caption and value of the funds, the guests and the rating.
        private readonly UITextComponent[] m_Captions = new UITextComponent[3], m_Values = new UITextComponent[3];
        private readonly Entity[] m_Plates = new Entity[Plates];
        private readonly Entity m_Face, m_Hours, m_Minutes, m_Hub;
        private readonly Entity[] m_Ticks = new Entity[ClockTicks];
        private readonly Entity m_Stars;
        // Today's result so far, beside the funds (#2288).
        private readonly UITextComponent m_Trend;
        // A thermometer from -20 to 20 °C, where a theme has instruments.
        private readonly Entity m_Gauge, m_GaugeHand, m_GaugeHub;
        private readonly Entity[] m_GaugeTicks = new Entity[GaugeTicks];
        private readonly UITextComponent[] m_GaugeLabels = new UITextComponent[GaugeLabels];
        // The year at the foot of the notebook's date stamp, and the scale bar along its map.
        private readonly UITextComponent m_Year;
        private readonly Entity m_Scale, m_ScaleMarks;
        // The scene's own position; a saved scene can hold the bar where a theme moved it.
        private const float AuthoredTop = 9;
        private int m_ShownMinute = -1;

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
            string[] names = { "Funds", "Guests", "Rating" };
            for (int i = 0; i < names.Length; ++i)
            {
                m_Captions[i] = Text($"HUD {names[i]} Label");
                m_Values[i] = Text($"HUD {names[i]}");
            }
            for (int i = 0; i < Plates; ++i)
                m_Plates[i] = find($"HUD Plate {i}");
            m_Face = find("HUD Clock Face");
            m_Hours = find("HUD Clock Hours");
            m_Minutes = find("HUD Clock Minutes");
            m_Hub = find("HUD Clock Hub");
            for (int i = 0; i < ClockTicks; ++i)
                m_Ticks[i] = find($"HUD Clock Tick {i}");
            m_Stars = find("HUD Rating Stars");
            m_Trend = Text("HUD Trend");
            m_Year = Text("HUD Year");
            m_Scale = find("HUD Scale");
            m_ScaleMarks = find("HUD Scale Marks");
            m_Gauge = find("HUD Gauge Face");
            m_GaugeHand = find("HUD Gauge Hand");
            m_GaugeHub = find("HUD Gauge Hub");
            for (int i = 0; i < GaugeTicks; ++i)
                m_GaugeTicks[i] = find($"HUD Gauge Tick {i}");
            for (int i = 0; i < GaugeLabels; ++i)
                m_GaugeLabels[i] = Text($"HUD Gauge Label {i}");
        }

        /// <summary>False in a scene authored before the segmented bar: the HUD keeps its one-line readout.</summary>
        public bool IsBound => m_Bar != null && m_Date != null;

        public void ApplyStyle()
        {
            m_ShownMinute = -1;
            bool form = KestrelChrome.HasForm;
            var bar = m_Bar?.GetComponent<UIPanelComponent>();
            bool boards = KestrelStyle.Form == KestrelForm.Boards;
            bool map = KestrelChrome.IsNotebook;
            if (boards || map)
                KestrelChrome.Dress(bar, UiPart.Beam, UiPaint.Title);
            else if (form)
                KestrelChrome.Clear(bar);
            else
                KestrelChrome.Card(bar);
            KestrelChrome.Icon(m_ClockIcon?.GetComponent<UIImageComponent>(), "clock", KestrelStyle.TextMuted);
            KestrelChrome.Icon(m_WeatherIcon?.GetComponent<UIImageComponent>(), "snow", form ? KestrelChrome.Paint(UiPart.Station, UiPaint.Title).Ink : KestrelStyle.TextMuted);
            foreach (Entity part in m_Ticks)
                m_Visibility.SetShown(part, form);
            foreach (Entity part in new[] { m_Face, m_Hours, m_Minutes, m_Hub })
                m_Visibility.SetShown(part, form);
            ShowGauge(false);
            foreach (var line in new[] { m_Date, m_Time })
                if (line != null)
                    line.Alignment = 3; // the notebook's stamp centres them
            foreach (Entity part in new[] { m_Year?.Entity, m_Scale, m_ScaleMarks })
                m_Visibility.SetShown(part, map);
            if (!form)
            {
                foreach (Entity plate in m_Plates)
                    m_Visibility.SetShown(plate, false);
                m_Visibility.SetShown(m_Stars, false);
                KestrelChrome.Strong(m_Date);
                KestrelChrome.Value(m_Time, accent: true);
                KestrelChrome.Strong(m_Weather);
                foreach (var caption in m_Captions)
                    KestrelChrome.Caps(caption, accent: true);
                KestrelChrome.Value(m_Values[0]);
                KestrelChrome.Value(m_Values[1]);
                KestrelChrome.Small(m_Values[2], muted: true);
                KestrelChrome.Strong(m_Trend);
                if (m_Trend != null)
                    m_Trend.WordWrap = false;
                foreach (var line in new[] { m_Date, m_Time, m_Weather, m_Captions[0], m_Captions[1], m_Captions[2], m_Values[0], m_Values[1], m_Values[2] })
                    if (line != null)
                        line.WordWrap = false;
                return;
            }

            // On a beam the date and the weather are carved into it; only the counters have windows.
            if (boards)
                KestrelChrome.Clear(m_Plates[0]?.GetComponent<UIPanelComponent>());
            else
                KestrelChrome.Dress(m_Plates[0]?.GetComponent<UIPanelComponent>(), UiPart.Station, UiPaint.Title);
            for (int i = 1; i < Plates; ++i)
                KestrelChrome.Dress(m_Plates[i]?.GetComponent<UIPanelComponent>(), UiPart.Figure, UiPaint.Plain);
            KestrelChrome.Value(m_Time);
            KestrelChrome.Small(m_Date, muted: false);
            KestrelChrome.Small(m_Weather, muted: false);
            Vector4 onPlate = KestrelChrome.Paint(UiPart.Station, UiPaint.Title).Ink;
            foreach (var line in new[] { m_Time, m_Date, m_Weather })
                if (line != null)
                    line.Color = onPlate;
            if (m_Time != null)
            {
                m_Time.SetFont(KestrelStyle.DisplayFont);
                m_Time.FontSize = KestrelChrome.BodyType * 1.22f;
            }
            foreach (var caption in m_Captions)
                KestrelChrome.Caps(caption, accent: true);
            KestrelChrome.Strong(m_Trend);
            foreach (var value in m_Values)
            {
                KestrelChrome.Value(value);
                if (value == null)
                    continue;
                value.SetFont(KestrelStyle.DisplayFont);
                value.FontSize = KestrelChrome.BodyType * 1.45f;
            }
            KestrelChrome.Clock(m_Face?.GetComponent<UIPanelComponent>(), m_Hours?.GetComponent<UIPanelComponent>(),
                                m_Minutes?.GetComponent<UIPanelComponent>(), m_Hub?.GetComponent<UIPanelComponent>());
            foreach (Entity tick in m_Ticks)
                KestrelChrome.Stroke(tick?.GetComponent<UIPanelComponent>(), KestrelChrome.Paint(UiPart.Dial, UiPaint.Plain).Ink, 1);
            KestrelChrome.Figures(m_Stars?.GetComponent<UIProgressBarComponent>(), "star", KestrelStyle.Accent, KestrelStyle.BorderSubtle, 5, 0, 2);
            PartPaint dial = KestrelChrome.Paint(UiPart.Dial, UiPaint.Plain);
            KestrelChrome.Dress(m_Gauge?.GetComponent<UIPanelComponent>(), UiPart.Dial, dial);
            KestrelChrome.Dress(m_GaugeHub?.GetComponent<UIPanelComponent>(), UiPart.Disc, UiPaint.Plain);
            foreach (Entity tick in m_GaugeTicks)
                KestrelChrome.Stroke(tick?.GetComponent<UIPanelComponent>(), dial.Ink, 1.2f);
            var hand = m_GaugeHand?.GetComponent<UIPanelComponent>();
            if (hand != null)
            {
                KestrelChrome.Clear(hand);
                hand.BackgroundColor = KestrelStyle.StateClosed;
                hand.Outline = (int)UIOutline.Needle;
                hand.OutlineSize = KestrelChrome.Px(4.6f);
            }
            if (map)
                StyleStamp();
            string[] degrees = { "-20", "0", "20" };
            for (int i = 0; i < GaugeLabels; ++i)
            {
                KestrelChrome.Value(m_GaugeLabels[i]);
                if (m_GaugeLabels[i] == null)
                    continue;
                m_GaugeLabels[i].Text = degrees[i];
                m_GaugeLabels[i].SetFont(KestrelStyle.DisplayFont);
                m_GaugeLabels[i].Color = dial.Ink;
                m_GaugeLabels[i].Alignment = 4;
            }
        }

        // The date and time as a rubber stamp in one ink, and the map's scale in black and white.
        private void StyleStamp()
        {
            Vector4 ink = KestrelChrome.Paint(UiPart.Dial, UiPaint.Plain).Ink;
            foreach (var line in new[] { m_Date, m_Time, m_Year })
            {
                if (line == null)
                    continue;
                line.SetFont(KestrelStyle.NumericFont);
                line.Color = ink;
                line.Alignment = 4;
                line.WordWrap = false;
                line.FontSize = line == m_Time ? KestrelChrome.BodyType * 1.05f : KestrelChrome.BodyType * 0.66f;
            }
            for (int i = 0; i < 2; ++i)
                KestrelChrome.Stroke(m_Ticks[i]?.GetComponent<UIPanelComponent>(), ink, 1.4f);
            var scale = m_Scale?.GetComponent<UIPanelComponent>();
            KestrelChrome.Clear(scale);
            if (scale != null)
                scale.BackgroundColor = new Vector4(0.23f, 0.19f, 0.13f, 1);
            var marks = m_ScaleMarks?.GetComponent<UIProgressBarComponent>();
            if (marks == null)
                return;
            marks.MinValue = 0;
            marks.MaxValue = marks.Value = 1;
            marks.FillColor = new Vector4(0.96f, 0.93f, 0.85f, 1);
            marks.BackgroundColor = Vector4.Zero;
            marks.SegmentIcon = "";
            marks.CornerRadius = 0;
        }

        private void ShowGauge(bool shown)
        {
            foreach (Entity part in new[] { m_Gauge, m_GaugeHand, m_GaugeHub })
                m_Visibility.SetShown(part, shown);
            foreach (Entity tick in m_GaugeTicks)
                m_Visibility.SetShown(tick, shown);
            foreach (var label in m_GaugeLabels)
                m_Visibility.SetShown(label?.Entity, shown);
        }

        /// <summary>Fills and lays out the readouts within <paramref name="maxWidth"/> canvas units.</summary>
        public void Present(IResortStateView view, HudIndicators shown, float maxWidth)
        {
            if (!IsBound)
                return;
            m_MaxWidth = Math.Max(MinWidth, maxWidth);
            bool form = KestrelChrome.HasForm;
            bool clock = view.ClockAvailable && view.Date.Year != 0;
            string day = clock ? HudFormat.Day(view.Date) : "Date unavailable";
            if (clock && KestrelChrome.IsNotebook)
            {
                // The stamp has the day over the time and the year under it.
                int year = day.LastIndexOf(' ');
                SetText(m_Year, day.Substring(year + 1));
                day = day.Substring(0, year);
            }
            SetText(m_Date, day);
            SetText(m_Time, clock ? HudFormat.Time(view.Date) : "");
            string weather = view.Weather is WeatherView w ? HudFormat.Weather(w) : "Weather unavailable";
            // On a plate the forecast is the second line.
            SetText(m_Weather, form ? weather.Replace(", tomorrow ", "\nTomorrow ") : weather);
            string[] captions = { "Funds", "Guests", "Rating" };
            for (int i = 0; i < captions.Length; ++i)
                SetText(m_Captions[i], form ? captions[i] : captions[i].ToUpperInvariant());
            SetText(m_Values[0], view.Money is long funds ? KestrelMoney.FormatMoney(funds) : "unavailable");
            PresentTrend((view as IBusinessToday)?.BusinessToday, view.Money.HasValue && (shown & HudIndicators.Money) != 0);
            SetText(m_Values[1], view.Guests is int count ? HudFormat.Number(count) : "unavailable");
            SetText(m_Values[2], HudFormat.RatingValue(view));
            KestrelChrome.Icon(m_WeatherIcon?.GetComponent<UIImageComponent>(), form ? WeatherIcon(view.Weather) : "snow",
                               form ? KestrelChrome.Paint(UiPart.Station, UiPaint.Title).Ink : KestrelStyle.TextMuted);

            m_ShowsTrend = m_HasTrend;
            Vector2 size = form ? PresentPlates(view, shown, clock) : PresentCard(shown, clock);
            // At the largest text the readouts already take a third of the screen: then today's result is
            // under the pointer and in Finance only, if that saves a row.
            if (m_ShowsTrend && size.Y > 0.3f * HudLayout.Canvas.Y)
            {
                m_ShowsTrend = false;
                m_MaxWidth = Math.Max(MinWidth, maxWidth);
                m_Visibility.SetShown(m_Trend.Entity, false);
                size = form ? PresentPlates(view, shown, clock) : PresentCard(shown, clock);
            }
            var barRect = m_Bar.GetComponent<UIRectTransformComponent>();
            // A beam starts beyond the window's edge, as if it came out of a wall; the map lies in the corner.
            bool map = KestrelChrome.IsNotebook;
            var corner = new Vector2(map ? 0 : KestrelStyle.Form == KestrelForm.Boards ? -KestrelChrome.Px(20) : HudLayout.Margin, map ? 0 : AuthoredTop);
            if (barRect != null && (Math.Abs(barRect.AnchoredPosition.X - corner.X) > 0.25f || Math.Abs(barRect.AnchoredPosition.Y - corner.Y) > 0.25f))
                barRect.AnchoredPosition = corner;
            if (barRect != null && (Math.Abs(barRect.SizeDelta.X - size.X) > 0.5f || Math.Abs(barRect.SizeDelta.Y - size.Y) > 0.5f))
                barRect.SizeDelta = size;
        }

        internal static string WeatherIcon(WeatherView? weather) => weather?.Kind switch
        {
            WeatherKind.Clear => "clear",
            WeatherKind.Cloudy => "cloudy",
            WeatherKind.Fog => "fog",
            WeatherKind.Rain => "rain",
            WeatherKind.Sleet => "rain",
            WeatherKind.Storm => "storm",
            _ => "snow"
        };

        // One card, left to right.
        private Vector2 PresentCard(HudIndicators shown, bool clock)
        {
            bool date = (shown & HudIndicators.Date) != 0, weather = (shown & HudIndicators.Weather) != 0;
            m_RowHeight = Math.Max(RowHeight, KestrelChrome.RenderedFontSize(KestrelChrome.ValueType) * 2.2f);
            m_Row = 0;
            float right = 0;
            float x = Inset;
            float icon = IconSize * UiText.Growth;
            x = Place(m_ClockIcon, date, x, icon, ref right, icon: true);
            x = Place(m_Date?.Entity, date, x, UiText.Width(m_Date) + 1, ref right, gap: IconGap);
            x = Place(m_Time?.Entity, date && clock, x, UiText.FigureWidth(m_Time) + 1, ref right, gap: 5);
            x = Place(m_WeatherIcon, weather, x, icon, ref right, icon: true, gap: GroupGap);
            x = Place(m_Weather?.Entity, weather, x, UiText.Width(m_Weather) + 1, ref right, gap: IconGap);
            for (int i = 0; i < s_Figures.Length; ++i)
            {
                bool on = (shown & s_Figures[i]) != 0;
                x = Place(m_Captions[i]?.Entity, on, x, UiText.Width(m_Captions[i]) + 1, ref right, gap: GroupGap);
                int captionRow = m_Row;
                float start = x - UiText.Width(m_Captions[i]);
                x = Place(m_Values[i]?.Entity, on, x, UiText.FigureWidth(m_Values[i]) + 1, ref right, gap: CaptionGap);
                if (i == 0)
                {
                    // The value's row; today's result too, unless it had to start the next one.
                    int fundsRow = m_Row;
                    float funds = Math.Max(Inset, captionRow == m_Row ? start : x - UiText.FigureWidth(m_Values[i])), fundsEnd = x;
                    x = Place(m_Trend?.Entity, on && m_ShowsTrend, x, UiText.FigureWidth(m_Trend) + 1, ref right, gap: 6);
                    FundsPosition = new Vector2(funds, fundsRow * m_RowHeight);
                    FundsSize = on ? new Vector2((m_Row == fundsRow ? x : fundsEnd) - funds, m_RowHeight) : Vector2.Zero;
                }
                if (s_Figures[i] != HudIndicators.Rating || !on)
                    continue;
                // Around the caption and its value, or the value alone when it wrapped to the next row.
                if (captionRow != m_Row)
                    start = Inset;
                RatingPosition = new Vector2(start - 4, m_Row * m_RowHeight + 5);
                RatingSize = new Vector2(x - start + 8, m_RowHeight - 10);
            }
            return new Vector2(Math.Max(MinWidth, right + Inset + 4), (m_Row + 1) * m_RowHeight);
        }

        // Each readout on its own plate, in rows. The clock hangs over the first plate's left end.
        private Vector2 PresentPlates(IResortStateView view, HudIndicators shown, bool clock)
        {
            // On a beam (Timber & Brass) everything stands a margin inside it, and a figure's window holds
            // the number alone, under its caption.
            // On the map (Map & Notebook) they are slips of paper with the map's margin around them.
            bool beam = KestrelStyle.Form == KestrelForm.Boards, map = KestrelChrome.IsNotebook;
            float edge = beam ? KestrelChrome.Px(40) : map ? KestrelChrome.Px(12) : 0, tail = beam ? KestrelChrome.Px(34) : map ? KestrelChrome.Px(26) : 0;
            float dial = KestrelChrome.Px(88) * (beam ? HudLayout.Instrument(0.28f) : 1);
            bool gauge = beam && (shown & HudIndicators.Weather) != 0 && view.Weather.HasValue;
            ShowGauge(gauge);
            m_MaxWidth -= edge + tail;
            float gap = KestrelChrome.Px(beam ? 20 : 10), padX = KestrelChrome.Px(beam ? 9 : 20), padY = KestrelChrome.Px(beam ? 4 : 9);
            bool date = (shown & HudIndicators.Date) != 0, weather = (shown & HudIndicators.Weather) != 0;
            float x = 0, y = 0, row = 0, right = 0, face = 0;
            foreach (Entity part in new[] { m_Hours, m_Minutes, m_Hub })
                m_Visibility.SetShown(part, date && clock && !map);
            m_Visibility.SetShown(m_Face, date && clock);
            for (int i = 0; i < ClockTicks; ++i)
                m_Visibility.SetShown(m_Ticks[i], date && clock && (!map || i < 2));
            m_Visibility.SetShown(m_Year?.Entity, map && date && clock);
            m_Visibility.SetShown(m_ClockIcon, false);
            m_Visibility.SetShown(m_Date?.Entity, date);
            m_Visibility.SetShown(m_Time?.Entity, date && clock);
            m_Visibility.SetShown(m_WeatherIcon, weather && !gauge);
            m_Visibility.SetShown(m_Weather?.Entity, weather);
            m_Visibility.SetShown(m_Plates[0], map ? weather : date || weather);
            if (map && (date || weather))
            {
                right = x = PlaceStamp(date, weather, clock, ref row);
            }
            else if (date || weather)
            {
                face = date && clock ? dial : 0;
                float plateX = face > 0 ? face - KestrelChrome.Px(34) : 0;
                float left = face > 0 ? face + KestrelChrome.Px(14) : plateX + padX;
                float when = date ? Math.Max(UiText.Width(m_Date), clock ? UiText.FigureWidth(m_Time) : 0) : 0;
                float timeHeight = date && clock ? UiText.Line(m_Time) : 0, dateHeight = date ? UiText.Line(m_Date) : 0;
                float icon = !weather ? 0 : gauge ? dial : KestrelChrome.Px(26) * UiText.Growth;
                float weatherX = left + when + (date && weather ? KestrelChrome.Px(24) : 0) + icon + (weather ? KestrelChrome.Px(11) : 0);
                float weatherRoom = Math.Max(KestrelChrome.Px(120) * UiText.Growth, m_MaxWidth - weatherX - padX);
                Vector2 forecast = weather ? UiText.Measure(m_Weather, weatherRoom) : Vector2.Zero;
                if (m_Weather != null)
                    m_Weather.WordWrap = true;
                float inner = Math.Max(timeHeight + dateHeight, Math.Max(forecast.Y, icon));
                float height = inner + 2 * padY + KestrelChrome.Px(3);
                row = Math.Max(height, beam ? face * 0.8f : face); // on a beam the dials stand out of it
                float top = (row - height) * 0.5f, middle = row * 0.5f;
                float width = (weather ? weatherX + forecast.X + 1 : left + when) + padX - plateX;
                m_Visibility.Place(m_Plates[0], new Vector2(plateX, top), new Vector2(width, height));
                m_Visibility.Place(m_Time?.Entity, new Vector2(left, middle - (timeHeight + dateHeight) * 0.5f), new Vector2(when, timeHeight));
                m_Visibility.Place(m_Date?.Entity, new Vector2(left, middle - (timeHeight + dateHeight) * 0.5f + timeHeight), new Vector2(when, dateHeight));
                m_Visibility.Place(m_WeatherIcon, new Vector2(weatherX - icon - KestrelChrome.Px(11), middle - icon * 0.5f), new Vector2(icon, icon));
                m_Visibility.Place(m_Weather?.Entity, new Vector2(weatherX, middle - forecast.Y * 0.5f), new Vector2(forecast.X + 1, forecast.Y));
                x = right = plateX + width;
                if (face > 0)
                    PlaceClock(view, face, middle);
                if (gauge)
                    PlaceGauge(view.Weather.Value.TemperatureC, weatherX - icon - KestrelChrome.Px(11), middle, dial);
            }

            float firstRow = row;
            for (int i = 0; i < s_Figures.Length; ++i)
            {
                bool on = (shown & s_Figures[i]) != 0;
                bool stars = on && i == 2 && view.Rating.HasValue;
                Entity plate = m_Plates[i + 1];
                m_Visibility.SetShown(plate, on);
                m_Visibility.SetShown(m_Captions[i]?.Entity, on);
                m_Visibility.SetShown(m_Values[i]?.Entity, on);
                if (i == 2)
                    m_Visibility.SetShown(m_Stars, stars);
                if (!on)
                    continue;
                // A value that is not known is said in small type, like a caption.
                bool known = i == 0 ? view.Money.HasValue : i == 1 ? view.Guests.HasValue : view.Rating.HasValue;
                if (m_Values[i] != null)
                    m_Values[i].FontSize = known && !stars ? KestrelChrome.BodyType * 1.45f : KestrelChrome.SmallType;
                float caption = UiText.Line(m_Captions[i]), value = UiText.Line(m_Values[i]);
                float captionWidth = UiText.Width(m_Captions[i]), valueWidth = UiText.FigureWidth(m_Values[i]);
                float star = stars ? KestrelChrome.Px(20) * UiText.Growth : 0;
                // Behind the funds, on their line; on a beam past the counter's window.
                float trend = i == 0 && m_ShowsTrend ? UiText.FigureWidth(m_Trend) : 0, trendGap = trend > 0 ? KestrelChrome.Px(9) + (beam ? padX : 0) : 0;
                // The rating stands beside its caption, over the stars.
                float inner = stars ? Math.Max(captionWidth + KestrelChrome.Px(6) + valueWidth, 5 * star + KestrelChrome.Px(8)) : Math.Max(captionWidth, valueWidth + trendGap + trend);
                float width = beam ? inner + 2 * padX : Math.Max(KestrelChrome.Px(104), inner + 2 * padX);
                float height = caption + (stars ? star + KestrelChrome.Px(5) : value) + 2 * padY;
                float from = right > 0 ? x + gap : 0;
                if (from > 0 && from + width > m_MaxWidth)
                {
                    y += row + gap;
                    row = firstRow = 0;
                    from = 0;
                }
                row = Math.Max(row, height);
                float top = y + (firstRow > 0 ? (firstRow - height) * 0.5f : 0);
                if (beam)
                    m_Visibility.Place(plate, new Vector2(from, top + padY + caption), new Vector2(valueWidth + 2 * padX, stars ? 0.1f : value));
                else
                    m_Visibility.Place(plate, new Vector2(from, top), new Vector2(width, height));
                m_Visibility.SetShown(plate, on && !(beam && (stars || !known)));
                if (i == 2)
                {
                    RatingPosition = new Vector2(from, top);
                    RatingSize = new Vector2(width, height);
                }
                if (i == 0)
                {
                    FundsPosition = new Vector2(from, top);
                    FundsSize = new Vector2(width, height);
                    if (trend > 0)
                    {
                        // Its feet on the line of the larger figure's.
                        float line = UiText.Line(m_Trend);
                        m_Visibility.Place(m_Trend.Entity, new Vector2(from + padX + valueWidth + trendGap, top + padY + caption + (value - line) * 0.72f), new Vector2(trend, line));
                    }
                }
                m_Visibility.Place(m_Captions[i]?.Entity, new Vector2(from + padX, top + padY), new Vector2(captionWidth, caption));
                if (stars)
                {
                    m_Visibility.Place(m_Values[i]?.Entity, new Vector2(from + padX + captionWidth + KestrelChrome.Px(6), top + padY), new Vector2(valueWidth, caption));
                    m_Visibility.Place(m_Stars, new Vector2(from + padX, top + padY + caption + KestrelChrome.Px(3)), new Vector2(5 * star + KestrelChrome.Px(8), star));
                    var bar = m_Stars?.GetComponent<UIProgressBarComponent>();
                    if (bar != null)
                        bar.Value = Math.Max(0, Math.Min(1, view.Rating.Value / 5));
                }
                else
                {
                    m_Visibility.Place(m_Values[i]?.Entity, new Vector2(from + padX, top + padY + caption), new Vector2(valueWidth, value));
                }
                x = from + width;
                right = Math.Max(right, x);
            }
            if (!beam && !map)
                return new Vector2(right, y + row);
            float above = map ? KestrelChrome.Px(9) : KestrelChrome.Px(4);
            RatingPosition = new Vector2(RatingPosition.X + edge, RatingPosition.Y + above); // it moves in with the readouts
            FundsPosition = new Vector2(FundsPosition.X + edge, FundsPosition.Y + above);
            Vector2 size = MoveIn(edge, right + tail, y + row, above, map ? KestrelChrome.Px(20) : KestrelChrome.Px(4));
            if (map)
            {
                // Black and white along the lower edge, a mark every 60 mockup pixels.
                float thick = KestrelChrome.Px(7), length = size.X - KestrelChrome.Px(14);
                m_Visibility.Place(m_Scale, new Vector2(0, size.Y - thick - KestrelChrome.Px(4)), new Vector2(length, thick));
                m_Visibility.Place(m_ScaleMarks, new Vector2(0, size.Y - thick - KestrelChrome.Px(4) + KestrelChrome.Px(1.3f)), new Vector2(length, thick - KestrelChrome.Px(2.6f)));
                var marks = m_ScaleMarks?.GetComponent<UIProgressBarComponent>();
                if (marks != null)
                {
                    marks.Segments = Math.Max(1, (int)Math.Round(length / KestrelChrome.Px(60)));
                    marks.SegmentGap = KestrelChrome.Px(30);
                }
            }
            return size;
        }

        // The stamp with the date and time, and the weather's slip beside it. Returns their right edge.
        private float PlaceStamp(bool date, bool weather, bool clock, ref float row)
        {
            float side = 0, x = 0, gap = KestrelChrome.Px(10);
            float day = date ? UiText.Width(m_Date) : 0, dayLine = date ? UiText.Line(m_Date) : 0;
            float hour = date && clock ? UiText.FigureWidth(m_Time) : 0, half = date && clock ? UiText.Line(m_Time) * 0.5f : 0;
            if (date && clock)
            {
                // Round, so the day above the time has less width than the time: it sets the size.
                float corner = (float)Math.Sqrt((half + dayLine) * (half + dayLine) + day * day * 0.25f);
                side = 2 * Math.Max(KestrelChrome.Px(49), Math.Max(corner, hour * 0.5f) + KestrelChrome.Px(7));
            }
            float room = Math.Max(KestrelChrome.Px(120) * UiText.Growth, m_MaxWidth - side - gap - KestrelChrome.Px(70) * UiText.Growth);
            Vector2 forecast = weather ? UiText.Measure(m_Weather, room) : Vector2.Zero;
            if (m_Weather != null)
                m_Weather.WordWrap = true;
            float icon = weather ? KestrelChrome.Px(30) * UiText.Growth : 0, padX = KestrelChrome.Px(13), padY = KestrelChrome.Px(6);
            float slip = weather ? Math.Max(forecast.Y, icon) + 2 * padY : 0;
            row = Math.Max(side, Math.Max(slip, dayLine));
            float middle = row * 0.5f;
            if (date && clock)
            {
                m_Visibility.Place(m_Face, new Vector2(0, middle - side * 0.5f), new Vector2(side, side));
                var stamp = m_Face?.GetComponent<UIPanelComponent>();
                if (stamp != null)
                    stamp.LineInset = KestrelChrome.Px(5);
                m_Visibility.Place(m_Time?.Entity, new Vector2(0, middle - half), new Vector2(side, 2 * half));
                m_Visibility.Place(m_Date?.Entity, new Vector2(0, middle - half - dayLine), new Vector2(side, dayLine));
                m_Visibility.Place(m_Year?.Entity, new Vector2(0, middle + half), new Vector2(side, dayLine));
                float reach = (float)Math.Sqrt(Math.Max(0, side * side * 0.25f - half * half)) - KestrelChrome.Px(9);
                for (int i = 0; i < 2; ++i)
                {
                    float at = middle + (i == 0 ? -half : half);
                    KestrelChrome.PlaceStroke(m_Visibility, m_Ticks[i], side * 0.5f - reach, at, side * 0.5f + reach, at, KestrelChrome.Px(1.4f));
                }
                x = side + gap;
            }
            else if (date)
            {
                m_Visibility.Place(m_Date?.Entity, new Vector2(0, middle - dayLine * 0.5f), new Vector2(day, dayLine));
                x = day + gap;
            }
            if (!weather)
                return Math.Max(0, x - gap);
            float width = padX + icon + KestrelChrome.Px(10) + forecast.X + 1 + padX;
            m_Visibility.Place(m_Plates[0], new Vector2(x, middle - slip * 0.5f), new Vector2(width, slip));
            m_Visibility.Place(m_WeatherIcon, new Vector2(x + padX, middle - icon * 0.5f), new Vector2(icon, icon));
            m_Visibility.Place(m_Weather?.Entity, new Vector2(x + padX + icon + KestrelChrome.Px(10), middle - forecast.Y * 0.5f), new Vector2(forecast.X + 1, forecast.Y));
            return x + width;
        }

        // Moves everything on the beam or the map in from its edges and returns its size.
        private Vector2 MoveIn(float edge, float right, float bottom, float above, float below)
        {
            var parts = new List<Entity> { m_Face, m_Hours, m_Minutes, m_Hub, m_WeatherIcon, m_Date?.Entity, m_Time?.Entity, m_Weather?.Entity, m_Stars, m_Gauge, m_GaugeHand, m_GaugeHub, m_Year?.Entity };
            parts.AddRange(m_GaugeTicks);
            foreach (var text in m_GaugeLabels)
                parts.Add(text?.Entity);
            parts.AddRange(m_Ticks);
            parts.AddRange(m_Plates);
            foreach (var text in m_Captions)
                parts.Add(text?.Entity);
            foreach (var text in m_Values)
                parts.Add(text?.Entity);
            parts.Add(m_Trend?.Entity);
            foreach (Entity part in parts)
            {
                // What is hidden was not placed this time, so moving it would add up.
                if (m_Visibility.IsShown(part))
                    m_Visibility.Nudge(part, edge, above);
            }
            var beam = m_Bar?.GetComponent<UIPanelComponent>();
            if (beam != null && KestrelStyle.Form == KestrelForm.Boards)
                beam.OutlineSize = Math.Min(KestrelChrome.Px(26), (bottom + above + below) * 0.35f);
            return new Vector2(right + edge, bottom + above + below);
        }

        private void PlaceGauge(float degrees, float left, float middle, float size)
        {
            float radius = size * 0.5f;
            m_Visibility.Place(m_Gauge, new Vector2(left, middle - radius), new Vector2(size, size));
            m_Visibility.Place(m_GaugeHand, new Vector2(left, middle - radius), new Vector2(size, size));
            float hub = size * 0.1f;
            m_Visibility.Place(m_GaugeHub, new Vector2(left + radius - hub * 0.5f, middle - hub * 0.5f), new Vector2(hub, hub));
            var hand = m_GaugeHand?.GetComponent<UIPanelComponent>();
            if (hand != null)
                hand.OutlineAngles = new Vector2(Math.Max(-20, Math.Min(20, degrees)) * 6.5f, 0.18f);
            for (int i = 0; i < GaugeTicks; ++i)
            {
                double angle = (i - 2) * 65 * Math.PI / 180;
                float dx = (float)Math.Sin(angle), dy = -(float)Math.Cos(angle), outer = radius * 0.52f, inner = radius * (i % 2 == 0 ? 0.40f : 0.45f);
                KestrelChrome.PlaceStroke(m_Visibility, m_GaugeTicks[i], left + radius + dx * outer, middle + dy * outer, left + radius + dx * inner, middle + dy * inner, KestrelChrome.Px(1.4f));
            }
            for (int i = 0; i < GaugeLabels; ++i)
            {
                double angle = (i - 1) * 130 * Math.PI / 180;
                float x = left + radius + (float)Math.Sin(angle) * radius * 0.68f, y = middle - (float)Math.Cos(angle) * radius * 0.68f;
                float width = size * 0.36f, height = size * 0.22f;
                // The figures grow with the dial they are printed on; the weather's words say the value.
                if (m_GaugeLabels[i] != null)
                    m_GaugeLabels[i].FontSize = size * 0.155f * KestrelChrome.CssToEngineType / UiText.Growth;
                m_Visibility.Place(m_GaugeLabels[i]?.Entity, new Vector2(x - width * 0.5f, y - height * 0.5f), new Vector2(width, height));
            }
        }

        private void PlaceClock(IResortStateView view, float face, float middle)
        {
            foreach (Entity part in new[] { m_Face, m_Hours, m_Minutes })
                m_Visibility.Place(part, new Vector2(0, middle - face * 0.5f), new Vector2(face, face));
            float hub = KestrelChrome.Px(9);
            m_Visibility.Place(m_Hub, new Vector2((face - hub) * 0.5f, middle - hub * 0.5f), new Vector2(hub, hub));
            for (int i = 0; i < ClockTicks; ++i)
            {
                // From the rim inwards, thicker at the quarters. A stroke runs through its rect's
                // diagonal, so a negative size turns it.
                double angle = i * Math.PI / 6;
                float dx = (float)Math.Sin(angle), dy = -(float)Math.Cos(angle);
                float thick = KestrelChrome.Px(i % 3 == 0 ? 3.6f : 2.2f), outer = face * 0.5f - KestrelChrome.Px(9), inner = outer - KestrelChrome.Px(i % 3 == 0 ? 9 : 6);
                float x0 = face * 0.5f + dx * outer, y0 = middle + dy * outer, x1 = face * 0.5f + dx * inner, y1 = middle + dy * inner;
                KestrelChrome.PlaceStroke(m_Visibility, m_Ticks[i], x0, y0, x1, y1, thick);
            }
            int minute = view.Date.MinuteOfDay;
            if (minute == m_ShownMinute)
                return;
            m_ShownMinute = minute;
            Turn(m_Hours, minute / 720.0f * 360, 0.2f);
            Turn(m_Minutes, minute % 60 * 6, 0.2f);
        }

        private static void Turn(Entity hand, float degrees, float tail)
        {
            var panel = hand?.GetComponent<UIPanelComponent>();
            if (panel != null)
                panel.OutlineAngles = new Vector2(degrees % 360, tail);
        }

        // Whether there is a result, and whether it has room.
        private bool m_HasTrend, m_ShowsTrend;

        // Green or red, and always with its sign.
        private void PresentTrend(BusinessDay? today, bool shown)
        {
            m_HasTrend = shown && today.HasValue && m_Trend != null;
            m_Visibility.SetShown(m_Trend?.Entity, m_HasTrend);
            if (!m_HasTrend)
                return;
            string words = FinanceText.Trend(today.Value);
            SetText(m_Trend, words);
            // On a beam it stands on the wood beside the counter's window.
            Vector4 plate = !KestrelChrome.HasForm ? KestrelStyle.Surface
                          : KestrelStyle.Form == KestrelForm.Boards ? KestrelChrome.Paint(UiPart.Beam, UiPaint.Title).Fill : KestrelChrome.Paint(UiPart.Figure, UiPaint.Plain).Fill;
            m_Trend.Color = words[0] == '-' ? KestrelChrome.InkOver(KestrelStyle.StateClosedText, plate)
                          : words[0] == '+' ? KestrelChrome.InkOver(KestrelStyle.StateOpenText, plate) : KestrelChrome.InkOver(KestrelStyle.TextMuted, plate);
        }

        /// <summary>Whether the pointer is on the funds.</summary>
        public bool IsOverFunds(Vector2 cursor, Vector2 viewport)
        {
            var rect = m_Bar?.GetComponent<UIRectTransformComponent>();
            if (rect == null || !m_HasTrend || viewport.X <= 0 || viewport.Y <= 0)
                return false;
            float scale = CanvasRect.Scale(viewport, KestrelStyle.CanvasSize), x = cursor.X / scale - rect.AnchoredPosition.X - FundsPosition.X, y = cursor.Y / scale - rect.AnchoredPosition.Y - FundsPosition.Y;
            return x >= 0 && y >= 0 && x < FundsSize.X && y < FundsSize.Y;
        }

        /// <summary>Where the funds stand, in the bar's own units.</summary>
        public Vector2 FundsPosition { get; private set; }
        public Vector2 FundsSize { get; private set; }

        /// <summary>Where the rating stands, in the bar's own units, for the button around it (#1860).</summary>
        public Vector2 RatingPosition { get; private set; }
        public Vector2 RatingSize { get; private set; }

        /// <summary>The readouts' right edge in canvas units, so what stands beside them follows.</summary>
        public float Right
        {
            get
            {
                var rect = m_Bar?.GetComponent<UIRectTransformComponent>();
                return rect == null ? 0 : rect.AnchoredPosition.X + rect.SizeDelta.X;
            }
        }

        /// <summary>Their lower edge: the left column starts below it.</summary>
        public float Bottom
        {
            get
            {
                var rect = m_Bar?.GetComponent<UIRectTransformComponent>();
                return rect == null ? 0 : rect.AnchoredPosition.Y + rect.SizeDelta.Y;
            }
        }

        // Left to right; a readout that would pass the width starts the next row.
        private float Place(Entity entity, bool shown, float x, float width, ref float right, bool icon = false, float gap = 0)
        {
            if (entity == null)
                return x;
            m_Visibility.SetShown(entity, shown);
            if (!shown)
                return x;
            x += x > Inset ? gap : 0;
            // One label wider than a row (a long forecast at a large text scale) is clamped to it and
            // wraps inside: the bar never passes the width it was given.
            float most = m_MaxWidth - Inset;
            float height = m_RowHeight;
            var text = entity.GetComponent<UITextComponent>();
            bool wraps = text != null && width > most;
            if (text != null && text.WordWrap != wraps)
                text.WordWrap = wraps;
            width = Math.Min(width, most);
            if (x > Inset && x + width > m_MaxWidth)
            {
                ++m_Row;
                x = Inset;
            }
            float top = m_Row * m_RowHeight;
            if (wraps)
            {
                height = Math.Max(m_RowHeight, UiText.Measure(text, width).Y);
                m_Row += (int)Math.Ceiling(height / m_RowHeight) - 1;
                height = (float)Math.Ceiling(height / m_RowHeight) * m_RowHeight;
            }
            float size = icon ? width : height;
            m_Visibility.Place(entity, new Vector2(x, icon ? top + (m_RowHeight - size) * 0.5f : top), new Vector2(width, size));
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
