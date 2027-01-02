using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What on the left edge is chosen now, and what else moves its layout.</summary>
    internal readonly struct RailState : IEquatable<RailState>
    {
        public readonly bool Build, Finance, Research, Resort, Problems;
        public readonly MapOverlay Map;
        public readonly int ProblemCount;
        /// <summary>The worst problem of the list: its colour is the sign's.</summary>
        public readonly ProblemLevel Worst;
        public readonly float Growth;
        public readonly int Style, Layout;

        public RailState(bool build, bool finance, bool research, bool resort, bool problems, MapOverlay map, int problemCount, ProblemLevel worst)
        {
            Build = build;
            Finance = finance;
            Research = research;
            Resort = resort;
            Problems = problems;
            Map = map;
            ProblemCount = problemCount;
            Worst = worst;
            Growth = UiText.Growth;
            Style = KestrelStyle.Version;
            Layout = HudLayout.Revision;
        }

        public bool Equals(RailState other) =>
            Build == other.Build && Finance == other.Finance && Research == other.Research && Resort == other.Resort && Problems == other.Problems &&
            Map == other.Map && ProblemCount == other.ProblemCount && Worst == other.Worst && Math.Abs(Growth - other.Growth) < 0.001f && Style == other.Style && Layout == other.Layout;
    }

    // The tools and maps on the left edge, Finance, Research and Resort, and the problems sign
    // (#2095, #2097). The buttons and their clicks belong to the panels they open; this puts them
    // in place for the active form and text size. In Glacier Instrument the tools and maps are two
    // small cards and the three panel buttons follow the top bar. In Enamel signs every one is an
    // arm on a signpost, the chosen one longer and marked like a waymarked path, and the problems
    // sign stands under the speeds. In Timber & Brass they are brass knobs on one board, which bulges
    // beside each, and a lamp counts the problems. In Map & Notebook they are cloth index tabs in the
    // window's edge, the chosen one in paper, and the count is ringed on a slip. What does not fit the edge starts another column.
    internal sealed class HudRail
    {
        private sealed class Item
        {
            public Entity Holder; // the card its button is a child of, or null on the canvas
            public Entity Button;
            public Entity Icon;
            public Entity Knob; // the disc its icon stands on, on a board
            public Entity Bulge; // the board's edge beside it
            public UITextComponent Label;
            public string IconName;
            public bool IsMap;
        }

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Pole, m_PoleLight, m_Dock, m_Maps, m_DockTitle, m_MapsTitle;
        private readonly Entity[] m_Marks = new Entity[4];
        private readonly List<Item> m_Items = new List<Item>();
        private readonly Entity m_Problems, m_ProblemsBadge, m_ProblemsIcon;
        private readonly UITextComponent m_ProblemsLabel, m_ProblemsCount;
        private RailState m_Laid;
        private bool m_IsLaid;
        private Vector4 m_Edges;
        private float m_SignTop;

        public HudRail(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Pole = find("Rail Pole");
            m_PoleLight = find("Rail Pole Light");
            for (int i = 0; i < m_Marks.Length; ++i)
                m_Marks[i] = find($"Rail Mark {i}");
            m_Dock = find("Build Dock");
            m_Maps = find("Map Tools");
            m_DockTitle = find("Build Dock Title");
            m_MapsTitle = find("Map Tools Title");
            void Add(string name, string icon, Entity holder, bool map)
            {
                m_Items.Add(new Item
                {
                    Holder = holder,
                    Button = find(name),
                    Icon = find(name + " Icon"),
                    Knob = find(name + " Knob"),
                    Bulge = find($"Rail Bulge {m_Items.Count}"),
                    Label = find(name + " Label")?.GetComponent<UITextComponent>(),
                    IconName = icon,
                    IsMap = map
                });
            }
            Add("Dock Build", "building", m_Dock, false);
            Add("Finance Button", "funds", null, false);
            Add("Research Button", "research", null, false);
            Add("Resort Button", "resort", null, false);
            foreach (var (map, _, _) in s_Maps)
                Add("Dock " + map, map.ToLowerInvariant(), m_Maps, true);
            m_Problems = find("Problems Button");
            m_ProblemsBadge = find("Problems Badge");
            m_ProblemsIcon = find("Problems Button Icon");
            m_ProblemsLabel = find("Problems Button Label")?.GetComponent<UITextComponent>();
            m_ProblemsCount = find("Problems Count")?.GetComponent<UITextComponent>();
        }

        // The maps in the scene's order: the widget, the name, and the shorter one for large text.
        private static readonly (string Widget, string Name, string Short)[] s_Maps =
        {
            ("Slope", "Steepness", "Steepness"), ("Runs", "Pistes", "Pistes"), ("Depth", "Snow depth", "Depth"), ("Quality", "Snow quality", "Quality"), ("Guests", "Guests", "Guests")
        };

        // Above this text size the full names would take the messages and the panels their room.
        private const float MostGrowthForNames = 1.3f;

        private void NameMaps()
        {
            int map = 0;
            foreach (Item item in m_Items)
            {
                if (!item.IsMap)
                    continue;
                var (_, name, brief) = s_Maps[map++];
                string words = UiText.Growth > MostGrowthForNames ? brief : name;
                if (item.Label != null && item.Label.Text != words)
                    item.Label.Text = words;
            }
        }

        /// <summary>Lays the edge out when something it depends on changed. <paramref name="barRight"/> and
        /// <paramref name="barBottom"/> end the readouts, <paramref name="speedLeft"/> and
        /// <paramref name="speedBottom"/> bound the speeds, and <paramref name="signTop"/> is where the
        /// problems sign can stand under them, all in canvas units.</summary>
        public void Update(RailState state, float barRight, float barBottom, float speedLeft, float speedBottom, float signTop)
        {
            var edges = new Vector4(barRight, barBottom, speedLeft, speedBottom);
            bool moved = Math.Abs(edges.X - m_Edges.X) > 0.25f || Math.Abs(edges.Y - m_Edges.Y) > 0.25f ||
                         Math.Abs(edges.Z - m_Edges.Z) > 0.25f || Math.Abs(edges.W - m_Edges.W) > 0.25f ||
                         Math.Abs(signTop - m_SignTop) > 0.25f;
            if (m_IsLaid && !moved && state.Equals(m_Laid))
                return;
            NameMaps();
            m_Edges = edges;
            m_SignTop = signTop;
            bool form = KestrelChrome.HasForm, board = KestrelStyle.Form == KestrelForm.Boards;
            foreach (Item item in m_Items)
            {
                m_Visibility.SetShown(item.Knob, board);
                m_Visibility.SetShown(item.Bulge, board);
            }
            m_Visibility.SetShown(m_DockTitle, !form);
            m_Visibility.SetShown(m_MapsTitle, !form);
            m_Visibility.SetShown(m_Pole, form && !KestrelChrome.IsNotebook);
            m_Visibility.SetShown(m_PoleLight, form && !board && !KestrelChrome.IsNotebook);
            foreach (Entity mark in m_Marks)
                m_Visibility.SetShown(mark, false);
            if (m_ProblemsCount != null)
                m_ProblemsCount.Text = state.ProblemCount.ToString();
            if (board)
                LayBoard(state, barBottom, speedBottom, signTop);
            else if (form)
                LaySigns(state, barBottom, signTop);
            else
                LayCards(state, barRight, barBottom, speedLeft, speedBottom);
            // Laying out can move the shared edges, which is part of the state.
            m_Laid = new RailState(state.Build, state.Finance, state.Research, state.Resort, state.Problems, state.Map, state.ProblemCount, state.Worst);
            m_IsLaid = true;
        }

        private static bool IsOn(RailState state, Item item) => item.IconName switch
        {
            "building" => state.Build,
            "funds" => state.Finance,
            "research" => state.Research,
            "resort" => state.Resort,
            "slope" => state.Map == MapOverlay.Slope,
            "runs" => state.Map == MapOverlay.RunDifficulty,
            "depth" => state.Map == MapOverlay.SnowDepth,
            "quality" => state.Map == MapOverlay.SnowQuality,
            _ => state.Map == MapOverlay.Guests
        };

        // ---- Glacier Instrument: two cards of icons over their names ------------------

        private void LayCards(RailState state, float barRight, float barBottom, float speedLeft, float speedBottom)
        {
            float g = UiText.Growth;
            foreach (Item item in m_Items)
                StyleCard(item, IsOn(state, item));
            // Finance, Research and Resort follow the readouts while there is room before the speeds,
            // else they stand in a row of their own below.
            float x = barRight + KestrelStyle.PanelGap, y = 9, below = barBottom, height = 31;
            var beside = m_Items.FindAll(item => item.Holder == null);
            float total = 0;
            foreach (Item item in beside)
            {
                height = Math.Max(height, UiText.Line(item.Label) + 8);
                total += PanelButtonWidth(item) + KestrelStyle.TileGap;
            }
            if (x + total > speedLeft)
            {
                x = HudLayout.Margin;
                // Below the speeds as well where the row reaches under them.
                y = (x + total > speedLeft ? Math.Max(barBottom, speedBottom) : barBottom) + KestrelStyle.TileGap;
                below = y + height;
            }
            foreach (Item item in beside)
            {
                float width = PanelButtonWidth(item);
                m_Visibility.SetShown(item.Icon, false);
                m_Visibility.Place(item.Button, new Vector2(x, y), new Vector2(width, height));
                m_Visibility.Place(item.Label?.Entity, Vector2.Zero, new Vector2(width, height));
                Align(item.Label, 4);
                x += width + KestrelStyle.TileGap;
            }

            float top = Math.Max(HudLayout.AuthoredTop, below + 12);
            float icon = 14 * g, column = 56;
            foreach (Item item in m_Items)
                if (item.Holder != null)
                    column = Math.Max(column, UiText.Width(item.Label) + 16);
            column = Math.Max(column, UiText.Width(m_ProblemsLabel) + 16);
            float bottom = HudLayout.StripTop - KestrelStyle.PanelGap;
            float left = HudLayout.Margin, at = top;
            at = LayCard(state, m_Dock, m_DockTitle, false, left, at, column, icon, 44, 7) + KestrelStyle.PanelGap;
            float maps = CardHeight(true, icon, 38, 5);
            if (at + maps > bottom && at > top)
            {
                left += column + KestrelStyle.TileGap;
                at = top;
            }
            at = LayCard(state, m_Maps, m_MapsTitle, true, left, at, column, icon, 38, 5) + KestrelStyle.PanelGap;
            float card = 6 + icon + UiText.Line(m_ProblemsLabel, 14) + 8;
            if (at + card > bottom)
            {
                left += column + KestrelStyle.TileGap;
                at = top;
            }
            // Problems, a card like the others: the icon, the word, and how many in a badge.
            FloatingButton(m_Problems?.GetComponent<UIButtonComponent>(), m_ProblemsLabel, state.Problems);
            if (m_ProblemsLabel != null)
                m_ProblemsLabel.FontSize = KestrelChrome.SmallType;
            KestrelChrome.Icon(m_ProblemsIcon?.GetComponent<UIImageComponent>(), "problems", state.Problems ? KestrelStyle.ActiveText : KestrelStyle.TextMuted);
            m_Visibility.SetShown(m_ProblemsIcon, true);
            m_Visibility.Place(m_Problems, new Vector2(left, at), new Vector2(column, card));
            m_Visibility.Place(m_ProblemsIcon, new Vector2(column * 0.5f - icon, 6), new Vector2(icon, icon));
            m_Visibility.Place(m_ProblemsLabel?.Entity, new Vector2(0, 6 + icon), new Vector2(column, UiText.Line(m_ProblemsLabel, 14)));
            Align(m_ProblemsLabel, 4);
            BadgeTone tone = ProblemList.ToneOf(state.Worst);
            KestrelChrome.Pill(m_ProblemsBadge?.GetComponent<UIPanelComponent>(), KestrelStyle.Tone(tone), Vector4.Zero);
            KestrelChrome.Strong(m_ProblemsCount);
            if (m_ProblemsCount != null)
            {
                m_ProblemsCount.FontSize = KestrelChrome.MicroType;
                m_ProblemsCount.Color = KestrelStyle.ToneGlyph(tone);
            }
            float badge = Math.Max(12 * g, UiText.Width(m_ProblemsCount) + 5);
            m_Visibility.Place(m_ProblemsBadge, new Vector2(left + column * 0.5f + 3, at + 6), new Vector2(badge, 12 * g));
            m_Visibility.Place(m_ProblemsCount?.Entity, Vector2.Zero, new Vector2(badge, 12 * g));
            HudLayout.Set(leftTop: top, rightTop: Math.Max(HudLayout.AuthoredTop, speedBottom + 11), railRight: left + column);
            HudLayout.ToolsRight = HudLayout.RailRight;
        }

        // A tool or map is an icon over its name, filled and outlined in the accent while it is on; a
        // panel's button is a small floating card like the bar beside it.
        private static void StyleCard(Item item, bool on)
        {
            var button = item.Button?.GetComponent<UIButtonComponent>();
            if (item.Holder == null)
            {
                FloatingButton(button, item.Label, on);
                return;
            }
            KestrelChrome.Card(item.Holder.GetComponent<UIPanelComponent>());
            KestrelChrome.Quiet(button, item.Label, on);
            if (item.Label != null)
            {
                item.Label.FontSize = KestrelChrome.SmallType;
                if (!on)
                    item.Label.Color = KestrelStyle.TextMuted;
            }
            KestrelChrome.Icon(item.Icon?.GetComponent<UIImageComponent>(), item.IconName, on ? KestrelStyle.ActiveText : KestrelStyle.TextMuted);
        }

        private static void FloatingButton(UIButtonComponent button, UITextComponent label, bool on)
        {
            KestrelChrome.Toggle(button, label, on);
            if (button != null)
            {
                if (!on)
                    button.NormalColor = KestrelStyle.Surface;
                button.CornerRadii = KestrelChrome.Corners(KestrelChrome.PanelRadius);
                button.ShadowBlur = KestrelChrome.Px(18);
                button.ShadowOffset = new Vector2(0, KestrelChrome.Px(6));
                button.ShadowColor = KestrelChrome.ShadowColor;
            }
            if (label != null)
                label.FontSize = KestrelChrome.BodyType;
        }

        private static float PanelButtonWidth(Item item) =>
            Math.Max(item.IconName == "resort" ? 62 : item.IconName == "funds" ? 66 : 70, UiText.Width(item.Label) + 20);

        private float ButtonHeight(Item item, float icon, float authored) => authored + (icon - 14) + (UiText.Line(item.Label, 14) - 14);

        private float CardHeight(bool maps, float icon, float authored, float iconTop)
        {
            float height = Math.Max(16, UiText.Line((maps ? m_MapsTitle : m_DockTitle)?.GetComponent<UITextComponent>()) + 6) + (maps ? 2 : 0);
            foreach (Item item in m_Items)
                if (item.Holder != null && item.IsMap == maps)
                    height += ButtonHeight(item, icon, authored) + (maps ? 3 : 0);
            return height + 4;
        }

        private float LayCard(RailState state, Entity card, Entity title, bool maps, float x, float y, float width, float icon, float authored, float iconTop)
        {
            var caps = title?.GetComponent<UITextComponent>();
            float line = UiText.Line(caps, 10);
            m_Visibility.Place(title, new Vector2(0, 4), new Vector2(width, line));
            float at = Math.Max(16, line + 6) + (maps ? 2 : 0);
            foreach (Item item in m_Items)
            {
                if (item.Holder == null || item.IsMap != maps)
                    continue;
                float height = ButtonHeight(item, icon, authored);
                m_Visibility.SetShown(item.Icon, true);
                m_Visibility.Place(item.Button, new Vector2(4, at), new Vector2(width - 8, height));
                m_Visibility.Place(item.Icon, new Vector2((width - 8 - icon) * 0.5f, iconTop), new Vector2(icon, icon));
                m_Visibility.Place(item.Label?.Entity, new Vector2(0, iconTop + icon + 2), new Vector2(width - 8, UiText.Line(item.Label, 14)));
                Align(item.Label, 4);
                at += height + (maps ? 3 : 0);
            }
            m_Visibility.Place(card, new Vector2(x, y), new Vector2(width, at + 4));
            return y + at + 4;
        }

        // ---- Enamel signs: arms on a post ---------------------------------------------

        private void LaySigns(RailState state, float barBottom, float signTop)
        {
            float g = UiText.Growth;
            KestrelChrome.Clear(m_Dock?.GetComponent<UIPanelComponent>());
            KestrelChrome.Clear(m_Maps?.GetComponent<UIPanelComponent>());
            float top = Math.Max(HudLayout.AuthoredTop, barBottom + KestrelChrome.Px(24));
            float bottom = HudLayout.StripTop - KestrelChrome.Px(24);
            float icon = KestrelChrome.Px(26) * g, height = 0, label = 0;
            foreach (Item item in m_Items)
            {
                KestrelChrome.Part(item.Button?.GetComponent<UIButtonComponent>(), item.Label, UiPart.Arm, IsOn(state, item), item.IsMap ? UiPaint.Map : UiPaint.Plain);
                if (item.Label != null)
                    item.Label.FontSize = KestrelChrome.BodyType;
                height = Math.Max(height, Math.Max(icon + KestrelChrome.Px(11), UiText.Line(item.Label) + KestrelChrome.Px(10)));
                label = Math.Max(label, UiText.Width(item.Label));
            }
            bool tabs = KestrelChrome.IsNotebook;
            float tip = tabs ? KestrelChrome.Px(20) : Math.Min(height * 0.42f, KestrelChrome.Px(34));
            float textX = KestrelChrome.Px(12) + icon + KestrelChrome.Px(9);
            float width = Math.Max(KestrelChrome.Px(140), textX + label + KestrelChrome.Px(12) + tip);
            // An index tab stays in the window's edge: the chosen one is longer and its words move out with it.
            float shift = tabs ? 0 : KestrelChrome.Px(12), longer = KestrelChrome.Px(16), step = height + KestrelChrome.Px(tabs ? 4 : 7);
            float left = tabs ? 0 : HudLayout.Margin, x = left, y = top, foot = top;
            bool lastMap = false;
            float mapsLeft = float.MaxValue, mapsTop = float.MaxValue, mapsRight = 0, mapsBottom = 0;
            var places = new List<(Item Item, float X, float Y, float W)>();
            foreach (Item item in m_Items)
            {
                if (item.IsMap && !lastMap && y > top)
                    y += KestrelChrome.Px(9);
                lastMap = item.IsMap;
                if (y + height > bottom)
                {
                    x += width + shift + longer + KestrelChrome.Px(8);
                    y = top;
                }
                bool on = IsOn(state, item);
                places.Add((item, x + (on ? shift : 0), y, width + (on ? longer : 0)));
                if (x <= left)
                    foot = y + height;
                if (item.IsMap)
                {
                    mapsLeft = Math.Min(mapsLeft, x);
                    mapsTop = Math.Min(mapsTop, y);
                    mapsRight = Math.Max(mapsRight, x + width + shift + longer);
                    mapsBottom = Math.Max(mapsBottom, y + height);
                }
                y += step;
            }
            m_Visibility.Place(m_Maps, new Vector2(mapsLeft, mapsTop), new Vector2(mapsRight - mapsLeft, mapsBottom - mapsTop));
            foreach (var place in places)
            {
                Item item = place.Item;
                var holder = Vector2.Zero;
                if (item.IsMap)
                {
                    holder = new Vector2(mapsLeft, mapsTop);
                }
                else if (item.Holder != null)
                {
                    holder = new Vector2(place.X, place.Y);
                    m_Visibility.Place(item.Holder, holder, new Vector2(place.W, height));
                }
                m_Visibility.SetShown(item.Icon, true);
                m_Visibility.Place(item.Button, new Vector2(place.X - holder.X, place.Y - holder.Y), new Vector2(place.W, height));
                KestrelChrome.FitOutline(item.Button?.GetComponent<UIButtonComponent>(), UiPart.Arm, height);
                bool on = IsOn(state, item);
                KestrelChrome.Icon(item.Icon?.GetComponent<UIImageComponent>(), item.IconName, KestrelChrome.Paint(UiPart.Arm, on ? UiPaint.Main : item.IsMap ? UiPaint.Map : UiPaint.Plain).Ink);
                float moved = tabs && on ? KestrelChrome.Px(12) : 0;
                m_Visibility.Place(item.Icon, new Vector2(moved + KestrelChrome.Px(12), (height - icon) * 0.5f), new Vector2(icon, icon));
                m_Visibility.Place(item.Label?.Entity, new Vector2(moved + textX, 0), new Vector2(label + 2, height));
                Align(item.Label, 3);
                if (on && !tabs)
                    Mark(item.IsMap ? 2 : 0, place.X, place.Y, place.W, height);
            }
            if (!tabs)
                Pole(left + KestrelChrome.Px(17), top - KestrelChrome.Px(20), foot + KestrelChrome.Px(28));
            // At the largest text the tools take several columns: a panel then covers the last, but stays on the screen.
            float toolsRight = x + width + shift + longer + KestrelChrome.Px(8), railRight = Math.Min(toolsRight, 0.4f * HudLayout.Canvas.X);
            HudLayout.ToolsRight = toolsRight;
            if (tabs)
            {
                LaySlip(state, signTop, top, railRight);
                return;
            }

            // The problems sign under the speeds: how many on a triangle, the word on its plate.
            KestrelChrome.Part(m_Problems?.GetComponent<UIButtonComponent>(), m_ProblemsLabel, UiPart.Figure, state.Problems);
            if (m_ProblemsLabel != null)
                m_ProblemsLabel.FontSize = KestrelChrome.BodyType;
            m_Visibility.SetShown(m_ProblemsIcon, false);
            PartPaint calm = KestrelChrome.Paint(UiPart.Alarm, UiPaint.Plain);
            KestrelChrome.Dress(m_ProblemsBadge?.GetComponent<UIPanelComponent>(), UiPart.Alarm,
                                state.Worst >= ProblemLevel.Warning ? new PartPaint(calm.Fill, calm.Hover, calm.Pressed, KestrelStyle.Tone(ProblemList.ToneOf(state.Worst)), Vector4.Zero, calm.Ink) : calm);
            KestrelChrome.Strong(m_ProblemsCount);
            Align(m_ProblemsCount, 7);
            float triangle = KestrelChrome.Px(50) * g, triangleWidth = triangle * 1.12f;
            float word = UiText.Width(m_ProblemsLabel), plate = Math.Max(UiText.Line(m_ProblemsLabel) + KestrelChrome.Px(14), KestrelChrome.Px(36));
            float signWidth = KestrelChrome.Px(24) + word + KestrelChrome.Px(16);
            float right = HudLayout.Canvas.X - HudLayout.Margin;
            m_Visibility.Place(m_Problems, new Vector2(right - signWidth, signTop + (triangle - plate) * 0.5f), new Vector2(signWidth, plate));
            m_Visibility.Place(m_ProblemsLabel?.Entity, new Vector2(KestrelChrome.Px(24), 0), new Vector2(word, plate));
            Align(m_ProblemsLabel, 3);
            m_Visibility.Place(m_ProblemsBadge, new Vector2(right - signWidth - triangleWidth + KestrelChrome.Px(14), signTop), new Vector2(triangleWidth, triangle));
            m_Visibility.Place(m_ProblemsCount?.Entity, Vector2.Zero, new Vector2(triangleWidth, triangle * 0.93f));
            HudLayout.Set(leftTop: top, rightTop: signTop + triangle + KestrelChrome.Px(18), railRight: railRight);
        }

        // The problems on a slip of paper: how many, ringed in pencil in the worst one's colour, and the word.
        private void LaySlip(RailState state, float signTop, float top, float railRight)
        {
            KestrelChrome.Part(m_Problems?.GetComponent<UIButtonComponent>(), m_ProblemsLabel, UiPart.Figure, false);
            var slip = m_Problems?.GetComponent<UIButtonComponent>();
            if (slip != null && state.Problems)
            {
                slip.BorderColor = KestrelStyle.StateClosed;
                slip.BorderWidth = KestrelChrome.Px(2.4f);
            }
            if (m_ProblemsLabel != null)
                m_ProblemsLabel.FontSize = KestrelChrome.BodyType;
            m_Visibility.SetShown(m_ProblemsIcon, false);
            UiPaint pencil = ProblemList.PaintOf(state.Worst);
            PartPaint ring = KestrelChrome.Paint(UiPart.Alarm, pencil);
            KestrelChrome.Dress(m_ProblemsBadge?.GetComponent<UIPanelComponent>(), UiPart.Alarm, ring);
            KestrelChrome.Strong(m_ProblemsCount);
            if (m_ProblemsCount != null)
            {
                m_ProblemsCount.SetFont(KestrelStyle.DisplayFont);
                m_ProblemsCount.FontSize = KestrelChrome.BodyType * 1.3f;
                m_ProblemsCount.Color = ring.Ink;
            }
            Align(m_ProblemsCount, 4);
            Align(m_ProblemsLabel, 3);
            float round = Math.Max(UiText.Width(m_ProblemsCount), UiText.Line(m_ProblemsCount)) + KestrelChrome.Px(6), word = UiText.Width(m_ProblemsLabel);
            float height = round + KestrelChrome.Px(8), pad = KestrelChrome.Px(10), width = pad + round + KestrelChrome.Px(6) + word + KestrelChrome.Px(14);
            float left = HudLayout.Canvas.X - HudLayout.Margin - width;
            m_Visibility.Place(m_Problems, new Vector2(left, signTop), new Vector2(width, height));
            m_Visibility.Place(m_ProblemsLabel?.Entity, new Vector2(pad + round + KestrelChrome.Px(6), 0), new Vector2(word, height));
            m_Visibility.Place(m_ProblemsBadge, new Vector2(left + pad, signTop + (height - round) * 0.5f), new Vector2(round, round));
            m_Visibility.Place(m_ProblemsCount?.Entity, Vector2.Zero, new Vector2(round, round));
            HudLayout.Set(leftTop: top, rightTop: signTop + height + KestrelChrome.Px(22), railRight: railRight);
        }

        // ---- Timber & Brass: knobs on a board -----------------------------------------

        // Instruments grow by this share of what the words grow by.
        private const float KnobGrowth = 0.5f;

        /// <summary>The room the problems sign needs at the right edge beside the speeds, or 0 where it
        /// stands under them.</summary>
        public float SignWidth
        {
            get
            {
                if (KestrelStyle.Form != KestrelForm.Boards || m_ProblemsLabel == null)
                    return 0;
                m_ProblemsLabel.SetFont(KestrelStyle.NumericFont);
                m_ProblemsLabel.FontSize = KestrelChrome.BodyType;
                return UiText.Width(m_ProblemsLabel) + KestrelChrome.Px(36 + 10) + KestrelChrome.Px(48) * HudLayout.Instrument(KnobGrowth);
            }
        }

        private void LayBoard(RailState state, float barBottom, float speedBottom, float signTop)
        {
            KestrelChrome.Clear(m_Dock?.GetComponent<UIPanelComponent>());
            KestrelChrome.Clear(m_Maps?.GetComponent<UIPanelComponent>());
            float top = Math.Max(HudLayout.AuthoredTop, barBottom + KestrelChrome.Px(26));
            float bottom = HudLayout.StripTop - KestrelChrome.Px(24), first = top + KestrelChrome.Px(9);
            float knob = KestrelChrome.Px(40) * HudLayout.Instrument(KnobGrowth), height = knob + KestrelChrome.Px(9), label = 0;
            foreach (Item item in m_Items)
            {
                bool on = IsOn(state, item);
                KestrelChrome.Part(item.Button?.GetComponent<UIButtonComponent>(), item.Label, UiPart.Arm, on);
                if (item.Label != null)
                    item.Label.FontSize = KestrelChrome.BodyType;
                KestrelChrome.Dress(item.Knob?.GetComponent<UIPanelComponent>(), UiPart.Disc, on ? UiPaint.Main : UiPaint.Plain);
                KestrelChrome.Icon(item.Icon?.GetComponent<UIImageComponent>(), item.IconName, KestrelChrome.Paint(UiPart.Disc, on ? UiPaint.Main : UiPaint.Plain).Ink);
                height = Math.Max(height, UiText.Line(item.Label) + KestrelChrome.Px(4));
                label = Math.Max(label, UiText.Width(item.Label));
            }
            float pad = KestrelChrome.Px(4), textX = pad + knob + KestrelChrome.Px(12), width = textX + label + KestrelChrome.Px(10);
            float left = KestrelChrome.Px(10), x = left, y = first, foot = first;
            bool lastMap = false;
            var places = new List<(Item Item, float X, float Y)>();
            foreach (Item item in m_Items)
            {
                if (item.IsMap && !lastMap && y > first)
                    y += KestrelChrome.Px(15);
                lastMap = item.IsMap;
                if (y + height > bottom && y > first)
                {
                    x += width + KestrelChrome.Px(8);
                    y = first;
                }
                places.Add((item, x, y));
                foot = Math.Max(foot, y + height);
                y += height;
            }
            float right = x + width, bulge = KestrelChrome.Px(24), icon = knob * 0.62f;
            // The cards the buttons are children of cover the whole board here.
            var board = new Vector2(-KestrelChrome.Px(24), top);
            var size = new Vector2(right - board.X, foot + KestrelChrome.Px(9) - top);
            KestrelChrome.Dress(m_Pole?.GetComponent<UIPanelComponent>(), UiPart.Rail, UiPaint.Plain);
            m_Visibility.Place(m_Pole, board, size);
            m_Visibility.Place(m_Dock, board, size);
            m_Visibility.Place(m_Maps, board, size);
            foreach (var place in places)
            {
                Item item = place.Item;
                Vector2 holder = item.Holder != null ? board : Vector2.Zero;
                m_Visibility.SetShown(item.Icon, true);
                m_Visibility.Place(item.Button, new Vector2(place.X - holder.X, place.Y - holder.Y), new Vector2(width, height));
                m_Visibility.Place(item.Knob, new Vector2(pad, (height - knob) * 0.5f), new Vector2(knob, knob));
                m_Visibility.Place(item.Icon, new Vector2(pad + (knob - icon) * 0.5f, (height - icon) * 0.5f), new Vector2(icon, icon));
                m_Visibility.Place(item.Label?.Entity, new Vector2(textX, 0), new Vector2(label + 2, height));
                Align(item.Label, 3);
                // The bulge is a piece of the same board that sticks out from behind it. Where two columns
                // stand on the board, the first one's stay hidden behind it.
                var edge = item.Bulge?.GetComponent<UIPanelComponent>();
                KestrelChrome.Dress(edge, UiPart.Rail, UiPaint.Plain);
                float tall = height - KestrelChrome.Px(4), round = tall * 0.46f;
                if (edge != null)
                    edge.CornerRadii = new Vector4(0, round, round, 0);
                m_Visibility.Place(item.Bulge, new Vector2(right - tall + (place.X < x ? -bulge : 0), place.Y + KestrelChrome.Px(2)), new Vector2(tall + bulge, tall));
            }

            // Problems: the word on a wooden plate, how many on a lamp in the worst one's colour, both beside the speeds.
            float lamp = KestrelChrome.Px(48) * HudLayout.Instrument(KnobGrowth), edgeRight = HudLayout.Canvas.X - HudLayout.Margin;
            KestrelChrome.Part(m_Problems?.GetComponent<UIButtonComponent>(), m_ProblemsLabel, UiPart.Button, state.Problems);
            if (m_ProblemsLabel != null)
                m_ProblemsLabel.FontSize = KestrelChrome.BodyType;
            m_Visibility.SetShown(m_ProblemsIcon, false);
            UiPaint light = ProblemList.PaintOf(state.Worst);
            KestrelChrome.Dress(m_ProblemsBadge?.GetComponent<UIPanelComponent>(), UiPart.Alarm, light);
            KestrelChrome.Strong(m_ProblemsCount);
            if (m_ProblemsCount != null)
            {
                m_ProblemsCount.FontSize = KestrelChrome.BodyType;
                m_ProblemsCount.Color = KestrelChrome.Paint(UiPart.Alarm, light).Ink;
            }
            Align(m_ProblemsCount, 4);
            Align(m_ProblemsLabel, 4);
            lamp = Math.Max(lamp, Math.Max(UiText.Width(m_ProblemsCount), UiText.Line(m_ProblemsCount)) + KestrelChrome.Px(8));
            float word = UiText.Width(m_ProblemsLabel) + KestrelChrome.Px(36), plate = UiText.Line(m_ProblemsLabel) + KestrelChrome.Px(14);
            float row = Math.Max(lamp, plate);
            m_Visibility.Place(m_ProblemsBadge, new Vector2(edgeRight - lamp, signTop + (row - lamp) * 0.5f), new Vector2(lamp, lamp));
            m_Visibility.Place(m_ProblemsCount?.Entity, Vector2.Zero, new Vector2(lamp, lamp));
            m_Visibility.Place(m_Problems, new Vector2(edgeRight - lamp - KestrelChrome.Px(10) - word, signTop + (row - plate) * 0.5f), new Vector2(word, plate));
            m_Visibility.Place(m_ProblemsLabel?.Entity, Vector2.Zero, new Vector2(word, plate));
            HudLayout.Set(leftTop: top, rightTop: Math.Max(signTop + row, speedBottom) + KestrelChrome.Px(18), railRight: right + bulge + KestrelChrome.Px(12));
            HudLayout.ToolsRight = HudLayout.RailRight;
        }

        // The red and white mark of a waymarked path: two longer arms behind the chosen one.
        private void Mark(int first, float x, float y, float width, float height)
        {
            for (int i = 0; i < 2; ++i)
            {
                Entity mark = m_Marks[first + i];
                var panel = mark?.GetComponent<UIPanelComponent>();
                if (panel == null)
                    continue;
                Vector4 color = i == 0 ? KestrelStyle.StateClosed : KestrelStyle.TextOnState;
                KestrelChrome.Dress(panel, UiPart.Arm, new PartPaint(color, color, color, i == 0 ? KestrelStyle.StateClosedBorder : color, Vector4.Zero, color));
                KestrelChrome.FitOutline(panel, UiPart.Arm, height);
                m_Visibility.SetShown(mark, true);
                m_Visibility.Place(mark, new Vector2(x, y), new Vector2(width + KestrelChrome.Px(i == 0 ? 18 : 9), height));
            }
        }

        private void Pole(float x, float top, float bottom)
        {
            foreach (var (pole, color, from, width) in new[] { (m_Pole, new Vector4(0.33f, 0.37f, 0.41f, 1), 0f, 13f), (m_PoleLight, new Vector4(0.80f, 0.84f, 0.87f, 1), 3f, 4f) })
            {
                var panel = pole?.GetComponent<UIPanelComponent>();
                if (panel == null)
                    continue;
                KestrelChrome.Clear(panel);
                panel.BackgroundColor = color;
                panel.CornerRadii = KestrelChrome.Corners(KestrelChrome.Px(width * 0.45f));
                if (from <= 0)
                {
                    panel.ShadowColor = new Vector4(0, 0, 0, 0.33f);
                    panel.ShadowOffset = new Vector2(KestrelChrome.Px(2), KestrelChrome.Px(4));
                    panel.ShadowBlur = KestrelChrome.Px(7);
                }
                m_Visibility.Place(pole, new Vector2(x + KestrelChrome.Px(from), top), new Vector2(KestrelChrome.Px(width), bottom - top));
            }
        }

        private static void Align(UITextComponent text, int alignment)
        {
            if (text == null)
                return;
            if (text.Alignment != alignment)
                text.Alignment = alignment;
            if (text.WordWrap)
                text.WordWrap = false;
        }
    }
}
