using System;
using System.Collections.Generic;
using OloEngine;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>
    /// The Research page (#1752, #2288): the technologies as a way through the years, a row for each kind, with what
    /// is known, what can be had now and what comes later. Below them the chosen one: what it brings, what it costs
    /// and what is left after that. It submits Kestrel.ResearchTechnology and owns no state the game reads: every
    /// technology comes back from the Kestrel.Research view.
    /// </summary>
    internal sealed class ResearchPanel
    {
        /// <summary>What the scene has widgets for.</summary>
        public const int MostNodes = 24, MostRows = 8;
        private const int MostYears = 20, MostLines = 2 * MostNodes;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly ResearchView m_View = new ResearchView();
        private readonly PanelFrame m_Frame;
        private readonly Entity m_Panel, m_OpenButton, m_Close, m_Go, m_Rule, m_NowLine, m_Now, m_Disc;
        private readonly UIButtonComponent m_GoButton;
        private readonly UIImageComponent m_CloseIcon, m_DiscIcon;
        private readonly UITextComponent m_Title, m_Name, m_Detail, m_GoLabel, m_Left, m_Result, m_Start, m_NowText;
        private readonly Entity[] m_Node = new Entity[MostNodes], m_Line = new Entity[MostLines], m_YearLine = new Entity[MostYears], m_RowLine = new Entity[MostRows];
        private readonly UITextComponent[] m_NodeName = new UITextComponent[MostNodes], m_NodeNote = new UITextComponent[MostNodes], m_Year = new UITextComponent[MostYears], m_RowName = new UITextComponent[MostRows];
        private readonly UIImageComponent[] m_RowIcon = new UIImageComponent[MostRows];
        private readonly ButtonClick m_OpenClick, m_CloseClick, m_GoClick;
        private readonly ButtonClick[] m_NodeClicks = new ButtonClick[MostNodes];
        private readonly Func<int?> m_YearNow;
        private readonly Func<long?> m_Money;

        private readonly List<string> m_Rows = new List<string>();
        private string m_SelectedId;
        private ulong m_Pending;
        private string m_PendingName;
        private string m_ResultText = "";
        // What the page last showed: it is laid out again only when one changed.
        private (long Revision, string Selection, string Result, int? Year, long? Money, ulong Pending, int Layout, float Growth) m_Presented;
        private bool m_Stale = true;

        public bool IsOpen { get; private set; }

        /// <summary>The widgets are found by their scene names (KestrelStart.olo).</summary>
        public ResearchPanel(Func<string, Entity> find, Func<int?> year, Func<long?> money)
        {
            m_YearNow = year ?? throw new ArgumentNullException(nameof(year));
            m_Money = money ?? throw new ArgumentNullException(nameof(money));
            UITextComponent Text(string name) => find("Research " + name)?.GetComponent<UITextComponent>();
            m_OpenButton = find("Research Button");
            m_OpenClick = new ButtonClick(m_OpenButton);
            m_Panel = find("Research Panel");
            m_Frame = new PanelFrame(find, m_Visibility, "Research Panel");
            m_Close = find("Research Close");
            m_CloseIcon = find("Research Close Icon")?.GetComponent<UIImageComponent>();
            m_CloseClick = new ButtonClick(m_Close);
            m_Go = find("Research Go");
            m_GoButton = m_Go?.GetComponent<UIButtonComponent>();
            m_GoClick = new ButtonClick(m_Go);
            m_GoLabel = Text("Go Label");
            m_Rule = find("Research Rule");
            m_NowLine = find("Research Now Line");
            m_Now = find("Research Now");
            m_NowText = Text("Now Text");
            m_Disc = find("Research Pick");
            m_DiscIcon = find("Research Pick Icon")?.GetComponent<UIImageComponent>();
            m_Title = Text("Title");
            m_Name = Text("Pick Name");
            m_Detail = Text("Detail");
            m_Left = Text("Left");
            m_Result = Text("Result");
            m_Start = Text("Start");
            for (int i = 0; i < MostNodes; ++i)
            {
                m_Node[i] = find($"Research Node {i}");
                m_NodeClicks[i] = new ButtonClick(m_Node[i]);
                m_NodeName[i] = Text($"Node Name {i}");
                m_NodeNote[i] = Text($"Node Note {i}");
            }
            for (int i = 0; i < MostLines; ++i)
                m_Line[i] = find($"Research Line {i}");
            for (int i = 0; i < MostYears; ++i)
            {
                m_Year[i] = Text($"Year {i}");
                m_YearLine[i] = find($"Research Year Line {i}");
            }
            for (int i = 0; i < MostRows; ++i)
            {
                m_RowLine[i] = find($"Research Row Line {i}");
                m_RowName[i] = Text($"Row Name {i}");
                m_RowIcon[i] = find($"Research Row Icon {i}")?.GetComponent<UIImageComponent>();
            }
            SetText(Text("Button Label"), "Research");
            SetText(m_Title, "Research");
            SetText(m_Start, "from the start");
            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
        }

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.IconButton(m_Close?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.Title(m_Name);
            KestrelChrome.Body(m_Detail);
            KestrelChrome.Small(m_Left, muted: false);
            KestrelChrome.Body(m_Result);
            KestrelChrome.Rule(m_Rule?.GetComponent<UIPanelComponent>());
            KestrelChrome.Strong(m_Start);
            foreach (UITextComponent year in m_Year)
                KestrelChrome.Strong(year);
            foreach (Entity line in m_YearLine)
                KestrelChrome.Rule(line?.GetComponent<UIPanelComponent>(), subtle: true);
            for (int i = 0; i < MostRows; ++i)
            {
                KestrelChrome.Rule(m_RowLine[i]?.GetComponent<UIPanelComponent>(), subtle: true);
                KestrelChrome.Strong(m_RowName[i]);
                if (m_RowName[i] != null)
                    m_RowName[i].Color = KestrelChrome.AccentInk;
            }
            Vector4 red = KestrelStyle.StateClosed;
            KestrelChrome.Bar(m_NowLine?.GetComponent<UIPanelComponent>(), red, Vector4.Zero);
            KestrelChrome.Bar(m_Now?.GetComponent<UIPanelComponent>(), red, Vector4.Zero);
            KestrelChrome.Strong(m_NowText);
            if (m_NowText != null)
                m_NowText.Color = KestrelStyle.ContrastInkOn(red);
            if (KestrelChrome.HasForm)
                KestrelChrome.Dress(m_Disc?.GetComponent<UIPanelComponent>(), UiPart.Disc, UiPaint.Plain);
            else
                KestrelChrome.Inset(m_Disc?.GetComponent<UIPanelComponent>());
            m_Stale = true;
        }

        public bool IsBound => m_Panel != null && m_OpenClick.IsBound;
        public PanelFrame Frame => m_Frame;

        public void Close()
        {
            IsOpen = false;
            m_Visibility.SetShown(m_Panel, false);
        }

        /// <summary>True when the pointer is over the open panel or the button that opens it.</summary>
        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            CanvasRect.Contains(m_OpenButton, cursor, viewport, s_Reference) ||
            (IsOpen && CanvasRect.Contains(m_Panel, cursor, viewport, s_Reference));

        /// <summary>Opens the panel as its button does (for visual evidence stages).</summary>
        internal void Open()
        {
            if (IsOpen)
                return;
            IsOpen = true;
            // A reopened page starts from the tree, not from last time's outcome.
            if (m_Pending == 0)
                m_ResultText = "";
            m_Stale = true;
            m_Visibility.SetShown(m_Panel, true);
            m_Frame.Rewind();
        }

        /// <summary>Once per frame. True on the frame the panel opened, so the HUD can close
        /// its other contextual panels.</summary>
        public bool Update()
        {
            bool opened = false;
            if (m_OpenClick.Poll())
            {
                if (IsOpen)
                    Close();
                else
                {
                    Open();
                    opened = true;
                }
            }
            if (m_CloseClick.Poll())
                Close();
            PollPending();
            if (IsOpen)
                m_View.Refresh();
            // Every button is polled every frame, open or not (as the HUD's Advance panel does): a click is a press
            // then a release in consecutive polls.
            for (int i = 0; i < MostNodes; ++i)
                if (m_NodeClicks[i].Poll() && IsOpen && i < m_View.Nodes.Count)
                    m_SelectedId = m_View.Nodes[i].Id;
            if (m_GoClick.Poll() && IsOpen)
                Submit();
            m_Frame.Update();
            if (IsOpen)
                Present();
            return opened;
        }

        /// <summary>What the page starts with: something the player can research, else the first technology.</summary>
        internal static ResearchNode FirstChoice(IReadOnlyList<ResearchNode> nodes)
        {
            foreach (ResearchNode node in nodes)
                if (node.Status == ResearchStatus.Available)
                    return node;
            return nodes.Count > 0 ? nodes[0] : null;
        }

        /// <summary>Middles of plates in a row, in order, moved apart where two years stand closer than a plate is wide.</summary>
        internal static float[] Spread(float[] middles, float width, float gap, float right)
        {
            var places = (float[])middles.Clone();
            for (int i = 1; i < places.Length; ++i)
                places[i] = Math.Max(places[i], places[i - 1] + width + gap);
            for (int i = places.Length - 1; i >= 0; --i)
                places[i] = Math.Min(places[i], (i == places.Length - 1 ? right : places[i + 1] - width * 0.5f - gap) - width * 0.5f);
            return places;
        }

        private void Submit()
        {
            ResearchNode node = m_SelectedId != null ? m_View.Find(m_SelectedId) : null;
            if (node == null || node.Status != ResearchStatus.Available || m_Pending != 0)
                return;
            CommandReceipt receipt = ResearchCommands.Submit(node);
            if (!receipt.Accepted)
            {
                m_ResultText = receipt.Reason ?? "The research was refused.";
                return;
            }
            m_Pending = receipt.Id;
            m_PendingName = node.Name;
            m_ResultText = $"Researching {node.Name}...";
        }

        private void PollPending()
        {
            if (m_Pending == 0)
                return;
            CommandStatus status = GameCommands.GetStatus(m_Pending);
            if (status == CommandStatus.Queued)
                return;
            m_ResultText = status == CommandStatus.Applied
                ? $"You know {m_PendingName} now."
                : GameCommands.GetRefusalReason(m_Pending) ?? $"{m_PendingName} was not researched.";
            m_Pending = 0;
        }

        private void Present()
        {
            if (m_SelectedId == null || m_View.Find(m_SelectedId) == null)
                m_SelectedId = FirstChoice(m_View.Nodes)?.Id;
            var now = (m_View.Revision, m_SelectedId, m_ResultText, m_YearNow(), m_Money(), m_Pending, HudLayout.Revision, UiText.Growth);
            if (!m_Stale && now.Equals(m_Presented))
                return;
            m_Presented = now;
            m_Stale = false;
            Layout(m_View.Find(m_SelectedId ?? ""), m_YearNow(), m_Money());
        }

        private void Layout(ResearchNode selected, int? year, long? money)
        {
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, pad = form ? PanelFrame.Pad : 12;
            float left = form ? HudLayout.RailRight + KestrelChrome.Px(24) : HudLayout.RailRight + KestrelStyle.PanelGap, top = form ? HudLayout.LeftTop : Math.Max(48, HudLayout.LeftTop - 4);
            float width = Math.Min(KestrelChrome.Px(1560) * Math.Min(g, 1.3f), HudLayout.Canvas.X - HudLayout.Margin - (form ? KestrelChrome.Px(20) : 0) - left), inner = width - 2 * pad;
            float head = m_Frame.Head(width, null, m_Title, null, m_Close, KestrelChrome.CloseSize);
            KestrelChrome.FitIcon(m_CloseIcon, KestrelChrome.CloseSize, g);

            m_Rows.Clear();
            int count = Math.Min(MostNodes, m_View.Nodes.Count);
            for (int i = 0; i < count; ++i)
                if (!m_Rows.Contains(m_View.Nodes[i].Branch) && m_Rows.Count < MostRows)
                    m_Rows.Add(m_View.Nodes[i].Branch);
            // The rows stand in the order their first technology can be had, lifts before all others.
            m_Rows.Sort((a, b) => Order(a).CompareTo(Order(b)));
            float y = LayTree(count, year, pad, inner, g);

            // The chosen one stays in view under the tree.
            bool available = selected?.Status == ResearchStatus.Available, affordable = available && money >= selected.Cost;
            SetText(m_Name, m_View.Problem != null ? "No research" : selected?.Name ?? "");
            SetText(m_Detail, m_View.Problem != null ? $"There is nothing to show: {m_View.Problem}." : selected != null ? ResearchText.Detail(selected) : "");
            // What the last click did, or else when something new comes.
            string news = m_ResultText.Length > 0 ? m_ResultText : m_View.Problem == null ? ResearchText.Next(m_View.Nodes) ?? "" : "";
            SetText(m_Result, news);
            SetText(m_GoLabel, available ? ResearchText.Action(selected) : "");
            SetText(m_Left, available ? ResearchText.Left(selected, money) : "");
            KestrelChrome.Icon(m_DiscIcon, ResearchText.IconOf(selected?.Branch), form ? KestrelChrome.KnobInk : KestrelChrome.AccentInk);
            m_Visibility.SetShown(m_Go, available);
            m_Visibility.SetShown(m_Left?.Entity, available);
            if (m_GoButton != null)
                m_GoButton.Interactable = affordable && m_Pending == 0;
            KestrelChrome.Part(m_GoButton, m_GoLabel, UiPart.Button, !form, UiPaint.Go);
            if (m_GoLabel != null)
            {
                m_GoLabel.FontSize = KestrelChrome.BodyType;
                if (!form && m_GoButton?.Interactable == false)
                    m_GoLabel.Color = KestrelChrome.InkOver(KestrelStyle.TextDisabled, KestrelStyle.DisabledFill);
            }

            float gap = KestrelChrome.Px(16), disc = KestrelChrome.Px(66) * Math.Min(g, 1.5f), rule = KestrelChrome.RuleHeight + KestrelChrome.Px(11);
            float buy = available ? Math.Max(UiText.Width(m_GoLabel) + KestrelChrome.Px(44), UiText.Width(m_Left)) : 0, go = UiText.Line(m_GoLabel) + KestrelChrome.Px(20), leftLine = UiText.Line(m_Left);
            float textX = pad + disc + gap, room = inner - disc - gap - (available ? buy + gap : 0);
            bool under = available && room < KestrelChrome.Px(260) * Math.Min(g, 1.6f);
            if (under)
                room = inner - disc - gap;
            float name = UiText.Wrap(m_Name, room), detail = UiText.Wrap(m_Detail, room), result = news.Length > 0 ? UiText.Wrap(m_Result, room) : 0;
            float words = name + detail + result, buyTall = available ? go + KestrelChrome.Px(4) + leftLine : 0, tall = under ? Math.Max(disc, words) + gap * 0.5f + buyTall : Math.Max(Math.Max(disc, words), buyTall);
            float foot = KestrelChrome.Px(8) + rule + tall + (form ? KestrelChrome.Px(26) : 10);
            float at = m_Frame.Fit(head, y, foot, HudLayout.RoomBelow(top)) + KestrelChrome.Px(8);
            m_Visibility.Place(m_Rule, new Vector2(pad, at), new Vector2(inner, KestrelChrome.RuleHeight));
            at += rule;
            float block = under ? Math.Max(disc, words) : tall;
            m_Visibility.Place(m_Disc, new Vector2(pad, at + (block - disc) * 0.5f), new Vector2(disc, disc));
            m_Visibility.Place(m_DiscIcon?.Entity, new Vector2(disc * 0.2f, disc * 0.2f), new Vector2(disc * 0.6f, disc * 0.6f));
            float textY = at + (block - words) * 0.5f;
            m_Visibility.Place(m_Name?.Entity, new Vector2(textX, textY), new Vector2(room, name));
            m_Visibility.Place(m_Detail?.Entity, new Vector2(textX, textY + name), new Vector2(room, detail));
            m_Visibility.Place(m_Result?.Entity, new Vector2(textX, textY + name + detail), new Vector2(room, Math.Max(0.1f, result)));
            float buyX = under ? textX : pad + inner - buy, buyY = under ? at + block + gap * 0.5f : at + (tall - buyTall) * 0.5f;
            m_Visibility.Place(m_Go, new Vector2(buyX, buyY), new Vector2(buy, go));
            m_Visibility.Place(m_GoLabel?.Entity, Vector2.Zero, new Vector2(buy, go));
            m_Visibility.Place(m_Left?.Entity, new Vector2(buyX, buyY + go + KestrelChrome.Px(4)), new Vector2(buy, leftLine));
            m_Frame.MoveTo(left, top);
        }

        private int Order(string branch)
        {
            int first = int.MaxValue;
            foreach (ResearchNode node in m_View.Nodes)
                if (node.Branch == branch)
                    first = Math.Min(first, node.From.Year * 2 + (node.IsFree ? 0 : 1));
            return branch == "Lifts" ? 0 : first;
        }

        // The rows over the years. Large text has no room for years side by side: then each row's technologies follow
        // each other under its name, and the line under each says when.
        private float LayTree(int count, int? year, float pad, float inner, float g)
        {
            int first = int.MaxValue, last = int.MinValue;
            float node = KestrelChrome.Px(134) * g, names = 0;
            for (int i = 0; i < count; ++i)
            {
                ResearchNode it = m_View.Nodes[i];
                SetText(m_NodeName[i], it.Name);
                SetText(m_NodeNote[i], ResearchText.Status(it));
                PaintNode(i, it);
                node = Math.Max(node, Math.Max(UiText.Width(m_NodeName[i]), UiText.Width(m_NodeNote[i])) + KestrelChrome.Px(20));
                if (it.IsFree)
                    continue;
                first = Math.Min(first, it.From.Year);
                last = Math.Max(last, it.From.Year);
            }
            float icon = KestrelChrome.Px(26) * g, plate = 0;
            for (int i = 0; i < count; ++i)
                plate = Math.Max(plate, UiText.Line(m_NodeName[i]) + UiText.Line(m_NodeNote[i]) + KestrelChrome.Px(12));
            for (int r = 0; r < MostRows; ++r)
            {
                bool on = r < m_Rows.Count;
                m_Visibility.SetShown(m_RowName[r]?.Entity, on);
                m_Visibility.SetShown(m_RowIcon[r]?.Entity, on);
                m_Visibility.SetShown(m_RowLine[r], on);
                if (!on)
                    continue;
                SetText(m_RowName[r], m_Rows[r]);
                KestrelChrome.Icon(m_RowIcon[r], ResearchText.IconOf(m_Rows[r]), KestrelChrome.AccentInk);
                names = Math.Max(names, icon + KestrelChrome.Px(11) + UiText.Width(m_RowName[r]));
            }
            int years = count == 0 || first > last ? 0 : last - first + 1;
            float gap = KestrelChrome.Px(12), start = pad + names + gap * 2 + node * 0.5f, from = start + node + gap, to = pad + inner - node * 0.5f, step = years > 1 ? (to - from) / (years - 1) : 0;
            bool timeline = years > 0 && years <= MostYears && step >= Math.Max(UiText.Width(m_Start) * 0.3f, KestrelChrome.Px(52) * Math.Min(g, 1.5f)) && step >= YearWidth() + KestrelChrome.Px(6);
            var places = new Vector2[count];
            float y = timeline ? LayYears(first, years, start, from, step, year, pad) : 0;
            float bottom = timeline ? LayRowsOverYears(count, first, start, from, step, node, plate, pad, inner, icon, y, places) : LayRowsBelowEachOther(count, node, plate, pad, inner, icon, places);
            if (!timeline)
                HideYears();
            else
            {
                for (int i = 0; i < years; ++i)
                    m_Visibility.Place(m_YearLine[i], new Vector2(from + i * step, y), new Vector2(1, bottom - y));
                float now = NowX(year, first, last, from, step);
                m_Visibility.Place(m_NowLine, new Vector2(now - 1, y - KestrelChrome.Px(4)), new Vector2(KestrelChrome.Px(3.5f), bottom - y + KestrelChrome.Px(4)));
            }
            for (int i = 0; i < MostNodes; ++i)
            {
                // One of a row the page has no room for (ResearchChecks tells before that happens).
                bool on = i < count && m_Rows.Contains(m_View.Nodes[i].Branch);
                m_Visibility.SetShown(m_Node[i], on);
                if (!on)
                    continue;
                float name = UiText.Line(m_NodeName[i]), note = UiText.Line(m_NodeNote[i]);
                m_Visibility.Place(m_Node[i], new Vector2(places[i].X - node * 0.5f, places[i].Y - plate * 0.5f), new Vector2(node, plate));
                m_Visibility.Place(m_NodeName[i]?.Entity, new Vector2(0, (plate - name - note) * 0.5f), new Vector2(node, name));
                m_Visibility.Place(m_NodeNote[i]?.Entity, new Vector2(0, (plate - name - note) * 0.5f + name), new Vector2(node, note));
            }
            LayLines(count, node, plate, places, timeline);
            return bottom;
        }

        private float YearWidth()
        {
            SetText(m_Year[0], "1950");
            return UiText.Width(m_Year[0]);
        }

        // The year now, on the scale; before it at the start, and after its last year at the end.
        private static float NowX(int? year, int first, int last, float from, float step) => from + (Math.Max(first, Math.Min(last, year ?? first)) - first) * step;

        private float LayYears(int first, int years, float start, float from, float step, int? year, float pad)
        {
            float line = UiText.Line(m_Start) + KestrelChrome.Px(6), wide = UiText.Width(m_Start);
            m_Visibility.SetShown(m_Start?.Entity, true);
            m_Visibility.Place(m_Start?.Entity, new Vector2(start - wide * 0.5f, 0), new Vector2(wide, line));
            SetText(m_NowText, year.HasValue ? $"now, {year}" : "now");
            float nowWide = UiText.Width(m_NowText) + KestrelChrome.Px(16), now = NowX(year, first, first + years - 1, from, step), nowLeft = now - nowWide * 0.5f;
            for (int i = 0; i < MostYears; ++i)
            {
                bool on = i < years;
                m_Visibility.SetShown(m_YearLine[i], on);
                if (on)
                    SetText(m_Year[i], (first + i).ToString());
                float word = on ? UiText.Width(m_Year[i]) : 0, x = from + i * step - word * 0.5f;
                // The sign of the year now covers its neighbours where they are close.
                m_Visibility.SetShown(m_Year[i]?.Entity, on && (x + word < nowLeft - 1 || x > nowLeft + nowWide + 1));
                if (on)
                    m_Visibility.Place(m_Year[i]?.Entity, new Vector2(x, 0), new Vector2(word, line));
            }
            m_Visibility.SetShown(m_Now, true);
            m_Visibility.SetShown(m_NowLine, true);
            m_Visibility.Place(m_Now, new Vector2(nowLeft, 0), new Vector2(nowWide, line));
            m_Visibility.Place(m_NowText?.Entity, Vector2.Zero, new Vector2(nowWide, line));
            return line + KestrelChrome.Px(4);
        }

        private void HideYears()
        {
            for (int i = 0; i < MostYears; ++i)
            {
                m_Visibility.SetShown(m_Year[i]?.Entity, false);
                m_Visibility.SetShown(m_YearLine[i], false);
            }
            foreach (Entity part in new[] { m_Start?.Entity, m_Now, m_NowLine })
                m_Visibility.SetShown(part, false);
        }

        // The technologies of a row in the order of their years, by their index in the view.
        private List<int> InRow(int row, int count)
        {
            var nodes = new List<int>();
            for (int i = 0; i < count; ++i)
                if (m_View.Nodes[i].Branch == m_Rows[row])
                    nodes.Add(i);
            nodes.Sort((a, b) => Column(a) != Column(b) ? Column(a).CompareTo(Column(b)) : Needs(a, b) ? 1 : Needs(b, a) ? -1 : a.CompareTo(b));
            return nodes;
        }

        private bool Needs(int node, int other) => Array.IndexOf(m_View.Nodes[node].PrerequisiteIds, m_View.Nodes[other].Id) >= 0;

        private int Column(int node) => m_View.Nodes[node].IsFree ? int.MinValue : m_View.Nodes[node].From.Year;

        private float LayRowsOverYears(int count, int first, float start, float from, float step, float node, float plate, float pad, float inner, float icon, float y, Vector2[] places)
        {
            // As airy as the sketch where the screen has the height.
            float row = plate + KestrelChrome.Px(18);
            for (int r = 0; r < m_Rows.Count; ++r)
            {
                List<int> nodes = InRow(r, count);
                var middles = new float[nodes.Count];
                for (int k = 0; k < nodes.Count; ++k)
                    middles[k] = m_View.Nodes[nodes[k]].IsFree ? start : from + (m_View.Nodes[nodes[k]].From.Year - first) * step;
                middles = Spread(middles, node, KestrelChrome.Px(10), pad + inner);
                float middle = y + row * 0.5f;
                for (int k = 0; k < nodes.Count; ++k)
                    places[nodes[k]] = new Vector2(middles[k], middle);
                float line = UiText.Line(m_RowName[r]);
                m_Visibility.Place(m_RowLine[r], new Vector2(pad, y), new Vector2(inner, 1));
                m_Visibility.Place(m_RowIcon[r]?.Entity, new Vector2(pad, middle - icon * 0.5f), new Vector2(icon, icon));
                m_Visibility.Place(m_RowName[r]?.Entity, new Vector2(pad + icon + KestrelChrome.Px(11), middle - line * 0.5f), new Vector2(UiText.Width(m_RowName[r]), line));
                y += row;
            }
            return y;
        }

        private float LayRowsBelowEachOther(int count, float node, float plate, float pad, float inner, float icon, Vector2[] places)
        {
            float y = 0, gap = KestrelChrome.Px(14);
            for (int r = 0; r < m_Rows.Count; ++r)
            {
                float line = Math.Max(icon, UiText.Line(m_RowName[r]));
                m_Visibility.Place(m_RowLine[r], new Vector2(pad, y), new Vector2(inner, 1));
                y += KestrelChrome.Px(6);
                m_Visibility.Place(m_RowIcon[r]?.Entity, new Vector2(pad, y + (line - icon) * 0.5f), new Vector2(icon, icon));
                m_Visibility.Place(m_RowName[r]?.Entity, new Vector2(pad + icon + KestrelChrome.Px(11), y), new Vector2(UiText.Width(m_RowName[r]), line));
                y += line + KestrelChrome.Px(4);
                float x = pad;
                foreach (int i in InRow(r, count))
                {
                    if (x > pad && x + node > pad + inner)
                    {
                        x = pad;
                        y += plate + KestrelChrome.Px(8);
                    }
                    places[i] = new Vector2(x + node * 0.5f, y + plate * 0.5f);
                    x += node + gap;
                }
                y += plate + KestrelChrome.Px(10);
            }
            return y;
        }

        // From what a technology needs to itself: along the row, or down from another row and then along.
        private void LayLines(int count, float node, float plate, Vector2[] places, bool shown)
        {
            int used = 0;
            float thick = KestrelChrome.Px(5);
            void Add(float x, float y, float width, float height, bool known)
            {
                if (used >= MostLines || width <= 0 || height <= 0)
                    return;
                KestrelChrome.Bar(m_Line[used]?.GetComponent<UIPanelComponent>(), known ? KestrelStyle.Tone(BadgeTone.Good) : KestrelStyle.Tone(BadgeTone.Neutral), Vector4.Zero);
                m_Visibility.SetShown(m_Line[used], true);
                m_Visibility.Place(m_Line[used++], new Vector2(x, y), new Vector2(width, height));
            }
            for (int i = 0; shown && i < count; ++i)
            {
                foreach (string needs in m_View.Nodes[i].PrerequisiteIds)
                {
                    int k = 0;
                    while (k < count && m_View.Nodes[k].Id != needs)
                        ++k;
                    if (k == count || !m_Rows.Contains(m_View.Nodes[k].Branch) || !m_Rows.Contains(m_View.Nodes[i].Branch))
                        continue;
                    bool known = m_View.Nodes[i].Status == ResearchStatus.Unlocked;
                    Vector2 a = places[k], b = places[i];
                    if (Math.Abs(a.Y - b.Y) < 1)
                    {
                        Add(a.X + node * 0.5f, a.Y - thick * 0.5f, b.X - a.X - node, thick, known);
                        continue;
                    }
                    bool down = b.Y > a.Y;
                    Add(a.X - thick * 0.5f, down ? a.Y + plate * 0.5f : b.Y - thick * 0.5f, thick, Math.Abs(b.Y - a.Y) - plate * 0.5f + thick * 0.5f, known);
                    // To its nearer side: Spread can have moved it left of what it needs.
                    float side = b.X >= a.X ? b.X - node * 0.5f : b.X + node * 0.5f;
                    Add(Math.Min(a.X, side), b.Y - thick * 0.5f, Math.Abs(side - a.X), thick, known);
                }
            }
            for (int i = used; i < MostLines; ++i)
                m_Visibility.SetShown(m_Line[i], false);
        }

        // Known in green, to be had now on white with its price, later in grey; the chosen one as every chosen thing.
        private void PaintNode(int i, ResearchNode node)
        {
            var button = m_Node[i]?.GetComponent<UIButtonComponent>();
            bool chosen = node.Id == m_SelectedId, known = node.Status == ResearchStatus.Unlocked, now = node.Status == ResearchStatus.Available;
            KestrelChrome.Technology(button, m_NodeName[i], m_NodeNote[i], chosen, known, now);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
