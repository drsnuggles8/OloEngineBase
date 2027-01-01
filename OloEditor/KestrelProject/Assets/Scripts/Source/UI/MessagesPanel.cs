using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What a message is about: its icon.</summary>
    public enum MessageTopic
    {
        Lift,
        Piste,
        Snow,
        Money,
        Guests,
        Patrol,
        Weather,
        Building,
        Research,
        /// <summary>The clock itself: a refused speed or advance.</summary>
        Clock
    }

    /// <summary>How serious a message is: the shape and the colour of its sign.</summary>
    public enum MessageLevel
    {
        /// <summary>A green ring.</summary>
        Good,
        /// <summary>A blue ring.</summary>
        Note,
        /// <summary>A yellow diamond.</summary>
        Warning,
        /// <summary>A red triangle with an exclamation mark.</summary>
        Serious
    }

    /// <summary>A message as the player reads it: one short line with its sign and its time, and more under it.</summary>
    internal static class MessageText
    {
        public static MessageLevel LevelOf(NotificationKind kind) => kind switch
        {
            NotificationKind.Good => MessageLevel.Good,
            NotificationKind.Warning => MessageLevel.Warning,
            NotificationKind.Problem => MessageLevel.Serious,
            _ => MessageLevel.Note
        };

        public static string IconOf(MessageTopic topic) => topic switch
        {
            MessageTopic.Lift => "chair",
            MessageTopic.Piste => "flag",
            MessageTopic.Snow => "snow",
            MessageTopic.Money => "money",
            MessageTopic.Guests => "figure",
            MessageTopic.Patrol => "cross",
            MessageTopic.Weather => "clear",
            MessageTopic.Building => "building",
            MessageTopic.Research => "research",
            _ => "clock"
        };

        /// <summary>The time of one from today, the date before it of any other: "1 Nov 08:32", with the year of another year.</summary>
        public static string When(ResortDate when, ResortDate today)
        {
            string time = HudFormat.Time(when);
            if (when.Year == today.Year && when.Month == today.Month && when.Day == today.Day)
                return time;
            return when.Year == today.Year ? $"{HudFormat.DayAndMonth(when)} {time}" : $"{HudFormat.DayAndMonth(when)} {when.Year} {time}";
        }

        /// <summary>The first sentence, without its full stop: the line that is always shown.</summary>
        /// <param name="names">Of the things it is about: a full stop inside one ends no sentence.</param>
        public static string Head(string text, IReadOnlyList<string> names = null)
        {
            int end = SentenceEnd(text, names);
            return end < 0 ? text.TrimEnd('.') : text.Substring(0, end);
        }

        // Where the first full stop with something behind it stands, or -1. The one in "St. Anton" or "Dr. Huber"
        // is part of a name (#2286).
        private static int SentenceEnd(string text, IReadOnlyList<string> names)
        {
            for (int end = text.IndexOf(". ", StringComparison.Ordinal); end >= 0; end = text.IndexOf(". ", end + 1, StringComparison.Ordinal))
            {
                int start = end;
                while (start > 0 && char.IsLetter(text[start - 1]))
                    --start;
                bool shortened = end - start >= 2 && end - start <= 3 && char.IsUpper(text[start]) && char.IsLower(text[end - 1]);
                if (!shortened && !IsInside(text, end, names))
                    return end;
            }
            return -1;
        }

        private static bool IsInside(string text, int at, IReadOnlyList<string> names)
        {
            foreach (string name in names ?? Array.Empty<string>())
            {
                if (string.IsNullOrEmpty(name))
                    continue;
                // The last letter of a name is no place inside it: "Berg." ends a sentence after all.
                for (int from = text.IndexOf(name, StringComparison.Ordinal); from >= 0 && from <= at; from = text.IndexOf(name, from + 1, StringComparison.Ordinal))
                    if (at < from + name.Length - 1)
                        return true;
            }
            return false;
        }

        /// <summary>A text with one name in place of another; "Lift #1" is not part of "Lift #12".</summary>
        public static string Renamed(string text, string from, string to)
        {
            if (string.IsNullOrEmpty(text) || string.IsNullOrEmpty(from))
                return text;
            for (int at = text.IndexOf(from, StringComparison.Ordinal); at >= 0;)
            {
                int end = at + from.Length;
                bool whole = (at == 0 || !char.IsLetterOrDigit(text[at - 1])) && (end == text.Length || !char.IsLetterOrDigit(text[end]));
                if (whole)
                    text = text.Substring(0, at) + to + text.Substring(end);
                int next = whole ? at + to.Length : end;
                at = next >= text.Length ? -1 : text.IndexOf(from, next, StringComparison.Ordinal);
            }
            return text;
        }

        /// <summary>What comes after it.</summary>
        public static string Rest(string text, IReadOnlyList<string> names = null)
        {
            int end = SentenceEnd(text, names);
            return end < 0 ? "" : text.Substring(end + 2);
        }

        /// <summary>What a problem is about: by its cause where that says it, else by the thing it is wrong with.</summary>
        public static MessageTopic TopicOf(ResortProblem problem, IResortStateView view)
        {
            switch (problem.Cause)
            {
                case ProblemList.NoSnow:
                case ProblemList.NotGroomed:
                case ProblemList.NoSnowMade:
                    return MessageTopic.Snow;
                case ProblemList.SweepPending:
                case ProblemList.WayHeld:
                case ProblemList.Unswept:
                case ProblemList.SkierHurt:
                    return MessageTopic.Patrol;
                case ProblemList.GuestTrouble:
                case ProblemList.GuestsHungry:
                case ProblemList.GuestsCold:
                case NobodyComes.Cause:
                    return MessageTopic.Guests;
                case ProblemList.Debt:
                case ProblemList.MoneyRunsOut:
                    return MessageTopic.Money;
            }
            return problem.Lift >= 0 ? MessageTopic.Lift : TopicOf(problem.Building, view);
        }

        public static MessageTopic TopicOf(ulong thing, IResortStateView view) =>
            view is IDemandView game && game.IsLift(thing) ? MessageTopic.Lift
            : view is IDemandView network && network.IsPiste(thing) ? MessageTopic.Piste : MessageTopic.Building;
    }

    /// <summary>The messages at the upper left, under the readouts (#2288, #2307): a line each, the newest on top, with the sign of what it is
    /// about. Resting the pointer on one opens it, and it stays open until the pointer leaves them all, so that nothing
    /// moves away under the pointer. Older ones are behind the bell. Beside a panel that stands
    /// in their place they start right of it, and wait where that leaves no room.</summary>
    internal sealed class MessagesPanel
    {
        /// <summary>The lines the scene has; <see cref="Newest"/> of them are shown until the bell is pressed.</summary>
        internal const int Rows = 10, Newest = 5;
        private const float RestSeconds = 0.15f, LeaveSeconds = 0.35f;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly NotificationFeed m_Feed = new NotificationFeed(Newest);
        private readonly Entity m_Root, m_Bell, m_Back, m_Clear;
        private readonly UIRectTransformComponent m_Rect;
        private readonly UIImageComponent m_BellIcon;
        private readonly UITextComponent m_BellLabel, m_BackLabel, m_ClearLabel;
        private readonly ButtonClick m_BellClick, m_BackClick, m_ClearClick;
        private readonly Entity[] m_Row = new Entity[Rows], m_Sign = new Entity[Rows], m_Bang = new Entity[Rows], m_Show = new Entity[Rows], m_Dismiss = new Entity[Rows];
        private readonly UIButtonComponent[] m_RowButton = new UIButtonComponent[Rows], m_DismissButton = new UIButtonComponent[Rows];
        private readonly UIImageComponent[] m_Icon = new UIImageComponent[Rows], m_DismissIcon = new UIImageComponent[Rows];
        private readonly UITextComponent[] m_BangText = new UITextComponent[Rows], m_Head = new UITextComponent[Rows], m_When = new UITextComponent[Rows],
                                           m_More = new UITextComponent[Rows], m_ShowLabel = new UITextComponent[Rows];
        private readonly ButtonClick[] m_RowClicks = new ButtonClick[Rows], m_ShowClicks = new ButtonClick[Rows], m_DismissClicks = new ButtonClick[Rows];
        // By message: a new one moves the rows down, also while the button is held on one.
        private readonly RowClicks<int> m_Presses = new RowClicks<int>(Rows);
        private readonly bool[] m_OnCross = new bool[Rows];

        private readonly List<ResortNotification> m_Listed = new List<ResortNotification>();
        private readonly HashSet<int> m_Open = new HashSet<int>();
        private IReadOnlyList<ResortNotification> m_All = Array.Empty<ResortNotification>();
        private int m_From = Latest; // how many are newer than the first one shown, or Latest for the unread ones
        private const int Latest = -1;
        private int m_Shown;     // rows on the screen
        private int? m_Pointed;  // the row the pointer rests on
        private float m_Rested, m_Left;
        private int m_Revision = 1;
        private (int Revision, Vector4 Room, int Layout, float Growth, int Style) m_Laid;

        public MessagesPanel(Func<string, Entity> find)
        {
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_Root = find("HUD Feed");
            m_Rect = m_Root?.GetComponent<UIRectTransformComponent>();
            m_Bell = find("Feed Bell");
            m_BellClick = new ButtonClick(m_Bell);
            m_BellIcon = find("Feed Bell Icon")?.GetComponent<UIImageComponent>();
            m_BellLabel = Text("Feed Bell Label");
            m_Back = find("Feed Newest");
            m_BackClick = new ButtonClick(m_Back);
            m_BackLabel = Text("Feed Newest Label");
            m_Clear = find("Feed Clear");
            m_ClearClick = new ButtonClick(m_Clear);
            m_ClearLabel = Text("Feed Clear Label");
            for (int i = 0; i < Rows; ++i)
            {
                m_Row[i] = find($"Feed Row {i}");
                m_RowButton[i] = m_Row[i]?.GetComponent<UIButtonComponent>();
                m_RowClicks[i] = new ButtonClick(m_Row[i]);
                m_Sign[i] = find($"Feed Badge {i}");
                m_Icon[i] = find($"Feed Icon {i}")?.GetComponent<UIImageComponent>();
                m_Bang[i] = find($"Feed Bang {i}");
                m_BangText[i] = Text($"Feed Bang Text {i}");
                m_Head[i] = Text($"Feed Text {i}");
                m_When[i] = Text($"Feed When {i}");
                m_More[i] = Text($"Feed More {i}");
                m_Show[i] = find($"Feed Show {i}");
                m_ShowLabel[i] = Text($"Feed Show Label {i}");
                m_ShowClicks[i] = new ButtonClick(m_Show[i]);
                m_Dismiss[i] = find($"Feed Dismiss {i}");
                m_DismissButton[i] = m_Dismiss[i]?.GetComponent<UIButtonComponent>();
                m_DismissIcon[i] = find($"Feed Dismiss Icon {i}")?.GetComponent<UIImageComponent>();
                m_DismissClicks[i] = new ButtonClick(m_Dismiss[i]);
                SetText(m_BangText[i], "!");
                SetText(m_ShowLabel[i], "Show");
                m_Visibility.SetShown(m_Row[i], false);
            }
            SetText(m_BackLabel, "Newest");
            SetText(m_ClearLabel, "Clear all");
            m_Visibility.SetShown(m_Bell, false);
            m_Visibility.SetShown(m_Back, false);
            m_Visibility.SetShown(m_Clear, false);
        }

        /// <summary>Whether older messages are shown.</summary>
        public bool ShowsOlder => m_From != Latest;
        /// <summary>Another value whenever Present has to run again without a new message.</summary>
        public (int Dismissed, int From) State => (m_Feed.DismissedCount, m_From);

        public void ShowNewest()
        {
            if (m_From == Latest)
                return;
            m_From = Latest;
            m_Open.Clear();
        }

        /// <summary>The bell pressed: the next page of all messages.</summary>
        internal void ShowOlder()
        {
            // By what had room, so that none is skipped.
            m_From = m_From == Latest ? 0 : Older() > 0 ? m_From + m_Shown : Latest;
            m_Open.Clear();
        }

        public void ApplyStyle()
        {
            for (int i = 0; i < Rows; ++i)
            {
                KestrelChrome.Plate(m_RowButton[i]);
                KestrelChrome.Strong(m_Head[i]);
                KestrelChrome.Small(m_When[i]);
                KestrelChrome.Small(m_More[i], muted: false);
                KestrelChrome.Control(m_Show[i]?.GetComponent<UIButtonComponent>());
                KestrelChrome.Small(m_ShowLabel[i], muted: false);
                KestrelChrome.IconButton(m_DismissButton[i]);
                KestrelChrome.Icon(m_DismissIcon[i], "close", KestrelChrome.KnobInk);
                KestrelChrome.Bang(m_Bang[i]?.GetComponent<UIPanelComponent>(), m_BangText[i]);
            }
            foreach (Entity button in new[] { m_Bell, m_Back, m_Clear })
                KestrelChrome.Plate(button?.GetComponent<UIButtonComponent>());
            KestrelChrome.Strong(m_BellLabel);
            KestrelChrome.Strong(m_BackLabel);
            KestrelChrome.Strong(m_ClearLabel);
            KestrelChrome.Icon(m_BellIcon, "bell", KestrelStyle.Text);
            ++m_Revision;
        }

        /// <summary>Once per frame: the clicks and the pointer. The message the player wants to see the place of or
        /// has done with, or null.</summary>
        /// <param name="keyed">The key that opens the newest was pressed.</param>
        public int? Update(float dt, bool keyed)
        {
            if (m_BellClick.Poll())
                ShowOlder();
            if (m_BackClick.Poll())
                ShowNewest();
            if (m_ClearClick.Poll())
                DismissAll();
            int? opened = null, pointed = null, dismissed = null;
            for (int i = 0; i < Rows; ++i)
            {
                int? shown = i < m_Shown && i < m_Listed.Count ? m_Listed[i].Id : (int?)null;
                bool closes = m_DismissClicks[i].Poll(), opens = m_RowClicks[i].Poll() | m_ShowClicks[i].Poll();
                var (gone, seen) = Press(m_Presses, m_OnCross, i, m_DismissClicks[i].IsPressed, m_RowClicks[i].IsPressed || m_ShowClicks[i].IsPressed,
                                         Input.IsMouseButtonDown(0), closes, opens, shown);
                dismissed = gone ?? dismissed;
                opened = seen ?? opened;
                bool overRow = m_RowButton[i] != null && (m_RowButton[i].State == 1 || m_RowButton[i].State == 2);
                bool overDismiss = m_DismissButton[i] != null && (m_DismissButton[i].State == 1 || m_DismissButton[i].State == 2);
                if (shown.HasValue && (overRow || overDismiss))
                    pointed = shown;
            }
            if (dismissed is int one)
                Dismiss(one);
            if (keyed && m_From == Latest && m_Listed.Count > 0)
                opened = opened ?? m_Listed[0].Id;
            Point(dt, pointed);
            // One nobody could see has not been read.
            m_Feed.Tick(m_From == Latest && pointed == null ? dt : 0, m_Shown);
            return opened;
        }

        /// <summary>One press on a line is for one message, the one that stood there when it began, and for one thing: begun on
        /// the cross it clears, begun beside it it opens.</summary>
        internal static (int? Dismissed, int? Opened) Press(RowClicks<int> presses, bool[] onCross, int row, bool cross, bool line,
                                                            bool mouseDown, bool closes, bool opens, int? shown)
        {
            if (!presses.IsHeld(row))
                onCross[row] = cross;
            bool pressed = cross || line;
            int? message = presses.Note(row, pressed, presses.IsHeld(row) && !pressed && mouseDown, onCross[row] ? closes : opens, shown);
            return onCross[row] ? (message, (int?)null) : ((int?)null, message);
        }

        internal void Point(float dt, int? pointed)
        {
            m_Rested = pointed.HasValue && pointed == m_Pointed ? m_Rested + dt : 0;
            m_Pointed = pointed;
            m_Left = pointed.HasValue ? 0 : m_Left + dt;
            if (pointed is int row && m_Rested >= RestSeconds && m_Open.Add(row))
                ++m_Revision;
            else if (m_Open.Count > 0 && m_Left >= LeaveSeconds)
            {
                m_Open.Clear();
                ++m_Revision;
            }
        }

        public void Dismiss(int id)
        {
            m_Feed.Dismiss(id);
            m_Open.Remove(id);
        }

        public void DismissAll()
        {
            m_Feed.DismissAll(m_All);
            m_From = Latest;
            m_Open.Clear();
            ++m_Revision;
        }

        // How many the bell has: all but those on the screen, or those older than them.
        private int Older() => Math.Max(0, m_All.Count - Math.Max(0, m_From) - Math.Min(m_Listed.Count, m_Shown));

        private void List()
        {
            m_Listed.Clear();
            if (m_From >= m_All.Count)
                m_From = Latest;
            if (m_From == Latest)
                m_Listed.AddRange(m_Feed.Visible);
            for (int i = 0; m_From != Latest && i < Rows; ++i)
            {
                int at = m_All.Count - 1 - m_From - i;
                if (at >= 0)
                    m_Listed.Add(m_All[at]);
            }
            ++m_Revision;
        }

        /// <summary>Fills the lines; Lay puts them on the screen.</summary>
        public void Present(IReadOnlyList<ResortNotification> all, ResortDate today)
        {
            m_All = all;
            m_Feed.Update(all);
            List();
            for (int i = 0; i < m_Listed.Count; ++i)
            {
                ResortNotification message = m_Listed[i];
                SetText(m_Head[i], message.Head);
                SetText(m_When[i], MessageText.When(message.When, today));
                SetText(m_More[i], message.More);
                MessageLevel level = MessageText.LevelOf(message.Kind);
                KestrelChrome.MessageSign(m_Sign[i]?.GetComponent<UIPanelComponent>(), m_Icon[i], MessageText.IconOf(message.Topic), level);
                m_Visibility.SetShown(m_Bang[i], level == MessageLevel.Serious);
            }
        }

        private bool IsOpen(ResortNotification message) => message.More.Length > 0 && m_Open.Contains(message.Id);

        /// <summary>Narrower than this no message is shown.</summary>
        public static float LeastWidth => KestrelChrome.Px(200) * Math.Min(UiText.Growth, 1.5f);

        /// <summary>Lays the lines out from the upper left corner of <paramref name="room"/> (left, top, right, bottom on
        /// the canvas) down. Where the room is, is decided in one place: KestrelHud.RoomForMessages.</summary>
        public void Lay(Vector4 room)
        {
            if (m_Rect == null)
                return;
            var key = (m_Revision, room, HudLayout.Revision, UiText.Growth, KestrelStyle.Version);
            if (key.Equals(m_Laid))
                return;
            m_Laid = key;

            float g = UiText.Growth, width = Math.Min(HudLayout.Grow(KestrelChrome.Px(340), 0.4f), room.Z - room.X);
            float tall = Math.Min(room.W - room.Y, HudLayout.Canvas.Y * (ShowsOlder ? 0.7f : 0.5f)), gap = KestrelChrome.Px(6);
            float bell = UiText.Line(m_BellLabel) + KestrelChrome.Px(12), y = 0, foot = FootHeight(width, bell);
            bool fits = width >= LeastWidth;
            m_Shown = 0;
            for (int i = 0; i < Rows; ++i)
            {
                bool on = fits && i == m_Shown && i < m_Listed.Count;
                float height = on ? LayRow(i, y, width, g) : 0;
                // The bell stands below them.
                on &= y + height <= tall - foot - gap;
                m_Visibility.SetShown(m_Row[i], on);
                if (!on)
                    continue;
                ++m_Shown;
                y += height + gap;
            }
            y += LayFoot(y, width, bell, fits && m_All.Count > 0 && y + foot <= tall);
            var at = new Vector2(room.X, room.Y);
            var size = new Vector2(width, Math.Max(1, y));
            if (Math.Abs(m_Rect.AnchoredPosition.X - at.X) > 0.25f || Math.Abs(m_Rect.AnchoredPosition.Y - at.Y) > 0.25f)
                m_Rect.AnchoredPosition = at;
            if (Math.Abs(m_Rect.SizeDelta.X - size.X) > 0.25f || Math.Abs(m_Rect.SizeDelta.Y - size.Y) > 0.25f)
                m_Rect.SizeDelta = size;
            m_IsShown = y > 0;
        }

        private bool m_IsShown;

        // The sign, the line and its time; under them what an open one adds.
        private float LayRow(int i, float y, float width, float g)
        {
            ResortNotification message = m_Listed[i];
            float padX = KestrelChrome.Px(12), padY = KestrelChrome.Px(6), sign = KestrelChrome.Px(33) * g, between = KestrelChrome.Px(10);
            // What was already told is only read again: there is nothing to clear in it.
            bool hasDismiss = m_Dismiss[i] != null && !ShowsOlder;
            float dismiss = hasDismiss ? KestrelChrome.Px(28) * Math.Min(g, 2) : 0;
            float dismissGap = hasDismiss ? KestrelChrome.Px(6) : 0;
            float textX = padX + sign + between, when = UiText.Width(m_When[i]), room = Math.Max(40, width - textX - when - between - padX - dismiss - dismissGap);
            float line = UiText.Line(m_Head[i]), head = UiText.Wrap(m_Head[i], room), first = Math.Max(sign, head);
            float headY = padY + (head <= line * 1.5f ? (first - head) * 0.5f : 0), height = padY + first;
            m_Visibility.Place(m_Sign[i], new Vector2(padX, padY), new Vector2(sign, sign));
            MessageLevel level = MessageText.LevelOf(message.Kind);
            // A triangle is widest at its foot, so its icon is smaller and stands lower.
            float icon = sign * (level == MessageLevel.Serious ? 0.42f : level == MessageLevel.Warning ? 0.54f : 0.62f);
            m_Visibility.Place(m_Icon[i]?.Entity, new Vector2((sign - icon) * 0.5f, level == MessageLevel.Serious ? sign * 0.43f : (sign - icon) * 0.5f), new Vector2(icon, icon));
            float bang = sign * 0.5f;
            m_Visibility.Place(m_Bang[i], new Vector2(padX + sign - bang * 0.62f, padY - bang * 0.22f), new Vector2(bang, bang));
            m_Visibility.Place(m_BangText[i]?.Entity, Vector2.Zero, new Vector2(bang, bang));
            if (m_BangText[i] != null)
                m_BangText[i].FontSize = bang * 0.84f / g;
            m_Visibility.Place(m_Head[i]?.Entity, new Vector2(textX, headY), new Vector2(room, head));
            float whenX = width - padX - dismiss - dismissGap - when;
            m_Visibility.Place(m_When[i]?.Entity, new Vector2(whenX, headY + (line - UiText.Line(m_When[i])) * 0.5f), new Vector2(when, UiText.Line(m_When[i])));
            m_Visibility.SetShown(m_Dismiss[i], hasDismiss);
            if (hasDismiss)
            {
                m_Visibility.Place(m_Dismiss[i], new Vector2(width - padX - dismiss, padY + (first - dismiss) * 0.5f), new Vector2(dismiss, dismiss));
                float xIcon = dismiss * 0.55f;
                m_Visibility.Place(m_DismissIcon[i]?.Entity, new Vector2((dismiss - xIcon) * 0.5f, (dismiss - xIcon) * 0.5f), new Vector2(xIcon, xIcon));
            }

            bool open = IsOpen(message), shows = open && message.HasPlace;
            m_Visibility.SetShown(m_More[i]?.Entity, open);
            m_Visibility.SetShown(m_Show[i], shows);
            if (open)
            {
                float text = width - textX - padX, more = UiText.Wrap(m_More[i], text);
                m_Visibility.Place(m_More[i]?.Entity, new Vector2(textX, height), new Vector2(text, more));
                height += more;
            }
            if (shows)
            {
                float show = UiText.Width(m_ShowLabel[i]) + KestrelChrome.Px(30), showHeight = UiText.Line(m_ShowLabel[i]) + KestrelChrome.Px(10);
                height += KestrelChrome.Px(5);
                m_Visibility.Place(m_Show[i], new Vector2(textX, height), new Vector2(show, showHeight));
                m_Visibility.Place(m_ShowLabel[i]?.Entity, Vector2.Zero, new Vector2(show, showHeight));
                height += showHeight + KestrelChrome.Px(2);
            }
            else if (open)
            {
                height += KestrelChrome.Px(7); // the words keep clear of the rim
            }
            height += padY;
            m_Visibility.Place(m_Row[i], new Vector2(0, y), new Vector2(width, height));
            return height;
        }

        // What the buttons under the lines need at most: side by side, or one under the other in large type.
        private float FootHeight(float width, float height)
        {
            SetText(m_BellLabel, EarlierText(m_All.Count));
            float pad = 2 * KestrelChrome.Px(14), between = KestrelChrome.Px(8);
            float first = pad + UiText.Line(m_BellLabel) * 0.8f + between + UiText.Width(m_BellLabel);
            float second = pad + UiText.Width(ShowsOlder ? m_BackLabel : m_ClearLabel);
            return first + between + second <= width ? height : 2 * height + KestrelChrome.Px(6);
        }

        private static string EarlierText(int older) => $"{HudFormat.Number(older)} earlier";

        // The bell with how many are older, and beside it Clear all, or the way back from the older ones.
        private float LayFoot(float y, float width, float height, bool room)
        {
            int older = Older();
            bool bell = room && older > 0, back = room && ShowsOlder, clear = room && m_Clear != null && m_Shown > 0 && !ShowsOlder;
            m_Visibility.SetShown(m_Bell, bell);
            m_Visibility.SetShown(m_Back, back);
            m_Visibility.SetShown(m_Clear, clear);
            float x = 0, rowY = y, padX = KestrelChrome.Px(14), between = KestrelChrome.Px(8), rowGap = KestrelChrome.Px(6);
            void PlaceFoot(Entity button, float wide, Action<float, float> inner)
            {
                if (x > 0 && x + wide > width)
                {
                    x = 0;
                    rowY += height + rowGap;
                }
                m_Visibility.Place(button, new Vector2(x, rowY), new Vector2(wide, height));
                inner(x, rowY);
                x += wide + between;
            }
            if (bell)
            {
                SetText(m_BellLabel, EarlierText(older));
                float icon = UiText.Line(m_BellLabel) * 0.8f, words = UiText.Width(m_BellLabel), wide = 2 * padX + icon + between + words;
                PlaceFoot(m_Bell, wide, (_, __) =>
                {
                    m_Visibility.Place(m_BellIcon?.Entity, new Vector2(padX, (height - icon) * 0.5f), new Vector2(icon, icon));
                    m_Visibility.Place(m_BellLabel?.Entity, new Vector2(padX + icon + between, 0), new Vector2(words, height));
                });
            }
            if (back)
            {
                float wide = UiText.Width(m_BackLabel) + 2 * padX;
                PlaceFoot(m_Back, wide, (_, __) => m_Visibility.Place(m_BackLabel?.Entity, Vector2.Zero, new Vector2(wide, height)));
            }
            if (clear)
            {
                float wide = UiText.Width(m_ClearLabel) + 2 * padX;
                PlaceFoot(m_Clear, wide, (_, __) => m_Visibility.Place(m_ClearLabel?.Entity, Vector2.Zero, new Vector2(wide, height)));
            }
            return bell || back || clear ? rowY - y + height : 0;
        }

        /// <summary>Whether the pointer is over a line or the bell; the gaps between them are the mountain's.</summary>
        public bool Contains(Vector2 cursor, Vector2 viewport)
        {
            if (!m_IsShown || !CanvasRect.Contains(m_Root, cursor, viewport, KestrelStyle.CanvasSize))
                return false;
            var root = new[] { m_Root };
            for (int i = 0; i < m_Shown; ++i)
                if (CanvasRect.Contains(m_Row[i], root, cursor, viewport, KestrelStyle.CanvasSize))
                    return true;
            return CanvasRect.Contains(m_Bell, root, cursor, viewport, KestrelStyle.CanvasSize) ||
                   CanvasRect.Contains(m_Back, root, cursor, viewport, KestrelStyle.CanvasSize) ||
                   (m_Clear != null && CanvasRect.Contains(m_Clear, root, cursor, viewport, KestrelStyle.CanvasSize));
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
