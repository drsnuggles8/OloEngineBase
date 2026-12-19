using System;
using OloEngine;

namespace Kestrel.UI
{
    // The shapes of the 2026-12 mockups (#2071) on the engine's styled UI primitives (#2078):
    // rounded, bordered, shadowed and gradient cards, pills, vector icons, segmented bars and
    // the Closed/Test/Open state tiles with lamps. Every value comes from the active
    // KestrelTheme, so a theme swap reshapes the panels as well as recolouring them.
    //
    // Theme lengths and type sizes are the mockups' pixels at 1920x1080. The HUD canvas is
    // authored at 1280x720 and scaled up 1.5x at 1080p, so each length is converted once here.
    public static class KestrelChrome
    {
        /// <summary>Canvas units per mockup pixel (1280 / 1920).</summary>
        public const float PxToCanvas = 1280.0f / 1920.0f;

        public static float Px(float mockupPixels) => mockupPixels * PxToCanvas;

        // The engine's FontSize sets a slightly smaller em than a CSS font-size: measured against the
        // mockups at 1080p, a label needs 1.2x the mockup's pixel size to render as large.
        public const float CssToEngineType = 1.2f;

        private static float Type(float mockupPixels) => Px(mockupPixels) * CssToEngineType;

        // Type scale, in canvas units.
        public static float TitleType => Type(KestrelStyle.HeadingSize + 2);
        public static float BodyType => Type(KestrelStyle.BodySize);
        public static float SmallType => Type(KestrelStyle.BodySize - 1.5f);
        public static float MicroType => Type(KestrelStyle.MicroLabelSize);
        public static float ValueType => Type(KestrelStyle.BodySize + 1);

        public static float PanelRadius => Px(KestrelStyle.PanelRadius);
        public static float ControlRadius => Px(KestrelStyle.ControlRadius);
        public static float BorderWidth => Px(KestrelStyle.BorderWidth);

        private static Vector4 Corners(float radius) => new Vector4(radius, radius, radius, radius);

        private static Vector4 Darken(Vector4 color, float factor) =>
            new Vector4(color.X * factor, color.Y * factor, color.Z * factor, color.W);

        private static Vector4 WithAlpha(Vector4 color, float alpha) => new Vector4(color.X, color.Y, color.Z, alpha);

        /// <summary>The drop shadow every floating panel casts on the snow.</summary>
        public static Vector4 ShadowColor => KestrelStyle.Theme.IsLight
            ? new Vector4(0.09f, 0.13f, 0.18f, 0.20f)
            : new Vector4(0.0f, 0.0f, 0.0f, 0.42f);

        /// <summary>A floating panel: rounded, bordered, a vertical gradient and a soft shadow.</summary>
        public static void Card(UIPanelComponent panel)
        {
            if (panel == null)
                return;
            Vector4 surface = KestrelStyle.Surface;
            panel.BackgroundColor = surface;
            panel.CornerRadii = Corners(PanelRadius);
            panel.BorderWidth = BorderWidth;
            panel.BorderColor = KestrelStyle.Border;
            panel.DashedBorder = false;
            panel.Gradient = true;
            panel.GradientEnd = KestrelStyle.Theme.IsLight ? Darken(surface, 0.965f) : Darken(surface, 0.72f);
            panel.ShadowOffset = new Vector2(0, Px(KestrelStyle.Theme.IsLight ? 5 : 9));
            panel.ShadowBlur = Px(KestrelStyle.Theme.IsLight ? 16 : 28);
            panel.ShadowColor = ShadowColor;
            panel.Pill = false;
        }

        /// <summary>A card inside a panel (a telemetry tile, a tab strip): inset fill, subtle border, no shadow.</summary>
        public static void Inset(UIPanelComponent panel) => Inset(panel, KestrelStyle.SurfaceInset, KestrelStyle.BorderSubtle);

        public static void Inset(UIPanelComponent panel, Vector4 fill, Vector4 border, bool dashed = false)
        {
            if (panel == null)
                return;
            panel.BackgroundColor = fill;
            panel.CornerRadii = Corners(ControlRadius);
            panel.BorderWidth = BorderWidth;
            panel.BorderColor = border;
            panel.DashedBorder = dashed;
            panel.Gradient = false;
            panel.ShadowBlur = 0;
            panel.ShadowColor = Vector4.Zero;
            panel.Pill = false;
        }

        /// <summary>A one-pixel divider.</summary>
        public static void Rule(UIPanelComponent panel)
        {
            if (panel == null)
                return;
            panel.BackgroundColor = KestrelStyle.BorderSubtle;
            panel.CornerRadii = Vector4.Zero;
            panel.BorderWidth = 0;
            panel.Gradient = false;
            panel.ShadowBlur = 0;
            panel.ShadowColor = Vector4.Zero;
            panel.Pill = false;
        }

        /// <summary>A badge or lamp: a pill in a fill colour with an optional border.</summary>
        public static void Pill(UIPanelComponent panel, Vector4 fill, Vector4 border)
        {
            if (panel == null)
                return;
            panel.BackgroundColor = fill;
            panel.BorderWidth = border.W > 0 ? BorderWidth : 0;
            panel.BorderColor = border;
            panel.DashedBorder = false;
            panel.Gradient = false;
            panel.ShadowBlur = 0;
            panel.ShadowColor = Vector4.Zero;
            panel.Pill = true;
        }

        /// <summary>An ordinary button: theme fills, control radius, a subtle border.</summary>
        public static void Control(UIButtonComponent button, bool pill = false)
        {
            if (button == null)
                return;
            KestrelStyle.Button(button);
            Shape(button, KestrelStyle.Border, pill);
        }

        /// <summary>A tab, rail tool or option that is on or off: active fill and accent border when on.</summary>
        public static void Toggle(UIButtonComponent button, UITextComponent label, bool on, bool pill = false)
        {
            KestrelStyle.ToggleButton(button, label, on);
            if (button == null)
                return;
            Shape(button, on && button.Interactable ? KestrelStyle.ActiveBorder : KestrelStyle.BorderSubtle, pill);
            if (!on)
                button.NormalColor = WithAlpha(KestrelStyle.SurfaceRaised, KestrelStyle.SurfaceRaised.W * 0.55f);
        }

        /// <summary>A transparent button that only shows a fill on hover (tabs, rail tools at rest).</summary>
        public static void Quiet(UIButtonComponent button, UITextComponent label, bool on, bool pill = false)
        {
            Toggle(button, label, on, pill);
            if (button != null && !on)
            {
                button.NormalColor = Vector4.Zero;
                button.BorderWidth = 0;
            }
        }

        /// <summary>A close or icon-only button: no fill at rest, a fill on hover.</summary>
        public static void IconButton(UIButtonComponent button)
        {
            if (button == null)
                return;
            KestrelStyle.Button(button);
            button.NormalColor = WithAlpha(KestrelStyle.SurfaceRaised, 0.0f);
            Shape(button, KestrelStyle.Border, pill: false);
        }

        private static void Shape(UIButtonComponent button, Vector4 border, bool pill)
        {
            button.CornerRadii = Corners(ControlRadius);
            button.BorderWidth = BorderWidth;
            button.BorderColor = border;
            button.DashedBorder = false;
            button.Gradient = false;
            button.ShadowBlur = 0;
            button.ShadowColor = Vector4.Zero;
            button.Pill = pill;
            button.Selected = false;
            button.DisabledDashed = true;
        }

        /// <summary>A vector icon from the engine's instrument atlas, tinted.</summary>
        public static void Icon(UIImageComponent image, string name, Vector4 color)
        {
            if (image == null)
                return;
            if (image.IconName != name)
                image.IconName = name;
            image.Color = color;
        }

        /// <summary>Small caps over a section: muted or accent ink, micro size, tracked.</summary>
        public static void Caps(UITextComponent text, bool accent = false)
        {
            if (text == null)
                return;
            KestrelStyle.MicroLabel(text, muted: true);
            text.FontSize = MicroType;
            text.Kerning = Math.Max(KestrelStyle.MicroLabelTracking, 0.06f);
            if (accent)
                text.Color = AccentInk;
        }

        /// <summary>The accent as ink: the theme's accent where it reads on the panel, else the text colour.</summary>
        public static Vector4 AccentInk =>
            KestrelStyle.ContrastRatio(KestrelStyle.Accent, KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop)) >= 4.5f
                ? KestrelStyle.Accent
                : KestrelStyle.Text;

        /// <summary>What a panel's translucent fill is composited over for contrast checks: bright snow.</summary>
        public static readonly Vector4 Backdrop = new Vector4(0.86f, 0.89f, 0.93f, 1.0f);

        public static void Title(UITextComponent text)
        {
            if (text == null)
                return;
            KestrelStyle.Heading(text, applySize: false);
            text.FontSize = TitleType;
        }

        public static void Body(UITextComponent text, bool muted = false)
        {
            if (text == null)
                return;
            KestrelStyle.Label(text, muted);
            text.FontSize = BodyType;
        }

        public static void Small(UITextComponent text, bool muted = true)
        {
            if (text == null)
                return;
            KestrelStyle.Label(text, muted);
            text.FontSize = SmallType;
        }

        public static void Value(UITextComponent text, bool accent = false)
        {
            if (text == null)
                return;
            KestrelStyle.NumericLabel(text);
            text.FontSize = ValueType;
            if (accent)
                text.Color = AccentInk;
        }

        public static void Strong(UITextComponent text)
        {
            if (text == null)
                return;
            KestrelStyle.Heading(text, applySize: false);
            text.FontSize = BodyType;
        }

        // ---- Closed / Test / Open --------------------------------------------------

        /// <summary>The three fills a state tile shows: at rest, hovered and pressed.</summary>
        internal static (Vector4 Normal, Vector4 Hover, Vector4 Pressed) StateFills(BadgeTone tone, bool current)
        {
            Vector4 inset = KestrelStyle.CompositeOver(KestrelStyle.SurfaceInset, KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop));
            Vector4 soft = KestrelStyle.ToneSoft(tone);
            Vector4 Tint(float alpha, Vector4 under) => KestrelStyle.CompositeOver(WithAlpha(KestrelStyle.Tone(tone), alpha), under);
            if (soft.W >= 0.99f)
            {
                // A light theme's soft tint is an opaque pale colour: tint from it, not from the tone.
                return current
                    ? (soft, Tint(0.10f, soft), Tint(0.18f, soft))
                    : (inset, soft, Tint(0.10f, soft));
            }
            float a = Math.Max(0.12f, soft.W);
            return current
                ? (Tint(a * 1.6f, inset), Tint(a * 2.2f, inset), Tint(a * 2.8f, inset))
                : (inset, Tint(a, inset), Tint(a * 1.6f, inset));
        }

        /// <summary>The fill a disabled, non-current state tile shows, composited over its panel.</summary>
        internal static Vector4 StateDisabledFill(BadgeTone tone) =>
            KestrelStyle.CompositeOver(WithAlpha(StateFills(tone, false).Normal, 0.55f), PanelOnSnow);

        /// <summary>A panel's translucent fill composited over the snow behind it.</summary>
        public static Vector4 PanelOnSnow => KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop);

        /// <summary>The preferred ink when it keeps WCAG 4.5:1 over the fill (composited over its panel),
        /// else whichever of the theme's muted text and text does best.</summary>
        public static Vector4 InkOver(Vector4 preferred, Vector4 fill) => InkOver(preferred, fill, fill, fill);

        /// <summary>InkOver for a control's rest, hover and pressed fills: the ink must read on all three.
        /// Fixed arity, not params: it runs on every presentation of a selected lift.</summary>
        public static Vector4 InkOver(Vector4 preferred, Vector4 normal, Vector4 hovered, Vector4 pressed)
        {
            Vector4 a = KestrelStyle.CompositeOver(normal, PanelOnSnow);
            Vector4 b = KestrelStyle.CompositeOver(hovered, PanelOnSnow);
            Vector4 c = KestrelStyle.CompositeOver(pressed, PanelOnSnow);
            float Worst(Vector4 ink) => Math.Min(KestrelStyle.ContrastRatio(ink, a),
                                                 Math.Min(KestrelStyle.ContrastRatio(ink, b), KestrelStyle.ContrastRatio(ink, c)));
            float preferredWorst = Worst(preferred);
            if (preferredWorst >= 4.5f)
                return preferred;
            Vector4 muted = KestrelStyle.TextMuted, text = KestrelStyle.Text;
            float mutedWorst = Worst(muted), textWorst = Worst(text);
            if (mutedWorst >= 4.5f && mutedWorst >= preferredWorst)
                return muted;
            return textWorst >= preferredWorst ? text : preferred;
        }

        /// <summary>The ink with the best worst-case contrast over every fill the tile can show, so the
        /// label stays legible while it is hovered and pressed as well as at rest.</summary>
        internal static Vector4 StateInk(BadgeTone tone, bool current)
        {
            var fills = StateFills(tone, current);
            float Worst(Vector4 ink) => Math.Min(KestrelStyle.ContrastRatio(ink, fills.Normal),
                                                 Math.Min(KestrelStyle.ContrastRatio(ink, fills.Hover), KestrelStyle.ContrastRatio(ink, fills.Pressed)));
            // Prefer the tone's own ink when it is legible: the tile then reads as its state.
            Vector4 toneInk = KestrelStyle.ToneText(tone);
            float toneWorst = Worst(toneInk);
            if (toneWorst >= 4.5f)
                return toneInk;
            Vector4 text = KestrelStyle.Text;
            return Worst(text) > toneWorst ? text : toneInk;
        }

        /// <summary>A Closed/Test/Open tile: a lamp, the state word and its shortcut. The tile for the
        /// lift's current state is filled in the state's colour; a disabled one is dashed and dim.</summary>
        public static void StateTile(UIButtonComponent button, UITextComponent label, UIImageComponent lamp,
                                     UITextComponent key, string icon, BadgeTone tone, bool current)
        {
            bool enabled = button == null || button.Interactable;
            var fills = StateFills(tone, current);
            if (button != null)
            {
                button.NormalColor = fills.Normal;
                button.HoveredColor = fills.Hover;
                button.PressedColor = fills.Pressed;
                button.DisabledColor = current ? fills.Normal : StateDisabledFill(tone);
                button.CornerRadii = Corners(ControlRadius);
                button.BorderWidth = BorderWidth * (current ? 1.5f : 1.0f);
                button.BorderColor = current ? KestrelStyle.Tone(tone) : KestrelStyle.ToneBorder(tone);
                button.DashedBorder = false;
                button.DisabledDashed = !current;
                button.Gradient = false;
                button.ShadowBlur = current ? Px(14) : 0;
                button.ShadowColor = current ? WithAlpha(KestrelStyle.Tone(tone), 0.28f) : Vector4.Zero;
                button.Pill = false;
                button.Selected = false;
            }
            if (label != null)
            {
                KestrelStyle.Heading(label, applySize: false);
                label.FontSize = BodyType;
                label.Color = enabled || current ? StateInk(tone, current) : InkOver(KestrelStyle.TextDisabled, StateDisabledFill(tone));
            }
            if (key != null)
            {
                KestrelStyle.MicroLabel(key, muted: true);
                key.FontSize = MicroType;
                key.Color = InkOver(enabled || current ? KestrelStyle.TextMuted : KestrelStyle.TextDisabled,
                                    enabled || current ? StateFills(tone, current).Normal : StateDisabledFill(tone));
            }
            Icon(lamp, icon, enabled || current ? KestrelStyle.Tone(tone) : WithAlpha(KestrelStyle.Tone(tone), 0.45f));
        }

        /// <summary>A segmented progress bar in a state colour.</summary>
        public static void Progress(UIProgressBarComponent bar, BadgeTone tone, float value)
        {
            if (bar == null)
                return;
            bar.MinValue = 0;
            bar.MaxValue = 1;
            bar.Value = Math.Max(0, Math.Min(1, value));
            bar.FillColor = KestrelStyle.Tone(tone);
            bar.BackgroundColor = KestrelStyle.Theme.IsLight ? new Vector4(0, 0, 0, 0.10f) : new Vector4(0, 0, 0, 0.35f);
            bar.Segments = 18;
            bar.SegmentGap = Px(2);
            bar.CornerRadius = Px(2);
        }

        private static bool s_ResolveFontSizeMissing;

        /// <summary>The size the renderer draws an authored font size at, after the player's UI text
        /// scale and minimum size (AccessibilitySettings). The authored size where the module's
        /// binding is absent (a scene run without the KESTREL module).</summary>
        public static float RenderedFontSize(float authored)
        {
            if (s_ResolveFontSizeMissing)
                return authored;
            try
            {
                float resolved = InternalCalls.Ui_GetRenderedFontSize(authored);
                return float.IsNaN(resolved) || float.IsInfinity(resolved) || resolved <= 0 ? authored : resolved;
            }
            catch (MissingMethodException)
            {
                s_ResolveFontSizeMissing = true;
                return authored;
            }
        }

        /// <summary>A rough width for a single-line label: the runtime offers scripts no text
        /// measurement, and the top bar lays its readouts out left to right.</summary>
        public static float EstimateWidth(string text, float fontSize, float tracking = 0)
        {
            if (string.IsNullOrEmpty(text))
                return 0;
            float width = 0;
            foreach (char c in text)
            {
                width += (EmWidth(c) * MeasuredEm + tracking) * fontSize;
            }
            return width;
        }

        // Rendered advance per table em, measured on the 1080p captures (the engine's em is smaller
        // than a CSS em). Open Sans measured 0.71; this errs wide, because a few units of gap
        // read fine and an overlap does not.
        private const float MeasuredEm = 0.75f;

        /// <summary>How much wider a display face runs than Open Sans, for EstimateWidth callers:
        /// Roboto Bold (Alpine Enamel) about 8 %, Caladea Bold (Timber &amp; Brass) about 12 %.</summary>
        public static float DisplayFaceWidth
        {
            get
            {
                string face = KestrelStyle.DisplayFont ?? "";
                if (face.IndexOf("Caladea", StringComparison.OrdinalIgnoreCase) >= 0)
                    return 1.12f;
                return face.IndexOf("Roboto", StringComparison.OrdinalIgnoreCase) >= 0 ? 1.08f : 1.0f;
            }
        }

        // Average advance widths of Open Sans / Roboto, in ems (LangVersion 8: no `or` patterns).
        private static float EmWidth(char c)
        {
            if (c == ' ')
                return 0.28f;
            if ("ilj.,:;'|!".IndexOf(c) >= 0)
                return 0.26f;
            if ("ftrI".IndexOf(c) >= 0)
                return 0.36f;
            if ("mwMW%".IndexOf(c) >= 0)
                return 0.86f;
            if (c >= 'A' && c <= 'Z')
                return 0.64f;
            if (c >= '0' && c <= '9')
                return 0.56f;
            return 0.54f;
        }
    }
}
