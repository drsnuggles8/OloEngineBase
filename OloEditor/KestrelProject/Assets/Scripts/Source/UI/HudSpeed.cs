using System;
using OloEngine;

namespace Kestrel.UI
{
    // The clock's state in words, pause and the speeds, and Advance, at the top right. In Glacier
    // Instrument a segmented track in a card (#2071): the running speed's segment is filled and
    // underlined. In a theme with a form (#2095) each speed is a disc, the running one larger, with a
    // painted ring. Laid out from the right edge at the player's text size (#2097).
    internal sealed class HudSpeed
    {
        public const int Buttons = 6; // pause + five levels (#1842)

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Panel, m_Track, m_Marker, m_Lamp, m_Advance;
        private readonly Entity[] m_Buttons = new Entity[Buttons];
        private readonly UITextComponent[] m_Labels = new UITextComponent[Buttons];
        private readonly Entity m_PauseIcon;
        private readonly UITextComponent m_State, m_AdvanceLabel;
        private (string State, SimSpeed Speed, bool Available, bool Marker, int Max, float Growth, int Style, int Layout) m_Laid = (null, 0, false, false, 0, 0, 0, 0);

        public HudSpeed(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Panel = find("HUD Speed");
            m_Track = find("Speed Track");
            m_Marker = find("Speed Marker");
            m_Lamp = find("Speed Lamp");
            m_Advance = find("Advance Button");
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

        /// <summary>Shows the clock's state and lays the controls out when anything about them changed.</summary>
        public void Present(IResortStateView view, string state)
        {
            bool available = view.ClockAvailable;
            SimSpeed speed = available ? view.Speed : (SimSpeed)(-1);
            bool marker = available && (!view.Advancing || view.Speed != SimSpeed.Paused);
            int most = Math.Min(Buttons - 1, (int)view.MaxSpeed);
            var now = (state, speed, available, marker, most, UiText.Growth, KestrelStyle.Version, HudLayout.Revision);
            if (now.Equals(m_Laid))
                return;
            m_Laid = now;
            if (m_State != null && m_State.Text != state)
                m_State.Text = state;
            for (int i = 0; i < Buttons; ++i)
                m_Visibility.SetShown(m_Buttons[i], available && i <= most);
            m_Visibility.SetShown(m_Advance, available);
            KestrelChrome.Strong(m_State);
            KestrelChrome.Strong(m_AdvanceLabel);
            BadgeTone tone = !available ? BadgeTone.Neutral : speed == SimSpeed.Paused ? BadgeTone.Caution : BadgeTone.Good;
            KestrelChrome.Pill(m_Lamp?.GetComponent<UIPanelComponent>(), KestrelStyle.Tone(tone), Vector4.Zero);
            if (KestrelChrome.HasForm)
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
            // as it needs, wrapped before the controls pass half the screen.
            float fixedWidth = 19 + 1 + trackWidth + 6 + advance + 6;
            float room = Math.Max(46, Math.Min(UiText.Width(m_State) + 2, HudLayout.Canvas.X * 0.62f - fixedWidth));
            float text = UiText.Wrap(m_State, room);
            float height = Math.Max(32, Math.Max(trackHeight + 8, text + 6)), middle = height * 0.5f;
            m_Visibility.Place(m_State?.Entity, new Vector2(19, 0), new Vector2(room, height));
            m_Visibility.Place(m_Lamp, new Vector2(10, middle - 2.5f), new Vector2(5, 5));
            float x = 19 + room + 1;
            m_Visibility.Place(m_Track, new Vector2(x, middle - trackHeight * 0.5f), new Vector2(trackWidth, trackHeight));
            for (int i = 0; i < Buttons; ++i)
            {
                m_Visibility.Place(m_Buttons[i], new Vector2(x + 3 + pitch * i, middle - segment * 0.5f), new Vector2(segment, segment));
                m_Visibility.Place(m_Labels[i]?.Entity, Vector2.Zero, new Vector2(segment, segment));
            }
            int running = Math.Max(0, (int)speed);
            m_Visibility.Place(m_Marker, new Vector2(x + 3 + pitch * running + (segment - 6) * 0.5f, middle + trackHeight * 0.5f - 1), new Vector2(6, 1.5f));
            x += trackWidth + 6;
            m_Visibility.Place(m_Advance, new Vector2(x, middle - trackHeight * 0.5f), new Vector2(advance, trackHeight));
            m_Visibility.Place(m_AdvanceLabel?.Entity, Vector2.Zero, new Vector2(advance, trackHeight));
            Resize(x + advance + 6, height);
        }

        private void LayDiscs(SimSpeed speed, int most, bool available)
        {
            float g = UiText.Growth;
            KestrelChrome.Clear(m_Panel?.GetComponent<UIPanelComponent>());
            // The larger, ringed disc marks the running speed here; the marker keeps the theme's accent.
            KestrelChrome.Pill(m_Marker?.GetComponent<UIPanelComponent>(), KestrelStyle.Accent, Vector4.Zero);
            m_Visibility.SetShown(m_Marker, false);
            m_Visibility.SetShown(m_Labels[0]?.Entity, false);
            m_Visibility.SetShown(m_PauseIcon, true);
            float disc = KestrelChrome.Px(44) * g, running = KestrelChrome.Px(54) * g, gap = KestrelChrome.Px(5);
            KestrelChrome.Part(m_Advance?.GetComponent<UIButtonComponent>(), m_AdvanceLabel, UiPart.Arm, false);
            float advanceHeight = UiText.Line(m_AdvanceLabel) + KestrelChrome.Px(16), tip = Math.Min(advanceHeight * 0.42f, KestrelChrome.Px(34));
            float advance = available ? KestrelChrome.Px(15) + UiText.Width(m_AdvanceLabel) + KestrelChrome.Px(8) + tip : 0;
            float discs = 0;
            for (int i = 0; i <= most; ++i)
                discs += ((int)speed == i ? running : disc) + gap;
            // The state in words on its own plate, before the discs; under them where the row is full.
            float pad = KestrelChrome.Px(14), lamp = KestrelChrome.Px(11);
            float want = UiText.Width(m_State) + 2 * pad + lamp + KestrelChrome.Px(8);
            float controls = discs + advance, limit = HudLayout.Canvas.X * 0.56f;
            bool under = controls + gap + want > limit;
            float plate = under ? Math.Min(want, Math.Max(controls, KestrelChrome.Px(200))) : want;
            float textWidth = plate - 2 * pad - lamp - KestrelChrome.Px(8);
            float plateHeight = UiText.Wrap(m_State, textWidth) + KestrelChrome.Px(16);
            float width = under ? Math.Max(controls, plate) : controls + gap + plate, row = Math.Max(running, plateHeight);
            if (under)
                row = running;
            float middle = row * 0.5f, x = width - controls;
            for (int i = 0; i <= most; ++i)
            {
                bool on = (int)speed == i;
                float size = on ? running : disc;
                KestrelChrome.Part(m_Buttons[i]?.GetComponent<UIButtonComponent>(), m_Labels[i], UiPart.Disc, on);
                if (m_Labels[i] != null)
                    m_Labels[i].FontSize = KestrelChrome.BodyType * (on ? 1.35f : 1.12f);
                m_Visibility.Place(m_Buttons[i], new Vector2(x, middle - size * 0.5f), new Vector2(size, size));
                m_Visibility.Place(m_Labels[i]?.Entity, Vector2.Zero, new Vector2(size, size));
                if (i == 0)
                {
                    float icon = size * 0.46f;
                    KestrelChrome.Icon(m_PauseIcon?.GetComponent<UIImageComponent>(), "pause", KestrelChrome.Paint(on ? UiPaint.Main : UiPaint.Plain).Ink);
                    m_Visibility.Place(m_PauseIcon, new Vector2((size - icon) * 0.5f, (size - icon) * 0.5f), new Vector2(icon, icon));
                }
                x += size + gap;
            }
            if (available)
            {
                m_Visibility.Place(m_Advance, new Vector2(width - advance, middle - advanceHeight * 0.5f), new Vector2(advance, advanceHeight));
                KestrelChrome.FitOutline(m_Advance?.GetComponent<UIButtonComponent>(), UiPart.Arm, advanceHeight);
                m_Visibility.Place(m_AdvanceLabel?.Entity, new Vector2(KestrelChrome.Px(15), 0), new Vector2(advance - KestrelChrome.Px(15) - tip, advanceHeight));
            }
            KestrelChrome.Dress(m_Track?.GetComponent<UIPanelComponent>(), UiPart.Figure, KestrelChrome.Paint(UiPaint.Plain));
            m_Visibility.SetShown(m_Track, true);
            float plateX = under ? width - plate : 0, plateY = under ? row + KestrelChrome.Px(8) : middle - plateHeight * 0.5f;
            m_Visibility.Place(m_Track, new Vector2(plateX, plateY), new Vector2(plate, plateHeight));
            m_Visibility.Place(m_Lamp, new Vector2(plateX + pad, plateY + (plateHeight - lamp) * 0.5f), new Vector2(lamp, lamp));
            m_Visibility.Place(m_State?.Entity, new Vector2(plateX + pad + lamp + KestrelChrome.Px(8), plateY), new Vector2(textWidth, plateHeight));
            Resize(width, under ? plateY + plateHeight : row);
        }

        private void Resize(float width, float height)
        {
            var rect = PanelRect;
            if (rect != null && (Math.Abs(rect.SizeDelta.X - width) > 0.25f || Math.Abs(rect.SizeDelta.Y - height) > 0.25f))
                rect.SizeDelta = new Vector2(width, height);
        }
    }
}
