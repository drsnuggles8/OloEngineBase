using System;
using System.Collections.Generic;
using System.Linq;
using OloEngine;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>
    /// The finance panel (#1866), opened by the "Finance" button at the top edge and laid out in
    /// three tabs: what the resort earned and cost, who came at which price, and what it owes. It
    /// reads the native finance views and submits Kestrel.SetPassPrice, Kestrel.DrawLoan and
    /// Kestrel.RepayLoan; it adds nothing up and owns no state the game reads.
    /// </summary>
    internal sealed class FinancePanel
    {
        public enum Tab
        {
            Results,
            Prices,
            Loans
        }

        public const int Rows = 18, DayRows = 9, DayColumns = 8, ResultColumns = 4;
        private const int Tabs = 3, Passes = 2, Offers = 3, Owed = 4, Totals = 4;
        private const float Width = 620, Inset = 12;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;
        private static readonly string[] s_TabNames = { "Results", "Guests and prices", "Loans" };
        private static readonly string[] s_PassIds = { "kestrel.pass.day_pass", "kestrel.pass.season_pass" };
        // One click: a whole unit on a day pass, five on a season pass (minor units).
        private static readonly long[] s_PriceSteps = { 100, 500 };
        // Left edge and width of each column of the two tables.
        private static readonly (float X, float Width)[] s_ResultLayout = { (22, 220), (250, 108), (368, 108), (486, 108) };
        private static readonly (float X, float Width)[] s_DayLayout =
        {
            (22, 72), (92, 46), (140, 58), (200, 62), (264, 62), (328, 56), (386, 64), (462, 142)
        };

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly KestrelLedgerPeriods m_Periods = new KestrelLedgerPeriods();
        private readonly KestrelLedgerBalances m_Balances = new KestrelLedgerBalances();
        private readonly KestrelPassProducts m_Products = new KestrelPassProducts();
        private readonly KestrelDemand m_Demand = new KestrelDemand();
        private readonly KestrelLoans m_Loans = new KestrelLoans();
        private readonly KestrelBusinessDays m_Days = new KestrelBusinessDays();
        private readonly Func<IResortStateView> m_View;
        private readonly Func<(ulong Resort, ulong Owner)?> m_Book;

        private readonly Entity m_Panel, m_OpenButton, m_CloseEntity, m_TableCard, m_Chart;
        private readonly ButtonClick m_Open, m_Close;
        private readonly ButtonClick[] m_TabClicks = new ButtonClick[Tabs];
        private readonly Entity[] m_TabEntities = new Entity[Tabs];
        private readonly UITextComponent[] m_TabLabels = new UITextComponent[Tabs];
        private readonly UITextComponent m_OpenLabel, m_CloseLabel, m_Title, m_Subtitle, m_Headline, m_Note, m_ChartLabel;
        private readonly Entity[] m_Strips = new Entity[Totals];
        private readonly UITextComponent[,] m_Cells = new UITextComponent[Rows, DayColumns];
        private readonly Entity[] m_PassCards = new Entity[Passes];
        private readonly Entity[] m_PassLess = new Entity[Passes], m_PassMore = new Entity[Passes];
        private readonly ButtonClick[] m_PassLessClicks = new ButtonClick[Passes], m_PassMoreClicks = new ButtonClick[Passes];
        private readonly UITextComponent[] m_PassTitles = new UITextComponent[Passes], m_PassValues = new UITextComponent[Passes],
                                           m_PassNotes = new UITextComponent[Passes];
        private readonly Entity[] m_LoanRows = new Entity[Offers + Owed], m_LoanButtons = new Entity[Offers + Owed];
        private readonly ButtonClick[] m_LoanClicks = new ButtonClick[Offers + Owed];
        private readonly UITextComponent[] m_LoanTexts = new UITextComponent[Offers + Owed], m_LoanLabels = new UITextComponent[Offers + Owed];
        // What each loan row shows (an offer's product key or an owed loan's ID, 0 for
        // nothing) and what it showed when its button went down. A month end can pay a
        // loan off and move the others up while the player holds the button.
        private readonly ulong[] m_LoanShown = new ulong[Offers + Owed], m_LoanHeld = new ulong[Offers + Owed];
        private readonly Entity m_LoansPrevious, m_LoansNext;
        private readonly ButtonClick m_LoansPreviousClick, m_LoansNextClick;
        private readonly UITextComponent m_LoansPage;
        private int m_LoanPage;
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();

        private Tab m_Tab;
        private ulong m_Pending;
        private string m_PendingDone, m_Result = "";
        // The price the clicks have reached while the last one is still queued.
        private readonly long?[] m_WantedPrice = new long?[Passes];
        private int m_PendingPass = -1;
        private (Tab Tab, ulong Ledger, ulong Products, ulong Demand, ulong Loans, ulong Days, long View, string Result, ulong Pending, long Wanted, int LoanPage) m_Presented;
        private bool m_Stale = true;
        // Positions, sizes and styles change with the tab, the theme and the number of loans only.
        private bool m_LayoutStale = true;
        private (int Rows, bool Paged) m_LaidOutLoans = (-1, false);

        private sealed class LoanOffer
        {
            public string Id, Name;
            public ulong Key;
            public uint Rate;
            public long Term, MinDraw, MaxPrincipal;
            public bool Emergency; // offered in distress only (AUD-11)
        }

        private LoanOffer[] m_Offers = Array.Empty<LoanOffer>();
        private ulong m_OfferRevision = ulong.MaxValue;

        public bool IsOpen { get; private set; }
        internal Tab ActiveTab => m_Tab;

        /// <summary>The widgets are found by their scene names (KestrelStart.olo).</summary>
        public FinancePanel(Func<string, Entity> find, Func<IResortStateView> view, Func<(ulong Resort, ulong Owner)?> book)
        {
            m_View = view ?? throw new ArgumentNullException(nameof(view));
            m_Book = book ?? throw new ArgumentNullException(nameof(book));
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_OpenButton = find("Finance Button");
            m_Open = new ButtonClick(m_OpenButton);
            m_OpenLabel = Text("Finance Button Label");
            m_Panel = find("Finance Panel");
            m_CloseEntity = find("Finance Close");
            m_Close = new ButtonClick(m_CloseEntity);
            m_CloseLabel = Text("Finance Close Label");
            m_Title = Text("Finance Title");
            m_Subtitle = Text("Finance Subtitle");
            m_Headline = Text("Finance Headline");
            m_Note = Text("Finance Note");
            m_TableCard = find("Finance Table");
            m_Chart = find("Finance Chart");
            m_ChartLabel = Text("Finance Chart Label");
            for (int i = 0; i < Tabs; ++i)
            {
                m_TabEntities[i] = find($"Finance Tab {i}");
                m_TabClicks[i] = new ButtonClick(m_TabEntities[i]);
                m_TabLabels[i] = Text($"Finance Tab Label {i}");
                SetText(m_TabLabels[i], s_TabNames[i]);
            }
            for (int i = 0; i < Totals; ++i)
                m_Strips[i] = find($"Finance Total {i}");
            for (int row = 0; row < Rows; ++row)
                for (int column = 0; column < ColumnsOf(row); ++column)
                    m_Cells[row, column] = Text($"Finance Cell {row} {column}");
            for (int i = 0; i < Passes; ++i)
            {
                m_PassCards[i] = find($"Finance Pass {i}");
                m_PassTitles[i] = Text($"Finance Pass Title {i}");
                m_PassValues[i] = Text($"Finance Pass Value {i}");
                m_PassNotes[i] = Text($"Finance Pass Note {i}");
                m_PassLess[i] = find($"Finance Pass Less {i}");
                m_PassMore[i] = find($"Finance Pass More {i}");
                m_PassLessClicks[i] = new ButtonClick(m_PassLess[i]);
                m_PassMoreClicks[i] = new ButtonClick(m_PassMore[i]);
                SetText(Text($"Finance Pass Less Label {i}"), "-");
                SetText(Text($"Finance Pass More Label {i}"), "+");
            }
            for (int i = 0; i < Offers + Owed; ++i)
            {
                m_LoanRows[i] = find($"Finance Loan {i}");
                m_LoanTexts[i] = Text($"Finance Loan Text {i}");
                m_LoanButtons[i] = find($"Finance Loan Button {i}");
                m_LoanClicks[i] = new ButtonClick(m_LoanButtons[i]);
                m_LoanLabels[i] = Text($"Finance Loan Label {i}");
            }
            m_LoansPrevious = find("Finance Loans Previous");
            m_LoansNext = find("Finance Loans Next");
            m_LoansPreviousClick = new ButtonClick(m_LoansPrevious);
            m_LoansNextClick = new ButtonClick(m_LoansNext);
            m_LoansPage = Text("Finance Loans Page");
            SetText(Text("Finance Loans Previous Label"), "<");
            SetText(Text("Finance Loans Next Label"), ">");
            SetText(m_OpenLabel, "Finance");
            SetText(m_CloseLabel, "Close");
            SetText(m_Title, "Finance");
            SetText(m_ChartLabel, "RESULT PER DAY");
            m_FindText = Text;
            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
        }

        private readonly Func<string, UITextComponent> m_FindText;

        /// <summary>The day table needs eight cells a row, the results table four on every row.</summary>
        internal static int ColumnsOf(int row) => row < DayRows ? DayColumns : ResultColumns;

        public bool IsBound => m_Panel != null && m_Open.IsBound;

        public void ApplyStyle()
        {
            KestrelChrome.Card(m_Panel?.GetComponent<UIPanelComponent>());
            StyleOpenButton();
            KestrelChrome.Control(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_CloseLabel, muted: false);
            KestrelChrome.Title(m_Title);
            KestrelChrome.Small(m_Subtitle);
            KestrelChrome.Body(m_Headline);
            KestrelChrome.Small(m_Note, muted: false);
            KestrelChrome.Caps(m_ChartLabel, accent: true);
            KestrelChrome.Inset(m_TableCard?.GetComponent<UIPanelComponent>());
            foreach (Entity strip in m_Strips)
                KestrelChrome.Pill(strip?.GetComponent<UIPanelComponent>(), KestrelStyle.AccentSoft, Vector4.Zero);
            for (int i = 0; i < Passes; ++i)
            {
                KestrelChrome.Inset(m_PassCards[i]?.GetComponent<UIPanelComponent>());
                KestrelChrome.Caps(m_PassTitles[i], accent: true);
                KestrelChrome.Title(m_PassValues[i]);
                KestrelChrome.Small(m_PassNotes[i], muted: false);
                KestrelChrome.Control(m_PassLess[i]?.GetComponent<UIButtonComponent>());
                KestrelChrome.Control(m_PassMore[i]?.GetComponent<UIButtonComponent>());
                KestrelChrome.Strong(m_FindText($"Finance Pass Less Label {i}"));
                KestrelChrome.Strong(m_FindText($"Finance Pass More Label {i}"));
            }
            for (int i = 0; i < Offers + Owed; ++i)
            {
                KestrelChrome.Inset(m_LoanRows[i]?.GetComponent<UIPanelComponent>());
                KestrelChrome.Small(m_LoanTexts[i], muted: false);
                KestrelChrome.Control(m_LoanButtons[i]?.GetComponent<UIButtonComponent>());
                KestrelChrome.Small(m_LoanLabels[i], muted: false);
            }
            KestrelChrome.Small(m_LoansPage);
            KestrelChrome.Control(m_LoansPrevious?.GetComponent<UIButtonComponent>());
            KestrelChrome.Control(m_LoansNext?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_FindText("Finance Loans Previous Label"), muted: false);
            KestrelChrome.Small(m_FindText("Finance Loans Next Label"), muted: false);
            StyleTabs();
            m_Stale = m_LayoutStale = true;
        }

        private void StyleTabs()
        {
            for (int i = 0; i < Tabs; ++i)
            {
                KestrelChrome.Toggle(m_TabEntities[i]?.GetComponent<UIButtonComponent>(), m_TabLabels[i], (int)m_Tab == i);
                if (m_TabLabels[i] != null)
                    m_TabLabels[i].FontSize = KestrelChrome.BodyType;
            }
        }

        // The top-bar button is a small floating card like Research beside it.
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

        public void Close() => SetOpen(false);

        /// <summary>Opens the panel on a tab (its button opens it on the last one).</summary>
        internal void Open(Tab tab)
        {
            Select(tab);
            SetOpen(true);
        }

        private void SetOpen(bool open)
        {
            if (IsOpen == open)
                return;
            IsOpen = open;
            // A reopened panel does not show last time's outcome.
            if (open && m_Pending == 0)
                m_Result = "";
            m_Stale = true;
            m_Visibility.SetShown(m_Panel, open);
            StyleOpenButton();
        }

        private void Select(Tab tab)
        {
            if (m_Tab == tab)
                return;
            m_Tab = tab;
            m_Stale = m_LayoutStale = true;
            StyleTabs();
        }

        /// <summary>True when the pointer is over the open panel or the button that opens it.</summary>
        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            CanvasRect.Contains(m_OpenButton, cursor, viewport, s_Reference) ||
            (IsOpen && CanvasRect.Contains(m_Panel, cursor, viewport, s_Reference));

        /// <summary>Once per frame. True on the frame the panel opened, so the HUD can close its
        /// other contextual panels.</summary>
        public bool Update()
        {
            bool opened = false;
            if (m_Open.Poll())
            {
                SetOpen(!IsOpen);
                opened = IsOpen;
            }
            if (m_Close.Poll())
                Close();
            PollPending();
            // Every button is polled every frame, open or not: a click is a press then a
            // release in consecutive polls (ResearchPanel).
            for (int i = 0; i < Tabs; ++i)
                if (m_TabClicks[i].Poll() && IsOpen)
                    Select((Tab)i);
            for (int i = 0; i < Passes; ++i)
            {
                bool less = m_PassLessClicks[i].Poll(), more = m_PassMoreClicks[i].Poll();
                if (IsOpen && m_Tab == Tab.Prices && less != more)
                    StepPrice(i, more ? s_PriceSteps[i] : -s_PriceSteps[i]);
            }
            // Before Refresh: a click means what the row showed when the button went down.
            bool loansOpen = IsOpen && m_Tab == Tab.Loans;
            ulong offer = 0, owed = 0;
            for (int i = 0; i < m_LoanClicks.Length; ++i)
            {
                bool held = m_LoanClicks[i].IsPressed;
                bool clicked = m_LoanClicks[i].Poll();
                if (!held && m_LoanClicks[i].IsPressed)
                    m_LoanHeld[i] = m_LoanShown[i];
                if (clicked && loansOpen && i < Offers)
                    offer = m_LoanHeld[i];
                else if (clicked && loansOpen)
                    owed = m_LoanHeld[i];
            }
            bool previous = m_LoansPreviousClick.Poll(), next = m_LoansNextClick.Poll();
            if (loansOpen && previous != next)
                m_LoanPage += next ? 1 : -1;
            if (!IsOpen)
                return opened;
            Refresh();
            if (offer != 0)
                Borrow(offer);
            else if (owed != 0)
                Repay(owed);
            Present();
            return opened;
        }

        private void Refresh()
        {
            m_Periods.RefreshIfStale();
            m_Balances.RefreshIfStale();
            m_Products.RefreshIfStale();
            m_Demand.RefreshIfStale();
            m_Loans.RefreshIfStale();
            m_Days.RefreshIfStale();
            if (m_OfferRevision == GameContent.Revision)
                return;
            m_OfferRevision = GameContent.Revision;
            m_Stale = m_LayoutStale = true;
            var offers = new List<LoanOffer>();
            try
            {
                foreach (string id in GameContent.GetIds("LoanProduct"))
                {
                    offers.Add(new LoanOffer
                    {
                        Id = id,
                        Name = GameContent.GetString(id, "Name"),
                        Key = GameContent.GetReference(id),
                        Rate = (uint)GameContent.GetInteger(id, "AnnualInterestBasisPoints"),
                        Term = GameContent.GetInteger(id, "TermMonths"),
                        MinDraw = GameContent.GetInteger(id, "MinDraw"),
                        MaxPrincipal = GameContent.GetInteger(id, "MaxPrincipal"),
                        Emergency = GameContent.GetString(id, "Availability") == "Distress"
                    });
                }
                // Ordinary loans first; the order within each kind is the content's.
                offers = offers.OrderBy(offer => offer.Emergency).ToList();
            }
            catch (InvalidOperationException e)
            {
                m_Result = GameContent.UnavailableReason ?? e.Message;
                offers.Clear();
            }
            m_Offers = offers.ToArray();
        }

        internal PassProductViewRow? Pass(int index)
        {
            ulong key = GameContent.GetReference(s_PassIds[index]);
            for (int i = 0; i < m_Products.Count; ++i)
            {
                PassProductViewRow row = m_Products.Row(i);
                if (row.ProductKey == key)
                    return row;
            }
            return null;
        }

        /// <summary>Asks for a price one step away. Further clicks count from the price asked for, not
        /// from the one still in force.</summary>
        internal void StepPrice(int pass, long step)
        {
            if (!(Pass(pass) is PassProductViewRow row))
                return;
            long target = Math.Max(0, (m_WantedPrice[pass] ?? row.EffectivePrice) + step);
            if (target == (m_WantedPrice[pass] ?? row.EffectivePrice))
                return;
            m_WantedPrice[pass] = target;
            m_Stale = true;
            // One command at a time; the next one is sent when it is settled.
            if (m_Pending == 0)
                SendPrice(pass);
        }

        private void SendPrice(int pass)
        {
            if (!(Pass(pass) is PassProductViewRow row) || !(m_WantedPrice[pass] is long target))
                return;
            string name = GameContent.GetString(s_PassIds[pass], "Name");
            m_PendingPass = pass;
            if (!Track(KestrelEconomyCommands.SubmitPassPrice(row.ProductKey, target),
                       $"{name} costs {FinanceText.Money(target)} from now on. Guests already here have paid."))
            {
                m_WantedPrice[pass] = null;
                m_PendingPass = -1;
            }
        }

        private void Borrow(ulong product)
        {
            if (m_Pending != 0)
                return;
            foreach (LoanOffer offer in m_Offers)
            {
                if (offer.Key != product)
                    continue;
                long lot = DrawLot(offer);
                if (lot > 0)
                    Track(KestrelEconomyCommands.SubmitDrawLoan(offer.Key, lot), $"Borrowed {FinanceText.Money(lot)}: {offer.Name}.");
                return;
            }
        }

        private void Repay(ulong loanId)
        {
            if (m_Pending != 0)
                return;
            for (int i = 0; i < m_Loans.Count; ++i)
            {
                LoanViewRow loan = m_Loans.Row(i);
                if (loan.LoanId != loanId)
                    continue;
                long amount = RepayLot(loan);
                Track(KestrelEconomyCommands.SubmitRepayLoan(loan.LoanId, amount), $"Repaid {FinanceText.Money(amount)}.");
                return;
            }
            m_Result = "That loan is already paid back.";
        }

        // One click's worth of an offer, or what is left of it: a loan's limit counts what is
        // owed on it now, emergency credit also what was ever drawn. 0 when that is too
        // little to lend.
        private long DrawLot(LoanOffer offer)
        {
            long left = offer.MaxPrincipal;
            for (int i = 0; i < m_Loans.Count; ++i)
                if (m_Loans.Row(i).ProductKey == offer.Key)
                    left -= m_Loans.Row(i).Principal;
            if (offer.Emergency && m_Demand.Current is DemandViewSnapshot demand)
                left = Math.Min(left, demand.DistressAssistanceRemaining);
            return FinanceText.LotLeft(FinanceText.LoanLot(offer.MinDraw, offer.MaxPrincipal), offer.MinDraw, left);
        }

        private long RepayLot(LoanViewRow loan)
        {
            foreach (LoanOffer offer in m_Offers)
                if (offer.Key == loan.ProductKey)
                    return Math.Min(loan.Principal, FinanceText.LoanLot(offer.MinDraw, offer.MaxPrincipal));
            return loan.Principal;
        }

        private bool Track(CommandReceipt receipt, string done)
        {
            m_Stale = true;
            if (!receipt.Accepted)
            {
                m_Result = receipt.Reason ?? "The resort's bank refused that.";
                return false;
            }
            m_Pending = receipt.Id;
            m_PendingDone = done;
            return true;
        }

        private void PollPending()
        {
            if (m_Pending == 0)
                return;
            CommandStatus status = GameCommands.GetStatus(m_Pending);
            if (status == CommandStatus.Queued)
                return;
            m_Result = status == CommandStatus.Applied ? m_PendingDone : GameCommands.GetRefusalReason(m_Pending) ?? "That was not done.";
            m_Pending = 0;
            m_Stale = true;
            int pass = m_PendingPass;
            m_PendingPass = -1;
            if (pass < 0)
                return;
            m_Products.Refresh();
            // Clicks made while it was queued: send where they ended, unless it was refused.
            if (status == CommandStatus.Applied && m_WantedPrice[pass] is long wanted && Pass(pass) is PassProductViewRow row && row.EffectivePrice != wanted)
                SendPrice(pass);
            else
                m_WantedPrice[pass] = null;
        }

        private void Present()
        {
            IResortStateView view = m_View();
            var state = (m_Tab, m_Periods.Version, m_Products.Version, m_Demand.Version, m_Loans.Version, m_Days.Version, view?.Revision ?? 0, m_Result,
                         m_Pending, (m_WantedPrice[0] ?? -1) * 31 + (m_WantedPrice[1] ?? -1), m_LoanPage);
            if (!m_Stale && state.Equals(m_Presented))
                return;
            m_Presented = state;
            m_Stale = false;
            // The last page can empty when a loan is paid off.
            m_LoanPage = Math.Max(0, Math.Min(m_LoanPage, (m_Loans.Count - 1) / Owed));
            int loanRows = Math.Min(Owed, m_Loans.Count - m_LoanPage * Owed);
            // The first page's rows stand on every page, so the pager stays under the pointer.
            var loanLayout = (loanRows, m_Loans.Count > Owed);
            if (m_LayoutStale || loanLayout != m_LaidOutLoans)
            {
                m_LayoutStale = false;
                m_LaidOutLoans = loanLayout;
                Layout(loanRows, m_Loans.Count > Owed);
            }

            var book = m_Book();
            long? cash = null, owed = null;
            if (book is { } key)
            {
                cash = m_Balances.Balance(key.Resort, key.Owner, LedgerAccount.Cash);
                owed = m_Balances.Balance(key.Resort, key.Owner, LedgerAccount.Loans);
            }
            SetText(m_Subtitle, cash is long money
                ? $"Cash {FinanceText.Money(money)}, " + (owed is long loans && loans != 0 ? $"loans {FinanceText.Money(loans)}" : "no loans")
                : "The resort's book is unavailable");

            string note = m_Tab switch
            {
                Tab.Results => PresentResults(view, book),
                Tab.Prices => PresentPrices(view),
                _ => PresentLoans(cash, owed, loanRows)
            };
            SetText(m_Note, m_Pending != 0 ? "Sent to the office..." : string.IsNullOrEmpty(m_Result) ? note : m_Result);
        }

        private const float ResultsTop = 136, DaysTop = 306, Pitch = 18, LoansTop = 134, LoanHeight = 38, PagerHeight = 22;

        private void Layout(int loanRows, bool paged)
        {
            const float full = Width - 2 * Inset;
            bool results = m_Tab == Tab.Results, prices = m_Tab == Tab.Prices, loans = m_Tab == Tab.Loans;
            for (int i = 0; i < Passes; ++i)
            {
                Place(m_PassCards[i], Inset + i * 302, 82, 294, 60);
                m_Visibility.SetShown(m_PassCards[i], prices);
            }
            m_Visibility.SetShown(m_Chart, prices);
            m_Visibility.SetShown(m_ChartLabel?.Entity, prices);
            m_Visibility.SetShown(m_TableCard, !loans);
            Place(m_ChartLabel?.Entity, Inset + 4, 212, 200, 14);
            Place(m_Chart, Inset, 228, full, 66);
            Place(m_Headline?.Entity, Inset, prices ? 148 : 82, full, prices ? 60 : 48);

            float top = prices ? DaysTop : ResultsTop;
            int rows = prices ? DayRows : Rows;
            float bottom = top + rows * Pitch + 8;
            if (!loans)
                Place(m_TableCard, Inset, top - 4, full, rows * Pitch + 8);
            int strip = 0;
            for (int row = 0; row < Rows; ++row)
            {
                float y = top + row * Pitch;
                bool total = results && row > 0 && FinanceText.Results[row - 1].Total;
                if (total && strip < Totals)
                    Place(m_Strips[strip++], Inset + 4, y, full - 8, Pitch);
                for (int column = 0; column < ColumnsOf(row); ++column)
                {
                    UITextComponent cell = m_Cells[row, column];
                    bool shown = results ? column < ResultColumns : prices && row < DayRows;
                    m_Visibility.SetShown(cell?.Entity, shown);
                    if (cell == null || !shown)
                        continue;
                    var layout = results ? s_ResultLayout[column] : s_DayLayout[column];
                    Place(cell.Entity, layout.X, y, layout.Width, Pitch);
                    // Names read from the left, figures line up on the right.
                    bool left = column == 0 || (prices && column == DayColumns - 1);
                    cell.Alignment = left ? 3 : 5;
                    if (row == 0)
                        KestrelChrome.Small(cell, muted: true);
                    else if (total)
                        KestrelChrome.Strong(cell);
                    else
                        KestrelChrome.Body(cell);
                }
            }
            for (int i = 0; i < Totals; ++i)
                m_Visibility.SetShown(m_Strips[i], results);

            float at = LoansTop;
            for (int i = 0; i < Offers + Owed; ++i)
            {
                bool shown = loans && (i < Offers ? i < m_Offers.Length : i - Offers < loanRows);
                m_Visibility.SetShown(m_LoanRows[i], shown);
                if (!shown)
                    continue;
                // A gap sets what is owed apart from what is on offer.
                if (i == Offers)
                    at += 10;
                Place(m_LoanRows[i], Inset, at, full, LoanHeight);
                at += LoanHeight + 6;
            }
            bool pager = loans && paged;
            m_Visibility.SetShown(m_LoansPage?.Entity, pager);
            m_Visibility.SetShown(m_LoansPrevious, pager);
            m_Visibility.SetShown(m_LoansNext, pager);
            if (pager)
            {
                at += (Owed - loanRows) * (LoanHeight + 6);
                Place(m_LoansPage?.Entity, Inset + 10, at, 300, PagerHeight);
                Place(m_LoansPrevious, Inset + full - 74, at, 32, PagerHeight);
                Place(m_LoansNext, Inset + full - 38, at, 32, PagerHeight);
                at += PagerHeight;
            }
            if (loans)
                bottom = at + 4;
            Place(m_Note?.Entity, Inset, bottom, full, 28);
            var rect = m_Panel?.GetComponent<UIRectTransformComponent>();
            if (rect != null)
                rect.SizeDelta = new Vector2(Width, bottom + 34);
        }

        private string PresentResults(IResortStateView view, (ulong Resort, ulong Owner)? book)
        {
            LedgerPeriodSummary? month = null, before = null, season = null;
            string thisMonth = "This month", lastMonth = "Last month", year = "Season";
            if (view != null && view.ClockAvailable && book is { } key)
            {
                int y = view.Date.Year;
                uint m = (uint)view.Date.Month;
                int lastYear = m == 1 ? y - 1 : y;
                uint last = m == 1 ? 12 : m - 1;
                thisMonth = FinanceText.MonthName(y, m);
                lastMonth = FinanceText.MonthName(lastYear, last);
                month = m_Periods.MonthSummary(key.Resort, key.Owner, y, m);
                before = m_Periods.MonthSummary(key.Resort, key.Owner, lastYear, last);
                // The ledger names a financial year by the year it starts in.
                if (m_Periods.Count > 0)
                {
                    int financialYear = m >= m_Periods.Row(0).FinancialYearStartMonth ? y : y - 1;
                    year = FinanceText.YearName(financialYear);
                    season = m_Periods.YearSummary(key.Resort, key.Owner, financialYear);
                }
            }
            SetText(m_Headline, FinanceText.Wrap(FinanceText.Headline(month, $"{thisMonth} so far")));
            SetText(m_Cells[0, 0], "");
            SetText(m_Cells[0, 1], thisMonth);
            SetText(m_Cells[0, 2], lastMonth);
            SetText(m_Cells[0, 3], year);
            for (int row = 1; row < Rows; ++row)
            {
                FinanceText.Line line = FinanceText.Results[row - 1];
                SetText(m_Cells[row, 0], line.Label);
                SetText(m_Cells[row, 1], Figure(line, month));
                SetText(m_Cells[row, 2], Figure(line, before));
                SetText(m_Cells[row, 3], Figure(line, season));
            }
            return FinanceText.ResultsNote;
        }

        // A period the ledger holds nothing for is a dash, not a zero.
        private static string Figure(FinanceText.Line line, LedgerPeriodSummary? period) =>
            period is LedgerPeriodSummary p ? line.Figure(p) : "-";

        private string PresentPrices(IResortStateView view)
        {
            for (int i = 0; i < Passes; ++i)
            {
                PassProductViewRow? row = Pass(i);
                long? price = m_WantedPrice[i] ?? row?.EffectivePrice;
                SetText(m_PassTitles[i], i == 0 ? "DAY PASS" : "SEASON PASS");
                SetText(m_PassValues[i], row != null && price is long shown ? FinanceText.Money(shown) : "-");
                SetText(m_PassNotes[i], row is PassProductViewRow pass ? FinanceText.PassNote(pass) : "Not sold in this world");
                SetInteractable(m_PassLess[i], row != null && price > 0);
                SetInteractable(m_PassMore[i], row != null);
            }
            BusinessDay? today = m_Days.Count > 0 && !m_Days.Row(m_Days.Count - 1).Closed ? m_Days.Row(m_Days.Count - 1) : (BusinessDay?)null;
            SetText(m_Headline, FinanceText.Wrap(FinanceText.Demand(m_Demand.Current, FinanceText.PriceAsked(m_Demand.Current, Pass(0), today), Pass(0)?.ReferencePrice)));

            ResortCalendar? calendar = view?.Calendar;
            for (int column = 0; column < DayColumns; ++column)
                SetText(m_Cells[0, column], FinanceText.DayColumns[column]);
            for (int row = 1; row < DayRows; ++row)
            {
                // Today first, then back in time: the newest change is the one being judged.
                int index = m_Days.Count - row;
                bool known = index >= 0 && calendar.HasValue;
                BusinessDay day = known ? m_Days.Row(index) : default;
                ResortDate date = known ? calendar.Value.DateOf(day.DayStart) : default;
                string news = known ? News(view, date) : null;
                for (int column = 0; column < DayColumns; ++column)
                    SetText(m_Cells[row, column], known ? FinanceText.DayCell(day, date, column, news) : "");
            }
            return m_Days.Count == 0 ? "The first day is logged once the clock runs."
                                     : "A new price applies to people who arrive after it. Compare the days before and after.";
        }

        // What was built on a day, for the row it changed.
        private static string News(IResortStateView view, ResortDate date)
        {
            string name = null;
            int more = 0;
            foreach (IBuildingView building in view.Buildings)
            {
                if (!(building.Built is ResortDate built) || built.Year != date.Year || built.Month != date.Month || built.Day != date.Day)
                    continue;
                if (name != null)
                    ++more;
                else
                    name = building.Name;
            }
            return name == null || more == 0 ? name : $"{name}, {more} more";
        }

        private string PresentLoans(long? cash, long? owed, int loanRows)
        {
            bool overdue = false;
            bool? emergency = null; // unknown until the content offers such a loan
            for (int i = 0; i < m_Loans.Count; ++i)
                overdue |= FinanceText.IsOverdue(m_Loans.Row(i));
            for (int i = 0; i < Offers; ++i)
            {
                LoanOffer offer = i < m_Offers.Length ? m_Offers[i] : null;
                m_LoanShown[i] = offer?.Key ?? 0;
                if (offer == null)
                    continue;
                long lot = DrawLot(offer);
                if (offer.Emergency)
                    emergency = emergency == true || lot > 0;
                LoanRow(i, FinanceText.LoanOffer(offer.Name, offer.Rate, offer.Term, offer.MaxPrincipal, offer.Emergency),
                        lot > 0 ? $"Borrow {FinanceText.Money(lot)}" : "Limit reached",
                        lot > 0 && (!offer.Emergency || (m_Demand.Current?.DistressStage ?? KestrelDistressStage.Healthy) != KestrelDistressStage.Healthy));
            }
            SetText(m_Headline, FinanceText.Wrap(FinanceText.Standing(m_Demand.Current, cash, owed, overdue, emergency)));
            int first = m_LoanPage * Owed;
            for (int i = 0; i < Owed; ++i)
            {
                m_LoanShown[Offers + i] = i < loanRows ? m_Loans.Row(first + i).LoanId : 0;
                if (i >= loanRows)
                    continue;
                LoanViewRow loan = m_Loans.Row(first + i);
                string name = "Loan";
                foreach (LoanOffer offer in m_Offers)
                    if (offer.Key == loan.ProductKey)
                        name = offer.Name;
                LoanRow(Offers + i, FinanceText.LoanOwed(name, loan), $"Repay {FinanceText.Money(RepayLot(loan))}", true);
            }
            SetText(m_LoansPage, loanRows == 1 ? $"Loan {first + 1} of {m_Loans.Count}" : $"Loans {first + 1} to {first + loanRows} of {m_Loans.Count}");
            SetInteractable(m_LoansPrevious, m_LoanPage > 0);
            SetInteractable(m_LoansNext, first + loanRows < m_Loans.Count);
            return m_Loans.Count == 0 ? "Each click borrows a fifth of a loan's limit." : "Repaying early saves the interest of the months left.";
        }

        private void LoanRow(int index, string text, string action, bool offered)
        {
            SetText(m_LoanTexts[index], text);
            SetText(m_LoanLabels[index], action);
            SetInteractable(m_LoanButtons[index], offered && m_Pending == 0);
        }

        private static void SetInteractable(Entity entity, bool interactable)
        {
            var button = entity?.GetComponent<UIButtonComponent>();
            if (button != null && button.Interactable != interactable)
                button.Interactable = interactable;
        }

        private void Place(Entity entity, float x, float y, float width, float height) =>
            m_Visibility.Place(entity, new Vector2(x, y), new Vector2(width, height));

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
