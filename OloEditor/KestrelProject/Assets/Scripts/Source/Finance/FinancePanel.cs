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
        private const float Width = 620;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;
        private static readonly string[] s_TabNames = { "Results", "Guests and prices", "Loans" };
        private static readonly string[] s_PassIds = { "kestrel.pass.day_pass", "kestrel.pass.season_pass" };
        // One click: a whole unit on a day pass, five on a season pass (minor units).
        private static readonly long[] s_PriceSteps = { 100, 500 };
        // Each column's authored share of the two tables, so figures stand where they did at 100 %.
        private static readonly float[] s_ResultShares = { 228, 118, 118, 124 }, s_DayShares = { 70, 48, 60, 64, 64, 58, 76, 148 };

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly KestrelLedgerPeriods m_Periods = new KestrelLedgerPeriods();
        private readonly KestrelLedgerBalances m_Balances = new KestrelLedgerBalances();
        private readonly KestrelPassProducts m_Products = new KestrelPassProducts();
        private readonly KestrelDemand m_Demand = new KestrelDemand();
        private readonly KestrelOutlook m_Outlook = new KestrelOutlook();
        private readonly KestrelLoans m_Loans = new KestrelLoans();
        private readonly KestrelBusinessDays m_Days = new KestrelBusinessDays();
        private readonly Func<IResortStateView> m_View;
        private readonly Func<(ulong Resort, ulong Owner)?> m_Book;

        private readonly PanelFrame m_Frame;
        private readonly UIImageComponent m_CloseIcon;
        private readonly Entity m_Panel, m_OpenButton, m_CloseEntity, m_TableCard, m_Chart, m_TabRule;
        private readonly string[,] m_Plain = new string[Rows, DayColumns];
        private int m_LaidLayout;
        private float m_LaidGrowth;
        private readonly ButtonClick m_Open, m_Close;
        private readonly ButtonClick[] m_TabClicks = new ButtonClick[Tabs];
        private readonly Entity[] m_TabEntities = new Entity[Tabs];
        private readonly UITextComponent[] m_TabLabels = new UITextComponent[Tabs];
        private readonly UITextComponent m_OpenLabel, m_Title, m_Subtitle, m_Headline, m_Note, m_ChartLabel;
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
        private readonly ulong[] m_LoanShown = new ulong[Offers + Owed];
        private readonly RowClicks<ulong> m_LoanPresses = new RowClicks<ulong>(Offers + Owed);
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
            m_Frame = new PanelFrame(find, m_Visibility, "Finance Panel");
            m_TabRule = find("Finance Tab Rule");
            m_CloseEntity = find("Finance Close");
            m_Close = new ButtonClick(m_CloseEntity);
            m_CloseIcon = find("Finance Close Icon")?.GetComponent<UIImageComponent>();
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
        public PanelFrame Frame => m_Frame;

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.Rule(m_TabRule?.GetComponent<UIPanelComponent>());
            KestrelChrome.IconButton(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.PlateSmall(m_Subtitle);
            KestrelChrome.Body(m_Headline);
            KestrelChrome.Small(m_Note, muted: false);
            KestrelChrome.Caps(m_ChartLabel, accent: true);
            KestrelChrome.Inset(m_TableCard?.GetComponent<UIPanelComponent>());
            foreach (Entity strip in m_Strips)
            {
                KestrelChrome.Pill(strip?.GetComponent<UIPanelComponent>(), KestrelStyle.AccentSoft, Vector4.Zero);
                var band = strip?.GetComponent<UIPanelComponent>();
                if (band != null && KestrelChrome.HasForm)
                    band.Pill = false;
            }
            for (int i = 0; i < Passes; ++i)
            {
                if (KestrelChrome.HasForm)
                {
                    // A pass as it comes off the roll.
                    KestrelChrome.Dress(m_PassCards[i]?.GetComponent<UIPanelComponent>(), UiPart.Ticket, UiPaint.Plain);
                }
                else
                {
                    KestrelChrome.Inset(m_PassCards[i]?.GetComponent<UIPanelComponent>());
                }
                KestrelChrome.Caps(m_PassTitles[i], accent: true);
                KestrelChrome.Title(m_PassValues[i]);
                KestrelChrome.Small(m_PassNotes[i], muted: false);
                foreach (Entity step in new[] { m_PassLess[i], m_PassMore[i] })
                {
                    if (KestrelChrome.HasForm)
                        KestrelChrome.Dress(step?.GetComponent<UIButtonComponent>(), UiPart.Disc, UiPaint.Plain);
                    else
                        KestrelChrome.Control(step?.GetComponent<UIButtonComponent>());
                }
                UITextComponent less = m_FindText($"Finance Pass Less Label {i}"), more = m_FindText($"Finance Pass More Label {i}");
                KestrelChrome.Strong(less);
                KestrelChrome.Strong(more);
                if (KestrelChrome.HasForm)
                {
                    foreach (var sign in new[] { less, more })
                        if (sign != null)
                            sign.Color = KestrelChrome.KnobInk;
                    // The pass is its own sheet, with its own ink.
                    foreach (var line in new[] { m_PassTitles[i], m_PassValues[i], m_PassNotes[i] })
                        if (line != null)
                            line.Color = KestrelChrome.Paint(UiPart.Ticket, UiPaint.Plain).Ink;
                }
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
            m_Stale = true;
        }

        private void StyleTabs()
        {
            for (int i = 0; i < Tabs; ++i)
            {
                if (KestrelChrome.HasForm)
                    KestrelChrome.Part(m_TabEntities[i]?.GetComponent<UIButtonComponent>(), m_TabLabels[i], UiPart.Tab, (int)m_Tab == i);
                else
                    KestrelChrome.Toggle(m_TabEntities[i]?.GetComponent<UIButtonComponent>(), m_TabLabels[i], (int)m_Tab == i);
                if (m_TabLabels[i] != null)
                    m_TabLabels[i].FontSize = KestrelChrome.BodyType;
            }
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
            if (open)
                ForgetPriceRefusals();
            m_Stale = true;
            m_Visibility.SetShown(m_Panel, open);
            if (open)
                m_Frame.Rewind();
        }

        private void Select(Tab tab)
        {
            if (m_Tab == tab)
                return;
            m_Tab = tab;
            m_Stale = true;
            m_Frame.Rewind();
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
                ulong? clicked = m_LoanPresses.Poll(i, m_LoanClicks[i], m_LoanShown[i]);
                if (clicked is ulong loan && loansOpen && i < Offers)
                    offer = loan;
                else if (clicked is ulong debt && loansOpen)
                    owed = debt;
            }
            bool previous = m_LoansPreviousClick.Poll(), next = m_LoansNextClick.Poll();
            if (loansOpen && previous != next)
                m_LoanPage += next ? 1 : -1;
            m_Frame.Update();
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
            m_Outlook.RefreshIfStale(); // published with the demand, so its version is the demand's
            m_Loans.RefreshIfStale();
            m_Days.RefreshIfStale();
            if (m_OfferRevision == GameContent.Revision)
                return;
            m_OfferRevision = GameContent.Revision;
            m_Stale = true;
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

        internal const int PassKinds = Passes;

        /// <summary>For the ticket office's own panel: what a pass is called, what it costs or will cost once the click
        /// has arrived, and a note under it. Null where the product is not known.</summary>
        internal (string Name, long Price, string Note)? PassPrice(int pass)
        {
            m_Products.RefreshIfStale();
            return Pass(pass) is PassProductViewRow row
                ? (GameContent.GetString(s_PassIds[pass], "Name"), m_WantedPrice[pass] ?? row.EffectivePrice, m_PriceRefusal[pass] ?? FinanceText.PassNote(row))
                : ((string, long, string)?)null;
        }

        // Why the last click on a pass was refused, until the next one on it or until the prices are looked at anew.
        private readonly string[] m_PriceRefusal = new string[Passes];

        internal void ForgetPriceRefusals() => Array.Clear(m_PriceRefusal, 0, Passes);

        /// <summary>Changes with everything PassPrice says.</summary>
        internal int PriceStamp
        {
            get
            {
                m_Products.RefreshIfStale();
                return (m_Products.Version, m_WantedPrice[0], m_WantedPrice[1], m_PriceRefusal[0], m_PriceRefusal[1]).GetHashCode();
            }
        }

        /// <summary>One click on - or +, from the ticket office's panel too.</summary>
        internal void StepPrice(int pass, bool more) => StepPrice(pass, more ? s_PriceSteps[pass] : -s_PriceSteps[pass]);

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
            m_PriceRefusal[pass] = null;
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
                m_PriceRefusal[pass] = m_Result;
            }
        }

        // The prices asked for while another command was on its way, also of the other pass.
        private void SendWantedPrices()
        {
            for (int pass = 0; pass < Passes && m_Pending == 0; ++pass)
            {
                if (m_WantedPrice[pass] is long wanted && Pass(pass) is PassProductViewRow row && row.EffectivePrice != wanted)
                    SendPrice(pass);
                else
                    m_WantedPrice[pass] = null;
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
            m_Products.Refresh();
            if (pass >= 0)
            {
                // Clicks made on it while it was queued go with it when it is refused.
                bool applied = status == CommandStatus.Applied;
                m_PriceRefusal[pass] = applied ? null : m_Result;
                if (!applied)
                    m_WantedPrice[pass] = null;
            }
            SendWantedPrices();
        }

        private void Present()
        {
            IResortStateView view = m_View();
            var state = (m_Tab, m_Periods.Version, m_Products.Version, m_Demand.Version, m_Loans.Version, m_Days.Version, view?.Revision ?? 0, m_Result,
                         m_Pending, (m_WantedPrice[0] ?? -1) * 31 + (m_WantedPrice[1] ?? -1), m_LoanPage);
            if (!m_Stale && state.Equals(m_Presented) && m_LaidLayout == HudLayout.Revision && Math.Abs(m_LaidGrowth - UiText.Growth) < 0.001f)
                return;
            m_Presented = state;
            m_Stale = false;
            // The last page can empty when a loan is paid off.
            m_LoanPage = Math.Max(0, Math.Min(m_LoanPage, (m_Loans.Count - 1) / Owed));
            int loanRows = Math.Min(Owed, m_Loans.Count - m_LoanPage * Owed);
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
            Layout(loanRows, m_Loans.Count > Owed);
        }

        private const float LoanHeight = 38, PagerHeight = 22;

        // Title and tabs stay, what a tab holds scrolls, and what the panel has to say about it stays
        // below. Every part takes the height its words need at the player's text size.
        private void Layout(int loanRows, bool paged)
        {
            m_LaidLayout = HudLayout.Revision;
            m_LaidGrowth = UiText.Growth;
            bool results = m_Tab == Tab.Results, prices = m_Tab == Tab.Prices, loans = m_Tab == Tab.Loans, form = KestrelChrome.HasForm;
            float g = UiText.Growth, left = form ? HudLayout.RailRight + KestrelChrome.Px(24) : Math.Max(HudLayout.RailRight + KestrelStyle.PanelGap, 0);
            float widest = HudLayout.Canvas.X - left - HudLayout.Margin - (form ? KestrelChrome.Px(14) : 0);
            float width = Math.Min((form ? 700 : Width) * g, widest), pad = form ? PanelFrame.Pad : 12, full = width - 2 * pad;
            float y = m_Frame.Head(width, null, m_Title, m_Subtitle, m_CloseEntity, KestrelChrome.CloseSize, "funds");
            KestrelChrome.FitIcon(m_CloseIcon, KestrelChrome.CloseSize, g);
            y += LayTabs(pad, y, full, form) + (form ? KestrelChrome.Px(12) : 6);

            foreach (Entity part in m_PassCards)
                m_Visibility.SetShown(part, prices);
            m_Visibility.SetShown(m_Chart, prices);
            m_Visibility.SetShown(m_ChartLabel?.Entity, prices);
            m_Visibility.SetShown(m_TableCard, !loans);
            for (int i = 0; i < Totals; ++i)
                m_Visibility.SetShown(m_Strips[i], results);

            float at = 0;
            if (prices)
                at += LayPasses(pad, full, g) + 6;
            float headline = UiText.Wrap(m_Headline, full, UiText.Growth < 1.05f && !form ? prices ? 60 : 48 : 0);
            Place(m_Headline?.Entity, pad, at, full, headline);
            at += headline + 4;
            if (prices)
            {
                float caps = UiText.Line(m_ChartLabel, 14);
                Place(m_ChartLabel?.Entity, pad + 4, at, full - 8, caps);
                Place(m_Chart, pad, at + caps + 2, full, 66 * Math.Min(g, 1.6f));
                at += caps + 2 + 66 * Math.Min(g, 1.6f) + 8;
            }
            if (loans)
            {
                foreach (UITextComponent cell in m_Cells)
                    m_Visibility.SetShown(cell?.Entity, false);
            }
            else
            {
                float table = LayTable(results, pad + 10, at + 4, full - 20);
                Place(m_TableCard, pad, at, full, table + 8);
                at += table + 8;
            }
            at = LayLoans(loans, loanRows, paged, pad, at, full, g);

            float note = UiText.Wrap(m_Note, full - (form ? KestrelChrome.Px(28) : 0), 28), foot = 4 + note + (form ? KestrelChrome.Px(22) : 6);
            float top = form ? HudLayout.LeftTop : Math.Max(48, HudLayout.LeftTop - 4);
            // Results are the longest table in the game: the panel takes the whole height, and the feed waits.
            float across = form ? left : Math.Max(left, Math.Min(372, HudLayout.Canvas.X - HudLayout.Margin - width));
            float room = HudLayout.Canvas.Y - (across < HudLayout.CornerRight ? HudLayout.CornerBand : HudLayout.Margin) - top;
            float end = m_Frame.Fit(y, at, foot, room);
            Place(m_Note?.Entity, pad + (form ? KestrelChrome.Px(28) : 0), end + 4, full - (form ? KestrelChrome.Px(28) : 0), note);
            m_Frame.MoveTo(across, top);
        }

        private float LayTabs(float x, float y, float full, bool form)
        {
            float need = 0, line = 0;
            foreach (UITextComponent label in m_TabLabels)
            {
                need = Math.Max(need, UiText.Width(label) + (form ? KestrelChrome.Px(30) : 16));
                line = Math.Max(line, UiText.Line(label));
            }
            const float gap = 6;
            float authored = form ? need : Math.Max(136, need);
            int columns = authored * Tabs + gap * (Tabs - 1) <= full ? Tabs : 1;
            float tab = columns == 1 ? full : authored, height = Math.Max(24, line + (form ? KestrelChrome.Px(14) : 8));
            for (int i = 0; i < Tabs; ++i)
            {
                Place(m_TabEntities[i], x + i % columns * (tab + gap), y + i / columns * (height + 3), tab, height);
                Place(m_TabLabels[i]?.Entity, 0, 0, tab, height);
            }
            float total = (Tabs + columns - 1) / columns * (height + 3) - 3;
            m_Visibility.SetShown(m_TabRule, form);
            if (!form)
                return total;
            Place(m_TabRule, x, y + total - 1, full, KestrelChrome.RuleHeight);
            return total + KestrelChrome.RuleHeight;
        }

        // The two passes side by side, or below each other: name, price between its two buttons, and what
        // it usually costs and sold.
        private float LayPasses(float x, float full, float g)
        {
            float step = Math.Max(24, UiText.Line(m_PassTitles[0]) * 0.9f) * Math.Max(1, g * 0.9f), value = 0, title = 0;
            step = Math.Min(step, 26 * g);
            for (int i = 0; i < Passes; ++i)
            {
                value = Math.Max(value, UiText.Width(m_PassValues[i]));
                title = Math.Max(title, UiText.Width(m_PassTitles[i]));
            }
            value = Math.Max(56 * g, value + 8);
            float controls = Math.Max(2 * step + value + 4, title), note = 154;
            bool form = KestrelChrome.HasForm;
            float padX = form ? KestrelChrome.Px(28) : 10, need = padX * 2 + controls + 12 + note * Math.Min(g, 1.5f);
            int columns = need * 2 + 8 <= full ? 2 : 1;
            float card = (full - 8 * (columns - 1)) / columns;
            bool beside = need <= card;
            float noteWidth = beside ? card - 2 * padX - controls - 12 : card - 2 * padX, tallest = 60;
            float titleLine = UiText.Line(m_PassTitles[0], 16);
            for (int i = 0; i < Passes; ++i)
            {
                float words = UiText.Wrap(m_PassNotes[i], noteWidth), left = 4 + titleLine + 4 + step + 8;
                tallest = Math.Max(tallest, beside ? Math.Max(left, words + 12) : left + words + 4);
            }
            for (int i = 0; i < Passes; ++i)
            {
                float top = beside ? Math.Max(4, (tallest - titleLine - step - 4) * 0.5f) : 6, y = top + titleLine + 4;
                Place(m_PassCards[i], x + i % columns * (card + 8), i / columns * (tallest + 6), card, tallest);
                Place(m_PassTitles[i]?.Entity, padX, top, controls, titleLine);
                Place(m_PassLess[i], padX, y, step, step);
                Place(m_PassMore[i], padX + step + value + 4, y, step, step);
                Place(m_PassValues[i]?.Entity, padX + step + 2, y, value, step);
                foreach (string name in new[] { "Less", "More" })
                    Place(m_FindText($"Finance Pass {name} Label {i}")?.Entity, 0, 0, step, step);
                float words = UiText.Measure(m_PassNotes[i], noteWidth).Y;
                Place(m_PassNotes[i]?.Entity, beside ? padX + controls + 12 : padX, beside ? (tallest - words) * 0.5f : y + step + 6, noteWidth, Math.Max(words, 1));
            }
            return (Passes + columns - 1) / columns * (tallest + 6) - 6;
        }

        // Names on the left, figures lined up on the right. Where the figures no longer fit beside each
        // other, every row becomes its name over its figures, each with its column's name before it.
        private float LayTable(bool results, float x, float y, float width)
        {
            int rows = results ? Rows : DayRows, columns = results ? ResultColumns : DayColumns;
            float[] shares = results ? s_ResultShares : s_DayShares;
            float authored = 0, needed = 0;
            foreach (float share in shares)
                authored += share;
            var need = new float[columns];
            for (int row = 0; row < Rows; ++row)
                for (int column = 0; column < ColumnsOf(row); ++column)
                {
                    UITextComponent cell = m_Cells[row, column];
                    bool shown = row < rows && column < columns;
                    m_Visibility.SetShown(cell?.Entity, shown);
                    if (cell == null || !shown)
                        continue;
                    SetText(cell, m_Plain[row, column] ?? "");
                    if (cell.WordWrap)
                        cell.WordWrap = false;
                    bool total = results && row > 0 && FinanceText.Results[row - 1].Total;
                    if (row == 0)
                        KestrelChrome.Small(cell, muted: true);
                    else if (total)
                        KestrelChrome.Strong(cell);
                    else
                        KestrelChrome.Body(cell);
                    need[column] = Math.Max(need[column], UiText.Width(cell) + 8);
                }
            foreach (float n in need)
                needed += n;
            float pitch = Math.Max(18, UiText.Line(m_Cells[1, 0]) + (KestrelChrome.HasForm ? KestrelChrome.Px(4) : 0));
            if (needed <= width)
            {
                // The authored shares, widened where a column needs more, and the slack given to the first.
                var wide = new float[columns];
                float used = 0;
                for (int column = 0; column < columns; ++column)
                    used += wide[column] = Math.Max(need[column], shares[column] / authored * width);
                for (int column = 0; column < columns && used > width; ++column)
                {
                    float give = Math.Min(used - width, wide[column] - need[column]);
                    wide[column] -= give;
                    used -= give;
                }
                int strip = 0;
                for (int row = 0; row < rows; ++row)
                {
                    float top = y + row * pitch, at = x;
                    if (results && row > 0 && FinanceText.Results[row - 1].Total && strip < Totals)
                        Place(m_Strips[strip++], x - 6, top, width + 12, pitch);
                    for (int column = 0; column < columns; ++column)
                    {
                        bool named = column == 0 || (!results && column == DayColumns - 1);
                        m_Cells[row, column].Alignment = named ? 3 : 5;
                        Place(m_Cells[row, column].Entity, at + (named && column > 0 ? 8 : 0), top, wide[column] - (named && column > 0 ? 8 : 0), pitch);
                        at += wide[column];
                    }
                }
                return rows * pitch;
            }

            float below = y;
            int band = 0;
            for (int column = 0; column < columns; ++column)
                m_Visibility.SetShown(m_Cells[0, column]?.Entity, false);
            for (int row = 1; row < rows; ++row)
            {
                float start = below, at = 0;
                bool any = false;
                for (int column = 0; column < columns; ++column)
                {
                    UITextComponent cell = m_Cells[row, column];
                    string value = m_Plain[row, column] ?? "";
                    m_Visibility.SetShown(cell.Entity, value.Length > 0);
                    if (value.Length == 0)
                        continue;
                    any = true;
                    if (column > 0)
                        SetText(cell, $"{m_Plain[0, column]} {value}");
                    cell.Alignment = 3;
                    cell.WordWrap = true;
                    Vector2 size = UiText.Measure(cell, width);
                    // The name has its own line; the figures follow, as many to a line as fit.
                    if (column == 1 || (at > 0 && at + size.X > width))
                    {
                        below += pitch;
                        at = 0;
                    }
                    Place(cell.Entity, x + at, below, Math.Min(size.X + 1, width), Math.Max(pitch, size.Y));
                    if (size.Y > pitch * 1.5f)
                        below += size.Y - pitch;
                    at += size.X + 14;
                }
                if (!any)
                    continue;
                below += pitch;
                if (results && FinanceText.Results[row - 1].Total && band < Totals)
                    Place(m_Strips[band++], x - 6, start, width + 12, below - start);
                below += 4;
            }
            return below - y;
        }

        private float LayLoans(bool loans, int loanRows, bool paged, float x, float at, float full, float g)
        {
            float action = 0, line = 0;
            foreach (UITextComponent label in m_LoanLabels)
            {
                action = Math.Max(action, UiText.Width(label) + 20);
                line = Math.Max(line, UiText.Line(label));
            }
            action = Math.Max(120, action);
            float button = Math.Max(24, line + (KestrelChrome.HasForm ? KestrelChrome.Px(14) : 8)), first = 0;
            bool beside = full - action - 30 > 220 * Math.Min(g, 1.6f);
            float text = beside ? full - action - 28 : full - 20;
            for (int i = 0; i < Offers + Owed; ++i)
            {
                bool shown = loans && (i < Offers ? i < m_Offers.Length : i - Offers < loanRows);
                m_Visibility.SetShown(m_LoanRows[i], shown);
                if (!shown)
                    continue;
                // A gap sets what is owed apart from what is on offer.
                if (i == Offers)
                    at += 10;
                float words = UiText.Wrap(m_LoanTexts[i], text), height = beside ? Math.Max(LoanHeight, Math.Max(words, button) + 8) : words + button + 14;
                Place(m_LoanRows[i], x, at, full, height);
                Place(m_LoanTexts[i]?.Entity, 10, beside ? 0 : 4, text, beside ? height : words);
                Place(m_LoanButtons[i], beside ? full - action - 8 : 10, beside ? (height - button) * 0.5f : words + 8, action, button);
                Place(m_LoanLabels[i]?.Entity, 0, 0, action, button);
                first = first > 0 || i < Offers ? first : height;
                at += height + 6;
            }
            bool pager = loans && paged;
            m_Visibility.SetShown(m_LoansPage?.Entity, pager);
            m_Visibility.SetShown(m_LoansPrevious, pager);
            m_Visibility.SetShown(m_LoansNext, pager);
            if (!pager)
                return at;
            // The first page's rows stand on every page, so the pager stays under the pointer.
            at += (Owed - loanRows) * ((first > 0 ? first : LoanHeight) + 6);
            float tall = Math.Max(PagerHeight, UiText.Line(m_LoansPage) + 6), step = 32 * Math.Min(g, 2);
            Place(m_LoansPage?.Entity, x + 10, at, full - 2 * step - 24, tall);
            Place(m_LoansPrevious, x + full - 2 * step - 10, at, step, tall);
            Place(m_LoansNext, x + full - step - 6, at, step, tall);
            foreach (string name in new[] { "Previous", "Next" })
                Place(m_FindText($"Finance Loans {name} Label")?.Entity, 0, 0, step, tall);
            return at + tall;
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
            SetText(m_Headline, FinanceText.Headline(month, $"{thisMonth} so far"));
            Fill(0, 0, "");
            Fill(0, 1, thisMonth);
            Fill(0, 2, lastMonth);
            Fill(0, 3, year);
            for (int row = 1; row < Rows; ++row)
            {
                FinanceText.Line line = FinanceText.Results[row - 1];
                Fill(row, 0, line.Label);
                Fill(row, 1, Figure(line, month));
                Fill(row, 2, Figure(line, before));
                Fill(row, 3, Figure(line, season));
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
            string demand = FinanceText.Demand(m_Demand.Current, FinanceText.PriceAsked(m_Demand.Current, Pass(0), today), Pass(0)?.ReferencePrice, ProblemList.NobodyReachesALift(view));
            string word = FinanceText.WordOfMouth(m_Outlook.KnownBasisPoints, m_Outlook.KnownChange, m_Outlook.GuestsWhoTold, m_Outlook.TopComplaint, m_Outlook.TopComplaintGuests);
            SetText(m_Headline, m_Demand.Current?.Present == true ? $"{demand}\n{word}" : demand);

            ResortCalendar? calendar = view?.Calendar;
            for (int column = 0; column < DayColumns; ++column)
                Fill(0, column, FinanceText.DayColumns[column]);
            for (int row = 1; row < DayRows; ++row)
            {
                // Today first, then back in time: the newest change is the one being judged.
                int index = m_Days.Count - row;
                bool known = index >= 0 && calendar.HasValue;
                BusinessDay day = known ? m_Days.Row(index) : default;
                ResortDate date = known ? calendar.Value.DateOf(day.DayStart) : default;
                string news = known ? News(view, date) : null;
                for (int column = 0; column < DayColumns; ++column)
                    Fill(row, column, known ? FinanceText.DayCell(day, date, column, news) : "");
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
            SetText(m_Headline, FinanceText.Standing(m_Demand.Current, cash, owed, overdue, emergency));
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

        // What a cell says; the layout decides whether its column's name goes with it.
        private void Fill(int row, int column, string value) => m_Plain[row, column] = value;

        private void SetInteractable(Entity entity, bool interactable)
        {
            var button = entity?.GetComponent<UIButtonComponent>();
            if (button == null || button.Interactable == interactable)
                return;
            button.Interactable = interactable;
            if (!KestrelChrome.HasForm)
                return;
            // A theme with a form paints what cannot be used now grey, rim and all.
            bool step = Array.IndexOf(m_PassLess, entity) >= 0 || Array.IndexOf(m_PassMore, entity) >= 0;
            KestrelChrome.Dress(button, step ? UiPart.Disc : UiPart.Button, UiPaint.Plain);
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
