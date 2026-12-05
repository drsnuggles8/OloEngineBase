using OloEngine;

namespace Kestrel.UI
{
    // Every colour the KESTREL game UI uses, in one place. A first style pass and
    // a UX experiment (AUD-14: themes and detailed layouts stay experiments): calm,
    // dark and translucent so the mountain stays the main interface (U-04). The
    // scene's widgets carry neutral colours; KestrelHud applies these at start, so
    // #1929's theme asset can replace this file without touching the scene.
    public static class KestrelStyle
    {
        public static readonly Vector4 Surface = new Vector4(0.045f, 0.06f, 0.075f, 0.78f);
        public static readonly Vector4 SurfaceRaised = new Vector4(0.09f, 0.115f, 0.135f, 0.9f);
        public static readonly Vector4 Hover = new Vector4(0.16f, 0.21f, 0.24f, 0.95f);
        public static readonly Vector4 Pressed = new Vector4(0.26f, 0.33f, 0.37f, 0.98f);
        public static readonly Vector4 Disabled = new Vector4(0.06f, 0.07f, 0.08f, 0.55f);
        public static readonly Vector4 Text = new Vector4(0.93f, 0.95f, 0.96f, 1.0f);
        public static readonly Vector4 TextMuted = new Vector4(0.66f, 0.72f, 0.76f, 1.0f);
        public static readonly Vector4 Accent = new Vector4(0.86f, 0.9f, 0.93f, 1.0f);

        // Tones back up a badge's glyph and label; they never carry the meaning alone.
        public static Vector4 Tone(BadgeTone tone) => tone switch
        {
            BadgeTone.Good => new Vector4(0.2f, 0.5f, 0.36f, 1.0f),
            BadgeTone.Caution => new Vector4(0.62f, 0.5f, 0.18f, 1.0f),
            BadgeTone.Alert => new Vector4(0.7f, 0.22f, 0.18f, 1.0f),
            _ => new Vector4(0.3f, 0.37f, 0.42f, 1.0f)
        };

        public static void Panel(UIPanelComponent panel, Vector4 color)
        {
            if (panel != null)
                panel.BackgroundColor = color;
        }

        public static void Button(UIButtonComponent button)
        {
            if (button == null)
                return;
            button.NormalColor = SurfaceRaised;
            button.HoveredColor = Hover;
            button.PressedColor = Pressed;
            button.DisabledColor = Disabled;
        }

        public static void Label(UITextComponent text, bool muted = false)
        {
            if (text != null)
                text.Color = muted ? TextMuted : Text;
        }
    }
}
