using System;
using OloEngine;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>
    /// The research panel (#1752): a contextual panel the "Research" button at the top edge opens,
    /// following the HUD's "Quiet edges" setup. It lists the 1950s technologies from the native
    /// Kestrel.Research view with their year, cost and status in words, explains why a
    /// technology is not available, and submits Kestrel.ResearchTechnology for the selected one.
    /// It owns no state the game reads: every row comes back from the view.
    /// </summary>
    internal sealed class ResearchPanel
    {
        public const int Rows = 12;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly ResearchView m_View = new ResearchView();
        private readonly PanelFrame m_Frame;
        private readonly Entity m_Panel, m_OpenButton, m_CloseEntity, m_ActionEntity;
        private int m_LaidLayout;
        private float m_LaidGrowth;
        private readonly ButtonClick m_Open, m_Close, m_Research, m_PreviousPage, m_NextPage;
        private readonly Entity m_PreviousEntity, m_NextEntity;
        private int m_Page;
        private readonly ButtonClick[] m_RowClicks = new ButtonClick[Rows];
        private readonly Entity[] m_RowEntities = new Entity[Rows];
        private readonly UITextComponent[] m_RowText = new UITextComponent[Rows];
        private readonly UITextComponent m_Title, m_Subtitle, m_Detail, m_ActionLabel, m_Result,
                                         m_OpenLabel, m_CloseLabel, m_PreviousLabel, m_NextLabel;
        private readonly UIButtonComponent m_ActionButton;
        private readonly Func<int?> m_Year;
        private readonly Func<long?> m_Money;

        private string m_SelectedId;
        private ulong m_Pending;
        private string m_PendingName;
        private string m_ResultText = "";
        // What the panel last showed: Present formats strings only when one changed.
        private long m_PresentedRevision = -1;
        private string m_PresentedSelection, m_PresentedResult;
        private int? m_PresentedYear;
        private long? m_PresentedMoney;
        private ulong m_PresentedPending;
        private int m_PresentedPage = -1;

        public bool IsOpen { get; private set; }

        /// <summary>The widgets are found by their scene names (KestrelStart.olo).</summary>
        public ResearchPanel(Func<string, Entity> find, Func<int?> year, Func<long?> money)
        {
            m_Year = year ?? throw new ArgumentNullException(nameof(year));
            m_Money = money ?? throw new ArgumentNullException(nameof(money));
            m_OpenButton = find("Research Button");
            m_Open = new ButtonClick(m_OpenButton);
            m_OpenLabel = find("Research Button Label")?.GetComponent<UITextComponent>();
            m_Panel = find("Research Panel");
            m_Frame = new PanelFrame(find, m_Visibility, "Research Panel");
            m_CloseEntity = find("Research Close");
            m_Close = new ButtonClick(m_CloseEntity);
            m_CloseLabel = find("Research Close Label")?.GetComponent<UITextComponent>();
            m_PreviousEntity = find("Research Previous");
            m_NextEntity = find("Research Next");
            m_PreviousPage = new ButtonClick(m_PreviousEntity);
            m_NextPage = new ButtonClick(m_NextEntity);
            m_PreviousLabel = find("Research Previous Label")?.GetComponent<UITextComponent>();
            m_NextLabel = find("Research Next Label")?.GetComponent<UITextComponent>();
            SetText(m_PreviousLabel, "<");
            SetText(m_NextLabel, ">");
            Entity action = m_ActionEntity = find("Research Go");
            m_Research = new ButtonClick(action);
            m_ActionButton = action?.GetComponent<UIButtonComponent>();
            m_Title = find("Research Title")?.GetComponent<UITextComponent>();
            m_Subtitle = find("Research Subtitle")?.GetComponent<UITextComponent>();
            m_Detail = find("Research Detail")?.GetComponent<UITextComponent>();
            m_ActionLabel = find("Research Go Label")?.GetComponent<UITextComponent>();
            m_Result = find("Research Result")?.GetComponent<UITextComponent>();
            for (int i = 0; i < Rows; ++i)
            {
                m_RowEntities[i] = find($"Research Row {i}");
                m_RowClicks[i] = new ButtonClick(m_RowEntities[i]);
                m_RowText[i] = find($"Research Row Text {i}")?.GetComponent<UITextComponent>();
            }
            SetText(m_OpenLabel, "Research");
            SetText(m_CloseLabel, "Close");
            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
        }

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.Control(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Control(m_PreviousEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Control(m_NextEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Toggle(m_ActionButton, null, true);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.Small(m_CloseLabel, muted: false);
            KestrelChrome.Small(m_PreviousLabel, muted: false);
            KestrelChrome.Small(m_NextLabel, muted: false);
            KestrelChrome.Strong(m_ActionLabel);
            StyleActionLabel();
            // The detail and the result are what the player reads to decide: full contrast.
            KestrelChrome.PlateSmall(m_Subtitle);
            KestrelChrome.Body(m_Detail);
            KestrelChrome.Body(m_Result);
            for (int i = 0; i < Rows; ++i)
            {
                ResearchNode node = IsOpen ? NodeAt(i) : null;
                bool selected = node != null && node.Id == m_SelectedId;
                StyleRow(i, selected);
                if (m_RowText[i] != null)
                    m_RowText[i].FontSize = KestrelChrome.BodyType;
            }
            m_PresentedRevision = -1;
        }

        private void StyleRow(int row, bool selected)
        {
            var button = m_RowEntities[row]?.GetComponent<UIButtonComponent>();
            if (KestrelChrome.HasForm)
                KestrelChrome.Part(button, m_RowText[row], UiPart.Row, selected);
            else
                KestrelChrome.Toggle(button, m_RowText[row], selected);
        }

        // The list and what the chosen technology needs scroll; the action and its outcome stay.
        private void Layout()
        {
            m_LaidLayout = HudLayout.Revision;
            m_LaidGrowth = UiText.Growth;
            bool form = KestrelChrome.HasForm;
            float width = HudLayout.Grow(form ? 500 : 460, 0.62f), pad = form ? PanelFrame.Pad : 12, inner = width - 2 * pad;
            bool pages = PageCount > 1;
            float button = Math.Max(22, UiText.Line(m_CloseLabel) + (form ? KestrelChrome.Px(14) : 6)), step = Math.Max(32, UiText.Width(m_NextLabel) + 18);
            float close = Math.Max(76, UiText.Width(m_CloseLabel) + 24), beside = pages ? 2 * step + 8 : 0;
            // Head() grows its close button with the text itself; this one is already measured.
            float g = UiText.Growth;
            float head = m_Frame.Head(width, null, m_Title, m_Subtitle, m_CloseEntity, new Vector2(close / g, button / g), "research", beside);
            var at = m_CloseEntity?.GetComponent<UIRectTransformComponent>()?.AnchoredPosition ?? Vector2.Zero;
            m_Visibility.Place(m_CloseLabel?.Entity, Vector2.Zero, new Vector2(close, button));
            foreach (var (entity, label, x) in new[] { (m_PreviousEntity, m_PreviousLabel, at.X - 2 * step - 8), (m_NextEntity, m_NextLabel, at.X - step - 4) })
            {
                m_Visibility.Place(entity, new Vector2(x, at.Y), new Vector2(step, button));
                m_Visibility.Place(label?.Entity, Vector2.Zero, new Vector2(step, button));
            }

            float y = 0, tip = form ? KestrelChrome.Px(30) : 0, gap = form ? KestrelChrome.Px(6) : 2;
            for (int i = 0; i < Rows; ++i)
            {
                if (NodeAt(i) == null)
                    continue;
                float text = UiText.Wrap(m_RowText[i], inner - 12 - tip), row = Math.Max(22, text + (form ? KestrelChrome.Px(13) : 4));
                m_Visibility.Place(m_RowEntities[i], new Vector2(pad, y), new Vector2(inner, row));
                m_Visibility.Place(m_RowText[i]?.Entity, new Vector2(form ? KestrelChrome.Px(12) : 6, 0), new Vector2(inner - 12 - tip, row));
                y += row + gap;
            }
            float detail = UiText.Wrap(m_Detail, inner, 46);
            m_Visibility.Place(m_Detail?.Entity, new Vector2(pad, y + 4), new Vector2(inner, detail));
            y += 4 + detail;

            float act = Math.Max(180, UiText.Width(m_ActionLabel) + 24), actHeight = Math.Max(22, UiText.Line(m_ActionLabel) + (form ? KestrelChrome.Px(15) : 6));
            bool under = act + 8 + Math.Min(UiText.Width(m_Result), 160) > inner;
            float resultWidth = under ? inner : inner - act - 8;
            float result = string.IsNullOrEmpty(m_Result?.Text) ? 0 : UiText.Wrap(m_Result, resultWidth);
            float foot = 4 + (under ? actHeight + (result > 0 ? result + 4 : 0) : Math.Max(actHeight, result)) + (form ? KestrelChrome.Px(24) : 6);
            float top = form ? HudLayout.LeftTop : Math.Max(48, HudLayout.LeftTop - 4);
            float end = m_Frame.Fit(head, y, foot, HudLayout.RoomBelow(top)) + 4;
            m_Visibility.Place(m_ActionEntity, new Vector2(form ? pad + KestrelChrome.Px(14) : pad, end), new Vector2(Math.Min(act, inner), actHeight));
            m_Visibility.Place(m_ActionLabel?.Entity, Vector2.Zero, new Vector2(Math.Min(act, inner), actHeight));
            m_Visibility.Place(m_Result?.Entity, under ? new Vector2(pad, end + actHeight + 4) : new Vector2(pad + act + 8, end), new Vector2(resultWidth, under ? result : Math.Max(actHeight, result)));
            float left = form ? HudLayout.RailRight + KestrelChrome.Px(24) : Math.Max(HudLayout.RailRight + KestrelStyle.PanelGap, Math.Min(372, HudLayout.Canvas.X - HudLayout.Margin - width));
            m_Frame.MoveTo(left, top);
        }

        // The accent fill's light ink would vanish on the disabled fill: the ink follows the
        // button's state, on a theme restyle as on a refresh.
        private void StyleActionLabel()
        {
            if (m_ActionLabel != null)
                m_ActionLabel.Color = m_ActionButton == null || m_ActionButton.Interactable
                    ? KestrelStyle.ActiveText
                    : KestrelChrome.InkOver(KestrelStyle.TextDisabled, KestrelStyle.DisabledFill);
        }

        public bool IsBound => m_Panel != null && m_Open.IsBound;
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
            if (m_Pending == 0)
                m_ResultText = "";
            m_Visibility.SetShown(m_Panel, true);
            m_Frame.Rewind();
        }

        /// <summary>Once per frame. True on the frame the panel opened, so the HUD can close
        /// its other contextual panels.</summary>
        public bool Update()
        {
            bool opened = false;
            if (m_Open.Poll())
            {
                IsOpen = !IsOpen;
                opened = IsOpen;
                // A reopened panel starts from the list, not from last time's outcome.
                if (opened && m_Pending == 0)
                    m_ResultText = "";
                m_Visibility.SetShown(m_Panel, IsOpen);
                if (opened)
                    m_Frame.Rewind();
            }
            if (m_Close.Poll())
                Close();
            PollPending();
            if (IsOpen)
                m_View.Refresh();
            // Every button is polled every frame, open or not (as the HUD's advance
            // dialog does): a click is a press then a release in consecutive polls.
            // A tree longer than the rows pages through them; rows and clicks share NodeAt.
            bool previous = m_PreviousPage.Poll(), next = m_NextPage.Poll();
            if (IsOpen && previous)
                m_Page = Math.Max(0, m_Page - 1);
            if (IsOpen && next)
                m_Page = Math.Min(PageCount - 1, m_Page + 1);
            m_Page = Math.Min(m_Page, PageCount - 1);
            for (int i = 0; i < Rows; ++i)
            {
                if (m_RowClicks[i].Poll() && IsOpen && NodeAt(i) is ResearchNode clicked)
                    m_SelectedId = clicked.Id;
            }
            if (m_Research.Poll() && IsOpen)
                Submit();
            m_Frame.Update();
            if (IsOpen)
            {
                Present();
                if (m_LaidLayout != HudLayout.Revision || Math.Abs(m_LaidGrowth - UiText.Growth) > 0.001f)
                    Layout();
            }
            return opened;
        }

        /// <summary>Pages of <see cref="Rows"/> rows that <paramref name="nodes"/> nodes need; at least one.</summary>
        internal static int PagesFor(int nodes) => Math.Max(1, (nodes + Rows - 1) / Rows);

        /// <summary>The node index row <paramref name="row"/> shows on <paramref name="page"/>.</summary>
        internal static int IndexAt(int page, int row) => page * Rows + row;

        private int PageCount => PagesFor(m_View.Nodes.Count);

        /// <summary>The node row <paramref name="row"/> shows on the current page, or null.</summary>
        private ResearchNode NodeAt(int row)
        {
            int index = IndexAt(m_Page, row);
            return index < m_View.Nodes.Count ? m_View.Nodes[index] : null;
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
                ? $"{m_PendingName} researched."
                : GameCommands.GetRefusalReason(m_Pending) ?? $"{m_PendingName} was not researched.";
            m_Pending = 0;
        }

        private void Present()
        {
            int? year = m_Year();
            long? money = m_Money();
            if (m_View.Revision == m_PresentedRevision && m_SelectedId == m_PresentedSelection && m_ResultText == m_PresentedResult &&
                year == m_PresentedYear && money == m_PresentedMoney && m_Pending == m_PresentedPending && m_Page == m_PresentedPage)
                return;
            m_PresentedPage = m_Page;
            m_PresentedRevision = m_View.Revision;
            m_PresentedSelection = m_SelectedId;
            m_PresentedResult = m_ResultText;
            m_PresentedYear = year;
            m_PresentedMoney = money;
            m_PresentedPending = m_Pending;

            string page = PageCount > 1 ? $"   ({m_Page + 1}/{PageCount})" : "";
            SetText(m_Title, (year.HasValue ? $"Research  -  {year}" : "Research") + page);
            m_Visibility.SetShown(m_PreviousEntity, PageCount > 1);
            m_Visibility.SetShown(m_NextEntity, PageCount > 1);
            SetText(m_Subtitle, money.HasValue
                ? $"Funds {KestrelMoney.FormatMoney(money.Value)}. A technology is paid for once and kept for good."
                : "Funds unavailable. A technology is paid for once and kept for good.");
            ResearchNode selected = m_SelectedId != null ? m_View.Find(m_SelectedId) : null;
            for (int i = 0; i < Rows; ++i)
            {
                ResearchNode node = NodeAt(i);
                bool isSelected = node != null && node.Id == m_SelectedId;
                string marker = isSelected ? "> " : "  ";
                SetText(m_RowText[i], node == null ? "" : marker + ResearchText.Row(node));
                StyleRow(i, isSelected);
                if (m_RowText[i] != null)
                    m_RowText[i].FontSize = KestrelChrome.BodyType;
                m_Visibility.SetShown(m_RowEntities[i], node != null);
            }
            string detail = m_View.Problem != null ? $"No research: {m_View.Problem}."
                          : selected != null ? ResearchText.Detail(selected, year)
                          : "Select a technology to see what it needs and what it unlocks.";
            SetText(m_Detail, detail);
            SetText(m_ActionLabel, ResearchText.Action(selected));
            if (m_ActionButton != null)
                m_ActionButton.Interactable = selected?.Status == ResearchStatus.Available && m_Pending == 0;
            if (KestrelChrome.HasForm)
                KestrelChrome.Part(m_ActionButton, m_ActionLabel, UiPart.Button, true);
            StyleActionLabel();
            SetText(m_Result, m_ResultText);
            Layout();
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
