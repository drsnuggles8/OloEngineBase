using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>Text at the size the player sees it (#2097): every HUD layout measures its labels here
    /// and gives them the room they take, instead of assuming a character width.</summary>
    internal static class UiText
    {
        /// <summary>How much larger than authored the player's text is drawn: 1 at 100 % and below, up to
        /// 3. Icons, buttons and panel widths grow with it. The player's minimum font size can draw the
        /// words larger still; what is measured (Measure, Width, Line) follows them all the way.</summary>
        public static float Growth
        {
            get
            {
                float authored = KestrelChrome.BodyType;
                return Math.Max(1, Math.Min(MostGrowth, KestrelChrome.RenderedFontSize(authored) / authored));
            }
        }

        private const float MostGrowth = 3;

        /// <summary>Another number whenever the player's text settings draw any label at another size: the
        /// smallest type tells a minimum size, a large one the scale. HudLayout.Revision moves with it.</summary>
        public static float Drawn => KestrelChrome.RenderedFontSize(KestrelChrome.MicroType) + KestrelChrome.RenderedFontSize(100);

        /// <summary>The canvas units a label takes, wrapped at <paramref name="width"/> (0: one line per
        /// newline). An estimate where the font has no glyph data (a check without the engine's fonts).</summary>
        public static Vector2 Measure(UITextComponent text, float width = 0)
        {
            string value = text?.Text;
            if (string.IsNullOrEmpty(value))
                return Vector2.Zero;
            Vector2 size = text.Measure(width);
            if (size.X > 0 && size.Y > 0)
                return size;
            float type = KestrelChrome.RenderedFontSize(text.FontSize);
            float widest = 0;
            int lines = 0;
            foreach (string line in value.Split('\n'))
            {
                float w = KestrelChrome.EstimateWidth(line, type, text.Kerning) * KestrelChrome.DisplayFaceWidth;
                lines += width > 0 ? Math.Max(1, (int)Math.Ceiling(w / width)) : 1;
                widest = Math.Max(widest, width > 0 ? Math.Min(w, width) : w);
            }
            return new Vector2(widest, lines * type * 1.36f);
        }

        /// <summary>Lets a label wrap at <paramref name="width"/> and returns the height it needs, at
        /// least <paramref name="least"/>.</summary>
        public static float Wrap(UITextComponent text, float width, float least = 0)
        {
            if (text == null)
                return least;
            if (!text.WordWrap)
                text.WordWrap = true;
            return Math.Max(least, Measure(text, width).Y);
        }

        /// <summary>A one-line label's width with a hair's breadth to spare.</summary>
        public static float Width(UITextComponent text) => text == null ? 0 : Measure(text).X + 1;

        /// <summary>The width of a figure that keeps changing, every digit as wide as a 0, so that what is laid
        /// out around it moves with its number of digits and not with each of them.</summary>
        public static float FigureWidth(UITextComponent text)
        {
            float width = Width(text);
            string value = text?.Text;
            if (string.IsNullOrEmpty(value))
                return width;
            char[] digits = value.ToCharArray();
            for (int i = 0; i < digits.Length; ++i)
                if (char.IsDigit(digits[i]))
                    digits[i] = '0';
            text.Text = new string(digits);
            width = Math.Max(width, Width(text));
            text.Text = value;
            return width;
        }

        /// <summary>The height of one line of a label, whatever it says.</summary>
        public static float Line(UITextComponent text, float least = 0) =>
            text == null ? least : Math.Max(least, KestrelChrome.RenderedFontSize(text.FontSize) * 1.36f);
    }

    /// <summary>Where the HUD's fixed parts end, in canvas units, so panels start clear of them at every
    /// text size (#2097). KestrelHud writes it; every panel reads it. Revision moves with any change.</summary>
    internal static class HudLayout
    {
        public const float Margin = 11;
        public const float AuthoredTop = 52;

        public static Vector2 Canvas { get; private set; } = KestrelStyle.CanvasSize;
        /// <summary>The first free line under the readouts on the left.</summary>
        public static float LeftTop { get; private set; } = AuthoredTop;
        /// <summary>The first free line under the speeds, and the problems sign where it stands there.</summary>
        public static float RightTop { get; private set; } = AuthoredTop;
        /// <summary>What the goals' title takes under the speeds, with its gap; 0 without goals. A panel at the
        /// right edge starts below it.</summary>
        public static float GoalsLine { get; private set; }
        /// <summary>Where the goals end, or 0 while they are away.</summary>
        public static float GoalsBottom { get; private set; }
        /// <summary>Where the readouts at the upper edge end.</summary>
        public static float BarRight { get; private set; }
        public static float BarBottom { get; private set; } = AuthoredTop - KestrelStyle.PanelGap;
        /// <summary>Where the tools and maps on the left edge end.</summary>
        public static float RailRight { get; private set; } = 67;
        /// <summary>Where the status feed starts, or the canvas' lower edge.</summary>
        public static float FeedTop { get; private set; } = 720;
        /// <summary>The status feed's left and right edge.</summary>
        public static float FeedLeft { get; private set; } = 1280;
        public static float FeedRight { get; private set; } = 1280;
        /// <summary>The lowest strip on the left: the undo buttons, over the corner the frame rate stands in.
        /// The tools end above it.</summary>
        public static float StripTop { get; private set; } = 677;
        public static float StripRight { get; private set; } = 59;
        /// <summary>What the corner needs under the strip: the box of the app shell's frame-rate display
        /// (FrameRateCounter.h, the same numbers in mockup pixels) with its gap below and above, whether
        /// or not it is on.</summary>
        public static float CornerBand => KestrelChrome.Px(6 + 1.5f * KestrelChrome.RenderedFontSize(13) + 6);
        /// <summary>Where that box ends: 24 characters of a font whose characters are 0.6 of its size wide.</summary>
        public static float CornerRight => KestrelChrome.Px(6 + 24 * 0.6f * KestrelChrome.RenderedFontSize(13));
        /// <summary>Where the strip and a tool's line beside it start, and where they end.</summary>
        public static float ReadoutTop { get; private set; } = 677;
        public static float ReadoutRight { get; private set; } = 59;
        /// <summary>Where the room of a tool's line and the feed ends: at the canvas' margin, or before what
        /// is open at the right edge.</summary>
        public static float FreeRight { get; private set; } = 1280 - Margin;
        /// <summary>The least height the overlay legend can have, 0 while no overlay is on, and its left edge.</summary>
        public static float LegendLeast { get; private set; }
        public static float LegendLeft { get; private set; } = 1280;
        /// <summary>UiText.Drawn as last seen, so that every panel lays out again with the player's text.</summary>
        public static float Text { get; private set; }
        public static int Revision { get; private set; } = 1;

        public static void Set(Vector2? canvas = null, float? leftTop = null, float? rightTop = null, float? railRight = null, float? feedTop = null, float? feedLeft = null,
                               float? feedRight = null, float? readoutTop = null, float? readoutRight = null, float? stripTop = null, float? stripRight = null, float? freeRight = null,
                               float? legendLeast = null, float? legendLeft = null, float? text = null, float? barRight = null, float? barBottom = null,
                               float? goalsLine = null, float? goalsBottom = null)
        {
            Vector2 size = canvas ?? Canvas;
            bool moved = Moves(size.X, Canvas.X) || Moves(size.Y, Canvas.Y) || Moves(leftTop, LeftTop) || Moves(rightTop, RightTop) || Moves(railRight, RailRight) ||
                         Moves(feedTop, FeedTop) || Moves(feedLeft, FeedLeft) || Moves(feedRight, FeedRight) || Moves(readoutTop, ReadoutTop) ||
                         Moves(readoutRight, ReadoutRight) || Moves(stripTop, StripTop) || Moves(stripRight, StripRight) || Moves(freeRight, FreeRight) ||
                         Moves(legendLeast, LegendLeast) || Moves(legendLeft, LegendLeft) || Moves(barRight, BarRight) || Moves(barBottom, BarBottom) || Moves(goalsLine, GoalsLine) || Moves(goalsBottom, GoalsBottom) || (text is float drawn && Math.Abs(drawn - Text) > 0.01f);
            if (!moved)
                return;
            Canvas = size;
            LeftTop = leftTop ?? LeftTop;
            RightTop = rightTop ?? RightTop;
            RailRight = railRight ?? RailRight;
            FeedTop = feedTop ?? FeedTop;
            FeedLeft = feedLeft ?? FeedLeft;
            FeedRight = feedRight ?? FeedRight;
            ReadoutTop = readoutTop ?? ReadoutTop;
            ReadoutRight = readoutRight ?? ReadoutRight;
            StripTop = stripTop ?? StripTop;
            StripRight = stripRight ?? StripRight;
            FreeRight = freeRight ?? FreeRight;
            LegendLeast = legendLeast ?? LegendLeast;
            LegendLeft = legendLeft ?? LegendLeft;
            Text = text ?? Text;
            BarRight = barRight ?? BarRight;
            BarBottom = barBottom ?? BarBottom;
            GoalsLine = goalsLine ?? GoalsLine;
            GoalsBottom = goalsBottom ?? GoalsBottom;
            ++Revision;
        }

        private static bool Moves(float? to, float from) => to is float value && Math.Abs(value - from) > 0.25f;

        /// <summary>Puts the feed at the lower left, beside the tools and over the undo buttons and a tool's
        /// line. Where a panel on the left stands, near the middle of the lower edge instead, right of the
        /// line and of the frame rate's corner. False: there is no room for <paramref name="least"/> units, and the feed waits.</summary>
        public static bool PlaceFeed(float want, float least, bool leftPanel, out float left, out float width, out float bottom)
        {
            const float middleFromRight = 530; // as authored
            left = (leftPanel ? Math.Max(ReadoutRight, CornerRight) : RailRight) + KestrelStyle.PanelGap;
            bottom = leftPanel ? Canvas.Y - Margin : ReadoutTop - KestrelStyle.PanelGap;
            width = Math.Min(want, FreeRight - left);
            if (width < least)
                return false;
            if (leftPanel)
                left = Math.Max(left, Math.Min(Canvas.X - middleFromRight - width * 0.5f, FreeRight - width));
            return true;
        }

        /// <summary>Where a panel at the right edge starts: under the goals' title.</summary>
        public static float TopAtRight(float width) => UnderSpeeds(width) + GoalsLine;

        /// <summary>The first free line at the right edge: under the speeds, and under the readouts for what is
        /// wide enough to reach them.</summary>
        public static float UnderSpeeds(float width) =>
            Canvas.X - Margin - width < BarRight + KestrelStyle.PanelGap ? Math.Max(RightTop, BarBottom + KestrelStyle.PanelGap) : RightTop;

        /// <summary>How tall a panel in the middle can be before it covers a tool's line or the feed.</summary>
        public static float RoomAt(float top, float left, float right)
        {
            float bottom = Canvas.Y - Margin;
            if (left < ReadoutRight)
                bottom = Math.Min(bottom, ReadoutTop - KestrelStyle.PanelGap);
            if (left < FeedRight && right > FeedLeft)
                bottom = Math.Min(bottom, FeedTop - KestrelStyle.PanelGap);
            return bottom - top;
        }

        /// <summary>How tall a panel on the left or in the middle that starts at <paramref name="top"/> can
        /// be before it covers a tool's line or the feed.</summary>
        public static float RoomBelow(float top) => Math.Min(FeedTop, ReadoutTop) - KestrelStyle.PanelGap - top;

        /// <summary>How much larger a round instrument is drawn at the player's text size: a share of what
        /// the words beside it grow by, so that dials and knobs do not crowd them out.</summary>
        public static float Instrument(float share) => 1 + (UiText.Growth - 1) * share;

        /// <summary>A panel's width: the authored one grown with the text, up to a share of the canvas.</summary>
        public static float Grow(float authored, float share)
        {
            float most = Math.Max(authored, Canvas.X * share);
            return Math.Min(authored * UiText.Growth, most);
        }

        /// <summary>The canvas for a window, as UILayoutSystem scales it.</summary>
        public static Vector2 CanvasOf(Vector2 viewport)
        {
            if (viewport.X <= 0 || viewport.Y <= 0)
                return KestrelStyle.CanvasSize;
            float scale = CanvasRect.Scale(viewport, KestrelStyle.CanvasSize);
            return new Vector2(viewport.X / scale, viewport.Y / scale);
        }
    }

    /// <summary>A panel that grows with its content, then scrolls its middle (#2097): the head with the
    /// title and the foot with the buttons stay in view. The scene names its parts after the panel:
    /// "&lt;panel&gt; Plate" and "&lt;panel&gt; Badge" (the title plate of a theme with a form),
    /// "&lt;panel&gt; Body" (the scroll view the middle's widgets are children of), "&lt;panel&gt; Fade"
    /// and "&lt;panel&gt; More" ("More below").</summary>
    internal sealed class PanelFrame
    {
        private readonly WidgetVisibility m_Visibility;
        private readonly string m_Name;
        private readonly UIRectTransformComponent m_Rect;
        private readonly Entity m_Body, m_Plate, m_Badge, m_Fade, m_More;
        // The gable of a form with a roof: two beams and the snow on them.
        private readonly Entity[] m_Roof = new Entity[4];
        private readonly UIImageComponent m_BadgeIcon;
        private readonly UITextComponent m_MoreLabel;
        private readonly UIScrollViewComponent m_Scroll;
        private readonly ButtonClick m_MoreClick;
        private float m_ContentHeight, m_ViewHeight;
        private UiPart m_Title;
        private bool m_MoreShown;

        public Entity Panel { get; }
        public float Width { get; private set; }
        public float Height { get; private set; }
        /// <summary>Whether the middle holds more than it shows.</summary>
        public bool Scrolls => m_Scroll != null && m_ContentHeight > m_ViewHeight + 0.5f;

        public PanelFrame(Func<string, Entity> find, WidgetVisibility visibility, string name)
        {
            m_Visibility = visibility;
            m_Name = name;
            Panel = find(name);
            m_Rect = Panel?.GetComponent<UIRectTransformComponent>();
            m_Plate = find(name + " Plate");
            m_Badge = find(name + " Badge");
            m_BadgeIcon = find(name + " Badge Icon")?.GetComponent<UIImageComponent>();
            m_Body = find(name + " Body");
            m_Scroll = m_Body?.GetComponent<UIScrollViewComponent>();
            for (int i = 0; i < m_Roof.Length; ++i)
                m_Roof[i] = find($"{name} Roof {i}");
            m_Fade = find(name + " Fade");
            m_More = find(name + " More");
            m_MoreLabel = find(name + " More Label")?.GetComponent<UITextComponent>();
            m_MoreClick = new ButtonClick(m_More);
            if (m_MoreLabel != null)
                m_MoreLabel.Text = "More below";
            m_Visibility.SetShown(m_Fade, false);
            m_Visibility.SetShown(m_More, false);
        }

        /// <summary>Dresses the panel, its title plate and its scroll parts for the active theme.</summary>
        public void ApplyStyle(UiPart title)
        {
            m_Title = title;
            KestrelChrome.Card(Panel?.GetComponent<UIPanelComponent>());
            bool form = KestrelChrome.HasForm;
            m_Visibility.SetShown(m_Plate, form);
            for (int i = 0; i < m_Roof.Length; ++i)
            {
                m_Visibility.SetShown(m_Roof[i], HasRoof || (KestrelChrome.IsNotebook && i < 2));
                if (HasRoof)
                    KestrelChrome.Stroke(m_Roof[i]?.GetComponent<UIPanelComponent>(), i < 2 ? new Vector4(0.29f, 0.19f, 0.10f, 1) : new Vector4(0.93f, 0.96f, 0.99f, 1), i < 2 ? 15 : 9);
            }
            if (KestrelChrome.IsNotebook)
            {
                // A page's gutter: the fold in shade, and the thread along it.
                var fold = m_Roof[0]?.GetComponent<UIPanelComponent>();
                KestrelChrome.Clear(fold);
                if (fold != null)
                    fold.BackgroundColor = new Vector4(0.37f, 0.30f, 0.17f, 0.16f);
                KestrelChrome.Stroke(m_Roof[1]?.GetComponent<UIPanelComponent>(), new Vector4(0.37f, 0.30f, 0.17f, 0.45f), 1.6f);
            }
            if (form)
            {
                KestrelChrome.Dress(m_Plate?.GetComponent<UIPanelComponent>(), title, UiPaint.Title);
                KestrelChrome.Dress(m_Badge?.GetComponent<UIPanelComponent>(), UiPart.Disc, UiPaint.Plain);
            }
            if (m_Scroll != null)
            {
                m_Scroll.ScrollbarTrackColor = Vector4.Zero;
                m_Scroll.ScrollbarColor = form ? KestrelStyle.Border : KestrelStyle.BorderStrong;
                m_Scroll.ScrollSpeed = 28;
            }
            KestrelChrome.Fade(m_Fade?.GetComponent<UIPanelComponent>());
            KestrelChrome.Chip(m_More?.GetComponent<UIButtonComponent>(), m_MoreLabel);
        }

        private static void Rect(Entity entity, float x, float y, float width, float height)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            if (Math.Abs(rect.AnchoredPosition.X - x) > 0.01f || Math.Abs(rect.AnchoredPosition.Y - y) > 0.01f)
                rect.AnchoredPosition = new Vector2(x, y);
            if (Math.Abs(rect.SizeDelta.X - width) > 0.01f || Math.Abs(rect.SizeDelta.Y - height) > 0.01f)
                rect.SizeDelta = new Vector2(width, height);
        }

        /// <summary>The panel's inner margin.</summary>
        public static float Pad => KestrelChrome.HasForm ? KestrelChrome.Px(KestrelStyle.PanelPadding) : 12;

        private static bool HasRoof => KestrelStyle.Form == KestrelForm.Boards;

        /// <summary>How far the title stands above the panel's own edge: a gable's ridge and its snow.</summary>
        private static float Ridge => HasRoof ? KestrelChrome.Px(40) : 0;

        /// <summary>Lays out the title: small caps, the name and a line under it, the close button on the
        /// right. In a theme with a form they stand on the title plate, beside the badge when
        /// <paramref name="icon"/> names one. Returns where the middle starts.</summary>
        public float Head(float width, UITextComponent eyebrow, UITextComponent title, UITextComponent subtitle, Entity close, Vector2 closeSize,
                          string icon = null, float reserve = 0)
        {
            Width = width;
            float g = UiText.Growth;
            float closeWidth = closeSize.X * g, closeHeight = closeSize.Y * g;
            bool form = KestrelChrome.HasForm;
            m_Visibility.SetShown(m_Badge, form && icon != null && !KestrelChrome.IsNotebook);
            m_Visibility.SetShown(eyebrow?.Entity, !form);
            if (!form)
            {
                float inner = width - 2 * Pad, beside = inner - closeWidth - 4 - reserve;
                float y = 9;
                if (eyebrow != null)
                {
                    float caps = UiText.Line(eyebrow, 9);
                    m_Visibility.Place(eyebrow.Entity, new Vector2(Pad, y), new Vector2(beside, caps));
                    y += caps - 1;
                }
                float name = UiText.Wrap(title, beside, 17);
                m_Visibility.Place(title?.Entity, new Vector2(Pad, y), new Vector2(beside, name));
                y += name + 1;
                m_Visibility.Place(close, new Vector2(width - Pad - closeWidth, 12), new Vector2(closeWidth, closeHeight));
                if (subtitle != null)
                {
                    float line = UiText.Wrap(subtitle, y >= 12 + closeHeight ? inner : beside, 12);
                    m_Visibility.Place(subtitle.Entity, new Vector2(Pad, y), new Vector2(y >= 12 + closeHeight ? inner : beside, line));
                    y += line;
                }
                return Math.Max(y, 12 + closeHeight) + 5;
            }

            if (KestrelChrome.IsNotebook)
                return Page(width, title, subtitle, close, closeWidth, closeHeight, reserve);
            if (HasRoof)
                return Gable(width, title, subtitle, close, closeWidth, closeHeight, icon, reserve, g);

            float side = KestrelChrome.Px(14), top = -KestrelChrome.Px(6);
            float left = m_Title == UiPart.Subject ? KestrelChrome.Px(28) : KestrelChrome.Px(20);
            float badge = icon != null ? KestrelChrome.Px(54) * g : 0;
            float textLeft = left + (icon != null ? badge + KestrelChrome.Px(14) : 0);
            float textWidth = width - textLeft - closeWidth - KestrelChrome.Px(28) - reserve;
            float titleHeight = UiText.Wrap(title, textWidth), subtitleHeight = subtitle != null ? UiText.Wrap(subtitle, textWidth) : 0;
            float rise = m_Title == UiPart.Title ? KestrelChrome.Px(12) : 0;
            float text = titleHeight + subtitleHeight, room = Math.Max(text, Math.Max(badge, closeHeight));
            float plate = rise + room + KestrelChrome.Px(24), middle = top + rise + KestrelChrome.Px(11) + room * 0.5f;
            m_Visibility.Place(m_Plate, new Vector2(-side, top), new Vector2(width + 2 * side, plate));
            m_Visibility.Place(m_Badge, new Vector2(left, middle - badge * 0.5f), new Vector2(badge, badge));
            KestrelChrome.Icon(m_BadgeIcon, icon ?? "", form ? KestrelChrome.Paint(UiPart.Disc, UiPaint.Plain).Ink : KestrelStyle.Accent);
            Rect(m_BadgeIcon?.Entity, badge * 0.2f, badge * 0.2f, badge * 0.6f, badge * 0.6f);
            m_Visibility.Place(title?.Entity, new Vector2(textLeft, middle - text * 0.5f), new Vector2(textWidth, titleHeight));
            m_Visibility.Place(subtitle?.Entity, new Vector2(textLeft, middle - text * 0.5f + titleHeight), new Vector2(textWidth, subtitleHeight));
            m_Visibility.Place(close, new Vector2(width - closeWidth - KestrelChrome.Px(14), middle - closeHeight * 0.5f), new Vector2(closeWidth, closeHeight));
            return top + plate + KestrelChrome.Px(12);
        }

        // A page: the title written at its top, and the tape that holds it.
        private float Page(float width, UITextComponent title, UITextComponent subtitle, Entity close, float closeWidth, float closeHeight, float reserve)
        {
            float pad = Pad, top = KestrelChrome.Px(18), textWidth = width - 2 * pad - closeWidth - KestrelChrome.Px(10) - reserve;
            float titleHeight = UiText.Wrap(title, textWidth), subtitleHeight = subtitle != null ? UiText.Wrap(subtitle, textWidth) : 0;
            float text = titleHeight + subtitleHeight, room = Math.Max(text, closeHeight), middle = top + room * 0.5f;
            m_Visibility.Place(m_Plate, new Vector2(width * 0.42f, -KestrelChrome.Px(13)), new Vector2(KestrelChrome.Px(86), KestrelChrome.Px(25)));
            m_Visibility.Place(title?.Entity, new Vector2(pad, middle - text * 0.5f), new Vector2(textWidth, titleHeight));
            m_Visibility.Place(subtitle?.Entity, new Vector2(pad, middle - text * 0.5f + titleHeight), new Vector2(textWidth, subtitleHeight));
            m_Visibility.Place(close, new Vector2(width - pad * 0.7f - closeWidth, middle - closeHeight * 0.5f), new Vector2(closeWidth, closeHeight));
            return top + room + KestrelChrome.Px(9);
        }

        // The title board under its gable: the ridge stands above the panel, the beams run down past its
        // sides, and snow lies on them.
        private float Gable(float width, UITextComponent title, UITextComponent subtitle, Entity close, float closeWidth, float closeHeight, string icon, float reserve, float g)
        {
            float side = KestrelChrome.Px(8), over = KestrelChrome.Px(20), ridge = Ridge, pad = Pad;
            float badge = icon != null ? KestrelChrome.Px(46) * g : 0, textLeft = pad + (icon != null ? badge + KestrelChrome.Px(12) : 0);
            float textWidth = width - textLeft - closeWidth - pad - KestrelChrome.Px(8) - reserve;
            float titleHeight = UiText.Wrap(title, textWidth), subtitleHeight = subtitle != null ? UiText.Wrap(subtitle, textWidth) : 0;
            float text = titleHeight + subtitleHeight, room = Math.Max(text, Math.Max(badge, closeHeight)), plate = room + KestrelChrome.Px(26);
            float middle = KestrelChrome.Px(15) + room * 0.5f;
            m_Visibility.Place(m_Plate, new Vector2(-side, -ridge), new Vector2(width + 2 * side, ridge + plate));
            var gable = m_Plate?.GetComponent<UIPanelComponent>();
            if (gable != null)
                gable.OutlineSize = ridge;
            m_Visibility.Place(m_Badge, new Vector2(pad, middle - badge * 0.5f), new Vector2(badge, badge));
            KestrelChrome.Icon(m_BadgeIcon, icon ?? "", KestrelChrome.Paint(UiPart.Disc, UiPaint.Plain).Ink);
            Rect(m_BadgeIcon?.Entity, badge * 0.2f, badge * 0.2f, badge * 0.6f, badge * 0.6f);
            m_Visibility.Place(title?.Entity, new Vector2(textLeft, middle - text * 0.5f), new Vector2(textWidth, titleHeight));
            m_Visibility.Place(subtitle?.Entity, new Vector2(textLeft, middle - text * 0.5f + titleHeight), new Vector2(textWidth, subtitleHeight));
            m_Visibility.Place(close, new Vector2(width - pad - closeWidth, middle - closeHeight * 0.5f), new Vector2(closeWidth, closeHeight));
            // The beams follow the gable's slope and end beyond the walls; the snow lies on their upper edge.
            float slope = ridge / (width * 0.5f + side), beam = KestrelChrome.Px(15), snow = KestrelChrome.Px(9), half = width * 0.5f;
            for (int i = 0; i < m_Roof.Length; ++i)
            {
                bool right = i % 2 == 1, white = i >= 2;
                float reach = half + (white ? over - KestrelChrome.Px(6) : over), lift = white ? beam * 0.5f + snow * 0.35f : 0;
                KestrelChrome.PlaceStroke(m_Visibility, m_Roof[i], half, -ridge - lift, right ? half + reach : half - reach, -ridge + slope * reach - lift, white ? snow : beam);
            }
            return plate + KestrelChrome.Px(14);
        }

        /// <summary>Sizes the panel: the middle takes <paramref name="content"/> if the panel then ends by
        /// <paramref name="most"/>, else what is left, and scrolls. Returns where the foot starts.</summary>
        public float Fit(float head, float content, float foot, float most, float leastLines = LeastLines)
        {
            most -= Ridge;
            float view = Math.Max(LeastMiddle(content, leastLines), Math.Min(content, most - head - foot));
            if (m_Scroll == null)
                view = content;
            m_ContentHeight = content;
            m_ViewHeight = view;
            Height = head + view + foot;
            if (m_Scroll != null)
            {
                m_Visibility.Place(m_Body, new Vector2(0, head), new Vector2(Width, view));
                m_Scroll.ContentSize = new Vector2(Width, content);
                m_Scroll.ShowVerticalScrollbar = Scrolls;
                float last = Math.Max(0, content - view);
                if (m_Scroll.ScrollPosition.Y > last)
                    m_Scroll.ScrollPosition = new Vector2(0, last);
                float fade = Math.Min(view * 0.5f, 18 * UiText.Growth);
                float chip = UiText.Line(m_MoreLabel) + 4, chipWidth = UiText.Width(m_MoreLabel) + 16;
                m_Visibility.Place(m_Fade, new Vector2(KestrelChrome.Px(6), head + view - fade), new Vector2(Width - KestrelChrome.Px(12) - 8, fade));
                m_Visibility.Place(m_More, new Vector2((Width - chipWidth) * 0.5f, head + view - chip), new Vector2(chipWidth, chip));
                Rect(m_MoreLabel?.Entity, 0, 0, chipWidth, chip);
            }
            if (m_Rect != null && (Math.Abs(m_Rect.SizeDelta.X - Width) > 0.25f || Math.Abs(m_Rect.SizeDelta.Y - Height) > 0.25f))
                m_Rect.SizeDelta = new Vector2(Width, Height);
            if (KestrelChrome.IsNotebook)
            {
                float fold = KestrelChrome.Px(20), thread = KestrelChrome.Px(24);
                m_Visibility.Place(m_Roof[0], new Vector2(KestrelChrome.Px(2), KestrelChrome.Px(6)), new Vector2(fold, Height - KestrelChrome.Px(8)));
                KestrelChrome.PlaceStroke(m_Visibility, m_Roof[1], thread, KestrelChrome.Px(10), thread, Height - KestrelChrome.Px(8), KestrelChrome.Px(1.6f));
            }
            return head + view;
        }

        // Never less than two lines of the middle: below that the panel runs past its limit instead.
        private const float LeastLines = 2.5f;
        private static float LeastMiddle(float content, float lines = LeastLines) => Math.Min(content, lines * KestrelChrome.RenderedFontSize(KestrelChrome.BodyType) * 1.36f);

        /// <summary>The least height a panel with this content can have, a gable included.</summary>
        public static float LeastHeight(float head, float content, float foot) => Ridge + head + LeastMiddle(content) + foot;

        /// <summary>Fit for a panel at the right edge from <paramref name="top"/> down: to the canvas' margin,
        /// or to the overlay legend where the panel can leave it its least height.</summary>
        public float FitAtRight(float head, float content, float foot, float top)
        {
            float most = HudLayout.Canvas.Y - HudLayout.Margin - top;
            if (HudLayout.LegendLeast > 0)
            {
                float above = most - HudLayout.LegendLeast - KestrelStyle.PanelGap;
                if (above >= LeastHeight(head, content, foot))
                    most = above;
            }
            // Under the speeds and the problems sign the room is short at the largest text.
            return Fit(head, content, foot, most, 2.0f);
        }

        /// <summary>Where the panel stands on the canvas: left, top, right and bottom, a gable included. All
        /// zero while it is hidden.</summary>
        public Vector4 Box
        {
            get
            {
                if (m_Rect == null || !m_Visibility.IsShown(Panel))
                    return Vector4.Zero;
                Vector2 at = m_Rect.AnchoredPosition, size = m_Rect.SizeDelta, anchor = m_Rect.AnchorMin, pivot = m_Rect.Pivot;
                float left = anchor.X * HudLayout.Canvas.X + at.X - pivot.X * size.X, top = anchor.Y * HudLayout.Canvas.Y + at.Y - pivot.Y * size.Y;
                return new Vector4(left, top - Ridge, left + size.X, top + size.Y);
            }
        }

        /// <summary>Whether two boxes cover each other by more than a unit; a hidden panel's covers nothing.</summary>
        public static bool Overlap(Vector4 a, Vector4 b) =>
            a.X < b.Z - 1 && b.X < a.Z - 1 && a.Y < b.W - 1 && b.Y < a.W - 1;

        /// <summary>Puts the panel at a canvas position (its anchor and pivot are the scene's).</summary>
        public void MoveTo(float x, float y) => m_Visibility.Place(Panel, new Vector2(x, y + Ridge), m_Rect?.SizeDelta ?? Vector2.Zero);

        /// <summary>Back to the top: what the panel shows is another thing now.</summary>
        public void Rewind()
        {
            if (m_Scroll != null && m_Scroll.ScrollPosition.Y > 0)
                m_Scroll.ScrollPosition = Vector2.Zero;
        }

        /// <summary>Once per frame: "More below" while there is more, and its click, a page down.</summary>
        public void Update()
        {
            bool clicked = m_MoreClick.Poll();
            if (m_Scroll == null)
                return;
            float last = Math.Max(0, m_ContentHeight - m_ViewHeight);
            if (clicked && m_MoreShown)
                m_Scroll.ScrollPosition = new Vector2(0, Math.Min(last, m_Scroll.ScrollPosition.Y + m_ViewHeight * 0.8f));
            bool more = Scrolls && m_Scroll.ScrollPosition.Y < last - 1;
            if (more == m_MoreShown)
                return;
            m_MoreShown = more;
            m_Visibility.SetShown(m_Fade, more);
            m_Visibility.SetShown(m_More, more);
        }

        /// <summary>Whether the wheel turns this panel's middle rather than the camera.</summary>
        public bool TakesWheel(Vector2 cursor, Vector2 viewport) =>
            Scrolls && m_Visibility.IsShown(Panel) && CanvasRect.Contains(Panel, cursor, viewport, KestrelStyle.CanvasSize);

        /// <summary>A panel's measurements in words, for a check: its size and whether it scrolls.</summary>
        public string Describe() => $"{m_Name} {Width:0}x{Height:0}{(Scrolls ? " scrolls" : "")}";
    }
}
