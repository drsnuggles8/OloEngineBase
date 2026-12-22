using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// The three visual themes approved in #2071. Glacier Instrument is the default;
    /// players can switch between all three at runtime without restarting.
    /// </summary>
    public enum KestrelThemeId
    {
        GlacierInstrument = 0,
        AlpineEnamel = 1,
        TimberAndBrass = 2
    }

    /// <summary>
    /// One central token set for the KESTREL game UI (#2071): colours (surfaces,
    /// borders, ink, brand accent, and Closed/Test/Open semantic states with soft and
    /// border variants), typography (bundled engine font paths, sizes, tracking), and
    /// layout metrics (radii, padding, gaps). Every panel reads through KestrelStyle so
    /// switching themes restyles the whole UI at once.
    /// </summary>
    public sealed class KestrelTheme
    {
        public KestrelThemeId Id { get; }
        public string Key { get; }
        public string DisplayName { get; }
        public string Summary { get; }
        public bool IsLight { get; }
        /// <summary>How the theme cuts its parts and lays the HUD out (KestrelForms).</summary>
        public KestrelForm Form { get; }

        // Surface tokens
        public Vector4 Surface { get; }
        public Vector4 SurfaceRaised { get; }
        public Vector4 SurfaceInset { get; }
        public Vector4 Hover { get; }
        public Vector4 Pressed { get; }
        public Vector4 ActiveFill { get; }
        public Vector4 ActiveBorder { get; }
        public Vector4 DisabledFill { get; }

        // Border tokens
        public Vector4 Border { get; }
        public Vector4 BorderSubtle { get; }
        public Vector4 BorderStrong { get; }

        // Ink tokens
        public Vector4 Text { get; }
        public Vector4 TextMuted { get; }
        public Vector4 TextDisabled { get; }
        public Vector4 TextInverse { get; }
        public Vector4 ActiveText { get; }
        public Vector4 TextOnState { get; }

        // Brand accent tokens
        public Vector4 Accent { get; }
        public Vector4 AccentHover { get; }
        public Vector4 AccentSoft { get; }

        // Semantic state tokens (Closed / Test / Open / Neutral)
        public Vector4 StateClosed { get; }
        public Vector4 StateClosedSoft { get; }
        public Vector4 StateClosedBorder { get; }
        public Vector4 StateClosedText { get; }

        public Vector4 StateTest { get; }
        public Vector4 StateTestSoft { get; }
        public Vector4 StateTestBorder { get; }
        public Vector4 StateTestText { get; }

        public Vector4 StateOpen { get; }
        public Vector4 StateOpenSoft { get; }
        public Vector4 StateOpenBorder { get; }
        public Vector4 StateOpenText { get; }

        public Vector4 StateNeutral { get; }
        public Vector4 StateNeutralSoft { get; }
        public Vector4 StateNeutralBorder { get; }
        public Vector4 StateNeutralText { get; }

        // Typography tokens (engine-bundled font paths + sizes + tracking)
        public string DisplayFont { get; }
        public string BodyFont { get; }
        public string NumericFont { get; }
        public float HeadingSize { get; }
        public float BodySize { get; }
        public float MicroLabelSize { get; }
        public float MicroLabelTracking { get; }

        // Metrics tokens (canvas units, 1280x720 reference)
        public float PanelRadius { get; }
        public float ControlRadius { get; }
        public float PillRadius { get; }
        public float BorderWidth { get; }
        public float PanelPadding { get; }
        public float SectionGap { get; }
        public float RowGap { get; }
        public float EdgeMargin { get; }

        public KestrelTheme(
            KestrelThemeId id,
            string key,
            string displayName,
            string summary,
            bool isLight,
            Vector4 surface,
            Vector4 surfaceRaised,
            Vector4 surfaceInset,
            Vector4 hover,
            Vector4 pressed,
            Vector4 activeFill,
            Vector4 activeBorder,
            Vector4 disabledFill,
            Vector4 border,
            Vector4 borderSubtle,
            Vector4 borderStrong,
            Vector4 text,
            Vector4 textMuted,
            Vector4 textDisabled,
            Vector4 textInverse,
            Vector4 activeText,
            Vector4 textOnState,
            Vector4 accent,
            Vector4 accentHover,
            Vector4 accentSoft,
            Vector4 stateClosed,
            Vector4 stateClosedSoft,
            Vector4 stateClosedBorder,
            Vector4 stateClosedText,
            Vector4 stateTest,
            Vector4 stateTestSoft,
            Vector4 stateTestBorder,
            Vector4 stateTestText,
            Vector4 stateOpen,
            Vector4 stateOpenSoft,
            Vector4 stateOpenBorder,
            Vector4 stateOpenText,
            Vector4 stateNeutral,
            Vector4 stateNeutralSoft,
            Vector4 stateNeutralBorder,
            Vector4 stateNeutralText,
            string displayFont,
            string bodyFont,
            string numericFont,
            float headingSize,
            float bodySize,
            float microLabelSize,
            float microLabelTracking,
            float panelRadius,
            float controlRadius,
            float pillRadius,
            float borderWidth,
            float panelPadding,
            float sectionGap,
            float rowGap,
            float edgeMargin,
            KestrelForm form = KestrelForm.Instrument)
        {
            Id = id;
            Key = key ?? throw new ArgumentNullException(nameof(key));
            DisplayName = displayName ?? throw new ArgumentNullException(nameof(displayName));
            Summary = summary ?? throw new ArgumentNullException(nameof(summary));
            IsLight = isLight;
            Form = form;

            Surface = surface;
            SurfaceRaised = surfaceRaised;
            SurfaceInset = surfaceInset;
            Hover = hover;
            Pressed = pressed;
            ActiveFill = activeFill;
            ActiveBorder = activeBorder;
            DisabledFill = disabledFill;

            Border = border;
            BorderSubtle = borderSubtle;
            BorderStrong = borderStrong;

            Text = text;
            TextMuted = textMuted;
            TextDisabled = textDisabled;
            TextInverse = textInverse;
            ActiveText = activeText;
            TextOnState = textOnState;

            Accent = accent;
            AccentHover = accentHover;
            AccentSoft = accentSoft;

            StateClosed = stateClosed;
            StateClosedSoft = stateClosedSoft;
            StateClosedBorder = stateClosedBorder;
            StateClosedText = stateClosedText;

            StateTest = stateTest;
            StateTestSoft = stateTestSoft;
            StateTestBorder = stateTestBorder;
            StateTestText = stateTestText;

            StateOpen = stateOpen;
            StateOpenSoft = stateOpenSoft;
            StateOpenBorder = stateOpenBorder;
            StateOpenText = stateOpenText;

            StateNeutral = stateNeutral;
            StateNeutralSoft = stateNeutralSoft;
            StateNeutralBorder = stateNeutralBorder;
            StateNeutralText = stateNeutralText;

            DisplayFont = displayFont ?? throw new ArgumentNullException(nameof(displayFont));
            BodyFont = bodyFont ?? throw new ArgumentNullException(nameof(bodyFont));
            NumericFont = numericFont ?? throw new ArgumentNullException(nameof(numericFont));
            HeadingSize = headingSize;
            BodySize = bodySize;
            MicroLabelSize = microLabelSize;
            MicroLabelTracking = microLabelTracking;

            PanelRadius = panelRadius;
            ControlRadius = controlRadius;
            PillRadius = pillRadius;
            BorderWidth = borderWidth;
            PanelPadding = panelPadding;
            SectionGap = sectionGap;
            RowGap = rowGap;
            EdgeMargin = edgeMargin;
        }
    }

    /// <summary>
    /// Built-in theme presets matching the three 2026-12 UI visual directions (#2071).
    /// Alpine Enamel took the shapes of the "Enamel signs" design (#2095). Every typeface is
    /// bundled under OloEditor/assets/fonts/ with its licence: Open Sans and Roboto (Apache 2.0),
    /// Caladea and Barlow Semi Condensed (SIL OFL 1.1).
    /// </summary>
    public static class KestrelThemePresets
    {
        public static readonly KestrelTheme GlacierInstrument = new KestrelTheme(
            id: KestrelThemeId.GlacierInstrument,
            key: "glacier-instrument",
            displayName: "Glacier Instrument",
            summary: "Frosted slate-glass with ice-cyan telemetry",
            isLight: false,
            surface: Rgba(15, 24, 34, 0.84f),
            surfaceRaised: Rgba(28, 43, 59, 0.86f),
            surfaceInset: Rgba(10, 17, 25, 0.74f),
            hover: Rgba(41, 61, 82, 0.92f),
            pressed: Rgba(52, 82, 110, 0.96f),
            activeFill: Rgba(34, 78, 108, 0.94f),
            activeBorder: Rgba(86, 180, 233, 0.52f),
            disabledFill: Rgba(16, 25, 35, 0.55f),
            border: Rgba(186, 214, 240, 0.17f),
            borderSubtle: Rgba(186, 214, 240, 0.10f),
            borderStrong: Rgba(220, 238, 255, 0.24f),
            text: Hex(0xF0F5FA),
            textMuted: Hex(0xC6D8EA),
            textDisabled: Hex(0xA6BCD2),
            textInverse: Hex(0x0D1620),
            activeText: Hex(0xE8F6FF),
            textOnState: Hex(0xF0F5FA),
            accent: Hex(0x56B4E9),
            accentHover: Hex(0x80CBF4),
            accentSoft: Rgba(86, 180, 233, 0.16f),
            stateClosed: Hex(0xE05252),
            stateClosedSoft: Rgba(224, 82, 82, 0.15f),
            stateClosedBorder: Rgba(224, 82, 82, 0.48f),
            stateClosedText: Hex(0xF89B9B),
            stateTest: Hex(0xE6A82E),
            stateTestSoft: Rgba(230, 168, 46, 0.15f),
            stateTestBorder: Rgba(230, 168, 46, 0.52f),
            stateTestText: Hex(0xF5CA6B),
            stateOpen: Hex(0x38B27A),
            stateOpenSoft: Rgba(56, 178, 122, 0.15f),
            stateOpenBorder: Rgba(56, 178, 122, 0.48f),
            stateOpenText: Hex(0x7AE0AE),
            stateNeutral: Hex(0x3D5266),
            stateNeutralSoft: Rgba(61, 82, 102, 0.24f),
            stateNeutralBorder: Rgba(150, 170, 191, 0.30f),
            stateNeutralText: Hex(0xD4E2F0),
            displayFont: "assets/fonts/opensans/OpenSans-SemiBold.ttf",
            bodyFont: "assets/fonts/opensans/OpenSans-Regular.ttf",
            numericFont: "assets/fonts/roboto/Roboto-Medium.ttf",
            headingSize: 17.0f,
            bodySize: 13.0f,
            microLabelSize: 10.0f,
            microLabelTracking: 0.04f,
            panelRadius: 10.0f,
            controlRadius: 6.0f,
            pillRadius: 999.0f,
            borderWidth: 1.0f,
            panelPadding: 14.0f,
            sectionGap: 12.0f,
            rowGap: 6.0f,
            edgeMargin: 14.0f);

        public static readonly KestrelTheme AlpineEnamel = new KestrelTheme(
            id: KestrelThemeId.AlpineEnamel,
            key: "alpine-enamel",
            displayName: "Alpine Enamel",
            summary: "Enamelled signs in cream, cobalt and yellow",
            isLight: true,
            surface: Hex(0xF6F2E6),
            surfaceRaised: Hex(0xFBF8EF),
            surfaceInset: Hex(0xECE7D8),
            hover: Hex(0xFFFFFF),
            pressed: Hex(0xDCD6C2),
            activeFill: Hex(0x123D78),
            activeBorder: Hex(0x0A2447),
            disabledFill: Hex(0xD3D0C4),
            border: Hex(0x123D78),
            borderSubtle: Hex(0xB9B5A5),
            borderStrong: Hex(0x0A2447),
            text: Hex(0x12171D),
            textMuted: Hex(0x444C55),
            textDisabled: Hex(0x45494C),
            textInverse: Hex(0xF6F2E6),
            activeText: Hex(0xF6F2E6),
            textOnState: Hex(0xFFFFFF),
            accent: Hex(0x123D78),
            accentHover: Hex(0x1C57A4),
            accentSoft: Hex(0xDDE6F2),
            stateClosed: Hex(0xAE1F19),
            stateClosedSoft: Hex(0xF6E0DC),
            stateClosedBorder: Hex(0x6E100C),
            stateClosedText: Hex(0x8D1610),
            stateTest: Hex(0xF2BB13),
            stateTestSoft: Hex(0xFBEFC4),
            stateTestBorder: Hex(0x171310),
            stateTestText: Hex(0x6B4A00),
            stateOpen: Hex(0x14603C),
            stateOpenSoft: Hex(0xDCEBE0),
            stateOpenBorder: Hex(0x0B3A24),
            stateOpenText: Hex(0x0F5232),
            stateNeutral: Hex(0x444C55),
            stateNeutralSoft: Hex(0xE9E5D6),
            stateNeutralBorder: Hex(0x8B8D8C),
            stateNeutralText: Hex(0x12171D),
            displayFont: "assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Bold.ttf",
            bodyFont: "assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Medium.ttf",
            numericFont: "assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-SemiBold.ttf",
            headingSize: 24.0f,
            bodySize: 16.0f,
            microLabelSize: 13.5f,
            microLabelTracking: 0.0f,
            panelRadius: 4.0f,
            controlRadius: 4.0f,
            pillRadius: 4.0f,
            borderWidth: 1.5f,
            panelPadding: 20.0f,
            sectionGap: 14.0f,
            rowGap: 10.0f,
            edgeMargin: 20.0f,
            form: KestrelForm.Signs);

        public static readonly KestrelTheme TimberAndBrass = new KestrelTheme(
            id: KestrelThemeId.TimberAndBrass,
            key: "timber-and-brass",
            displayName: "Timber & Brass",
            summary: "Smoked Alpine larch with brushed-brass inlay",
            isLight: false,
            surface: Rgba(36, 29, 24, 0.94f),
            surfaceRaised: Rgba(51, 41, 34, 0.96f),
            surfaceInset: Rgba(26, 20, 17, 0.94f),
            hover: Rgba(68, 55, 46, 0.98f),
            pressed: Rgba(87, 68, 52, 0.98f),
            activeFill: Hex(0xC8A15A),
            activeBorder: Hex(0xE2BE78),
            disabledFill: Rgba(26, 20, 17, 0.72f),
            border: Rgba(200, 161, 90, 0.34f),
            borderSubtle: Rgba(200, 161, 90, 0.18f),
            borderStrong: Hex(0xC8A15A),
            text: Hex(0xF4ECE0),
            textMuted: Hex(0xDFD3C1),
            textDisabled: Hex(0xB8A994),
            textInverse: Hex(0x1D1611),
            activeText: Hex(0x1D1611),
            textOnState: Hex(0xF4ECE0),
            accent: Hex(0xC8A15A),
            accentHover: Hex(0xE2BE78),
            accentSoft: Rgba(200, 161, 90, 0.20f),
            stateClosed: Hex(0xC94132),
            stateClosedSoft: Rgba(201, 65, 50, 0.16f),
            stateClosedBorder: Rgba(219, 98, 84, 0.50f),
            stateClosedText: Hex(0xF8A196),
            stateTest: Hex(0xDFA02C),
            stateTestSoft: Rgba(223, 160, 44, 0.16f),
            stateTestBorder: Rgba(223, 160, 44, 0.58f),
            stateTestText: Hex(0xF6CC76),
            stateOpen: Hex(0x3E9660),
            stateOpenSoft: Rgba(62, 150, 96, 0.16f),
            stateOpenBorder: Rgba(94, 179, 127, 0.45f),
            stateOpenText: Hex(0x8AD9A7),
            stateNeutral: Hex(0x594B3E),
            stateNeutralSoft: Rgba(89, 75, 62, 0.25f),
            stateNeutralBorder: Rgba(200, 161, 90, 0.28f),
            stateNeutralText: Hex(0xE8DCCB),
            displayFont: "assets/fonts/caladea/Caladea-Bold.ttf",
            bodyFont: "assets/fonts/opensans/OpenSans-Regular.ttf",
            numericFont: "assets/fonts/opensans/OpenSans-SemiBold.ttf",
            headingSize: 17.0f,
            bodySize: 13.0f,
            microLabelSize: 10.0f,
            microLabelTracking: 0.05f,
            panelRadius: 8.0f,
            controlRadius: 5.0f,
            pillRadius: 4.0f,
            borderWidth: 1.0f,
            panelPadding: 14.0f,
            sectionGap: 12.0f,
            rowGap: 6.0f,
            edgeMargin: 14.0f);

        public static KestrelTheme Default => GlacierInstrument;

        public static readonly IReadOnlyList<KestrelTheme> All = new[]
        {
            GlacierInstrument,
            AlpineEnamel,
            TimberAndBrass
        };

        public static KestrelTheme Get(KestrelThemeId id) => id switch
        {
            KestrelThemeId.AlpineEnamel => AlpineEnamel,
            KestrelThemeId.TimberAndBrass => TimberAndBrass,
            _ => GlacierInstrument
        };

        public static bool TryParseKey(string key, out KestrelThemeId id)
        {
            if (!string.IsNullOrWhiteSpace(key))
            {
                string trimmed = key.Trim();
                foreach (KestrelTheme preset in All)
                {
                    if (string.Equals(preset.Key, trimmed, StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(preset.Id.ToString(), trimmed, StringComparison.OrdinalIgnoreCase))
                    {
                        id = preset.Id;
                        return true;
                    }
                }
            }
            id = KestrelThemeId.GlacierInstrument;
            return false;
        }

        private static Vector4 Hex(uint rgb, float alpha = 1.0f) =>
            new Vector4(((rgb >> 16) & 0xFFu) / 255.0f,
                        ((rgb >> 8) & 0xFFu) / 255.0f,
                        (rgb & 0xFFu) / 255.0f,
                        alpha);

        private static Vector4 Rgba(int r, int g, int b, float a) =>
            new Vector4(r / 255.0f, g / 255.0f, b / 255.0f, a);
    }
}
