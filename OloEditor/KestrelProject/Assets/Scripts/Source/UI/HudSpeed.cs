using System;
using OloEngine;

namespace Kestrel.UI
{
    // Pause and the speeds, and Advance, at the top right, and the clock's state in words while the buttons
    // cannot tell it: why the game stopped by itself, or that it advances. In Glacier
    // Instrument a segmented track in a card (#2071): the running speed's segment is filled and
    // underlined. In a theme with a form (#2095) each speed is a disc, the running one larger, with a
    // painted ring. In Timber & Brass a brass dial hangs from the upper edge and its hand points at the
    // running speed; in Map & Notebook they are written on a strip of paper and one is ringed. Laid out from the right edge at the player's text size (#2097).
    internal sealed class HudSpeed
    {
        public const int Buttons = 7; // by SimSpeed: pause, five levels (#1842), watch (#2182)

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Panel, m_Track, m_Marker, m_Lamp, m_Advance;
        private readonly Entity m_Dial, m_DialPlate, m_Hand, m_Hub;
        private readonly Entity[] m_Buttons = new Entity[Buttons];
        private readonly UITextComponent[] m_Labels = new UITextComponent[Buttons];
        private readonly Entity m_PauseIcon;
        private readonly UITextComponent m_State, m_AdvanceLabel;
        private (string State, SimSpeed Speed, bool Available, bool Marker, int Max, float Text, int Style, int Layout, float Beside, float Below) m_Laid;
        private bool m_Said; // whether the state in words is shown
        private const float AuthoredTop = 9;
        // Where the next sign at the right edge can start, from the controls' top; negative: below them.
        private float m_SignTop = -1;

        public HudSpeed(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Panel = find("HUD Speed");
            m_Track = find("Speed Track");
            m_Marker = find("Speed Marker");
            m_Lamp = find("Speed Lamp");
            m_Advance = find("Advance Button");
            m_Dial = find("Speed Dial");
            m_DialPlate = find("Speed Dial Plate");
            m_Hand = find("Speed Dial Hand");
            m_Hub = find("Speed Dial Hub");
            m_AdvanceLabel = find("Advance Label")?.GetComponent<UITextComponent>();
            m_State = find("HUD Clock")?.GetComponent<UITextComponent>();
            m_PauseIcon = find("Speed Pause Icon");
            for (int i = 0; i < Buttons; ++i)
            {
                m_Buttons[i] = find($"Speed Button {i}");
                m_Labels[i] = find($"Speed Label {i}")?.GetComponent<UITextComponent>();
            }
        }

        public Entity Panel => m_Panel;

        private UIRectTransformComponent PanelRect => m_Panel?.GetComponent<UIRectTransformComponent>();

        /// <summary>The controls' left edge in canvas units.</summary>
        public float Left
        {
            get
            {
                var rect = PanelRect;
                return rect == null ? HudLayout.Canvas.X : HudLayout.Canvas.X + rect.AnchoredPosition.X - rect.SizeDelta.X;
            }
        }

        public float Bottom
        {
            get
            {
                var rect = PanelRect;
                return rect == null ? 0 : rect.AnchoredPosition.Y + rect.SizeDelta.Y;
            }
        }

        /// <summary>The first free line at the right edge: under the controls, or beside a dial.</summary>
        public float SignTop => m_SignTop < 0 ? Bottom + KestrelChrome.Px(10) : (PanelRect?.AnchoredPosition.Y ?? 0) + m_SignTop;

        /// <summary>Shows the clock's state and lays the controls out when anything about them changed.
        /// <paramref name="beside"/> is the room a sign at the right edge needs next to a dial. They stand at
        /// the upper edge, or from <paramref name="below"/> down where the readouts take the whole row.</summary>
        public void Present(IResortStateView view, string state, float beside, float below = 0)
        {
            bool available = view.ClockAvailable;
            SimSpeed speed = available ? view.Speed : (SimSpeed)(-1);
            bool marker = available && (!view.Advancing || view.Speed != SimSpeed.Paused);
            int most = Math.Min(Buttons - 1, SpeedControl.Slot(view.MaxSpeed)); // the last place on the track in use
            var now = (state, speed, available, marker, most, UiText.Drawn, KestrelStyle.Version, HudLayout.Revision, beside, below);
            if (now.Equals(m_Laid))
                return;
            m_Laid = now;
            // The way to the season is two advances: the words stay between them.
            m_Said = HudFormat.ClockStateIsNews(view) || state != HudFormat.ClockState(view);
            m_Visibility.SetShown(m_State?.Entity, m_Said);
            m_Visibility.SetShown(m_Lamp, m_Said);
            var rect = PanelRect;
            float top = below > 0 ? below : AuthoredTop;
            if (rect != null && Math.Abs(rect.AnchoredPosition.Y - top) > 0.25f)
                rect.AnchoredPosition = new Vector2(rect.AnchoredPosition.X, top);
            if (m_State != null && m_State.Text != state)
                m_State.Text = state;
            for (int i = 0; i < Buttons; ++i)
                m_Visibility.SetShown(m_Buttons[i], available && SpeedControl.Slot((SimSpeed)i) <= most);
            m_Visibility.SetShown(m_Advance, available);
            KestrelChrome.Strong(m_State);
            KestrelChrome.Strong(m_AdvanceLabel);
            BadgeTone tone = !available ? BadgeTone.Neutral : speed == SimSpeed.Paused ? BadgeTone.Caution : BadgeTone.Good;
            KestrelChrome.Pill(m_Lamp?.GetComponent<UIPanelComponent>(), KestrelStyle.Tone(tone), Vector4.Zero);
            // A dial hangs from the canvas' upper edge, so it is discs in a row where the controls go lower.
            bool dial = KestrelStyle.Form == KestrelForm.Boards && below <= 0;
            foreach (Entity part in new[] { m_Dial, m_DialPlate, m_Hand, m_Hub })
                m_Visibility.SetShown(part, dial);
            m_SignTop = -1;
            if (KestrelChrome.IsNotebook)
                m_Visibility.SetShown(m_Dial, available);
            if (dial)
                LayDial(speed, available ? most : -1, available, beside);
            else if (KestrelChrome.HasForm)
                LayDiscs(speed, available ? most : -1, available);
            else
                LayTrack(speed, marker);
        }

        private void LayTrack(SimSpeed speed, bool marker)
        {
            float g = UiText.Growth;
            KestrelChrome.Card(m_Panel?.GetComponent<UIPanelComponent>());
            var track = m_Track?.GetComponent<UIPanelComponent>();
            KestrelChrome.Inset(track);
            if (track != null)
                track.Pill = true;
            KestrelChrome.Pill(m_Marker?.GetComponent<UIPanelComponent>(), KestrelStyle.Accent, Vector4.Zero);
            m_Visibility.SetShown(m_PauseIcon, false);
            m_Visibility.SetShown(m_Marker, marker);
            m_Visibility.SetShown(m_Track, true);
            for (int i = 0; i < Buttons; ++i)
            {
                KestrelChrome.Quiet(m_Buttons[i]?.GetComponent<UIButtonComponent>(), m_Labels[i], (int)speed == i, pill: true);
                if (m_Labels[i] != null)
                    m_Labels[i].FontSize = KestrelChrome.BodyType;
                m_Visibility.SetShown(m_Labels[i]?.Entity, true);
            }
            KestrelChrome.Control(m_Advance?.GetComponent<UIButtonComponent>());

            float segment = 20 * g, pitch = segment + 1, trackWidth = Buttons * pitch + 6, trackHeight = segment + 4;
            float advance = Math.Max(62, UiText.Width(m_AdvanceLabel) + 18);
            // The state stands left of the track: "Speed 2" in the authored room, a stop reason in as much
            // as it needs, wrapped before the controls pass half the screen. Words too large for that stand
            // under the track, so that the controls leave the readouts their room.
            float fixedWidth = 19 + 1 + trackWidth + 6 + advance + 6, want = UiText.Width(m_State) + 2, most = HudLayout.Canvas.X * 0.62f - fixedWidth;
            bool under = m_Said && most < Math.Min(want, 60 * g);
            float room = !m_Said ? 0 : under ? trackWidth + 6 + advance - 11 : Math.Max(46, Math.Min(want, most));
            // Words larger than the track is tall push the state's line down.
            float text = m_Said ? UiText.Wrap(m_State, room) : 0, row = Math.Max(32, Math.Max(trackHeight, UiText.Line(m_AdvanceLabel)) + 8);
            float height = under ? row + text + 6 : Math.Max(row, text + 6), middle = (under ? row : height) * 0.5f;
            float line = under ? row + text * 0.5f : middle;
            m_Visibility.Place(m_State?.Entity, new Vector2(19, under ? row : 0), new Vector2(room, under ? text : height));
            m_Visibility.Place(m_Lamp, new Vector2(10, line - 2.5f), new Vector2(5, 5));
            float x = under || !m_Said ? 8 : 19 + room + 1;
            m_Visibility.Place(m_Track, new Vector2(x, middle - trackHeight * 0.5f), new Vector2(trackWidth, trackHeight));
            for (int i = 0; i < Buttons; ++i)
            {
                m_Visibility.Place(m_Buttons[i], new Vector2(x + 3 + pitch * SpeedControl.Slot((SimSpeed)i), middle - segment * 0.5f), new Vector2(segment, segment));
                m_Visibility.Place(m_Labels[i]?.Entity, Vector2.Zero, new Vector2(segment, segment));
            }
            int running = SpeedControl.Slot(speed);
            m_Visibility.Place(m_Marker, new Vector2(x + 3 + pitch * running + (segment - 6) * 0.5f, middle + trackHeight * 0.5f - 1), new Vector2(6, 1.5f));
            x += trackWidth + 6;
            m_Visibility.Place(m_Advance, new Vector2(x, middle - trackHeight * 0.5f), new Vector2(advance, trackHeight));
            m_Visibility.Place(m_AdvanceLabel?.Entity, Vector2.Zero, new Vector2(advance, trackHeight));
            Resize(x + advance + 6, height);
        }

        private void LayDiscs(SimSpeed speed, int most, bool available)
        {
            KestrelChrome.Clear(m_Panel?.GetComponent<UIPanelComponent>());
            // The larger, ringed disc marks the running speed here; the marker keeps the theme's accent.
            KestrelChrome.Pill(m_Marker?.GetComponent<UIPanelComponent>(), KestrelStyle.Accent, Vector4.Zero);
            m_Visibility.SetShown(m_Marker, false);
            m_Visibility.SetShown(m_Labels[0]?.Entity, false);
            m_Visibility.SetShown(m_PauseIcon, true);
            float grown = HudLayout.Instrument(0.52f), disc = KestrelChrome.Px(44) * grown, running = KestrelChrome.Px(54) * grown, gap = KestrelChrome.Px(5);
            bool paper = KestrelChrome.IsNotebook;
            KestrelChrome.Part(m_Advance?.GetComponent<UIButtonComponent>(), m_AdvanceLabel, paper ? UiPart.Button : UiPart.Arm, false);
            float advanceHeight = UiText.Line(m_AdvanceLabel) + KestrelChrome.Px(16), tip = paper ? KestrelChrome.Px(6) : Math.Min(advanceHeight * 0.42f, KestrelChrome.Px(34));
            float before = KestrelChrome.Px(paper ? 20 : 15), strip = paper ? KestrelChrome.Px(10) : 0;
            float advance = available ? before + UiText.Width(m_AdvanceLabel) + KestrelChrome.Px(8) + tip : 0;
            float discs = 2 * strip;
            for (int slot = 0; slot <= most; ++slot)
                discs += (speed == SpeedControl.At(slot) ? running : disc) + gap;
            // The state in words on its own plate, before the discs; under them where the row is full.
            float pad = KestrelChrome.Px(14), lamp = KestrelChrome.Px(11);
            float want = UiText.Width(m_State) + 2 * pad + lamp + KestrelChrome.Px(8);
            float controls = discs + advance, limit = HudLayout.Canvas.X * 0.56f;
            bool under = m_Said && controls + gap + want > limit;
            float plate = under ? Math.Min(want, Math.Max(controls, KestrelChrome.Px(200))) : want;
            float textWidth = plate - 2 * pad - lamp - KestrelChrome.Px(8);
            float plateHeight = m_Said ? UiText.Wrap(m_State, textWidth) + KestrelChrome.Px(16) : 0;
            float width = !m_Said ? controls : under ? Math.Max(controls, plate) : controls + gap + plate;
            float row = Math.Max(Math.Max(running, plateHeight), available ? advanceHeight : 0);
            if (under)
                row = Math.Max(running, available ? advanceHeight : 0);
            float middle = row * 0.5f, x = width - controls;
            if (paper && available)
            {
                KestrelChrome.Dress(m_Dial?.GetComponent<UIPanelComponent>(), UiPart.Station, UiPaint.Plain);
                float tall = running + KestrelChrome.Px(4);
                m_Visibility.Place(m_Dial, new Vector2(x, middle - tall * 0.5f), new Vector2(discs - gap, tall));
            }
            x += strip;
            for (int slot = 0; slot <= most; ++slot)
            {
                int i = (int)SpeedControl.At(slot);
                bool on = (int)speed == i;
                float size = on ? running : disc;
                KestrelChrome.Part(m_Buttons[i]?.GetComponent<UIButtonComponent>(), m_Labels[i], UiPart.Disc, on);
                if (paper && !on)
                    Bare(m_Buttons[i]?.GetComponent<UIButtonComponent>());
                if (m_Labels[i] != null)
                    m_Labels[i].FontSize = KestrelChrome.BodyType * (on ? 1.35f : 1.12f) * grown / UiText.Growth; // with the disc, as on the dial
                m_Visibility.Place(m_Buttons[i], new Vector2(x, middle - size * 0.5f), new Vector2(size, size));
                m_Visibility.Place(m_Labels[i]?.Entity, Vector2.Zero, new Vector2(size, size));
                if (i == 0)
                {
                    float icon = size * 0.46f;
                    KestrelChrome.Icon(m_PauseIcon?.GetComponent<UIImageComponent>(), "pause", KestrelChrome.Paint(UiPart.Disc, on ? UiPaint.Main : UiPaint.Plain).Ink);
                    m_Visibility.Place(m_PauseIcon, new Vector2((size - icon) * 0.5f, (size - icon) * 0.5f), new Vector2(icon, icon));
                }
                x += size + gap;
            }
            if (available)
            {
                m_Visibility.Place(m_Advance, new Vector2(width - advance, middle - advanceHeight * 0.5f), new Vector2(advance, advanceHeight));
                KestrelChrome.FitOutline(m_Advance?.GetComponent<UIButtonComponent>(), UiPart.Arm, advanceHeight);
                m_Visibility.Place(m_AdvanceLabel?.Entity, new Vector2(before, 0), new Vector2(advance - before - tip, advanceHeight));
            }
            KestrelChrome.Dress(m_Track?.GetComponent<UIPanelComponent>(), UiPart.Figure, UiPaint.Plain);
            m_Visibility.SetShown(m_Track, m_Said);
            float plateX = under ? width - plate : 0, plateY = under ? row + KestrelChrome.Px(8) : middle - plateHeight * 0.5f;
            m_Visibility.Place(m_Track, new Vector2(plateX, plateY), new Vector2(plate, plateHeight));
            m_Visibility.Place(m_Lamp, new Vector2(plateX + pad, plateY + (plateHeight - lamp) * 0.5f), new Vector2(lamp, lamp));
            m_Visibility.Place(m_State?.Entity, new Vector2(plateX + pad + lamp + KestrelChrome.Px(8), plateY), new Vector2(textWidth, plateHeight));
            Resize(width, under ? plateY + plateHeight : row);
        }

        // The lower half of a dial hangs from the canvas' upper edge: pause at its left, the fastest speed
        // at its right. Advance and the problems sign stand beside it, the clock's state under it.
        private void LayDial(SimSpeed speed, int most, bool available, float beside)
        {
            const float first = 258, step = 26; // degrees clockwise from up
            float grown = HudLayout.Instrument(0.52f), radius = KestrelChrome.Px(120) * grown;
            KestrelChrome.Clear(m_Panel?.GetComponent<UIPanelComponent>());
            KestrelChrome.Pill(m_Marker?.GetComponent<UIPanelComponent>(), KestrelStyle.Accent, Vector4.Zero);
            m_Visibility.SetShown(m_Marker, false);
            m_Visibility.SetShown(m_Labels[0]?.Entity, false);
            m_Visibility.SetShown(m_PauseIcon, true);
            KestrelChrome.Part(m_Advance?.GetComponent<UIButtonComponent>(), m_AdvanceLabel, UiPart.Button, false, UiPaint.Main);
            float advance = available ? UiText.Width(m_AdvanceLabel) + KestrelChrome.Px(36) : 0;
            float advanceHeight = UiText.Line(m_AdvanceLabel) + KestrelChrome.Px(14);
            float width = 2 * radius + KestrelChrome.Px(14) + Math.Max(advance, beside);
            float up = -(PanelRect?.AnchoredPosition.Y ?? 0); // the canvas' edge, seen from the panel

            PartPaint face = KestrelChrome.Paint(UiPart.Dial, UiPaint.Plain);
            KestrelChrome.Dress(m_Dial?.GetComponent<UIPanelComponent>(), UiPart.Dial, face);
            m_Visibility.Place(m_Dial, new Vector2(0, up - radius), new Vector2(2 * radius, 2 * radius));
            KestrelChrome.Dress(m_DialPlate?.GetComponent<UIPanelComponent>(), UiPart.Disc, UiPaint.Plain);
            float plateRadius = radius * 0.6f;
            m_Visibility.Place(m_DialPlate, new Vector2(radius - plateRadius, up - plateRadius), new Vector2(2 * plateRadius, 2 * plateRadius));
            int running = Math.Min(Buttons - 1, SpeedControl.Slot(speed));
            var hand = m_Hand?.GetComponent<UIPanelComponent>();
            if (hand != null)
            {
                KestrelChrome.Clear(hand);
                hand.BackgroundColor = face.Ink;
                hand.Outline = (int)UIOutline.Needle;
                hand.OutlineSize = KestrelChrome.Px(8) * grown;
                hand.OutlineAngles = new Vector2(first - step * running, 0);
            }
            float reach = radius * 0.62f;
            m_Visibility.Place(m_Hand, new Vector2(radius - reach, up - reach), new Vector2(2 * reach, 2 * reach));
            KestrelChrome.Dress(m_Hub?.GetComponent<UIPanelComponent>(), UiPart.Disc, UiPaint.Plain);
            float hub = KestrelChrome.Px(24) * grown;
            m_Visibility.Place(m_Hub, new Vector2(radius - hub * 0.5f, up - hub * 0.5f), new Vector2(hub, hub));

            float size = radius * 0.32f;
            for (int slot = 0; slot <= most; ++slot)
            {
                int i = (int)SpeedControl.At(slot);
                bool on = (int)speed == i;
                double angle = (first - step * slot) * Math.PI / 180;
                float x = radius + (float)Math.Sin(angle) * radius * 0.775f, y = up - (float)Math.Cos(angle) * radius * 0.775f;
                var button = m_Buttons[i]?.GetComponent<UIButtonComponent>();
                // A number printed on the face: a lamp behind it while it runs, a brass knob under the pointer.
                KestrelChrome.Part(button, m_Labels[i], UiPart.Disc, on);
                if (!on)
                    Bare(button);
                if (m_Labels[i] != null)
                {
                    m_Labels[i].SetFont(KestrelStyle.DisplayFont);
                    // The figures grow with the dial they are printed on, not with the words around it.
                    m_Labels[i].FontSize = KestrelChrome.BodyType * 1.2f * grown / UiText.Growth;
                }
                m_Visibility.Place(m_Buttons[i], new Vector2(x - size * 0.5f, y - size * 0.5f), new Vector2(size, size));
                m_Visibility.Place(m_Labels[i]?.Entity, Vector2.Zero, new Vector2(size, size));
                if (i == 0)
                {
                    float icon = size * 0.5f;
                    KestrelChrome.Icon(m_PauseIcon?.GetComponent<UIImageComponent>(), "pause", KestrelChrome.Paint(UiPart.Disc, on ? UiPaint.Main : UiPaint.Plain).Ink);
                    m_Visibility.Place(m_PauseIcon, new Vector2((size - icon) * 0.5f, (size - icon) * 0.5f), new Vector2(icon, icon));
                }
            }
            if (available)
            {
                m_Visibility.Place(m_Advance, new Vector2(width - advance, 0), new Vector2(advance, advanceHeight));
                m_Visibility.Place(m_AdvanceLabel?.Entity, Vector2.Zero, new Vector2(advance, advanceHeight));
            }
            m_SignTop = (available ? advanceHeight : 0) + KestrelChrome.Px(12);

            // The state in words on a small board under the dial.
            KestrelChrome.Dress(m_Track?.GetComponent<UIPanelComponent>(), UiPart.Button, UiPaint.Plain);
            m_Visibility.SetShown(m_Track, m_Said);
            if (!m_Said)
            {
                Resize(width, Math.Max(up + radius, available ? advanceHeight : 0));
                return;
            }
            float pad = KestrelChrome.Px(14), lamp = KestrelChrome.Px(11), before = pad + lamp + KestrelChrome.Px(8);
            float board = Math.Min(UiText.Width(m_State) + before + pad, 2 * radius), textWidth = board - before - pad;
            float boardHeight = UiText.Wrap(m_State, textWidth) + KestrelChrome.Px(12), boardX = radius - board * 0.5f, boardY = up + radius + KestrelChrome.Px(8);
            m_Visibility.Place(m_Track, new Vector2(boardX, boardY), new Vector2(board, boardHeight));
            m_Visibility.Place(m_Lamp, new Vector2(boardX + pad, boardY + (boardHeight - lamp) * 0.5f), new Vector2(lamp, lamp));
            m_Visibility.Place(m_State?.Entity, new Vector2(boardX + before, boardY), new Vector2(textWidth, boardHeight));
            Resize(width, boardY + boardHeight);
        }

        // A figure printed on what lies under it: the disc shows only under the pointer.
        private static void Bare(UIButtonComponent button)
        {
            if (button == null)
                return;
            PartPaint disc = KestrelChrome.Paint(UiPart.Disc, UiPaint.Plain);
            button.NormalColor = Vector4.Zero;
            button.Gradient = false;
            button.HoveredColor = KestrelChrome.IsNotebook ? disc.Hover : disc.Fill;
            button.PressedColor = disc.Pressed;
            button.BorderWidth = 0;
            button.LineWidth = 0;
            button.ShadowBlur = 0;
            button.ShadowColor = Vector4.Zero;
            // Depth and a round shade are painted whatever the fill: they made a black disc of a clear one.
            button.Sheen = 0;
            button.Depth = 0;
            button.Radial = false;
        }

        private void Resize(float width, float height)
        {
            var rect = PanelRect;
            if (rect != null && (Math.Abs(rect.SizeDelta.X - width) > 0.25f || Math.Abs(rect.SizeDelta.Y - height) > 0.25f))
                rect.SizeDelta = new Vector2(width, height);
        }
    }
}
