using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Goals_Get(out uint step, out bool liftOpen, out bool pisteOpen, out bool folded);
    }
}

namespace Kestrel.UI
{
    /// <summary>Kestrel::Goals::Step in Source/Kestrel/Goals/KestrelGoalsComponent.h.</summary>
    internal enum GoalStep : uint
    {
        BuildLift,
        OpenLiftAndPiste,
        TicketOffice,
        SeasonStart,
        FeedGuests,
        Done
    }

    /// <summary>One line of the goals: what to reach, and how much of it is.</summary>
    internal readonly struct Goal
    {
        public readonly string Text;
        /// <summary>"0/1", or empty for a goal that is not counted.</summary>
        public readonly string Count;
        public readonly bool Reached;

        public Goal(string text, bool reached, bool counted = true)
        {
            Text = text;
            Reached = reached;
            Count = !counted ? "" : reached ? "1/1" : "0/1";
        }
    }

    /// <summary>The goals of a new game's first weeks (#2285) as the module has them.</summary>
    internal readonly struct GoalsState : IEquatable<GoalsState>
    {
        internal const string FoldCommand = "Kestrel.FoldGoals";

        // FoldCommand in Source/Kestrel/Goals/KestrelGoals.h, field for field.
        [StructLayout(LayoutKind.Sequential)]
        internal struct FoldPayload
        {
            public uint Folded;
            public uint Reserved;
        }

        public readonly GoalStep Step;
        public readonly bool LiftOpen, PisteOpen;
        /// <summary>Only the title is shown.</summary>
        public readonly bool Folded;

        public GoalsState(GoalStep step, bool liftOpen = false, bool pisteOpen = false, bool folded = false)
        {
            Step = step;
            LiftOpen = liftOpen;
            PisteOpen = pisteOpen;
            Folded = folded;
        }

        public static GoalsState None => new GoalsState(GoalStep.Done);

        public static GoalsState Read() =>
            InternalCalls.Goals_Get(out uint step, out bool lift, out bool piste, out bool folded) ? new GoalsState((GoalStep)step, lift, piste, folded) : None;

        /// <summary>What the player is after now. A lift and a piste count once they are open (owner decision of 2026-12-25).</summary>
        public IReadOnlyList<Goal> Goals => Step switch
        {
            GoalStep.BuildLift => new[] { new Goal("Build a lift", false) },
            GoalStep.OpenLiftAndPiste => new[] { new Goal("Build a piste and open it", PisteOpen), new Goal("Test the lift and open it", LiftOpen) },
            GoalStep.TicketOffice => new[] { new Goal("Build a ticket office", false) },
            GoalStep.SeasonStart => new[] { new Goal("Advance to the start of the season", false, counted: false) },
            GoalStep.FeedGuests => new[] { new Goal("Give your guests something to eat", false) },
            _ => Array.Empty<Goal>()
        };

        public bool Equals(GoalsState other) => Step == other.Step && LiftOpen == other.LiftOpen && PisteOpen == other.PisteOpen && Folded == other.Folded;
        public override bool Equals(object other) => other is GoalsState state && Equals(state);
        public override int GetHashCode() => (int)Step * 8 + (LiftOpen ? 4 : 0) + (PisteOpen ? 2 : 0) + (Folded ? 1 : 0);
    }

    /// <summary>The goals on the screen: a card whose title folds it up and shows it again. While a panel needs
    /// its room only the title is there. KestrelHud.LayGoals says where it stands.</summary>
    internal sealed class GoalsCard
    {
        public const int Rows = 2;

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Card, m_Button;
        private readonly UITextComponent m_Title, m_Share;
        private readonly UIImageComponent m_Fold;
        private readonly Entity[] m_Marks = new Entity[Rows];
        private readonly UIImageComponent[] m_Checks = new UIImageComponent[Rows];
        private readonly UITextComponent[] m_Texts = new UITextComponent[Rows], m_Counts = new UITextComponent[Rows];
        private readonly ButtonClick m_Click;
        private IReadOnlyList<Goal> m_Goals = Array.Empty<Goal>();
        private bool m_Folded, m_MadeRoom;

        public bool IsShown => m_Visibility.IsShown(m_Card);
        /// <summary>Its left edge as last laid out.</summary>
        public float Left { get; private set; }

        public GoalsCard(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Card = find("HUD Goals");
            m_Button = find("Goals Button");
            m_Click = new ButtonClick(m_Button);
            m_Title = find("Goals Title")?.GetComponent<UITextComponent>();
            m_Share = find("Goals Share")?.GetComponent<UITextComponent>();
            m_Fold = find("Goals Fold")?.GetComponent<UIImageComponent>();
            for (int i = 0; i < Rows; ++i)
            {
                m_Marks[i] = find($"Goal Mark {i}");
                m_Checks[i] = find($"Goal Check {i}")?.GetComponent<UIImageComponent>();
                m_Texts[i] = find($"Goal Text {i}")?.GetComponent<UITextComponent>();
                m_Counts[i] = find($"Goal Count {i}")?.GetComponent<UITextComponent>();
            }
            SetText(m_Title, "Goals");
            m_Visibility.SetShown(m_Card, false);
        }

        /// <summary>Once per frame: true when the player clicked the title.</summary>
        public bool Clicked() => m_Click.Poll(IsShown && !m_MadeRoom);

        public bool Contains(Vector2 cursor, Vector2 viewport) => IsShown && CanvasRect.Contains(m_Card, cursor, viewport, KestrelStyle.CanvasSize);

        public void ApplyStyle()
        {
            var card = m_Card?.GetComponent<UIPanelComponent>();
            var button = m_Button?.GetComponent<UIButtonComponent>();
            Vector4 ink = KestrelStyle.Text;
            if (KestrelChrome.HasForm)
            {
                PartPaint plate = KestrelChrome.Paint(UiPart.Station, UiPaint.Plain);
                KestrelChrome.Dress(card, UiPart.Station, plate);
                ink = plate.Ink;
            }
            else
            {
                KestrelChrome.Card(card);
            }
            // The title is the whole upper line of the card, not a button of its own on it.
            KestrelChrome.Clear(button);
            KestrelChrome.Strong(m_Title);
            KestrelChrome.Small(m_Share, muted: false);
            for (int i = 0; i < Rows; ++i)
            {
                KestrelChrome.Small(m_Texts[i], muted: false);
                KestrelChrome.Small(m_Counts[i], muted: false);
            }
            foreach (UITextComponent text in new[] { m_Title, m_Share, m_Texts[0], m_Texts[1], m_Counts[0], m_Counts[1] })
                if (text != null)
                    text.Color = ink;
            Present();
        }

        /// <param name="makeRoom">A panel stands under the title: folded up, whatever the player chose.</param>
        public void Set(GoalsState state, bool makeRoom)
        {
            m_Goals = state.Goals;
            Fold(state.Folded || makeRoom, makeRoom);
        }

        // Folded up to make room is not the player's choice, so the title cannot be clicked meanwhile.
        private void Fold(bool folded, bool makeRoom)
        {
            m_Folded = folded;
            m_MadeRoom = makeRoom;
            if (m_Button?.GetComponent<UIButtonComponent>() is UIButtonComponent button)
                button.Interactable = !makeRoom;
            Present();
        }

        private void Present()
        {
            int reached = 0;
            for (int i = 0; i < Rows; ++i)
            {
                bool on = i < m_Goals.Count && !m_Folded;
                foreach (Entity part in new[] { m_Marks[i], m_Texts[i]?.Entity, m_Counts[i]?.Entity })
                    m_Visibility.SetShown(part, on);
                if (i >= m_Goals.Count)
                    continue;
                Goal goal = m_Goals[i];
                reached += goal.Reached ? 1 : 0;
                SetText(m_Texts[i], goal.Text);
                SetText(m_Counts[i], goal.Count);
                Vector4 ink = m_Texts[i]?.Color ?? KestrelStyle.Text;
                Vector4 fill = goal.Reached ? KestrelStyle.Tone(BadgeTone.Good) : Vector4.Zero;
                KestrelChrome.Pill(m_Marks[i]?.GetComponent<UIPanelComponent>(), fill, goal.Reached ? fill : ink);
                // Away, not without a name: an image without an icon is a filled square.
                m_Visibility.SetShown(m_Checks[i]?.Entity, goal.Reached);
                KestrelChrome.Icon(m_Checks[i], "check", KestrelStyle.ToneGlyph(BadgeTone.Good));
            }
            SetText(m_Share, m_Folded && m_Goals.Count > 0 ? $"{reached}/{m_Goals.Count}" : "");
            m_Visibility.SetShown(m_Fold?.Entity, !m_MadeRoom);
            KestrelChrome.Icon(m_Fold, m_Folded ? "plus" : "minus", m_Title?.Color ?? KestrelStyle.Text);
        }

        private static float Pad => KestrelChrome.Px(KestrelChrome.HasForm ? 18 : 14);
        private static float Gap => KestrelChrome.Px(10);
        private static float MarkSize => KestrelChrome.Px(20) * UiText.Growth;

        /// <summary>How wide the card would like to be, 0 without goals.</summary>
        public float Want
        {
            get
            {
                if (m_Goals.Count == 0)
                    return 0;
                float line = UiText.Width(m_Title) + Gap + UiText.Width(m_Share) + 2 * Gap + MarkSize;
                for (int i = 0; i < m_Goals.Count && i < Rows && !m_Folded; ++i)
                    line = Math.Max(line, MarkSize + Gap + UiText.Width(m_Texts[i]) + Gap + UiText.Width(m_Counts[i]));
                return line + 2 * Pad + 2;
            }
        }

        /// <summary>How tall the card is folded up.</summary>
        public float LineHeight => Math.Max(UiText.Line(m_Title), MarkSize) + Pad * 1.2f;

        /// <summary>Hangs the card from <paramref name="top"/> with its right edge at <paramref name="right"/> and
        /// returns its lower edge. Where the goals need more than <paramref name="room"/> only the title is shown.</summary>
        public float Lay(float right, float top, float room)
        {
            if (m_Goals.Count == 0)
            {
                Hide();
                return top;
            }
            float height = Fill();
            if (height > room && !m_Folded)
            {
                Fold(true, makeRoom: true);
                height = Fill();
            }
            float width = Want;
            Left = right - width;
            m_Visibility.Place(m_Card, new Vector2(Left, top), new Vector2(width, height));
            m_Visibility.SetShown(m_Card, true);
            if (KestrelChrome.HasForm)
                KestrelChrome.FitOutline(m_Card?.GetComponent<UIPanelComponent>(), UiPart.Station, height);
            return top + height;
        }

        // Places what is on the card and returns how tall it is.
        private float Fill()
        {
            float width = Want, inner = width - 2 * Pad, mark = MarkSize, y = Pad * 0.6f;
            float title = Math.Max(UiText.Line(m_Title), mark), share = UiText.Width(m_Share) + 1;
            m_Visibility.Place(m_Title?.Entity, new Vector2(Pad, y), new Vector2(UiText.Width(m_Title) + 1, title));
            m_Visibility.Place(m_Share?.Entity, new Vector2(width - Pad - mark - Gap - share, y), new Vector2(share, title));
            float sign = mark * 0.7f;
            m_Visibility.Place(m_Fold?.Entity, new Vector2(width - Pad - (mark + sign) * 0.5f, y + (title - sign) * 0.5f), new Vector2(sign, sign));
            float head = y + title;
            y = head;
            for (int i = 0; i < m_Goals.Count && i < Rows && !m_Folded; ++i)
            {
                float count = UiText.Width(m_Counts[i]) + 1, words = inner - mark - Gap - (count > 1.5f ? count + Gap : 0);
                float line = Math.Max(UiText.Wrap(m_Texts[i], words), mark), first = Math.Max(UiText.Line(m_Texts[i]), mark);
                y += Gap * 0.6f;
                m_Visibility.Place(m_Marks[i], new Vector2(Pad, y + (first - mark) * 0.5f), new Vector2(mark, mark));
                m_Visibility.Place(m_Checks[i]?.Entity, new Vector2(mark * 0.18f, mark * 0.18f), new Vector2(mark * 0.64f, mark * 0.64f));
                m_Visibility.Place(m_Texts[i]?.Entity, new Vector2(Pad + mark + Gap, y), new Vector2(words, line));
                m_Visibility.Place(m_Counts[i]?.Entity, new Vector2(width - Pad - count, y), new Vector2(count, first));
                y += line;
            }
            float height = y + Pad * 0.6f;
            m_Visibility.Place(m_Button, Vector2.Zero, new Vector2(width, m_Folded ? height : head));
            return height;
        }

        public void Hide() => m_Visibility.SetShown(m_Card, false);

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
