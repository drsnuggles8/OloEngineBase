using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// Managed checks for KESTREL's swappable UI themes (#2071), beside HudSeamChecks:
    /// every preset defines every token with valid contrast, swapping updates KestrelStyle's
    /// live tokens/version/event immediately, and player preferences round-trip safely.
    /// </summary>
    public static class ThemeChecks
    {
        private static readonly StringBuilder s_Failures = new StringBuilder();

        public static void Run()
        {
            s_Failures.Clear();
            KestrelThemeId original = KestrelStyle.ActiveId;
            try
            {
                EveryPresetDefinesEveryToken();
                SwapChangesTheLiveStyle();
                ChromeInkStaysLegible();
            }
            finally
            {
                KestrelStyle.SetTheme(original);
            }

            if (s_Failures.Length > 0)
                throw new InvalidOperationException("Kestrel theme checks failed:\n" + s_Failures);
        }

        /// <summary>Helper invoked by native tests to switch themes through the real C# API.</summary>
        public static void ApplyPreset(int id)
        {
            KestrelStyle.SetTheme((KestrelThemeId)id);
        }

        /// <summary>The theme KestrelStyle draws with now, for native tests.</summary>
        public static int ActiveThemeId() => (int)KestrelStyle.ActiveId;

        /// <summary>A script's save of a theme to the player's settings, for native tests.</summary>
        public static bool SaveThemeToSettings(int id) => PlayerSettings.SaveUiTheme(KestrelThemePresets.Get((KestrelThemeId)id).Key);

        /// <summary>
        /// The tokens the app shell's menus mirror natively (Kestrel/Playtest/MenuTheme.cpp, #1759),
        /// for KestrelMenuThemeTest to compare token for token: "Name=v[,v...];" with each float in
        /// round-trip form, and the strings as they are.
        /// </summary>
        public static string DescribeMenuTokens(int id)
        {
            KestrelTheme t = KestrelThemePresets.Get((KestrelThemeId)id);
            var text = new StringBuilder();
            void Text(string name, string value) => text.Append(name).Append('=').Append(value).Append(';');
            void Number(string name, float value) => Text(name, value.ToString("R", System.Globalization.CultureInfo.InvariantCulture));
            void Colour(string name, Vector4 c) => Text(name, string.Join(",", new[] { c.X, c.Y, c.Z, c.W }.Select(v => v.ToString("R", System.Globalization.CultureInfo.InvariantCulture))));
            Text("Key", t.Key);
            Text("IdName", t.Id.ToString());
            Text("DisplayName", t.DisplayName);
            Text("Summary", t.Summary);
            Text("IsLight", t.IsLight ? "1" : "0");
            Text("Form", ((int)t.Form).ToString());
            Colour("Surface", t.Surface);
            Colour("SurfaceRaised", t.SurfaceRaised);
            Colour("SurfaceInset", t.SurfaceInset);
            Colour("Hover", t.Hover);
            Colour("Pressed", t.Pressed);
            Colour("ActiveFill", t.ActiveFill);
            Colour("ActiveBorder", t.ActiveBorder);
            Colour("DisabledFill", t.DisabledFill);
            Colour("Border", t.Border);
            Colour("BorderSubtle", t.BorderSubtle);
            Colour("BorderStrong", t.BorderStrong);
            Colour("Text", t.Text);
            Colour("TextMuted", t.TextMuted);
            Colour("TextDisabled", t.TextDisabled);
            Colour("TextInverse", t.TextInverse);
            Colour("ActiveText", t.ActiveText);
            Colour("Accent", t.Accent);
            Colour("AccentHover", t.AccentHover);
            Colour("AccentSoft", t.AccentSoft);
            Colour("StateClosed", t.StateClosed);
            Colour("StateTest", t.StateTest);
            Colour("StateTestSoft", t.StateTestSoft);
            Colour("StateTestBorder", t.StateTestBorder);
            Colour("StateTestText", t.StateTestText);
            Colour("StateNeutralBorder", t.StateNeutralBorder);
            Text("DisplayFont", t.DisplayFont);
            Text("BodyFont", t.BodyFont);
            Text("NumericFont", t.NumericFont);
            Number("HeadingSize", t.HeadingSize);
            Number("BodySize", t.BodySize);
            Number("MicroLabelSize", t.MicroLabelSize);
            Number("MicroLabelTracking", t.MicroLabelTracking);
            Number("PanelRadius", t.PanelRadius);
            Number("ControlRadius", t.ControlRadius);
            Number("BorderWidth", t.BorderWidth);
            Number("PanelPadding", t.PanelPadding);
            Number("SectionGap", t.SectionGap);
            Number("RowGap", t.RowGap);
            return text.ToString();
        }

        /// <summary>One part of a theme's form in one paint, in mockup pixels, in DescribeMenuTokens' format:
        /// the menus cut the same parts natively (Kestrel/Playtest/MenuForm.cpp, #2095).</summary>
        public static string DescribeMenuPart(int id, string part, string paint)
        {
            KestrelTheme theme = KestrelThemePresets.Get((KestrelThemeId)id);
            var kind = (UiPart)Enum.Parse(typeof(UiPart), part);
            PartShape shape = KestrelForms.Shape(theme.Form, kind);
            PartPaint coat = KestrelForms.Paint(theme, kind, (UiPaint)Enum.Parse(typeof(UiPaint), paint));
            var text = new StringBuilder();
            void Numbers(string name, params float[] values) => text.Append(name).Append('=')
                .Append(string.Join(",", values.Select(v => v.ToString("R", System.Globalization.CultureInfo.InvariantCulture)))).Append(';');
            void Colour(string name, Vector4 c) => Numbers(name, c.X, c.Y, c.Z, c.W);
            Numbers("Outline", (int)shape.Outline);
            Numbers("Size", shape.Size);
            Colour("Corners", shape.Corners);
            Numbers("Rim", shape.Rim);
            Numbers("Line", shape.LineInset, shape.LineWidth);
            Numbers("Light", shape.Sheen, shape.Depth, shape.Radial ? 1 : 0);
            Numbers("Shadow", shape.ShadowDrop, shape.ShadowBlur, shape.ShadowAlpha);
            Colour("Fill", coat.Fill);
            Colour("Hover", coat.Hover);
            Colour("Pressed", coat.Pressed);
            Colour("RimColour", coat.Rim);
            Colour("LineColour", coat.Line);
            Colour("Ink", coat.Ink);
            Colour("End", coat.End);
            text.Append("Material=").Append(coat.Material).Append(';');
            text.Append("Lettering=").Append(KestrelForms.Lettering(theme, kind, false)).Append(';');
            text.Append("LetteringOn=").Append(KestrelForms.Lettering(theme, kind, true)).Append(';');
            return text.ToString();
        }

        private sealed class SceneLookup : Entity
        {
            public Entity Find(string name) => FindEntityByName(name);
        }

        /// <summary>Helper invoked by the visual evidence test: applies a theme and puts the HUD in one
        /// of its stages (KestrelHud.SetVisualStage: 0 mockup view, 1 Research + legend, 2 Resort, 3 Advance,
        /// 13 the problems, 14 nothing open, 15 events, 16 events and a tool, 17 snow depth, 18 the rating, 19 and 20 a building's card near and far,
        /// 25 the card at the pointer over a building).</summary>
        public static void PrepareVisualStage(ulong liftConstructionId, int themeId, int stage)
        {
            KestrelStyle.SetTheme((KestrelThemeId)themeId);
            var lookup = new SceneLookup();
            KestrelHud hud = lookup.Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.SetVisualStage(stage, liftConstructionId);
        }

        /// <summary>The running game's HUD advances to a target of its dialog.</summary>
        public static void AdvanceHud(int target)
        {
            KestrelHud hud = new SceneLookup().Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.AdvanceTo((AdvanceTarget)target);
        }

        /// <summary>Points the camera at a place (absolute metres) after the stage is set.</summary>
        public static void LookAt(float x, float y, float z, float distance)
        {
            var lookup = new SceneLookup();
            KestrelHud hud = lookup.Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.LookAt(new Vector3(x, y, z), distance);
        }

        /// <summary>Plans a hut at an absolute place after the stage is set, seen from so many metres.</summary>
        public static void PlanHut(float x, float y, float z, float distance)
        {
            KestrelHud hud = new SceneLookup().Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.PlanBuilding("kestrel.building.hut", new Vector3(x, y, z), distance);
        }

        /// <summary>The same with a ski school, whose practice meadow is marked.</summary>
        public static void PlanSchool(float x, float y, float z, float distance)
        {
            KestrelHud hud = new SceneLookup().Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.PlanBuilding(SkiSchoolView.Building, new Vector3(x, y, z), distance);
        }

        /// <summary>Plans a rope tow (0) or a single chairlift (1) between two absolute places after the stage is set.</summary>
        public static void PlanLift(int chair, float bottomX, float bottomZ, float topX, float topZ)
        {
            KestrelHud hud = new SceneLookup().Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.PlanLift(chair != 0 ? "kestrel.lift.single_chair" : "kestrel.lift.rope_tow", new Vector2(bottomX, bottomZ), new Vector2(topX, topZ));
        }

        /// <summary>Helper invoked by the visual evidence test after the stage settled: throws when the
        /// open panels are not the ones the stage asked for.</summary>
        public static void AssertVisualStageReady(int stage)
        {
            var lookup = new SceneLookup();
            KestrelHud hud = lookup.Find("Kestrel HUD")?.As<KestrelHud>();
            KestrelBuildDock dock = lookup.Find("Build Dock")?.As<KestrelBuildDock>();
            if (hud == null || dock == null)
                throw new InvalidOperationException($"Visual stage {stage}: hudBound={hud != null}, dockBound={dock != null}");
            string expected = stage switch
            {
                0 => "menu=True lift=True research=False finance=False resort=False advance=False overlay=None",
                1 => "menu=False lift=False research=True finance=False resort=False advance=False overlay=Slope",
                2 => "menu=False lift=False research=False finance=False resort=True advance=False overlay=None",
                3 => "menu=False lift=False research=False finance=False resort=False advance=True overlay=None",
                4 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                5 => "menu=False lift=False research=False finance=Results resort=False advance=False overlay=None",
                6 => "menu=False lift=False research=False finance=Prices resort=False advance=False overlay=None",
                7 => "menu=False lift=False research=False finance=Loans resort=False advance=False overlay=None",
                8 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                9 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=Guests",
                10 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=Guests",
                11 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                12 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                13 => "menu=False lift=False research=False finance=False resort=False problems=True advance=False overlay=None",
                14 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                15 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                16 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                17 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=SnowDepth",
                18 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None rating",
                19 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                20 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                21 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                22 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                23 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                24 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                25 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                26 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                int goals when (goals >= 30 && goals <= 35) || goals == 39 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                int card when card == 41 || card == 42 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None",
                36 => "menu=True lift=False research=False finance=False resort=False advance=False overlay=None",
                37 => "menu=False lift=True research=False finance=False resort=False advance=False overlay=None",
                38 => "menu=False lift=False research=False finance=False resort=False problems=True advance=False overlay=None",
                int season when season == 27 || season == 28 => "menu=False lift=False research=False finance=False resort=False advance=False overlay=None season",
                _ => throw new ArgumentOutOfRangeException(nameof(stage), stage, "the HUD has visual stages 0-28, 30-39, 41 and 42; the pause menu is the app shell's (#1759)")
            };
            if (stage == 4 && !hud.ShowsGroomingOrder())
                throw new InvalidOperationException("The selected piste has no grooming control or shift report");
            string actual = hud.OpenPanels();
            // At large text the menu and the lift's panel may not fit side by side: the menu stays, opened last (#2097).
            bool madeRoom = stage == 0 && UiText.Drawn > 1.0f && actual == expected.Replace("lift=True", "lift=False");
            if (actual != expected && !madeRoom)
                throw new InvalidOperationException($"Visual stage {stage} diverged: {actual}, expected {expected}");
        }

        /// <summary>Helper invoked by native tests to open or close the resort's panel through KestrelHud.</summary>
        public static void SetResortPanelOpen(bool open)
        {
            KestrelHud hud = new SceneLookup().Find("Kestrel HUD")?.As<KestrelHud>();
            if (hud == null)
                throw new InvalidOperationException("Kestrel HUD script not found");
            hud.SetResortPanelOpen(open);
        }

        /// <summary>Helper invoked by native tests to verify ToggleButton never paints ActiveText on a disabled button.</summary>
        public static void StyleDisabledSelectedRow(string buttonName, string labelName)
        {
            var lookup = new SceneLookup();
            UIButtonComponent button = lookup.Find(buttonName)?.GetComponent<UIButtonComponent>();
            UITextComponent label = lookup.Find(labelName)?.GetComponent<UITextComponent>();
            if (button != null)
                button.Interactable = false;
            KestrelStyle.ToggleButton(button, label, true);
        }

        /// <summary>Helper invoked by native tests to verify BadgeGlyph selects contrasting ink per tone.</summary>
        public static void StyleBadgeGlyph(string entityName, int tone)
        {
            var lookup = new SceneLookup();
            UITextComponent glyph = lookup.Find(entityName)?.GetComponent<UITextComponent>();
            if (glyph == null)
                throw new InvalidOperationException($"UITextComponent not found on '{entityName}'");
            KestrelStyle.BadgeGlyph(glyph, (BadgeTone)tone);
        }

        private static UITextComponent s_CapturedText;

        /// <summary>Helper invoked by native tests to assert UITextComponent.SetFont return value.</summary>
        public static void AssertSetFontResult(string entityName, string fontPath, bool expectOk)
        {
            var lookup = new SceneLookup();
            UITextComponent text = lookup.Find(entityName)?.GetComponent<UITextComponent>();
            if (text == null)
                throw new InvalidOperationException($"UITextComponent not found on '{entityName}'");
            bool ok = text.SetFont(fontPath);
            if (ok != expectOk)
                throw new InvalidOperationException($"SetFont('{fontPath}') returned {ok}, expected {expectOk}");
        }

        /// <summary>Capture a UITextComponent wrapper before its entity is destroyed.</summary>
        public static void CaptureTextComponent(string entityName)
        {
            var lookup = new SceneLookup();
            s_CapturedText = lookup.Find(entityName)?.GetComponent<UITextComponent>();
            if (s_CapturedText == null)
                throw new InvalidOperationException($"UITextComponent not found on '{entityName}'");
        }

        /// <summary>Verify GetFont/SetFont on a destroyed entity wrapper return empty/false without asserting.</summary>
        public static void AssertCapturedTextStaleSafe(string fontPath)
        {
            if (s_CapturedText == null)
                throw new InvalidOperationException("No captured UITextComponent");
            UITextComponent captured = s_CapturedText;
            s_CapturedText = null;
            string current = captured.FontPath;
            if (!string.IsNullOrEmpty(current))
                throw new InvalidOperationException($"Expected empty FontPath on destroyed entity, got '{current}'");
            if (captured.SetFont(fontPath))
                throw new InvalidOperationException($"Expected SetFont('{fontPath}') to return false on destroyed entity");
        }

        private static void Expect(bool condition, string what)
        {
            if (!condition)
                s_Failures.Append("  - ").Append(what).Append('\n');
        }

        private static void ExpectEqual<T>(T expected, T actual, string what)
        {
            if (!EqualityComparer<T>.Default.Equals(expected, actual))
                s_Failures.Append($"  - {what}: expected '{expected}', got '{actual}'\n");
        }

        private static void ExpectColor(Vector4 color, string name, bool allowTranslucent = true)
        {
            bool finite = !float.IsNaN(color.X) && !float.IsInfinity(color.X) &&
                          !float.IsNaN(color.Y) && !float.IsInfinity(color.Y) &&
                          !float.IsNaN(color.Z) && !float.IsInfinity(color.Z) &&
                          !float.IsNaN(color.W) && !float.IsInfinity(color.W);
            Expect(finite, $"{name} is finite");
            Expect(color.X >= 0.0f && color.X <= 1.0f &&
                   color.Y >= 0.0f && color.Y <= 1.0f &&
                   color.Z >= 0.0f && color.Z <= 1.0f &&
                   color.W > 0.0f && color.W <= 1.0f,
                   $"{name} RGBA is in range (0..1, alpha > 0)");
            if (!allowTranslucent)
                Expect(color.W >= 0.99f, $"{name} is opaque");
        }

        private static void ExpectPositive(float value, string name)
        {
            Expect(!float.IsNaN(value) && !float.IsInfinity(value) && value > 0.0f, $"{name} is finite and positive");
        }

        private static float Luminance(Vector4 c) => 0.2126f * c.X + 0.7152f * c.Y + 0.0722f * c.Z;

        private static Vector4 CompositeOver(Vector4 fg, Vector4 bg)
        {
            float a = Math.Max(0.0f, Math.Min(1.0f, fg.W));
            float inv = 1.0f - a;
            return new Vector4(
                fg.X * a + bg.X * inv,
                fg.Y * a + bg.Y * inv,
                fg.Z * a + bg.Z * inv,
                1.0f);
        }

        private static void ExpectWcagContrast(Vector4 fg, Vector4 bg, float minRatio, string what)
        {
            float ratio = KestrelStyle.ContrastRatio(fg, bg);
            Expect(ratio >= minRatio, $"{what} WCAG contrast {ratio:F2}:1 >= {minRatio:F1}:1");
        }

        private static void EveryPresetDefinesEveryToken()
        {
            ExpectEqual(KestrelThemeId.AlpineEnamel, KestrelThemePresets.Default.Id, "Alpine Enamel is the default theme");
            ExpectEqual(4, KestrelThemePresets.All.Count, "every approved theme exists as a preset");

            var ids = new HashSet<KestrelThemeId>();
            var keys = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var surfaces = new HashSet<Vector4>();
            var accents = new HashSet<Vector4>();
            var displayFonts = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            foreach (KestrelTheme preset in KestrelThemePresets.All)
            {
                string tag = preset.DisplayName;
                Expect(ids.Add(preset.Id), $"{tag}: unique ID");
                Expect(!string.IsNullOrWhiteSpace(preset.Key) && keys.Add(preset.Key), $"{tag}: unique non-empty key");
                Expect(!string.IsNullOrWhiteSpace(preset.DisplayName), $"{tag}: non-empty display name");
                Expect(!string.IsNullOrWhiteSpace(preset.Summary), $"{tag}: non-empty summary");
                Expect(KestrelThemePresets.TryParseKey(preset.Key, out KestrelThemeId parsed) && parsed == preset.Id,
                       $"{tag}: key round-trips through TryParseKey");
                Expect(ReferenceEquals(preset, KestrelThemePresets.Get(preset.Id)), $"{tag}: Get(Id) returns preset");

                surfaces.Add(preset.Surface);
                accents.Add(preset.Accent);
                displayFonts.Add(preset.DisplayFont);

                // Every colour token defined and in [0, 1]
                ExpectColor(preset.Surface, $"{tag}.Surface");
                ExpectColor(preset.SurfaceRaised, $"{tag}.SurfaceRaised");
                ExpectColor(preset.SurfaceInset, $"{tag}.SurfaceInset");
                ExpectColor(preset.Hover, $"{tag}.Hover");
                ExpectColor(preset.Pressed, $"{tag}.Pressed");
                ExpectColor(preset.ActiveFill, $"{tag}.ActiveFill");
                ExpectColor(preset.ActiveBorder, $"{tag}.ActiveBorder");
                ExpectColor(preset.DisabledFill, $"{tag}.DisabledFill");
                ExpectColor(preset.Border, $"{tag}.Border");
                ExpectColor(preset.BorderSubtle, $"{tag}.BorderSubtle");
                ExpectColor(preset.BorderStrong, $"{tag}.BorderStrong");
                ExpectColor(preset.Text, $"{tag}.Text", allowTranslucent: false);
                ExpectColor(preset.TextMuted, $"{tag}.TextMuted", allowTranslucent: false);
                ExpectColor(preset.TextDisabled, $"{tag}.TextDisabled", allowTranslucent: false);
                ExpectColor(preset.TextInverse, $"{tag}.TextInverse", allowTranslucent: false);
                ExpectColor(preset.ActiveText, $"{tag}.ActiveText", allowTranslucent: false);
                ExpectColor(preset.TextOnState, $"{tag}.TextOnState", allowTranslucent: false);
                ExpectColor(preset.Accent, $"{tag}.Accent", allowTranslucent: false);
                ExpectColor(preset.AccentHover, $"{tag}.AccentHover", allowTranslucent: false);
                ExpectColor(preset.AccentSoft, $"{tag}.AccentSoft");
                ExpectColor(preset.StateClosed, $"{tag}.StateClosed", allowTranslucent: false);
                ExpectColor(preset.StateClosedSoft, $"{tag}.StateClosedSoft");
                ExpectColor(preset.StateClosedBorder, $"{tag}.StateClosedBorder");
                ExpectColor(preset.StateClosedText, $"{tag}.StateClosedText", allowTranslucent: false);
                ExpectColor(preset.StateTest, $"{tag}.StateTest", allowTranslucent: false);
                ExpectColor(preset.StateTestSoft, $"{tag}.StateTestSoft");
                ExpectColor(preset.StateTestBorder, $"{tag}.StateTestBorder");
                ExpectColor(preset.StateTestText, $"{tag}.StateTestText", allowTranslucent: false);
                ExpectColor(preset.StateOpen, $"{tag}.StateOpen", allowTranslucent: false);
                ExpectColor(preset.StateOpenSoft, $"{tag}.StateOpenSoft");
                ExpectColor(preset.StateOpenBorder, $"{tag}.StateOpenBorder");
                ExpectColor(preset.StateOpenText, $"{tag}.StateOpenText", allowTranslucent: false);
                ExpectColor(preset.StateNeutral, $"{tag}.StateNeutral", allowTranslucent: false);
                ExpectColor(preset.StateNeutralSoft, $"{tag}.StateNeutralSoft");
                ExpectColor(preset.StateNeutralBorder, $"{tag}.StateNeutralBorder");
                ExpectColor(preset.StateNeutralText, $"{tag}.StateNeutralText", allowTranslucent: false);

                // Polarity and foreground/background separation
                float surfaceLum = Luminance(preset.Surface);
                float textLum = Luminance(preset.Text);
                if (preset.IsLight)
                {
                    Expect(surfaceLum > 0.75f, $"{tag}: light surface luminance");
                    Expect(textLum < 0.20f, $"{tag}: dark primary ink on light surface");
                }
                else
                {
                    Expect(surfaceLum < 0.20f, $"{tag}: dark surface luminance");
                    Expect(textLum > 0.75f, $"{tag}: light primary ink on dark surface");
                }
                Expect(Math.Abs(surfaceLum - textLum) > 0.55f, $"{tag}: strong surface/text luminance separation");
                Expect(Math.Abs(Luminance(preset.ActiveFill) - Luminance(preset.ActiveText)) > 0.35f,
                       $"{tag}: strong active button fill/text separation");

                // WCAG AA (4.5:1) contrast against panel fills as actually composited over the worst-case backdrop
                // (bright snow white for dark translucent panels, dark forest/shadow black for light panels).
                Vector4 worstBackdrop = preset.IsLight
                    ? new Vector4(0.0f, 0.0f, 0.0f, 1.0f)
                    : new Vector4(1.0f, 1.0f, 1.0f, 1.0f);
                Vector4 renderedSurface = CompositeOver(preset.Surface, worstBackdrop);
                Vector4 renderedSurfaceRaised = CompositeOver(preset.SurfaceRaised, worstBackdrop);
                Vector4 renderedSurfaceRaisedOnPanel = CompositeOver(preset.SurfaceRaised, renderedSurface);
                Vector4 renderedSurfaceInset = CompositeOver(preset.SurfaceInset, worstBackdrop);
                Vector4 renderedActiveFill = CompositeOver(preset.ActiveFill, worstBackdrop);

                const float wcagAA = 4.5f;
                ExpectWcagContrast(preset.Text, renderedSurface, wcagAA, $"{tag}.Text on Surface");
                ExpectWcagContrast(preset.Text, renderedSurfaceRaised, wcagAA, $"{tag}.Text on SurfaceRaised");
                ExpectWcagContrast(preset.Text, renderedSurfaceInset, wcagAA, $"{tag}.Text on SurfaceInset");
                ExpectWcagContrast(preset.TextMuted, renderedSurface, wcagAA, $"{tag}.TextMuted on Surface");
                ExpectWcagContrast(preset.TextMuted, renderedSurfaceRaised, wcagAA, $"{tag}.TextMuted on SurfaceRaised");
                ExpectWcagContrast(preset.TextMuted, renderedSurfaceRaisedOnPanel, wcagAA, $"{tag}.TextMuted on nested SurfaceRaised");
                ExpectWcagContrast(preset.TextMuted, renderedSurfaceInset, wcagAA, $"{tag}.TextMuted on SurfaceInset");
                ExpectWcagContrast(preset.ActiveText, renderedActiveFill, wcagAA, $"{tag}.ActiveText on ActiveFill");
                ExpectWcagContrast(preset.StateClosedText, renderedSurface, wcagAA, $"{tag}.StateClosedText on Surface");
                ExpectWcagContrast(preset.StateClosedText, CompositeOver(preset.StateClosedSoft, renderedSurface), wcagAA, $"{tag}.StateClosedText on StateClosedSoft");
                ExpectWcagContrast(preset.StateTestText, renderedSurface, wcagAA, $"{tag}.StateTestText on Surface");
                ExpectWcagContrast(preset.StateTestText, CompositeOver(preset.StateTestSoft, renderedSurface), wcagAA, $"{tag}.StateTestText on StateTestSoft");
                ExpectWcagContrast(preset.StateOpenText, renderedSurface, wcagAA, $"{tag}.StateOpenText on Surface");
                ExpectWcagContrast(preset.StateOpenText, CompositeOver(preset.StateOpenSoft, renderedSurface), wcagAA, $"{tag}.StateOpenText on StateOpenSoft");
                ExpectWcagContrast(preset.StateNeutralText, renderedSurface, wcagAA, $"{tag}.StateNeutralText on Surface");
                ExpectWcagContrast(preset.StateNeutralText, CompositeOver(preset.StateNeutralSoft, renderedSurface), wcagAA, $"{tag}.StateNeutralText on StateNeutralSoft");

                // Large-display badge glyphs over solid semantic tone fills require >= 3:1 WCAG contrast
                // across every preset and tone (Glacier/Timber Caution and Glacier Good select dark ink).
                const float wcagLargeGlyph = 3.0f;
                foreach (BadgeTone tone in new[] { BadgeTone.Alert, BadgeTone.Caution, BadgeTone.Good, BadgeTone.Neutral })
                {
                    Vector4 toneFill = KestrelStyle.Tone(preset, tone);
                    Vector4 glyphInk = KestrelStyle.ToneGlyph(preset, tone);
                    ExpectWcagContrast(glyphInk, toneFill, wcagLargeGlyph, $"{tag}.ToneGlyph({tone}) on {tone} fill");
                }
                // Arbitrary opaque legend swatches (bright snow vs deep shadow) also stay >= 3:1 via ContrastInkOn.
                Vector4 brightSwatch = new Vector4(0.95f, 0.92f, 0.70f, 1.0f);
                Vector4 darkSwatch = new Vector4(0.10f, 0.14f, 0.22f, 1.0f);
                ExpectWcagContrast(KestrelStyle.ContrastInkOn(preset, brightSwatch), brightSwatch, wcagLargeGlyph, $"{tag}.ContrastInkOn(bright swatch)");
                ExpectWcagContrast(KestrelStyle.ContrastInkOn(preset, darkSwatch), darkSwatch, wcagLargeGlyph, $"{tag}.ContrastInkOn(dark swatch)");

                // Typography tokens
                Expect(!string.IsNullOrWhiteSpace(preset.DisplayFont) && preset.DisplayFont.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase),
                       $"{tag}.DisplayFont is a bundled .ttf path");
                Expect(!string.IsNullOrWhiteSpace(preset.BodyFont) && preset.BodyFont.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase),
                       $"{tag}.BodyFont is a bundled .ttf path");
                Expect(!string.IsNullOrWhiteSpace(preset.NumericFont) && preset.NumericFont.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase),
                       $"{tag}.NumericFont is a bundled .ttf path");
                ExpectPositive(preset.HeadingSize, $"{tag}.HeadingSize");
                ExpectPositive(preset.BodySize, $"{tag}.BodySize");
                ExpectPositive(preset.MicroLabelSize, $"{tag}.MicroLabelSize");
                Expect(preset.HeadingSize > preset.BodySize && preset.BodySize > preset.MicroLabelSize,
                       $"{tag}: HeadingSize > BodySize > MicroLabelSize");
                Expect(!float.IsNaN(preset.MicroLabelTracking) && !float.IsInfinity(preset.MicroLabelTracking) && preset.MicroLabelTracking >= 0.0f,
                       $"{tag}.MicroLabelTracking is finite and non-negative");

                // Metrics tokens
                ExpectPositive(preset.PanelRadius, $"{tag}.PanelRadius");
                ExpectPositive(preset.ControlRadius, $"{tag}.ControlRadius");
                ExpectPositive(preset.PillRadius, $"{tag}.PillRadius");
                ExpectPositive(preset.BorderWidth, $"{tag}.BorderWidth");
                ExpectPositive(preset.PanelPadding, $"{tag}.PanelPadding");
                ExpectPositive(preset.SectionGap, $"{tag}.SectionGap");
                ExpectPositive(preset.RowGap, $"{tag}.RowGap");
                ExpectPositive(preset.EdgeMargin, $"{tag}.EdgeMargin");
            }

            ExpectEqual(KestrelThemePresets.All.Count, surfaces.Count, "every preset has its own surface colour");
            ExpectEqual(KestrelThemePresets.All.Count, accents.Count, "every preset has its own accent");
            ExpectEqual(KestrelThemePresets.All.Count, displayFonts.Count, "every preset has its own display font");
            Expect(KestrelThemePresets.TimberAndBrass.DisplayFont.IndexOf("Vollkorn", StringComparison.OrdinalIgnoreCase) >= 0,
                   "Timber & Brass is lettered in the bundled Vollkorn");
            Expect(KestrelThemePresets.AlpineEnamel.IsLight, "Alpine Enamel is a light theme");
            Expect(!KestrelThemePresets.GlacierInstrument.IsLight, "Glacier Instrument is a dark theme");
            Expect(!KestrelThemePresets.TimberAndBrass.IsLight, "Timber & Brass is a dark theme");
            Expect(KestrelThemePresets.MapAndNotebook.IsLight, "Map & Notebook is a light theme");
        }

        // The mockup chrome (#2071): a state tile's label keeps WCAG 4.5:1 over its rest, hover and
        // pressed fills, current or not (CodeRabbit on #2075: dark ink must not sit on a dark hover
        // fill); accent captions and the speed lamp's neighbours read on the composited panel.
        private static void ChromeInkStaysLegible()
        {
            foreach (KestrelTheme preset in KestrelThemePresets.All)
            {
                KestrelStyle.SetTheme(preset);
                string tag = preset.Key;
                foreach (BadgeTone tone in new[] { BadgeTone.Alert, BadgeTone.Caution, BadgeTone.Good })
                {
                    foreach (bool current in new[] { false, true })
                    {
                        var fills = KestrelChrome.StateFills(tone, current);
                        Vector4 ink = KestrelChrome.StateInk(tone, current);
                        ExpectWcagContrast(ink, fills.Normal, 4.5f, $"{tag} {tone} tile (current={current}) at rest");
                        ExpectWcagContrast(ink, fills.Hover, 4.5f, $"{tag} {tone} tile (current={current}) hovered");
                        ExpectWcagContrast(ink, fills.Pressed, 4.5f, $"{tag} {tone} tile (current={current}) pressed");
                    }
                    Vector4 disabled = KestrelChrome.StateDisabledFill(tone);
                    ExpectWcagContrast(KestrelChrome.InkOver(KestrelStyle.TextDisabled, disabled), disabled, 4.5f,
                                       $"{tag} {tone} tile disabled (Test first, Wait for test)");
                }
                Vector4 panel = KestrelStyle.CompositeOver(KestrelStyle.Surface, KestrelChrome.Backdrop);
                ExpectWcagContrast(KestrelChrome.AccentInk, panel, 4.5f, $"{tag} accent caption on its panel");
                ExpectWcagContrast(KestrelStyle.TextMuted, panel, 4.5f, $"{tag} muted text on its panel");
                ExpectWcagContrast(KestrelStyle.TextMuted, KestrelStyle.CompositeOver(KestrelStyle.SurfaceInset, panel), 4.5f,
                                   $"{tag} muted text on an inset card");
                ExpectWcagContrast(KestrelStyle.ToneText(BadgeTone.Alert), KestrelStyle.CompositeOver(KestrelStyle.SurfaceInset, panel), 4.5f,
                                   $"{tag} unaffordable reason on a build row");
                Vector4 demolish = KestrelStyle.CompositeOver(KestrelStyle.StateClosedSoft, panel);
                Vector4 demolishInk = KestrelChrome.InkOver(KestrelStyle.StateClosedText, demolish, KestrelStyle.Hover, KestrelStyle.Pressed);
                foreach (Vector4 fill in new[] { demolish, KestrelStyle.Hover, KestrelStyle.Pressed })
                    ExpectWcagContrast(demolishInk, KestrelStyle.CompositeOver(fill, panel), 4.5f, $"{tag} Demolish label at rest, hovered and pressed");
                ExpectWcagContrast(KestrelBuildDock.DisabledRowInk, KestrelStyle.CompositeOver(KestrelStyle.SurfaceInset, panel), 4.5f,
                                   $"{tag} unaffordable build row name and price");
                Vector4 researchInk = KestrelChrome.InkOver(KestrelStyle.TextDisabled, KestrelStyle.DisabledFill);
                ExpectWcagContrast(researchInk, KestrelStyle.CompositeOver(KestrelStyle.DisabledFill, panel), 4.5f, $"{tag} disabled Research action label");
            }
        }

        private static void SwapChangesTheLiveStyle()
        {
            var observed = new List<KestrelThemeId>();
            Action<KestrelTheme> listener = theme => observed.Add(theme.Id);
            KestrelStyle.ThemeChanged += listener;
            try
            {
                KestrelStyle.SetTheme(KestrelThemeId.GlacierInstrument);
                int v0 = KestrelStyle.Version;
                Vector4 glacierSurface = KestrelStyle.Surface;
                Vector4 glacierText = KestrelStyle.Text;
                Vector4 glacierAccent = KestrelStyle.Accent;
                string glacierDisplayFont = KestrelStyle.DisplayFont;

                // No-op swap must not churn Version or fire ThemeChanged
                int countBeforeNoOp = observed.Count;
                KestrelStyle.SetTheme(KestrelThemeId.GlacierInstrument);
                ExpectEqual(v0, KestrelStyle.Version, "no-op swap keeps Version unchanged");
                ExpectEqual(countBeforeNoOp, observed.Count, "no-op swap does not fire ThemeChanged");

                ExpectEqual(KestrelThemePresets.GlacierInstrument.TextInverse, KestrelStyle.ToneGlyph(BadgeTone.Caution), "Glacier Caution badge selects dark glyph ink");
                ExpectEqual(KestrelThemePresets.GlacierInstrument.TextInverse, KestrelStyle.ToneGlyph(BadgeTone.Good), "Glacier Good badge selects dark glyph ink");
                ExpectEqual(KestrelThemePresets.GlacierInstrument.TextOnState, KestrelStyle.ToneGlyph(BadgeTone.Neutral), "Glacier Neutral badge selects light glyph ink");

                // Swap to Alpine Enamel
                KestrelStyle.SetTheme(KestrelThemeId.AlpineEnamel);
                ExpectEqual(KestrelThemeId.AlpineEnamel, KestrelStyle.ActiveId, "active ID switches to Alpine Enamel");
                ExpectEqual(v0 + 1, KestrelStyle.Version, "swap increments Version");
                Expect(!KestrelStyle.Surface.Equals(glacierSurface), "Surface changes on swap to Alpine Enamel");
                Expect(!KestrelStyle.Text.Equals(glacierText), "Text changes on swap to Alpine Enamel");
                Expect(!KestrelStyle.Accent.Equals(glacierAccent), "Accent changes on swap to Alpine Enamel");
                Expect(KestrelStyle.DisplayFont != glacierDisplayFont, "DisplayFont changes on swap to Alpine Enamel");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.StateClosed, KestrelStyle.Tone(BadgeTone.Alert), "Alert tone tracks active preset");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.StateTest, KestrelStyle.Tone(BadgeTone.Caution), "Caution tone tracks active preset");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.StateOpen, KestrelStyle.Tone(BadgeTone.Good), "Good tone tracks active preset");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.StateClosedSoft, KestrelStyle.ToneSoft(BadgeTone.Alert), "Soft tone tracks active preset");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.StateTestBorder, KestrelStyle.ToneBorder(BadgeTone.Caution), "Border tone tracks active preset");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.StateOpenText, KestrelStyle.ToneText(BadgeTone.Good), "Text tone tracks active preset");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.Text, KestrelStyle.ToneGlyph(BadgeTone.Caution), "Alpine Caution badge selects dark glyph ink");
                ExpectEqual(KestrelThemePresets.AlpineEnamel.TextOnState, KestrelStyle.ToneGlyph(BadgeTone.Good), "Alpine Good badge selects light glyph ink");

                // Swap to Timber & Brass
                KestrelStyle.SetTheme(KestrelThemeId.TimberAndBrass);
                ExpectEqual(KestrelThemeId.TimberAndBrass, KestrelStyle.ActiveId, "active ID switches to Timber & Brass");
                ExpectEqual(v0 + 2, KestrelStyle.Version, "second swap increments Version");
                ExpectEqual(KestrelThemePresets.TimberAndBrass.Surface, KestrelStyle.Surface, "Surface matches Timber & Brass");
                ExpectEqual(KestrelThemePresets.TimberAndBrass.ActiveFill, KestrelStyle.ActiveFill, "ActiveFill matches Timber & Brass");
                ExpectEqual(KestrelThemePresets.TimberAndBrass.ActiveText, KestrelStyle.ActiveText, "ActiveText matches Timber & Brass");
                ExpectEqual(KestrelThemePresets.TimberAndBrass.DisplayFont, KestrelStyle.DisplayFont, "DisplayFont matches Timber & Brass");
                ExpectEqual(KestrelThemePresets.TimberAndBrass.TextInverse, KestrelStyle.ToneGlyph(BadgeTone.Caution), "Timber Caution badge selects dark glyph ink");
                ExpectEqual(KestrelThemePresets.TimberAndBrass.TextOnState, KestrelStyle.ToneGlyph(BadgeTone.Alert), "Timber Alert badge selects light glyph ink");

                // Swap back to Glacier Instrument
                KestrelStyle.SetTheme(KestrelThemeId.GlacierInstrument);
                ExpectEqual(v0 + 3, KestrelStyle.Version, "third swap increments Version");
                ExpectEqual(glacierSurface, KestrelStyle.Surface, "Surface returns to Glacier Instrument");
                Expect(observed.Count >= 3 &&
                       observed[observed.Count - 3] == KestrelThemeId.AlpineEnamel &&
                       observed[observed.Count - 2] == KestrelThemeId.TimberAndBrass &&
                       observed[observed.Count - 1] == KestrelThemeId.GlacierInstrument,
                       "ThemeChanged observed every live swap in order");
            }
            finally
            {
                KestrelStyle.ThemeChanged -= listener;
            }
        }
    }
}
