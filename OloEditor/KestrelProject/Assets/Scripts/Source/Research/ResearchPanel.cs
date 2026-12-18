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
        private const int DetailWidth = 72; // characters per line of the 436 px detail text at size 11
        private static readonly Vector2 s_Reference = new Vector2(1280, 720);

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly ResearchView m_View = new ResearchView();
        private readonly Entity m_Panel, m_OpenButton, m_CloseEntity;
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
            Entity action = find("Research Go");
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
            KestrelChrome.Card(m_Panel?.GetComponent<UIPanelComponent>());
            StyleOpenButton();
            KestrelChrome.Control(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Control(m_PreviousEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Control(m_NextEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Toggle(m_ActionButton, null, true);
            KestrelChrome.Title(m_Title);
            KestrelChrome.Small(m_CloseLabel, muted: false);
            KestrelChrome.Small(m_PreviousLabel, muted: false);
            KestrelChrome.Small(m_NextLabel, muted: false);
            KestrelChrome.Strong(m_ActionLabel);
            StyleActionLabel();
            // The detail and the result are what the player reads to decide: full contrast.
            KestrelChrome.Small(m_Subtitle);
            KestrelChrome.Body(m_Detail);
            KestrelChrome.Body(m_Result);
            for (int i = 0; i < Rows; ++i)
            {
                ResearchNode node = IsOpen ? NodeAt(i) : null;
                bool selected = node != null && node.Id == m_SelectedId;
                KestrelChrome.Toggle(m_RowEntities[i]?.GetComponent<UIButtonComponent>(), m_RowText[i], selected);
                if (m_RowText[i] != null)
                    m_RowText[i].FontSize = KestrelChrome.BodyType;
            }
            m_PresentedRevision = -1;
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

        // The top-bar Research button is a small floating card like the bar beside it.
        private void StyleOpenButton()
        {
            var button = m_OpenButton?.GetComponent<UIButtonComponent>();
            KestrelChrome.Toggle(button, m_OpenLabel, IsOpen);
            if (button != null)
            {
                if (!IsOpen)
                    button.NormalColor = KestrelStyle.Surface;
                button.CornerRadii = new Vector4(KestrelChrome.PanelRadius);
                button.ShadowBlur = KestrelChrome.Px(18);
                button.ShadowOffset = new Vector2(0, KestrelChrome.Px(6));
                button.ShadowColor = KestrelChrome.ShadowColor;
            }
            if (m_OpenLabel != null)
                m_OpenLabel.FontSize = KestrelChrome.BodyType;
        }

        public bool IsBound => m_Panel != null && m_Open.IsBound;

        public void ConsumeClicks()
        {
            m_Open?.Poll(false);
            m_Close?.Poll(false);
            m_Research?.Poll(false);
            m_PreviousPage?.Poll(false);
            m_NextPage?.Poll(false);
            for (int i = 0; i < Rows; ++i)
                m_RowClicks[i]?.Poll(false);
        }

        public void Close()
        {
            IsOpen = false;
            m_Visibility.SetShown(m_Panel, false);
            StyleOpenButton();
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
            StyleOpenButton();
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
                StyleOpenButton();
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
            if (IsOpen)
                Present();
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
                KestrelChrome.Toggle(m_RowEntities[i]?.GetComponent<UIButtonComponent>(), m_RowText[i], isSelected);
                m_Visibility.SetShown(m_RowEntities[i], node != null);
            }
            string detail = m_View.Problem != null ? $"No research: {m_View.Problem}."
                          : selected != null ? ResearchText.Detail(selected, year)
                          : "Select a technology to see what it needs and what it unlocks.";
            SetText(m_Detail, ResearchText.Wrap(detail, DetailWidth));
            SetText(m_ActionLabel, ResearchText.Action(selected));
            if (m_ActionButton != null)
                m_ActionButton.Interactable = selected?.Status == ResearchStatus.Available && m_Pending == 0;
            StyleActionLabel();
            SetText(m_Result, m_ResultText);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
