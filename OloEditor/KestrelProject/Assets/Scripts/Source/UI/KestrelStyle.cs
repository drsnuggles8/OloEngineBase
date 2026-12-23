using System;
using OloEngine;

namespace Kestrel.UI
{
    // Central live UI theme accessor for KESTREL (#2071).
    // Every Kestrel UI panel (HUD bar, speed controls, Advance dialog, Build dock,
    // Build menu, Overlay legend, Lift/Building panel, Research panel, Theme popover,
    // and Build readout) reads its colours, fonts, and metrics from the active
    // KestrelTheme here, so switching themes restyles everything at once with no
    // restart. Default theme is Direction 3 (Glacier Instrument).
    public static class KestrelStyle
    {
        private static KestrelTheme s_Active = KestrelThemePresets.Default;
        private static int s_Version = 1;

        public static event Action<KestrelTheme> ThemeChanged;

        /// <summary>The currently active theme token set.</summary>
        public static KestrelTheme Theme => s_Active;

        /// <summary>The currently active theme preset ID.</summary>
        public static KestrelThemeId ActiveId => s_Active.Id;

        /// <summary>Monotonic revision incremented whenever the active theme changes.</summary>
        public static int Version => s_Version;

        public static readonly Vector2 CanvasSize = new Vector2(1280, 720);
        // The 2026-12 mockup grid (#2071), in canvas units (mockup pixels / 1.5).
        public const float LiftPanelTop = 52;
        public const float LiftPanelWidth = 255;
        public const float LiftStateTop = 59;
        public const float TileGap = 6;
        public const float TileHeight = 50;
        public const float DetailLineHeight = 10;
        public const float FeedRowHeight = 28;
        public const float PanelInset = 12;
        public const float DisabledIntensity = 0.65f;
        public const float PanelGap = 8;
        public const float ActionHeight = 26;
        public const float ActionType = 14;
        public static readonly Vector4 Preview = new Vector4(0.06f, 0.72f, 0.62f, 1);
        public static readonly Vector4 Invalid = new Vector4(0.96f, 0.15f, 0.04f, 1);
        public static readonly Vector4 Selected = new Vector4(1, 0.76f, 0.06f, 1);

        // Under the centre of the running speed's 20-unit segment (segments start at 69, 21 apart).
        public static float SpeedMarkerX(SimSpeed speed) => 76 + (int)speed * 21;

        internal const float HoverWidth = 250;
        internal const float HoverHeight = 30;

        // Two lines: what it is, then its numbers (the Guests overlay).
        public const float HoverHeightTwoLines = 38;
        // Each line more, and the characters that fit one (why a thing does not work, #2177).
        public const float HoverLineHeight = 16;
        public const int HoverColumns = 44;

        public static Vector2 HoverPosition(Vector2 cursor, Vector2 viewport, float scale, Vector2 legendInset, float hoverHeight = HoverHeight)
        {
            float x = cursor.X / scale, y = cursor.Y / scale;
            float width = viewport.X / scale, height = viewport.Y / scale;
            float top = y - hoverHeight - PanelGap;
            if (top < 0)
                top = y + PanelGap;
            // The legend is anchored to the bottom right and draws over the label.
            float right = top + hoverHeight + PanelGap > height - legendInset.Y ? width - legendInset.X : width;
            float left = x + PanelGap;
            if (left + HoverWidth + PanelGap > right)
                left = x - HoverWidth - PanelGap;
            float maxLeft = Math.Max(0, right - HoverWidth - PanelGap);
            return new Vector2(Math.Max(0, Math.Min(left, maxLeft)), top);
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
                _ => 100
            };
            Size(entity, width, ActionHeight);
        }

        public static void PanelSizes(Entity notice, Entity hover)
        {
            Size(notice, 428, 32);
            Size(hover, HoverWidth, HoverHeight);
        }

        public static void DockSizes(Entity dock, Entity maps, Entity menu)
        {
            Size(dock, 56, 64);
            Size(maps, 56, 227);
            Size(menu, 248, 354);
        }

        // Surface tokens
        public static Vector4 Surface => s_Active.Surface;
        public static Vector4 SurfaceRaised => s_Active.SurfaceRaised;
        public static Vector4 SurfaceInset => s_Active.SurfaceInset;
        public static Vector4 Hover => s_Active.Hover;
        public static Vector4 Pressed => s_Active.Pressed;
        public static Vector4 ActiveFill => s_Active.ActiveFill;
        public static Vector4 ActiveBorder => s_Active.ActiveBorder;
        public static Vector4 Disabled => s_Active.DisabledFill;
        public static Vector4 DisabledFill => s_Active.DisabledFill;

        // Border tokens
        public static Vector4 Border => s_Active.Border;
        public static Vector4 BorderSubtle => s_Active.BorderSubtle;
        public static Vector4 BorderStrong => s_Active.BorderStrong;

        // Ink tokens
        public static Vector4 Text => s_Active.Text;
        public static Vector4 TextMuted => s_Active.TextMuted;
        public static Vector4 TextDisabled => s_Active.TextDisabled;
        public static Vector4 TextInverse => s_Active.TextInverse;
        public static Vector4 ActiveText => s_Active.ActiveText;
        public static Vector4 TextOnState => s_Active.TextOnState;

        // Brand accent tokens
        public static Vector4 Accent => s_Active.Accent;
        public static Vector4 AccentHover => s_Active.AccentHover;
        public static Vector4 AccentSoft => s_Active.AccentSoft;

        // Semantic state tokens (Closed / Test / Open)
        public static Vector4 StateClosed => s_Active.StateClosed;
        public static Vector4 StateClosedSoft => s_Active.StateClosedSoft;
        public static Vector4 StateClosedBorder => s_Active.StateClosedBorder;
        public static Vector4 StateClosedText => s_Active.StateClosedText;

        public static Vector4 StateTest => s_Active.StateTest;
        public static Vector4 StateTestSoft => s_Active.StateTestSoft;
        public static Vector4 StateTestBorder => s_Active.StateTestBorder;
        public static Vector4 StateTestText => s_Active.StateTestText;

        public static Vector4 StateOpen => s_Active.StateOpen;
        public static Vector4 StateOpenSoft => s_Active.StateOpenSoft;
        public static Vector4 StateOpenBorder => s_Active.StateOpenBorder;
        public static Vector4 StateOpenText => s_Active.StateOpenText;

        // Typography tokens
        public static string DisplayFont => s_Active.DisplayFont;
        public static string BodyFont => s_Active.BodyFont;
        public static string NumericFont => s_Active.NumericFont;
        public static float HeadingSize => s_Active.HeadingSize;
        public static float BodySize => s_Active.BodySize;
        public static float MicroLabelSize => s_Active.MicroLabelSize;
        public static float MicroLabelTracking => s_Active.MicroLabelTracking;

        // Metrics tokens (PanelPadding, SectionGap, RowGap drive live layout in ThemePanel;
        // PanelRadius, ControlRadius, BorderWidth shape every panel through KestrelChrome).
        public static float PanelRadius => s_Active.PanelRadius;
        public static float ControlRadius => s_Active.ControlRadius;
        public static float PillRadius => s_Active.PillRadius;
        public static float BorderWidth => s_Active.BorderWidth;
        public static float PanelPadding => s_Active.PanelPadding;
        public static float SectionGap => s_Active.SectionGap;
        public static float RowGap => s_Active.RowGap;
        public static float EdgeMargin => s_Active.EdgeMargin;

        /// <summary>Switch to a built-in preset immediately.</summary>
        public static void SetTheme(KestrelThemeId id) => SetTheme(KestrelThemePresets.Get(id));

        /// <summary>Switch to a theme token set immediately and notify listeners.</summary>
        public static void SetTheme(KestrelTheme theme)
        {
            if (theme == null)
                throw new ArgumentNullException(nameof(theme));
            if (ReferenceEquals(s_Active, theme))
                return;
            s_Active = theme;
            ++s_Version;
            ThemeChanged?.Invoke(s_Active);
        }

        /// <summary>Load the saved player theme preference and apply it.</summary>
        public static KestrelThemeId LoadSavedTheme(string preferencesPath = null)
        {
            KestrelThemeId saved = KestrelThemePreferences.Load(preferencesPath);
            SetTheme(saved);
            return saved;
        }

        /// <summary>Switch theme immediately and persist the choice to player preferences.</summary>
        public static bool SelectAndSaveTheme(KestrelThemeId id, string preferencesPath = null)
        {
            SetTheme(id);
            return KestrelThemePreferences.Save(id, preferencesPath);
        }

        // Tones back up a badge's glyph and label; they never carry the meaning alone (U-21).
        public static Vector4 Tone(BadgeTone tone) => Tone(s_Active, tone);

        internal static Vector4 Tone(KestrelTheme theme, BadgeTone tone) => tone switch
        {
            BadgeTone.Good => theme.StateOpen,
            BadgeTone.Caution => theme.StateTest,
            BadgeTone.Alert => theme.StateClosed,
            _ => theme.StateNeutral
        };

        /// <summary>High-contrast glyph ink paired with a solid semantic state badge fill (Closed/Test/Open/Neutral).</summary>
        public static Vector4 ToneGlyph(BadgeTone tone) => ToneGlyph(s_Active, tone);

        internal static Vector4 ToneGlyph(KestrelTheme theme, BadgeTone tone) =>
            ContrastInkOn(theme, Tone(theme, tone));

        /// <summary>Selects the active theme's light or dark ink with higher WCAG 2.1 contrast on an opaque fill.</summary>
        public static Vector4 ContrastInkOn(Vector4 background) => ContrastInkOn(s_Active, background);

        internal static Vector4 ContrastInkOn(KestrelTheme theme, Vector4 background)
        {
            Vector4 lightInk = theme.TextOnState;
            Vector4 darkInk = theme.IsLight ? theme.Text : theme.TextInverse;
            return ContrastRatio(lightInk, background) >= ContrastRatio(darkInk, background)
                ? lightInk
                : darkInk;
        }

        internal static Vector4 CompositeOver(Vector4 fg, Vector4 bg)
        {
            float a = Math.Max(0.0f, Math.Min(1.0f, fg.W));
            float inv = 1.0f - a;
            return new Vector4(
                fg.X * a + bg.X * inv,
                fg.Y * a + bg.Y * inv,
                fg.Z * a + bg.Z * inv,
                1.0f);
        }

        internal static float ContrastRatio(Vector4 a, Vector4 b)
        {
            float l1 = RelativeLuminance(a);
            float l2 = RelativeLuminance(b);
            float hi = Math.Max(l1, l2);
            float lo = Math.Min(l1, l2);
            return (hi + 0.05f) / (lo + 0.05f);
        }

        private static float RelativeLuminance(Vector4 c) =>
            0.2126f * SrgbChannelToLinear(c.X) +
            0.7152f * SrgbChannelToLinear(c.Y) +
            0.0722f * SrgbChannelToLinear(c.Z);

        private static float SrgbChannelToLinear(float c)
        {
            float clamped = Math.Max(0.0f, Math.Min(1.0f, c));
            return clamped <= 0.04045f
                ? clamped / 12.92f
                : (float)Math.Pow((clamped + 0.055f) / 1.055f, 2.4);
        }

        public static Vector4 ToneSoft(BadgeTone tone) => tone switch
        {
            BadgeTone.Good => s_Active.StateOpenSoft,
            BadgeTone.Caution => s_Active.StateTestSoft,
            BadgeTone.Alert => s_Active.StateClosedSoft,
            _ => s_Active.StateNeutralSoft
        };

        public static Vector4 ToneBorder(BadgeTone tone) => tone switch
        {
            BadgeTone.Good => s_Active.StateOpenBorder,
            BadgeTone.Caution => s_Active.StateTestBorder,
            BadgeTone.Alert => s_Active.StateClosedBorder,
            _ => s_Active.StateNeutralBorder
        };

        public static Vector4 ToneText(BadgeTone tone) => tone switch
        {
            BadgeTone.Good => s_Active.StateOpenText,
            BadgeTone.Caution => s_Active.StateTestText,
            BadgeTone.Alert => s_Active.StateClosedText,
            _ => s_Active.StateNeutralText
        };

        public static void Panel(UIPanelComponent panel) => Panel(panel, Surface);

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
            button.DisabledColor = DisabledFill;
        }

        /// <summary>Style a toggle/tab/selection button and its label together so both light
        /// and dark themes keep legible ink on active highlights. Non-interactable buttons render
        /// with DisabledFill, so they never receive ActiveText.</summary>
        public static void ToggleButton(UIButtonComponent button, UITextComponent label, bool active)
        {
            if (button != null)
            {
                button.NormalColor = active ? ActiveFill : SurfaceRaised;
                button.HoveredColor = active ? ActiveFill : Hover;
                button.PressedColor = active ? ActiveFill : Pressed;
                button.DisabledColor = DisabledFill;
            }
            if (label != null)
            {
                bool showActiveText = active && (button == null || button.Interactable);
                label.Color = showActiveText ? ActiveText : Text;
                ApplyFont(label, showActiveText ? DisplayFont : BodyFont);
            }
        }

        public static void Label(UITextComponent text, bool muted = false)
        {
            if (text == null)
                return;
            text.Color = muted ? TextMuted : Text;
            ApplyFont(text, BodyFont);
        }

        public static void DisabledLabel(UITextComponent text)
        {
            if (text == null)
                return;
            text.Color = TextDisabled;
            ApplyFont(text, BodyFont);
        }

        public static void Heading(UITextComponent text, bool applySize = true)
        {
            if (text == null)
                return;
            text.Color = Text;
            if (applySize)
                text.FontSize = HeadingSize;
            ApplyFont(text, DisplayFont);
        }

        /// <summary>Compact display-font label sized at BodySize (for tight single-line readouts such as HUD Clock).</summary>
        public static void DisplayLabel(UITextComponent text)
        {
            if (text == null)
                return;
            text.Color = Text;
            text.FontSize = BodySize;
            ApplyFont(text, DisplayFont);
        }

        /// <summary>Small secondary caption or hint driven by MicroLabelSize and MicroLabelTracking.</summary>
        public static void MicroLabel(UITextComponent text, bool muted = true)
        {
            if (text == null)
                return;
            text.Color = muted ? TextMuted : Text;
            text.FontSize = MicroLabelSize;
            text.Kerning = MicroLabelTracking;
            ApplyFont(text, BodyFont);
        }

        public static void NumericLabel(UITextComponent text, bool muted = false)
        {
            if (text == null)
                return;
            text.Color = muted ? TextMuted : Text;
            ApplyFont(text, NumericFont);
        }

        /// <summary>Glyph drawn over a solid semantic state badge (Closed/Test/Open/Neutral).</summary>
        public static void BadgeGlyph(UITextComponent text, BadgeTone tone = BadgeTone.Neutral)
        {
            if (text == null)
                return;
            text.Color = ToneGlyph(tone);
            ApplyFont(text, DisplayFont);
        }

        /// <summary>Updates a badge glyph's ink for a semantic tone without re-applying its font.</summary>
        public static void BadgeGlyphColor(UITextComponent text, BadgeTone tone)
        {
            if (text == null)
                return;
            text.Color = ToneGlyph(tone);
        }

        /// <summary>Updates a swatch glyph's ink for an arbitrary opaque background without re-applying its font.</summary>
        public static void BadgeGlyphColor(UITextComponent text, Vector4 background)
        {
            if (text == null)
                return;
            text.Color = ContrastInkOn(background);
        }

        private static void ApplyFont(UITextComponent text, string fontPath)
        {
            if (text == null || string.IsNullOrEmpty(fontPath))
                return;
            text.SetFont(fontPath);
        }
    }
}
