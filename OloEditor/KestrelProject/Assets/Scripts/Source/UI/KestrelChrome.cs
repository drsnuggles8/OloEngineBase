using System;
using OloEngine;

namespace Kestrel.UI
{
    // The shapes of the 2026-12 mockups (#2071) on the engine's styled UI primitives (#2078):
    // rounded, bordered, shadowed and gradient cards, pills, vector icons, segmented bars and
    // the Closed/Test/Open state tiles with lamps. Every value comes from the active
    // KestrelTheme, so a theme swap reshapes the panels as well as recolouring them.
    //
    // A theme with a form of its own (KestrelForm, #2095) takes its cuts and paints from
    // KestrelForms instead: every function below asks for it first, so the panels never do.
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

        /// <summary>Whether the active theme is cut from its own parts instead of rounded cards.</summary>
        public static bool HasForm => KestrelStyle.Form != KestrelForm.Instrument;

        /// <summary>Whether the HUD is written on paper, where the layout differs from signs and boards.</summary>
        public static bool IsNotebook => KestrelStyle.Form == KestrelForm.Notebook;

        /// <summary>What a part is painted with in the active theme.</summary>
        public static PartPaint Paint(UiPart part, UiPaint paint) => KestrelForms.Paint(KestrelStyle.Theme, part, paint);

        public static void Dress(UIPanelComponent panel, UiPart part, UiPaint paint) => Dress(panel, part, Paint(part, paint));

        public static void Dress(UIButtonComponent button, UiPart part, UiPaint paint) => Dress(button, part, Paint(part, paint));

        /// <summary>Cuts and paints a panel as one of the form's parts.</summary>
        public static void Dress(UIPanelComponent panel, UiPart part, PartPaint paint)
        {
            if (panel == null)
                return;
            PartShape shape = KestrelForms.Shape(KestrelStyle.Form, part);
            // A material brings its own colours; without one (a scene that names none) the paint's fill.
            ulong texture = KestrelMaterials.Handle(paint.Material);
            panel.BackgroundTexture = texture;
            panel.TextureTile = texture != 0 ? Px(KestrelMaterials.Tile(paint.Material)) : 0;
            panel.BackgroundColor = texture != 0 ? new Vector4(1, 1, 1, paint.Fill.W) : paint.Fill;
            panel.CornerRadii = Px(shape.Corners);
            panel.BorderWidth = Px(shape.Rim);
            panel.BorderColor = paint.Rim;
            panel.DashedBorder = false;
            panel.Gradient = paint.HasEnd;
            panel.GradientEnd = paint.HasEnd ? paint.End : paint.Fill;
            panel.Pill = false;
            panel.Outline = (int)shape.Outline;
            panel.OutlineSize = Px(Math.Max(0, shape.Size));
            panel.OutlineAngles = Vector2.Zero;
            panel.LineColor = paint.Line;
            panel.LineWidth = paint.Line.W > 0 ? Px(shape.LineWidth) : 0;
            panel.LineInset = Px(shape.LineInset);
            panel.Sheen = shape.Sheen;
            panel.Depth = Px(shape.Depth);
            panel.Hatch = 0;
            panel.Radial = shape.Radial;
            panel.ShadowOffset = new Vector2(Px(1), Px(shape.ShadowDrop));
            panel.ShadowBlur = Px(shape.ShadowBlur);
            panel.ShadowColor = new Vector4(0.03f, 0.06f, 0.10f, shape.ShadowAlpha);
        }

        /// <summary>Cuts and paints a button as one of the form's parts, with its states: a lighter fill
        /// under the pointer, a darker one that sinks when pressed, grey when it cannot be used.</summary>
        public static void Dress(UIButtonComponent button, UiPart part, PartPaint paint)
        {
            if (button == null)
                return;
            PartShape shape = KestrelForms.Shape(KestrelStyle.Form, part);
            PartPaint off = Paint(part, UiPaint.Off);
            bool usable = button.Interactable;
            button.NormalColor = paint.Fill;
            button.HoveredColor = paint.Hover;
            button.PressedColor = paint.Pressed;
            button.DisabledColor = off.Fill;
            button.CornerRadii = Px(shape.Corners);
            button.BorderWidth = Px(shape.Rim);
            button.BorderColor = usable ? paint.Rim : off.Rim;
            button.DashedBorder = false;
            // A tag that cannot be used has a dashed edge in the notebook, besides its grey card.
            button.DisabledDashed = IsNotebook && shape.Outline == UIOutline.Tag;
            PartPaint shown = usable ? paint : off;
            button.Gradient = shown.HasEnd;
            button.GradientEnd = shown.HasEnd ? shown.End : shown.Fill;
            button.Pill = false;
            button.Selected = false;
            button.Outline = (int)shape.Outline;
            button.OutlineSize = Px(Math.Max(0, shape.Size));
            button.OutlineAngles = Vector2.Zero;
            button.LineColor = usable ? paint.Line : Vector4.Zero;
            button.LineWidth = usable && paint.Line.W > 0 ? Px(shape.LineWidth) : 0;
            button.LineInset = Px(shape.LineInset);
            button.Sheen = shape.Sheen;
            button.Depth = Px(shape.Depth);
            button.Hatch = 0;
            button.Radial = shape.Radial;
            button.ShadowOffset = new Vector2(Px(1), Px(shape.ShadowDrop));
            button.ShadowBlur = Px(shape.ShadowBlur);
            button.ShadowColor = new Vector4(0.03f, 0.06f, 0.10f, shape.ShadowAlpha);
        }

        /// <summary>Gives an outline whose size is a share of its height (KestrelForms) its size at
        /// this height. Call it where a part is laid out.</summary>
        public static void FitOutline(UIButtonComponent button, UiPart part, float height)
        {
            if (button == null || !HasForm)
                return;
            float size = KestrelForms.Shape(KestrelStyle.Form, part).Size;
            if (size < 0)
                button.OutlineSize = Math.Min(-size * height, Px(34));
        }

        public static void FitOutline(UIPanelComponent panel, UiPart part, float height)
        {
            if (panel == null || !HasForm)
                return;
            float size = KestrelForms.Shape(KestrelStyle.Form, part).Size;
            if (size < 0)
                panel.OutlineSize = Math.Min(-size * height, Px(34));
        }

        // What a rounded card has none of: a theme swap must leave nothing of the last form behind.
        private static void Plain(UIPanelComponent panel)
        {
            panel.Outline = (int)UIOutline.Rounded;
            panel.LineWidth = 0;
            panel.Sheen = 0;
            panel.Depth = 0;
            panel.Hatch = 0;
            panel.Radial = false;
            panel.TextureTile = 0;
            if (panel.BackgroundTexture != 0)
                panel.BackgroundTexture = 0;
        }

        private static void Plain(UIButtonComponent button)
        {
            button.Outline = (int)UIOutline.Rounded;
            button.LineWidth = 0;
            button.Sheen = 0;
            button.Depth = 0;
            button.Hatch = 0;
            button.Radial = false;
        }

        /// <summary>Draws nothing: a holder of other widgets.</summary>
        public static void Clear(UIPanelComponent panel)
        {
            if (panel == null)
                return;
            Plain(panel);
            panel.BackgroundColor = Vector4.Zero;
            panel.BorderWidth = 0;
            panel.Gradient = false;
            panel.ShadowBlur = 0;
            panel.ShadowColor = Vector4.Zero;
        }

        /// <summary>A button that is part of what it stands on: nothing at rest, a shade under the pointer.</summary>
        public static void Clear(UIButtonComponent button)
        {
            if (button == null)
                return;
            Plain(button);
            button.NormalColor = button.DisabledColor = Vector4.Zero;
            button.HoveredColor = WithAlpha(KestrelStyle.Accent, 0.16f);
            button.PressedColor = WithAlpha(KestrelStyle.Accent, 0.28f);
            button.CornerRadii = Corners(ControlRadius);
            button.BorderWidth = 0;
            button.DashedBorder = false;
            button.DisabledDashed = false;
            button.Gradient = false;
            button.ShadowBlur = 0;
            button.ShadowColor = Vector4.Zero;
            button.Pill = false;
            button.Selected = false;
        }

        private static Vector4 Px(Vector4 v) => new Vector4(Px(v.X), Px(v.Y), Px(v.Z), Px(v.W));

        // Type scale, in canvas units.
        public static float TitleType => Type(KestrelStyle.HeadingSize + 2);
        public static float BodyType => Type(KestrelStyle.BodySize);
        public static float SmallType => Type(KestrelStyle.BodySize - 1.5f);
        public static float MicroType => Type(KestrelStyle.MicroLabelSize);
        public static float ValueType => Type(KestrelStyle.BodySize + 1);

        public static float PanelRadius => Px(KestrelStyle.PanelRadius);
        public static float ControlRadius => Px(KestrelStyle.ControlRadius);
        public static float BorderWidth => Px(KestrelStyle.BorderWidth);

        internal static Vector4 Corners(float radius) => new Vector4(radius, radius, radius, radius);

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
            if (HasForm)
            {
                Dress(panel, UiPart.Board, UiPaint.Board);
                return;
            }
            Plain(panel);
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
            if (HasForm)
            {
                Dress(panel, UiPart.Card, new PartPaint(fill, fill, fill, border, Vector4.Zero, KestrelStyle.Text));
                panel.DashedBorder = dashed;
                return;
            }
            Plain(panel);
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

        /// <summary>How thick a divider is, in canvas units.</summary>
        public static float RuleHeight => HasForm ? Px(3) : 1;

        /// <summary>A divider.</summary>
        public static void Rule(UIPanelComponent panel, bool subtle = false)
        {
            if (panel == null)
                return;
            Plain(panel);
            panel.BackgroundColor = HasForm && !subtle ? KestrelStyle.Border : KestrelStyle.BorderSubtle;
            panel.CornerRadii = Vector4.Zero;
            panel.BorderWidth = 0;
            panel.Gradient = false;
            panel.ShadowBlur = 0;
            panel.ShadowColor = Vector4.Zero;
            panel.Pill = false;
        }

        /// <summary>A plate over the mountain that can be pressed: a message, the bell. One that cannot be pressed is
        /// still read, so it keeps the plate's own colours.</summary>
        public static void Plate(UIButtonComponent button)
        {
            Control(button);
            if (button == null)
                return;
            if (HasForm)
            {
                PartPaint plate = Paint(UiPart.Station, UiPaint.Plain);
                Dress(button, UiPart.Station, plate);
                button.DisabledColor = plate.Fill;
                button.BorderColor = plate.Rim;
                return;
            }
            // Over snow it needs the panel's opacity, and its own shadow.
            button.NormalColor = KestrelStyle.Surface;
            button.DisabledColor = KestrelStyle.Surface;
            button.ShadowBlur = Px(14);
            button.ShadowOffset = new Vector2(0, Px(4));
            button.ShadowColor = ShadowColor;
            button.DisabledDashed = false;
        }

        /// <summary>The sign of a message (#2288): what it is about as its icon, how serious it is as its shape and
        /// colour. The same three shapes in every theme, in the theme's colours.</summary>
        public static void MessageSign(UIPanelComponent sign, UIImageComponent icon, string name, MessageLevel level)
        {
            Vector4 card = KestrelStyle.CompositeOver(KestrelStyle.SurfaceRaised, KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop));
            card.W = 1;
            Vector4 fill = card, rim, ink;
            switch (level)
            {
                case MessageLevel.Serious:
                    rim = KestrelStyle.StateClosed;
                    ink = InkOver(KestrelStyle.StateClosedText, card);
                    break;
                case MessageLevel.Warning:
                    fill = KestrelStyle.Tone(BadgeTone.Caution);
                    rim = ink = KestrelStyle.ToneGlyph(BadgeTone.Caution);
                    break;
                case MessageLevel.Good:
                    rim = KestrelStyle.Tone(BadgeTone.Good);
                    ink = InkOver(KestrelStyle.ToneText(BadgeTone.Good), card);
                    break;
                default:
                    rim = KestrelStyle.Accent;
                    ink = InkOver(KestrelStyle.Accent, card);
                    break;
            }
            Icon(icon, name, ink);
            if (sign == null)
                return;
            Clear(sign);
            sign.Pill = false;
            sign.BackgroundColor = fill;
            sign.BorderWidth = Px(level == MessageLevel.Serious ? 3 : 2.6f);
            sign.BorderColor = rim;
            sign.DashedBorder = false;
            sign.Outline = (int)(level == MessageLevel.Serious ? UIOutline.Triangle : level == MessageLevel.Warning ? UIOutline.Diamond : UIOutline.Ellipse);
            sign.OutlineSize = 0;
            sign.CornerRadii = Corners(Px(4));
        }

        /// <summary>A technology on the Research page: known, to be had now, or later; the words under its name say which.</summary>
        public static void Technology(UIButtonComponent button, UITextComponent name, UITextComponent note, bool chosen, bool known, bool now)
        {
            Strong(name);
            Small(note, muted: false);
            Vector4 card = KestrelStyle.CompositeOver(KestrelStyle.SurfaceRaised, KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop)), fill = card, rim = AccentInk;
            card.W = fill.W = 1;
            if (known)
                (fill, rim) = (KestrelStyle.CompositeOver(new Vector4(KestrelStyle.StateOpen.X, KestrelStyle.StateOpen.Y, KestrelStyle.StateOpen.Z, 0.16f), card), KestrelStyle.StateOpen);
            else if (!now)
                (fill, rim) = (KestrelStyle.CompositeOver(new Vector4(0.45f, 0.45f, 0.45f, 0.22f), card), KestrelStyle.Tone(BadgeTone.Neutral));
            Vector4 ink = InkOver(known || now ? KestrelStyle.Text : KestrelStyle.TextMuted, fill);
            if (chosen)
            {
                Part(button, name, UiPart.Button, true);
                ink = name?.Color ?? ink;
            }
            else if (HasForm)
                Dress(button, UiPart.Button, new PartPaint(fill, KestrelStyle.CompositeOver(new Vector4(1, 1, 1, 0.3f), fill), KestrelStyle.CompositeOver(new Vector4(0, 0, 0, 0.12f), fill), rim, Vector4.Zero, ink));
            else if (button != null)
            {
                Shape(button, rim, pill: false);
                button.NormalColor = fill;
                button.HoveredColor = KestrelStyle.CompositeOver(new Vector4(1, 1, 1, 0.12f), fill);
                button.PressedColor = KestrelStyle.CompositeOver(new Vector4(0, 0, 0, 0.2f), fill);
            }
            foreach (UITextComponent text in new[] { name, note })
            {
                if (text == null)
                    continue;
                text.Color = ink;
                text.Alignment = 4;
            }
            if (name != null)
                name.FontSize = BodyType;
        }

        /// <summary>A switch (SwitchControl): green with its knob on the right while it is on, grey while it is off.</summary>
        public static void Switch(UIButtonComponent button, UIPanelComponent knob, UITextComponent state, bool on)
        {
            Vector4 fill = on ? KestrelStyle.StateOpen : KestrelStyle.CompositeOver(KestrelStyle.Tone(BadgeTone.Neutral), KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop));
            fill.W = 1;
            if (button != null)
            {
                Shape(button, KestrelStyle.BorderStrong, pill: true);
                button.NormalColor = button.DisabledColor = fill;
                button.HoveredColor = KestrelStyle.CompositeOver(new Vector4(1, 1, 1, 0.12f), fill);
                button.PressedColor = Darken(fill, 0.85f);
            }
            if (state != null)
            {
                Strong(state);
                state.Color = KestrelStyle.ContrastInkOn(fill);
                state.Alignment = 4;
            }
            Pill(knob, new Vector4(1, 0.99f, 0.96f, 1), new Vector4(0, 0, 0, 0.45f));
        }

        /// <summary>The box of a CheckControl: filled with a tick, or empty.</summary>
        public static void CheckBox(UIPanelComponent box, UIImageComponent tick, bool on)
        {
            Vector4 fill = on ? KestrelStyle.Accent : KestrelStyle.SurfaceRaised;
            if (box != null)
            {
                Clear(box);
                box.Pill = false;
                box.BackgroundColor = fill;
                box.CornerRadii = Corners(Px(3));
                box.BorderWidth = Px(2.5f);
                box.BorderColor = on ? KestrelStyle.Accent : KestrelStyle.BorderStrong;
                box.DashedBorder = false;
            }
            Icon(tick, "check", on ? KestrelStyle.ContrastInkOn(fill) : Vector4.Zero);
        }

        /// <summary>A field to type in: light with a dark edge, thicker while it has the keyboard.</summary>
        public static void Field(UIButtonComponent button, UITextComponent text, bool typing)
        {
            Vector4 fill = KestrelStyle.CompositeOver(KestrelStyle.SurfaceRaised, KestrelStyle.CompositeOver(KestrelStyle.Surface, Backdrop));
            fill.W = 1;
            if (button != null)
            {
                Shape(button, typing ? KestrelStyle.Tone(BadgeTone.Caution) : AccentInk, pill: false);
                button.CornerRadii = Corners(Px(2));
                button.BorderWidth = Px(typing ? 3.5f : 2.2f);
                button.NormalColor = button.PressedColor = button.DisabledColor = fill;
                button.HoveredColor = KestrelStyle.CompositeOver(new Vector4(1, 1, 1, 0.25f), fill);
            }
            if (text != null)
            {
                Strong(text);
                text.Color = InkOver(KestrelStyle.Text, fill);
                text.Alignment = 4;
            }
        }

        /// <summary>A plain stretch of colour with an edge: a bar and its parts.</summary>
        public static void Bar(UIPanelComponent panel, Vector4 fill, Vector4 border)
        {
            if (panel == null)
                return;
            Clear(panel);
            panel.Pill = false;
            panel.CornerRadii = Vector4.Zero;
            panel.BackgroundColor = fill;
            panel.BorderWidth = border.W > 0 ? Px(2) : 0;
            panel.BorderColor = border;
            panel.DashedBorder = false;
        }

        /// <summary>What helps, on a plate of its own.</summary>
        public static void Tip(UIPanelComponent plate, UITextComponent words)
        {
            Small(words, muted: false);
            if (HasForm)
            {
                PartPaint paint = Paint(UiPart.Tip, UiPaint.Map);
                Dress(plate, UiPart.Tip, paint);
                if (words != null)
                    words.Color = paint.Ink;
                return;
            }
            Inset(plate, KestrelStyle.CompositeOver(KestrelStyle.ToneSoft(BadgeTone.Caution), KestrelStyle.CompositeOver(KestrelStyle.SurfaceInset, KestrelStyle.Surface)), KestrelStyle.ToneBorder(BadgeTone.Caution));
        }

        /// <summary>A button that shows only what stands on it, and a tint under the pointer.</summary>
        public static void Bare(UIButtonComponent button)
        {
            if (button == null)
                return;
            KestrelStyle.Button(button);
            Shape(button, Vector4.Zero, pill: false);
            button.BorderWidth = 0;
            button.DisabledDashed = false;
            Vector4 tint = KestrelStyle.Text;
            button.NormalColor = button.DisabledColor = Vector4.Zero;
            button.HoveredColor = WithAlpha(tint, 0.08f);
            button.PressedColor = WithAlpha(tint, 0.16f);
        }

        /// <summary>The exclamation mark on a serious message's sign.</summary>
        public static void Bang(UIPanelComponent disc, UITextComponent mark)
        {
            KestrelStyle.BadgeGlyph(mark, BadgeTone.Alert);
            Pill(disc, KestrelStyle.Tone(BadgeTone.Alert), Vector4.Zero);
        }

        /// <summary>A badge or lamp: a pill in a fill colour with an optional border.</summary>
        public static void Pill(UIPanelComponent panel, Vector4 fill, Vector4 border)
        {
            if (panel == null)
                return;
            Plain(panel);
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
            if (HasForm)
            {
                Dress(button, UiPart.Button, UiPaint.Plain);
                return;
            }
            KestrelStyle.Button(button);
            Shape(button, KestrelStyle.Border, pill);
        }

        /// <summary>A button as one of the form's parts, with its label's ink; on is the chosen one. In
        /// a theme without a form it is a Toggle, or a Quiet one.</summary>
        public static void Part(UIButtonComponent button, UITextComponent label, UiPart part, bool on, UiPaint rest = UiPaint.Plain, bool quiet = false)
        {
            if (!HasForm)
            {
                if (quiet)
                    Quiet(button, label, on);
                else
                    Toggle(button, label, on);
                return;
            }
            PartPaint paint = Paint(part, on ? UiPaint.Main : rest);
            Dress(button, part, paint);
            if (label != null)
            {
                KestrelStyle.Heading(label, applySize: false);
                label.SetFont(KestrelForms.Lettering(KestrelStyle.Theme, part, on));
                label.Color = button == null || button.Interactable ? paint.Ink : KestrelStyle.TextDisabled;
            }
        }

        /// <summary>Enables or disables a button and gives it the look that goes with it.</summary>
        public static void Enable(UIButtonComponent button, UITextComponent label, bool enabled)
        {
            if (button == null || button.Interactable == enabled)
                return;
            button.Interactable = enabled;
            if (!HasForm)
                return;
            Control(button);
            if (label != null)
                label.Color = enabled ? KestrelStyle.Text : KestrelStyle.TextDisabled;
        }

        /// <summary>A tab, rail tool or option that is on or off: active fill and accent border when on.</summary>
        public static void Toggle(UIButtonComponent button, UITextComponent label, bool on, bool pill = false)
        {
            if (HasForm)
            {
                Part(button, label, UiPart.Button, on);
                return;
            }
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
            if (HasForm)
            {
                Part(button, label, pill ? UiPart.Disc : UiPart.Tab, on);
                return;
            }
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
            if (HasForm)
            {
                Dress(button, UiPart.Disc, UiPaint.Plain);
                return;
            }
            KestrelStyle.Button(button);
            button.NormalColor = WithAlpha(KestrelStyle.SurfaceRaised, 0.0f);
            Shape(button, KestrelStyle.Border, pill: false);
        }

        private static void Shape(UIButtonComponent button, Vector4 border, bool pill)
        {
            Plain(button);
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

        /// <summary>A plain clock face with two hands and a red hub.</summary>
        public static void Clock(UIPanelComponent face, UIPanelComponent hours, UIPanelComponent minutes, UIPanelComponent hub)
        {
            Dress(face, UiPart.Dial, UiPaint.Plain);
            Vector4 ink = HasForm ? Paint(UiPart.Dial, UiPaint.Plain).Ink : KestrelStyle.Text;
            foreach (var (hand, reach) in new[] { (hours, 6.5f), (minutes, 4.5f) })
            {
                if (hand == null)
                    continue;
                Clear(hand);
                hand.BackgroundColor = ink;
                hand.Outline = (int)UIOutline.Needle;
                hand.OutlineSize = Px(reach);
            }
            if (hub != null)
            {
                Clear(hub);
                hub.BackgroundColor = KestrelStyle.StateClosed;
                hub.Outline = (int)UIOutline.Ellipse;
            }
        }

        /// <summary>A straight stroke with round ends (UIOutline.Line).</summary>
        public static void Stroke(UIPanelComponent panel, Vector4 color, float mockupThickness)
        {
            if (panel == null)
                return;
            Clear(panel);
            panel.BackgroundColor = color;
            panel.Outline = (int)UIOutline.Line;
            panel.OutlineSize = Px(mockupThickness);
        }

        /// <summary>Puts a stroke's widget so that it runs from one canvas point to another.</summary>
        internal static void PlaceStroke(WidgetVisibility visibility, Entity entity, float x0, float y0, float x1, float y1, float thickness)
        {
            var panel = entity?.GetComponent<UIPanelComponent>();
            if (panel == null)
                return;
            // The stroke's ends lie half its thickness inside the rect's corners; a rect mirrored
            // left to right (a negative width) turns the diagonal.
            float left = Math.Min(x0, x1) - thickness * 0.5f, right = Math.Max(x0, x1) + thickness * 0.5f;
            float top = Math.Min(y0, y1) - thickness * 0.5f, bottom = Math.Max(y0, y1) + thickness * 0.5f;
            bool rising = (x1 - x0) * (y1 - y0) < 0;
            panel.OutlineSize = thickness;
            visibility.Place(entity, new Vector2(rising ? right : left, top), new Vector2(rising ? left - right : right - left, bottom - top));
        }

        /// <summary>A bar of counted icons: the first ones in one colour, the rest in another.</summary>
        public static void Figures(UIProgressBarComponent bar, string icon, Vector4 color, Vector4 rest, int count, float share, float mockupGap)
        {
            if (bar == null)
                return;
            bar.MinValue = 0;
            bar.MaxValue = 1;
            bar.Value = Math.Max(0, Math.Min(1, share));
            bar.FillColor = color;
            bar.BackgroundColor = rest;
            bar.Segments = Math.Max(1, Math.Min(256, count));
            bar.SegmentGap = Px(mockupGap);
            bar.SegmentIcon = icon;
        }

        /// <summary>Fades the last lines of a scrolling middle into the panel.</summary>
        public static void Fade(UIPanelComponent panel)
        {
            if (panel == null)
                return;
            Clear(panel);
            Vector4 surface = HasForm ? KestrelStyle.Surface : Darken(KestrelStyle.Surface, KestrelStyle.Theme.IsLight ? 0.965f : 0.72f);
            panel.CornerRadii = Vector4.Zero;
            panel.BackgroundColor = WithAlpha(surface, 0);
            panel.Gradient = true;
            panel.GradientEnd = WithAlpha(surface, 1);
        }

        /// <summary>A small label that can be pressed: "More below".</summary>
        public static void Chip(UIButtonComponent button, UITextComponent label)
        {
            if (button == null)
                return;
            if (HasForm)
            {
                PartPaint paint = Paint(UiPart.Chip, UiPaint.Map);
                Dress(button, UiPart.Chip, paint);
                Small(label, muted: false);
                if (label != null)
                    label.Color = paint.Ink;
                return;
            }
            Control(button, pill: true);
            Small(label, muted: false);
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
            text.Kerning = HasForm ? 0 : Math.Max(KestrelStyle.MicroLabelTracking, 0.06f);
            if (HasForm)
                text.SetFont(IsNotebook ? KestrelStyle.BodyFont : KestrelStyle.NumericFont);
            if (accent && !IsNotebook)
                text.Color = AccentInk;
        }

        /// <summary>The ink on a disc or knob: a close button's cross, a step button's sign, a badge's icon.</summary>
        public static Vector4 KnobInk => HasForm ? Paint(UiPart.Disc, UiPaint.Plain).Ink : KestrelStyle.TextMuted;

        /// <summary>The ink on a list row while it is the chosen one.</summary>
        public static Vector4 ChosenRowInk => HasForm ? Paint(UiPart.Row, UiPaint.Main).Ink : KestrelStyle.ActiveText;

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

        /// <summary>A panel's title: on its plate in the plate's ink, else an ordinary title.</summary>
        public static void PlateTitle(UITextComponent text)
        {
            Title(text);
            if (text != null && HasForm)
                text.Color = Paint(UiPart.Title, UiPaint.Title).Ink;
        }

        /// <summary>The line under a panel's title.</summary>
        public static void PlateSmall(UITextComponent text)
        {
            Small(text, muted: !HasForm);
            if (text != null && HasForm)
                text.Color = Paint(UiPart.Title, UiPaint.Title).Ink;
        }

        /// <summary>A panel's close button: a small square, or a disc in a theme with a form.</summary>
        public static Vector2 CloseSize => HasForm ? new Vector2(Px(38), Px(38)) : new Vector2(18, 18);

        /// <summary>Centres a close button's icon at the player's text size.</summary>
        public static void FitIcon(UIImageComponent icon, Vector2 button, float growth)
        {
            var rect = icon?.Entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            float side = Math.Min(button.X, button.Y) * growth * 0.46f;
            rect.AnchoredPosition = new Vector2((button.X * growth - side) * 0.5f, (button.Y * growth - side) * 0.5f);
            rect.SizeDelta = new Vector2(side, side);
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
            if (HasForm)
            {
                StateSign(button, label, lamp, key, icon, tone, enabled || current, current);
                return;
            }
            if (button != null)
                Plain(button);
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

        // The same tile as a road sign: a disc to close or open, a diamond to test, the word and its
        // shortcut under it. The current state's sign is the larger one (KestrelHud lays it out); a
        // state that is not possible now is grey, and its label says what to do first.
        private static void StateSign(UIButtonComponent button, UITextComponent label, UIImageComponent lamp,
                                      UITextComponent key, string icon, BadgeTone tone, bool lit, bool current)
        {
            UiPart part = tone == BadgeTone.Caution ? UiPart.Trial : UiPart.Order;
            PartPaint paint = Paint(part, !lit ? UiPaint.Off : tone == BadgeTone.Alert ? UiPaint.Stop : tone == BadgeTone.Good ? UiPaint.Go : UiPaint.Trial);
            Dress(button, part, paint);
            if (button != null && lit)
            {
                // The current state's button cannot be pressed, and still shows its colour.
                button.DisabledColor = paint.Fill;
                button.Gradient = paint.HasEnd;
                button.GradientEnd = paint.HasEnd ? paint.End : paint.Fill;
                button.BorderColor = paint.Rim;
                button.LineColor = paint.Line;
                button.LineWidth = paint.Line.W > 0 ? Px(KestrelForms.Shape(KestrelStyle.Form, part).LineWidth) : 0;
            }
            Icon(lamp, icon, paint.Ink);
            if (label != null)
            {
                KestrelStyle.Heading(label, applySize: false);
                label.FontSize = BodyType;
                label.Color = lit ? KestrelStyle.Text : KestrelStyle.TextMuted;
            }
            // In the notebook the word is typed on the tag itself, and the current state's tag is
            // outlined twice as thick in its colour.
            if (IsNotebook)
            {
                if (button != null)
                {
                    button.DisabledColor = lit ? current ? KestrelStyle.ToneSoft(tone) : paint.Fill : button.DisabledColor;
                    if (current)
                        button.BorderWidth = Px(3.6f);
                }
                if (label != null)
                {
                    label.SetFont(KestrelStyle.NumericFont);
                    label.Color = current ? paint.Ink : lit ? KestrelStyle.Text : KestrelStyle.TextDisabled;
                }
            }
            if (key != null)
            {
                KestrelStyle.MicroLabel(key, muted: true);
                key.FontSize = MicroType;
            }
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
            bar.SegmentIcon = "";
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
        /// Vollkorn Bold (Timber &amp; Brass) about 12 %, the narrow Barlow (Alpine Enamel) no wider.</summary>
        public static float DisplayFaceWidth
        {
            get
            {
                string face = KestrelStyle.DisplayFont ?? "";
                return face.IndexOf("Vollkorn", StringComparison.OrdinalIgnoreCase) >= 0 ? 1.12f : 1.0f;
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
