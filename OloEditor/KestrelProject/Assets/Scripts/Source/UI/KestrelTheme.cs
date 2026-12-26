using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// The visual themes: the three approved in #2071, and Map &amp; Notebook from #2095. Alpine
    /// Enamel is the default (#2283); players can switch between them at runtime without restarting.
    /// </summary>
    public enum KestrelThemeId
    {
        GlacierInstrument = 0,
        AlpineEnamel = 1,
        TimberAndBrass = 2,
        MapAndNotebook = 3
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
    /// Alpine Enamel took the shapes of the "Enamel signs" design and Timber &amp; Brass those of
    /// "Wood and brass"; Map &amp; Notebook is the third design of that round (#2095). Every typeface is bundled under OloEditor/assets/fonts/ with its
    /// licence: Open Sans and Roboto (Apache 2.0), the others under the SIL
    /// OFL 1.1.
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
            summary: "Larch boards under a snowy gable, brass knobs and dials",
            isLight: false,
            surface: Hex(0x3D2713),
            surfaceRaised: Hex(0x4E3319),
            surfaceInset: Hex(0x2A1A0D),
            hover: Hex(0x6B4826),
            pressed: Hex(0x2F1F10),
            activeFill: Hex(0xD0A552),
            activeBorder: Hex(0x3D2B0C),
            disabledFill: Hex(0x3A342C),
            border: Hex(0xC99F4B),
            borderSubtle: Rgba(201, 159, 75, 0.35f),
            borderStrong: Hex(0xE8C97C),
            text: Hex(0xF6EBD3),
            textMuted: Hex(0xECDCBA),
            textDisabled: Hex(0xCFC2AB),
            textInverse: Hex(0x23160A),
            activeText: Hex(0x23160A),
            textOnState: Hex(0xFFF6E0),
            accent: Hex(0xD9B25A),
            accentHover: Hex(0xF0CF80),
            accentSoft: Rgba(217, 178, 90, 0.22f),
            stateClosed: Hex(0xB5301C),
            stateClosedSoft: Rgba(181, 48, 28, 0.16f),
            stateClosedBorder: Rgba(219, 98, 84, 0.60f),
            stateClosedText: Hex(0xFFCBB9),
            stateTest: Hex(0xEFAE35),
            stateTestSoft: Rgba(239, 174, 53, 0.16f),
            stateTestBorder: Rgba(239, 174, 53, 0.60f),
            stateTestText: Hex(0xFFE3A0),
            stateOpen: Hex(0x2F8A42),
            stateOpenSoft: Rgba(47, 138, 66, 0.18f),
            stateOpenBorder: Rgba(94, 179, 127, 0.55f),
            stateOpenText: Hex(0xA9E3B4),
            stateNeutral: Hex(0x5C5246),
            stateNeutralSoft: Rgba(92, 82, 70, 0.35f),
            stateNeutralBorder: Hex(0x8D7446),
            stateNeutralText: Hex(0xECDCBA),
            displayFont: "assets/fonts/vollkorn/Vollkorn-Bold.ttf",
            bodyFont: "assets/fonts/alegreya-sans/AlegreyaSans-Medium.ttf",
            numericFont: "assets/fonts/alegreya-sans/AlegreyaSans-Bold.ttf",
            headingSize: 22.0f,
            bodySize: 16.0f,
            microLabelSize: 14.0f,
            microLabelTracking: 0.0f,
            panelRadius: 8.0f,
            controlRadius: 5.0f,
            pillRadius: 4.0f,
            borderWidth: 1.5f,
            panelPadding: 26.0f,
            sectionGap: 14.0f,
            rowGap: 10.0f,
            edgeMargin: 20.0f,
            form: KestrelForm.Boards);

        public static readonly KestrelTheme MapAndNotebook = new KestrelTheme(
            id: KestrelThemeId.MapAndNotebook,
            key: "map-and-notebook",
            displayName: "Map & Notebook",
            summary: "A walking map, torn pages and luggage tags, written on by hand",
            isLight: true,
            surface: Hex(0xF2EAD5),
            surfaceRaised: Hex(0xFFFAF0),
            surfaceInset: Hex(0xEAE0C6),
            hover: Hex(0xFFE27A),
            pressed: Hex(0xE0C14C),
            activeFill: Hex(0x1C2742),
            activeBorder: Hex(0xA81F17),
            disabledFill: Hex(0xDDD3BD),
            border: Hex(0x1C2742),
            borderSubtle: Hex(0xB9AD8D),
            borderStrong: Hex(0x1C2742),
            text: Hex(0x1C2742),
            textMuted: Hex(0x4A463F),
            textDisabled: Hex(0x524D44),
            textInverse: Hex(0xFFFAF0),
            activeText: Hex(0xFFFAF0),
            textOnState: Hex(0xFFFAF0),
            accent: Hex(0x3A4F86),
            accentHover: Hex(0x35508F),
            accentSoft: Hex(0xDFE1E2),
            stateClosed: Hex(0xA81F17),
            stateClosedSoft: Hex(0xF3DCD0),
            stateClosedBorder: Hex(0x7D150F),
            stateClosedText: Hex(0x8F1A13),
            stateTest: Hex(0xD9A426),
            stateTestSoft: Hex(0xFBEBB8),
            stateTestBorder: Hex(0x7A5410),
            stateTestText: Hex(0x6A4706),
            stateOpen: Hex(0x17512F),
            stateOpenSoft: Hex(0xDCE8D4),
            stateOpenBorder: Hex(0x0F3A21),
            stateOpenText: Hex(0x17512F),
            stateNeutral: Hex(0x5C574D),
            stateNeutralSoft: Hex(0xE4DAC4),
            stateNeutralBorder: Hex(0x7D7668),
            stateNeutralText: Hex(0x1C2742),
            displayFont: "assets/fonts/caveat/Caveat-Bold.ttf",
            bodyFont: "assets/fonts/patrick-hand/PatrickHand-Regular.ttf",
            numericFont: "assets/fonts/courier-prime/CourierPrime-Bold.ttf",
            headingSize: 34.0f,
            bodySize: 17.5f,
            microLabelSize: 15.5f,
            microLabelTracking: 0.0f,
            panelRadius: 3.0f,
            controlRadius: 3.0f,
            pillRadius: 3.0f,
            borderWidth: 1.4f,
            panelPadding: 32.0f,
            sectionGap: 14.0f,
            rowGap: 8.0f,
            edgeMargin: 20.0f,
            form: KestrelForm.Notebook);

        /// <summary>A new player's (owner decision of 2026-12-25, #2283). MenuTheme.cpp names the same one.</summary>
        public static KestrelTheme Default => AlpineEnamel;

        public static readonly IReadOnlyList<KestrelTheme> All = new[]
        {
            GlacierInstrument,
            AlpineEnamel,
            TimberAndBrass,
            MapAndNotebook
        };

        public static KestrelTheme Get(KestrelThemeId id) => id switch
        {
            KestrelThemeId.GlacierInstrument => GlacierInstrument,
            KestrelThemeId.AlpineEnamel => AlpineEnamel,
            KestrelThemeId.TimberAndBrass => TimberAndBrass,
            KestrelThemeId.MapAndNotebook => MapAndNotebook,
            _ => Default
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
            id = Default.Id;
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
