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

        public static readonly Vector2 CanvasSize = new Vector2(1280, 720);
        public const float LiftPanelTop = 46;
        public const float LiftPanelCollapsedHeight = 160;
        public const float DetailTop = 226;
        public const float DetailLineHeight = 12.4f;
        public const float FeedRowHeight = 34;
        public const float PanelInset = 12;
        public const float DetailsY = 124;
        public const float RouteDetailsY = 190;
        public const float DisabledIntensity = 0.65f;
        public const float PanelGap = 8;
        public const float ActionHeight = 26;
        public const float ActionType = 14;
        public static readonly Vector4 Preview = new Vector4(0.06f, 0.72f, 0.62f, 1);
        public static readonly Vector4 Invalid = new Vector4(0.96f, 0.15f, 0.04f, 1);
        public static readonly Vector4 Selected = new Vector4(1, 0.76f, 0.06f, 1);

        public static float SpeedMarkerX(SimSpeed speed) => 10 + (int)speed * 38;

        private const float HoverWidth = 250;
        private const float HoverHeight = 30;

        public static Vector2 HoverPosition(Vector2 cursor, Vector2 viewport, float scale, Vector2 legendInset)
        {
            float x = cursor.X / scale, y = cursor.Y / scale;
            float width = viewport.X / scale, height = viewport.Y / scale;
            float top = y - HoverHeight - PanelGap;
            if (top < 0)
                top = y + PanelGap;
            // The legend is anchored to the bottom right and draws over the label.
            float right = top + HoverHeight + PanelGap > height - legendInset.Y ? width - legendInset.X : width;
            float left = x + PanelGap;
            if (left + HoverWidth + PanelGap > right)
                left = x - HoverWidth - PanelGap;
            float maxLeft = System.Math.Max(0, right - HoverWidth - PanelGap);
            return new Vector2(System.Math.Max(0, System.Math.Min(left, maxLeft)), top);
        }

        public static void ActionLabel(UITextComponent label)
        {
            Label(label);
            if (label != null)
                label.FontSize = ActionType;
        }

        public static void Size(Entity entity, float width, float height)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect != null)
                rect.SizeDelta = new Vector2(width, height);
        }

        public static void RouteWidget(Entity entity, string key)
        {
            float width = key switch
            {
                "Return" => 182,
                "Edit" => 182,
                "Remove" => 126,
                "Resume" => 220,
                "Quit Game" => 220,
                _ => 100
            };
            Size(entity, width, key == "Resume" || key == "Quit Game" ? 38 : ActionHeight);
        }

        public static void PanelSizes(Entity pause, Entity notice, Entity hover)
        {
            Size(pause, 252, 160);
            Size(notice, 428, 32);
            Size(hover, HoverWidth, HoverHeight);
        }

        public static void DockSizes(Entity dock, Entity maps, Entity menu)
        {
            Size(dock, 76, 38);
            Size(maps, 76, 166);
            Size(menu, 392, 270);
        }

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
