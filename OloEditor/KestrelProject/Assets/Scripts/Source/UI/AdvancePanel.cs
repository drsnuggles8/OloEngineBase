using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>The Advance panel (#2288): four choices with the day each leads to, or a date, and what stops it
    /// earlier. Every click changes only AdvanceDialog's state; Go sends its plan.</summary>
    internal sealed class AdvancePanel
    {
        private const int Choices = 4, Stops = (int)AdvanceStop.Count;
        private static readonly string[] s_Icons = { "clear", "star", "flag", "money" };
        private static readonly string[] s_Stops = { "something serious happens", "money falls below", "a month ends" };
        // The date runs while its button is held: a day at a time, then a week.
        private const float HoldSeconds = 0.4f, RepeatSeconds = 0.09f, WeekSeconds = 2.0f;

        private readonly AdvanceDialog m_Dialog;
        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Close, m_Rule, m_Go, m_Cancel;
        private readonly UIImageComponent m_CloseIcon;
        private readonly UITextComponent m_Title, m_Today, m_Date, m_DateTitle, m_StopsTitle, m_Status, m_GoLabel, m_CancelLabel;
        private readonly Entity[] m_Row = new Entity[Choices], m_Disc = new Entity[Choices], m_Step = new Entity[2];
        private readonly UIImageComponent[] m_Icon = new UIImageComponent[Choices], m_StepIcon = new UIImageComponent[2];
        private readonly UITextComponent[] m_Name = new UITextComponent[Choices], m_Note = new UITextComponent[Choices];
        private readonly ButtonClick[] m_RowClicks = new ButtonClick[Choices], m_StepClicks = new ButtonClick[2];
        private readonly CheckControl[] m_Stop = new CheckControl[Stops];
        private readonly AmountField m_Goal, m_Floor;
        private readonly ButtonClick m_CloseClick, m_GoClick, m_CancelClick;
        private float m_Held, m_Repeat;

        public PanelFrame Frame { get; }

        public AdvancePanel(Func<string, Entity> find, WidgetVisibility visibility, AdvanceDialog dialog)
        {
            m_Dialog = dialog;
            m_Visibility = visibility;
            UITextComponent Text(string name) => find("Advance " + name)?.GetComponent<UITextComponent>();
            Frame = new PanelFrame(find, visibility, "Advance Dialog");
            m_Title = Text("Title");
            m_Today = Text("Today");
            m_Close = find("Advance Close");
            m_CloseIcon = find("Advance Close Icon")?.GetComponent<UIImageComponent>();
            m_Rule = find("Advance Rule");
            m_Go = find("Advance Go");
            m_GoLabel = Text("Go Label");
            m_Cancel = find("Advance Cancel");
            m_CancelLabel = Text("Cancel Label");
            m_DateTitle = Text("Date Title");
            m_Date = Text("Date");
            m_StopsTitle = Text("Stops Title");
            m_Status = Text("Status");
            for (int i = 0; i < Choices; ++i)
            {
                m_Row[i] = find($"Advance Target {i}");
                m_RowClicks[i] = new ButtonClick(m_Row[i]);
                m_Disc[i] = find($"Advance Target Disc {i}");
                m_Icon[i] = find($"Advance Target Icon {i}")?.GetComponent<UIImageComponent>();
                m_Name[i] = Text($"Target Label {i}");
                m_Note[i] = Text($"Target Note {i}");
            }
            for (int i = 0; i < 2; ++i)
            {
                m_Step[i] = find($"Advance Date Button {i}");
                m_StepClicks[i] = new ButtonClick(m_Step[i]);
                m_StepIcon[i] = find($"Advance Date Icon {i}")?.GetComponent<UIImageComponent>();
            }
            for (int i = 0; i < Stops; ++i)
                m_Stop[i] = new CheckControl(find, visibility, $"Advance Stop {i}");
            m_Goal = new AmountField(find, visibility, "Advance Goal");
            m_Floor = new AmountField(find, visibility, "Advance Floor");
            m_CloseClick = new ButtonClick(m_Close);
            m_GoClick = new ButtonClick(m_Go);
            m_CancelClick = new ButtonClick(m_Cancel);
            SetText(m_Title, "Advance to");
            SetText(m_DateTitle, "Or a date");
            SetText(m_StopsTitle, "Stop earlier if");
            SetText(m_CancelLabel, "Cancel");
        }

        public bool CancelTyping()
        {
            if (!(m_Goal.Cancel() | m_Floor.Cancel()))
                return false;
            m_Dialog.Touch(); // the old amount is back on the screen, also while the game is paused
            return true;
        }

        public void ApplyStyle()
        {
            Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.PlateSmall(m_Today);
            KestrelChrome.IconButton(m_Close?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.Rule(m_Rule?.GetComponent<UIPanelComponent>());
            for (int i = 0; i < 2; ++i)
            {
                KestrelChrome.IconButton(m_Step[i]?.GetComponent<UIButtonComponent>());
                KestrelChrome.Icon(m_StepIcon[i], i == 0 ? "minus" : "plus", KestrelChrome.KnobInk);
            }
            foreach (CheckControl stop in m_Stop)
                stop.ApplyStyle();
            KestrelChrome.Strong(m_DateTitle);
            KestrelChrome.Strong(m_StopsTitle);
            KestrelChrome.Body(m_Date);
            KestrelChrome.Small(m_Status, muted: false);
            KestrelChrome.Control(m_Cancel?.GetComponent<UIButtonComponent>());
            KestrelChrome.Strong(m_CancelLabel);
            KestrelChrome.Part(m_Go?.GetComponent<UIButtonComponent>(), m_GoLabel, UiPart.Button, !KestrelChrome.HasForm, UiPaint.Go);
            if (m_GoLabel != null)
                m_GoLabel.FontSize = KestrelChrome.BodyType;
        }

        /// <summary>Once per frame, open or not: a click is a press then a release seen in consecutive polls, so a
        /// skipped frame could pair a press from before the panel closed with a later hover. True: go.</summary>
        public bool Update(float dt)
        {
            Frame.Update();
            bool open = m_Dialog.IsOpen;
            bool typing = m_Goal.IsTyping || m_Floor.IsTyping;
            long? goal = m_Goal.Update(open), floor = m_Floor.Update(open);
            if (goal is long amount)
                m_Dialog.SetGoal(amount);
            if (floor is long least)
                m_Dialog.SetFloor(least);
            // What is typed is shown at once.
            if (typing || m_Goal.IsTyping || m_Floor.IsTyping)
                m_Dialog.Touch();
            for (int i = 0; i < Choices; ++i)
                if (m_RowClicks[i].Poll() && open)
                    m_Dialog.Select((AdvanceTarget)i);
            for (int i = 0; i < Stops; ++i)
                if (m_Stop[i].Poll() && open)
                    m_Dialog.Tick((AdvanceStop)i);
            StepDate(dt, open);
            bool go = m_GoClick.Poll(), cancel = m_CancelClick.Poll() | m_CloseClick.Poll();
            if (open && !go && cancel)
                m_Dialog.Close();
            return open && go;
        }

        private void StepDate(float dt, bool open)
        {
            int held = -1;
            for (int i = 0; i < 2; ++i)
            {
                // A click that was held long enough to run has done its steps.
                if (m_StepClicks[i].Poll() && open && m_Held < HoldSeconds)
                    m_Dialog.StepDate(i == 0 ? -1 : 1, 0, 0);
                if (m_StepClicks[i].IsPressed)
                    held = i;
            }
            if (held < 0 || !open)
            {
                m_Held = m_Repeat = 0;
                return;
            }
            m_Held += dt;
            m_Repeat += dt;
            if (m_Held < HoldSeconds || m_Repeat < RepeatSeconds)
                return;
            m_Repeat = 0;
            m_Dialog.StepDate((held == 0 ? -1 : 1) * (m_Held > WeekSeconds ? 7 : 1), 0, 0);
        }

        public void Present(IResortStateView view, AdvanceOutlook outlook, bool atRight)
        {
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, pad = form ? PanelFrame.Pad : 12, width = HudLayout.Grow(form ? 352 : 330, 0.5f), inner = width - 2 * pad, gap = KestrelChrome.Px(10);
            SetText(m_Today, $"Today is {HudFormat.Day(view.Date)}");
            float head = Frame.Head(width, null, m_Title, m_Today, m_Close, KestrelChrome.CloseSize);
            KestrelChrome.FitIcon(m_CloseIcon, KestrelChrome.CloseSize, g);

            float y = form ? 0 : 4;
            for (int i = 0; i < Choices; ++i)
                y += LayChoice(i, view, outlook, pad, y, inner, g) + KestrelChrome.Px(9);

            // The date between its two buttons; a line of its own where the title leaves no room.
            SetText(m_Date, m_Dialog.ChosenDateText());
            bool dated = m_Dialog.Target == AdvanceTarget.ChosenDate;
            if (m_Date != null)
                m_Date.Color = dated ? KestrelChrome.AccentInk : KestrelStyle.Text;
            float side = KestrelChrome.Px(34) * g, title = UiText.Width(m_DateTitle), date = UiText.Width(m_Date), line = Math.Max(side, UiText.Line(m_Date)), steps = date + 2 * side + 2 * gap;
            bool beside = title + gap + steps <= inner;
            m_Visibility.Place(m_DateTitle?.Entity, new Vector2(pad, y), new Vector2(title, line));
            if (!beside)
                y += line;
            float x = Math.Max(pad, pad + inner - steps), icon = side * 0.5f;
            m_Visibility.Place(m_Step[0], new Vector2(x, y + (line - side) * 0.5f), new Vector2(side, side));
            m_Visibility.Place(m_Date?.Entity, new Vector2(x + side + gap, y), new Vector2(date, line));
            m_Visibility.Place(m_Step[1], new Vector2(x + side + 2 * gap + date, y + (line - side) * 0.5f), new Vector2(side, side));
            foreach (UIImageComponent sign in m_StepIcon)
                m_Visibility.Place(sign?.Entity, new Vector2((side - icon) * 0.5f, (side - icon) * 0.5f), new Vector2(icon, icon));
            y += line + gap;

            m_Visibility.Place(m_Rule, new Vector2(pad, y), new Vector2(inner, KestrelChrome.RuleHeight));
            y += KestrelChrome.RuleHeight + gap;
            float stops = UiText.Line(m_StopsTitle);
            m_Visibility.Place(m_StopsTitle?.Entity, new Vector2(pad, y), new Vector2(inner, stops));
            y += stops + KestrelChrome.Px(5);
            for (int i = 0; i < Stops; ++i)
            {
                m_Stop[i].Set(m_Dialog.IsTicked((AdvanceStop)i), s_Stops[i]);
                m_Stop[i].Show(true);
                float room = inner;
                if (i == (int)AdvanceStop.MoneyFloor)
                {
                    m_Floor.Set(m_Dialog.Floor);
                    room = Math.Min(inner - m_Floor.Width - gap, m_Stop[i].Width + 1);
                }
                float tall = m_Stop[i].Place(pad, y, room);
                if (i == (int)AdvanceStop.MoneyFloor)
                {
                    m_Floor.Place(pad + room + gap, y + (tall - m_Floor.Height) * 0.5f, m_Floor.Width);
                    tall = Math.Max(tall, m_Floor.Height);
                }
                y += tall + KestrelChrome.Px(8);
            }

            // Why it cannot start, and the two buttons, stay in view.
            SetText(m_Status, m_Dialog.StatusText(view));
            SetText(m_GoLabel, m_Dialog.GoText(view));
            bool refused = !string.IsNullOrEmpty(m_Status?.Text);
            m_Visibility.SetShown(m_Status?.Entity, refused);
            float words = refused ? UiText.Wrap(m_Status, inner) + 5 : 0, act = Math.Max(24, UiText.Line(m_GoLabel) + (form ? KestrelChrome.Px(17) : 9));
            float go = UiText.Width(m_GoLabel) + KestrelChrome.Px(40), cancel = UiText.Width(m_CancelLabel) + KestrelChrome.Px(40);
            bool stacked = go + cancel + gap > inner;
            float foot = 6 + words + act * (stacked ? 2 : 1) + (stacked ? 5 : 0) + (form ? KestrelChrome.Px(22) : 10);
            // In a form, or with large text, it stands at the right edge, where the selection's panel does; else left of
            // the status column, further left as it grows.
            float right = atRight ? HudLayout.Margin + (form ? KestrelChrome.Px(14) : 0) : Math.Min(444, Math.Max(HudLayout.Margin, HudLayout.Canvas.X - HudLayout.RailRight - HudLayout.Margin - width));
            float upper = atRight ? HudLayout.TopAtRight(width) : HudLayout.RightTop, top = form ? upper : Math.Max(48, upper - 4);
            float at = atRight ? Frame.FitAtRight(head, y, foot, top) : Frame.Fit(head, y, foot, HudLayout.RoomAt(top, HudLayout.Canvas.X - right - width));
            m_Visibility.Place(m_Status?.Entity, new Vector2(pad, at + 6), new Vector2(inner, Math.Max(0.1f, words - 5)));
            float buttons = at + 6 + words;
            go = Math.Min(go, inner);
            cancel = Math.Min(cancel, inner);
            m_Visibility.Place(m_Go, new Vector2(pad + inner - go, buttons), new Vector2(go, act));
            m_Visibility.Place(m_GoLabel?.Entity, Vector2.Zero, new Vector2(go, act));
            m_Visibility.Place(m_Cancel, new Vector2(stacked ? pad + inner - cancel : pad, stacked ? buttons + act + 5 : buttons), new Vector2(cancel, act));
            m_Visibility.Place(m_CancelLabel?.Entity, Vector2.Zero, new Vector2(cancel, act));
            Frame.MoveTo(-right, top);
        }

        // An icon, the choice, and the day it leads to; the third has the amount in its first line.
        private float LayChoice(int i, IResortStateView view, AdvanceOutlook outlook, float x, float y, float width, float g)
        {
            var target = (AdvanceTarget)i;
            bool on = m_Dialog.Target == target, can = AdvanceDialog.IsPossible(target, outlook, view.InSkiSeason), form = KestrelChrome.HasForm;
            var button = m_Row[i]?.GetComponent<UIButtonComponent>();
            if (button != null && button.Interactable != can)
                button.Interactable = can;
            KestrelChrome.Part(button, m_Name[i], UiPart.Row, on);
            Vector4 ink = m_Name[i]?.Color ?? KestrelStyle.Text;
            if (m_Name[i] != null)
                m_Name[i].FontSize = KestrelChrome.BodyType;
            KestrelChrome.Small(m_Note[i], muted: false);
            if (m_Note[i] != null)
                m_Note[i].Color = ink;
            if (form)
                KestrelChrome.Dress(m_Disc[i]?.GetComponent<UIPanelComponent>(), UiPart.Disc, UiPaint.Plain);
            else
                KestrelChrome.Clear(m_Disc[i]?.GetComponent<UIPanelComponent>());
            KestrelChrome.Icon(m_Icon[i], s_Icons[i], form ? KestrelChrome.KnobInk : ink);
            SetText(m_Name[i], AdvanceDialog.TargetLabel(target, view));
            SetText(m_Note[i], m_Dialog.TargetNote(target, view, outlook));

            float padX = KestrelChrome.Px(12), padY = KestrelChrome.Px(8), disc = KestrelChrome.Px(46) * g, left = padX + disc + KestrelChrome.Px(12), room = width - left - KestrelChrome.Px(34);
            float name = UiText.Wrap(m_Name[i], room), field = 0, note = UiText.Wrap(m_Note[i], room);
            if (target == AdvanceTarget.Money)
            {
                m_Goal.Set(m_Dialog.Goal);
                field = m_Goal.Width;
                float words = UiText.Width(m_Name[i]);
                bool beside = words + KestrelChrome.Px(10) + field <= room;
                name = beside ? Math.Max(UiText.Line(m_Name[i]), m_Goal.Height) : UiText.Line(m_Name[i]) + m_Goal.Height;
                float all = Math.Max(disc, name + note), from = padY + (all - name - note) * 0.5f;
                m_Goal.Place(beside ? left + words + KestrelChrome.Px(10) : left, beside ? from + (name - m_Goal.Height) * 0.5f : from + UiText.Line(m_Name[i]), field);
                m_Visibility.Place(m_Name[i]?.Entity, new Vector2(left, from), new Vector2(words, beside ? name : UiText.Line(m_Name[i])));
                if (m_Name[i] != null)
                    m_Name[i].Alignment = 3;
            }
            float tall = Math.Max(disc, name + note), top = padY + (tall - name - note) * 0.5f, icon = disc * 0.56f;
            if (target != AdvanceTarget.Money)
                m_Visibility.Place(m_Name[i]?.Entity, new Vector2(left, top), new Vector2(room, name));
            m_Visibility.Place(m_Note[i]?.Entity, new Vector2(left, top + name), new Vector2(room, note));
            m_Visibility.Place(m_Disc[i], new Vector2(padX, padY + (tall - disc) * 0.5f), new Vector2(disc, disc));
            m_Visibility.Place(m_Icon[i]?.Entity, new Vector2((disc - icon) * 0.5f, (disc - icon) * 0.5f), new Vector2(icon, icon));
            m_Visibility.Place(m_Row[i], new Vector2(x, y), new Vector2(width, tall + 2 * padY));
            return tall + 2 * padY;
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
