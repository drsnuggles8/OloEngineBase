using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        // Kestrel::PisteHours: opens, closes, whether each follows the lifts, the lifts' hours and the daylight, in
        // minutes of the day. What is odd about the hours, or an empty text; null for what is no piste.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Piste_GetHours(ulong record, uint[] numbers);
    }
}

namespace Kestrel.UI
{
    /// <summary>When a piste is open today, and what its hours go by (Kestrel::PisteHours, #2294).</summary>
    internal struct PisteHours
    {
        internal const int Step = 15;              // PisteHours::kStepMinutes
        internal const uint FollowsLifts = 0xFFFF; // PisteHours::kFollowsLifts

        public int Opens, Closes, LiftsOpen, LiftsClose, LightFrom, LightUntil;
        public bool OpensWithLifts, ClosesWithLifts;
        public string Hint;

        public static PisteHours? Read(ulong piste)
        {
            var numbers = new uint[8];
            string hint = InternalCalls.Piste_GetHours(piste, numbers);
            if (hint == null)
                return null;
            return new PisteHours
            {
                Opens = (int)numbers[0], Closes = (int)numbers[1], OpensWithLifts = numbers[2] != 0, ClosesWithLifts = numbers[3] != 0,
                LiftsOpen = (int)numbers[4], LiftsClose = (int)numbers[5], LightFrom = (int)numbers[6], LightUntil = (int)numbers[7], Hint = hint
            };
        }

        /// <summary>The hours the bar shows: 8 to 18 and as much more as the lifts or the piste need.</summary>
        public int ScaleFrom => Math.Min(8, Math.Min(Opens, LiftsOpen) / 60) * 60;
        public int ScaleUntil => Math.Max(18, (Math.Max(Closes, LiftsClose) + 59) / 60) * 60;

        public bool HasDaylight => LightUntil > LightFrom;

        /// <summary>The line under the bar: what the hours go by.</summary>
        public string Note => Lifts + (HasDaylight ? $" It gets dark at {Time(LightUntil)}." : "");

        private string Lifts => $"{(OpensWithLifts && ClosesWithLifts ? "It follows the lifts, which run" : "Lifts run")} {Time(LiftsOpen)} to {Time(LiftsClose)}.";

        /// <summary>The same over a hint, which may have said already when it gets dark.</summary>
        public string NoteOverHint => Hint.Contains("gets dark") ? Lifts : Note;

        public static string Time(int minute) => $"{minute / 60:00}:{minute % 60:00}";

        /// <summary>With one grip at <paramref name="minute"/>: a step apart at least, and within the day.</summary>
        public PisteHours Moved(bool closing, float minute)
        {
            PisteHours moved = this;
            int at = (int)Math.Round(minute / Step) * Step;
            if (closing)
            {
                moved.Closes = Math.Max(Opens + Step, Math.Min(24 * 60, at));
                moved.ClosesWithLifts = moved.Closes == LiftsClose;
            }
            else
            {
                moved.Opens = Math.Max(0, Math.Min(Closes - Step, at));
                moved.OpensWithLifts = moved.Opens == LiftsOpen;
            }
            return moved;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct Command
        {
            public ulong Record;
            public uint Opens, Closes;
        }

        public bool Send(ulong piste) => GameCommands.Submit("Kestrel.SetPisteHours", new Command
        {
            Record = piste,
            Opens = OpensWithLifts ? FollowsLifts : (uint)Opens,
            Closes = ClosesWithLifts ? FollowsLifts : (uint)Closes
        }).Accepted;
    }

    /// <summary>The opening hours in the panel of a piste: one bar with a grip at each end of the open time. Behind it the
    /// night, the daylight and the time now.</summary>
    internal sealed class PisteHoursBar
    {
        private const int Marks = 6, Patience = 120;

        private readonly Entity m_Bar, m_Light, m_Open, m_Now;
        private readonly Entity[] m_Grip = new Entity[2];
        private readonly ButtonClick[] m_Press = new ButtonClick[2];
        private readonly UITextComponent m_Title, m_Hours, m_Note, m_Hint;
        private readonly UITextComponent[] m_Mark = new UITextComponent[Marks];

        private ulong m_Piste;
        private PisteHours m_Shown;
        private float m_MinutesPerUnit; // of the canvas
        private int m_Held = -1;        // the grip that is dragged
        private float m_HeldFrom;       // the cursor there, pixels
        private int m_HeldMinute;
        private bool m_ButtonWasDown;
        private int m_Sent;             // frames left in which the piste can take the hours that were sent
        private PisteHours m_Before;    // what the piste had when the grip was let go

        /// <param name="part">Finds a part of the piste's panel by its name.</param>
        public PisteHoursBar(Func<string, Entity> part)
        {
            UITextComponent Text(string name) => part(name)?.GetComponent<UITextComponent>();
            m_Title = Text("Hours Title");
            m_Hours = Text("Hours Times");
            m_Bar = part("Hours Bar");
            m_Light = part("Hours Light");
            m_Open = part("Hours Open");
            m_Now = part("Hours Now");
            for (int i = 0; i < 2; ++i)
            {
                m_Grip[i] = part($"Hours Grip {i}");
                m_Press[i] = new ButtonClick(m_Grip[i]);
            }
            for (int i = 0; i < Marks; ++i)
                m_Mark[i] = Text($"Hours Mark {i}");
            m_Note = Text("Hours Note");
            m_Hint = Text("Hours Hint");
            SetText(m_Title, "Opening hours");
        }

        public void ApplyStyle()
        {
            Vector4 dark = new Vector4(0.07f, 0.09f, 0.11f, 1);
            KestrelChrome.Strong(m_Title);
            KestrelChrome.Strong(m_Hours);
            KestrelChrome.Small(m_Note);
            KestrelChrome.Small(m_Hint, muted: false);
            foreach (UITextComponent mark in m_Mark)
                KestrelChrome.Small(mark);
            KestrelChrome.Bar(m_Bar?.GetComponent<UIPanelComponent>(), new Vector4(0.35f, 0.40f, 0.47f, 1), dark);
            KestrelChrome.Bar(m_Light?.GetComponent<UIPanelComponent>(), new Vector4(0.95f, 0.83f, 0.45f, 1), Vector4.Zero);
            KestrelChrome.Bar(m_Open?.GetComponent<UIPanelComponent>(), new Vector4(0.25f, 0.62f, 0.33f, 1), Vector4.Zero);
            KestrelChrome.Bar(m_Now?.GetComponent<UIPanelComponent>(), new Vector4(0.85f, 0.13f, 0.11f, 1), Vector4.Zero);
            foreach (Entity grip in m_Grip)
            {
                var button = grip?.GetComponent<UIButtonComponent>();
                KestrelChrome.Control(button);
                // A flat look's buttons are as dark as the panel: on the bar they would not be seen.
                if (button == null || KestrelChrome.HasForm)
                    continue;
                button.NormalColor = new Vector4(0.84f, 0.89f, 0.94f, 1);
                button.HoveredColor = new Vector4(1, 1, 1, 1);
                button.PressedColor = new Vector4(0.62f, 0.78f, 0.92f, 1);
            }
        }

        /// <summary>Once per frame: drags the grips. The piste gets its new hours when one is let go.</summary>
        public void Update(bool shown)
        {
            foreach (ButtonClick press in m_Press)
                press.Poll();
            bool down = Input.IsMouseButtonDown(0), began = down && !m_ButtonWasDown;
            m_ButtonWasDown = down;
            if (!shown || InterfaceState.Hidden)
            {
                m_Held = -1;
                return;
            }
            float cursor = Input.GetMousePosition().X;
            for (int i = 0; i < 2 && began; ++i)
            {
                if (!m_Press[i].IsPressed)
                    continue;
                m_Held = i;
                m_HeldFrom = cursor;
                m_HeldMinute = i == 0 ? m_Shown.Opens : m_Shown.Closes;
                m_Before = m_Shown;
                m_Sent = 0;
                break;
            }
            if (m_Held < 0)
                return;
            float scale = CanvasRect.Scale(Input.GetWindowSize(), KestrelStyle.CanvasSize);
            m_Shown = m_Before.Moved(m_Held == 1, m_HeldMinute + (cursor - m_HeldFrom) / scale * m_MinutesPerUnit);
            if (down)
                return;
            m_Held = -1;
            m_Sent = !Same(m_Shown, m_Before) && m_Shown.Send(m_Piste) ? Patience : 1;
        }

        /// <summary>A grip is held, or the piste does not have its new hours yet.</summary>
        public bool IsChanging => m_Held >= 0 || m_Sent > 0;

        internal static bool Same(PisteHours a, PisteHours b) => a.Opens == b.Opens && a.Closes == b.Closes;

        /// <summary>Lays it out from <paramref name="y"/> down; returns where it ends. <paramref name="now"/> is the second
        /// of the day, or null.</summary>
        public float Lay(ulong piste, int? now, Action<Entity, float, float, float, float> put, Func<UITextComponent, UITextComponent, float, float> ends, float pad, float y, float width)
        {
            if (piste != m_Piste)
            {
                m_Piste = piste;
                m_Held = -1;
                m_Sent = 0;
            }
            if (!(PisteHours.Read(piste) is PisteHours hours))
                return y;
            // Until the command is carried out the grip stays where it was let go.
            if (m_Sent > 0)
                m_Sent = Same(hours, m_Before) ? m_Sent - 1 : 0;
            if (m_Held < 0 && m_Sent == 0)
                m_Shown = hours;
            hours = m_Shown;

            SetText(m_Hours, $"{PisteHours.Time(hours.Opens)} to {PisteHours.Time(hours.Closes)}");
            y = ends(m_Title, m_Hours, y) + KestrelChrome.Px(5);

            float g = UiText.Growth, bar = KestrelChrome.Px(24) * Math.Min(g, 1.5f), rim = KestrelChrome.Px(2), over = KestrelChrome.Px(6), grip = KestrelChrome.Px(14) * Math.Min(g, 1.5f);
            // While a grip is dragged the scale stays, or the bar would run away under it.
            int from = (m_Held >= 0 ? m_Before : hours).ScaleFrom, until = (m_Held >= 0 ? m_Before : hours).ScaleUntil;
            float left = pad + grip * 0.5f, room = width - grip, perMinute = room / (until - from);
            m_MinutesPerUnit = 1 / perMinute;
            float At(int minute) => Math.Max(0, Math.Min(until - from, minute - from)) * perMinute;
            y += over;
            put(m_Bar, left, y, room, bar);
            void Part(Entity entity, int begin, int end)
            {
                float a = Math.Max(rim, At(begin)), b = Math.Min(room - rim, At(end));
                if (b > a)
                    put(entity, a, rim, b - a, bar - 2 * rim);
            }
            if (hours.HasDaylight)
                Part(m_Light, hours.LightFrom, hours.LightUntil);
            Part(m_Open, hours.Opens, hours.Closes);
            if (now is int second && second / 60 >= from && second / 60 <= until)
                put(m_Now, left + At(second / 60) - rim, y - over * 0.5f, 2 * rim, bar + over);
            put(m_Grip[0], left + At(hours.Opens) - grip * 0.5f, y - over, grip, bar + 2 * over);
            put(m_Grip[1], left + At(hours.Closes) - grip * 0.5f, y - over, grip, bar + 2 * over);
            y += bar + over + KestrelChrome.Px(2);

            // As many hours under it as large letters leave room for.
            float line = UiText.Line(m_Mark[0]), last = float.MinValue;
            for (int i = 0; i < Marks; ++i)
            {
                int hour = from / 60 + (until - from) / 60 * i / (Marks - 1);
                SetText(m_Mark[i], $"{hour}:00");
                float word = UiText.Width(m_Mark[i]), x = Math.Max(pad, Math.Min(pad + width - word, left + At(hour * 60) - word * 0.5f));
                if (x < last + KestrelChrome.Px(8))
                    continue;
                put(m_Mark[i]?.Entity, x, y, word, line);
                last = x + word;
            }
            y += line + KestrelChrome.Px(4);

            // The module's words are about the hours the piste has, not about those under the pointer.
            bool hinted = hours.Hint.Length > 0 && m_Held < 0 && m_Sent == 0;
            SetText(m_Note, hinted ? hours.NoteOverHint : hours.Note);
            float note = UiText.Wrap(m_Note, width);
            put(m_Note?.Entity, pad, y, width, note);
            y += note;
            if (hinted)
            {
                SetText(m_Hint, hours.Hint);
                float hint = UiText.Wrap(m_Hint, width);
                put(m_Hint?.Entity, pad, y + KestrelChrome.Px(3), width, hint);
                y += hint + KestrelChrome.Px(3);
            }
            return y + KestrelChrome.Px(10);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
