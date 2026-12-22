using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What a theme's panels, plates and buttons are made of (#2095). The colours are
    /// KestrelTheme's tokens; the form says how a part is cut, what is painted on it and how the
    /// HUD is laid out for it.</summary>
    public enum KestrelForm
    {
        /// <summary>Rounded glass cards (Glacier Instrument).</summary>
        Instrument = 0,
        /// <summary>Enamelled steel signs: arrows on a post, notched plates, discs, triangles.</summary>
        Signs = 1
    }

    /// <summary>A part of the HUD that a form cuts its own way.</summary>
    public enum UiPart
    {
        /// <summary>The panel itself, under its title plate.</summary>
        Board,
        /// <summary>The plate over a panel's upper edge with its title.</summary>
        Title,
        /// <summary>The title of the selected thing: it points at the mountain.</summary>
        Subject,
        /// <summary>The date and the weather at the top.</summary>
        Station,
        /// <summary>One figure at the top: funds, guests, rating.</summary>
        Figure,
        /// <summary>A tool or map on the left edge.</summary>
        Arm,
        /// <summary>A round button: a speed, close, a step.</summary>
        Disc,
        Button,
        Tab,
        /// <summary>A row to choose from: something to build, a technology.</summary>
        Row,
        /// <summary>A block inside a panel.</summary>
        Card,
        /// <summary>What helps.</summary>
        Tip,
        /// <summary>A small label: "More below", the selected mark.</summary>
        Chip,
        /// <summary>How many problems there are.</summary>
        Alarm,
        /// <summary>The Closed and Open signs of a selected thing.</summary>
        Order,
        /// <summary>Its Test sign.</summary>
        Trial,
        /// <summary>A pass or a save: something torn off a roll.</summary>
        Ticket
    }

    /// <summary>How one part is cut and layered. Lengths are mockup pixels at 1920x1080.</summary>
    public readonly struct PartShape
    {
        public readonly UIOutline Outline;
        /// <summary>The outline's size (UIOutline); a negative one is that share of the part's height.</summary>
        public readonly float Size;
        public readonly Vector4 Corners;
        public readonly float Rim;
        public readonly float LineInset;
        public readonly float LineWidth;
        public readonly float Sheen;
        public readonly float Depth;
        public readonly float ShadowDrop;
        public readonly float ShadowBlur;
        public readonly float ShadowAlpha;

        public PartShape(UIOutline outline, Vector4 corners, float rim, float size = 0, float lineInset = 0, float lineWidth = 0,
                         float sheen = 1, float depth = 2, float shadowDrop = 6, float shadowBlur = 6, float shadowAlpha = 0.42f)
        {
            Outline = outline;
            Size = size;
            Corners = corners;
            Rim = rim;
            LineInset = lineInset;
            LineWidth = lineWidth;
            Sheen = sheen;
            Depth = depth;
            ShadowDrop = shadowDrop;
            ShadowBlur = shadowBlur;
            ShadowAlpha = shadowAlpha;
        }
    }

    /// <summary>What a part is painted with: a state changes the paint, and never only the paint.</summary>
    public enum UiPaint
    {
        /// <summary>A panel.</summary>
        Board,
        /// <summary>An ordinary plate or button.</summary>
        Plain,
        /// <summary>Titles, the main action and whatever is chosen.</summary>
        Main,
        /// <summary>A map, and what helps.</summary>
        Map,
        Stop,
        Trial,
        Go,
        /// <summary>Not possible now.</summary>
        Off
    }

    public readonly struct PartPaint
    {
        public readonly Vector4 Fill;
        public readonly Vector4 Hover;
        public readonly Vector4 Pressed;
        public readonly Vector4 Rim;
        public readonly Vector4 Line;
        public readonly Vector4 Ink;

        public PartPaint(Vector4 fill, Vector4 hover, Vector4 pressed, Vector4 rim, Vector4 line, Vector4 ink)
        {
            Fill = fill;
            Hover = hover;
            Pressed = pressed;
            Rim = rim;
            Line = line;
            Ink = ink;
        }
    }

    /// <summary>Each form's cuts and paints. Instrument has none here: KestrelChrome draws it as
    /// rounded cards from the theme's radii.</summary>
    public static class KestrelForms
    {
        private static Vector4 All(float v) => new Vector4(v, v, v, v);
        private static Vector4 Shade(Vector4 c, float factor) => new Vector4(c.X * factor, c.Y * factor, c.Z * factor, c.W);
        private static Vector4 Tint(Vector4 c, float amount) =>
            new Vector4(c.X + (1 - c.X) * amount, c.Y + (1 - c.Y) * amount, c.Z + (1 - c.Z) * amount, c.W);

        public static PartShape Shape(KestrelForm form, UiPart part) => form switch
        {
            KestrelForm.Signs => Sign(part),
            _ => throw new ArgumentOutOfRangeException(nameof(form), form, "Instrument has no parts of its own (KestrelChrome)")
        };

        // Vitreous enamel on pressed steel: a dark rim where the glaze thins, a painted line, the
        // light of the sky on the raised edge, the steel's thickness and a short shadow.
        private static PartShape Sign(UiPart part)
        {
            switch (part)
            {
                case UiPart.Board: // the title plate covers its upper corners
                    return new PartShape(UIOutline.Notched, new Vector4(0, 0, 28, 28), 5, sheen: 0.3f);
                case UiPart.Title:
                    return new PartShape(UIOutline.Arched, All(3), 3.5f, size: 14, lineInset: 6.5f, lineWidth: 2);
                case UiPart.Subject:
                    return new PartShape(UIOutline.ArrowLeft, All(3), 3.5f, size: 30, lineInset: 6.5f, lineWidth: 2);
                case UiPart.Station:
                    return new PartShape(UIOutline.Notched, All(13), 3.5f, lineInset: 7, lineWidth: 2);
                case UiPart.Figure:
                    return new PartShape(UIOutline.Notched, All(9), 3.5f);
                case UiPart.Arm:
                    return new PartShape(UIOutline.ArrowRight, All(4), 2.6f, size: -0.42f);
                case UiPart.Disc:
                    return new PartShape(UIOutline.Ellipse, All(0), 3.4f, lineInset: 5.5f, lineWidth: 1.6f);
                case UiPart.Button:
                    return new PartShape(UIOutline.Notched, All(7), 2.8f, lineInset: 5, lineWidth: 1.4f, shadowDrop: 4, shadowBlur: 4);
                case UiPart.Tab:
                    return new PartShape(UIOutline.Rounded, new Vector4(16, 16, 0, 0), 3, depth: 0, shadowAlpha: 0);
                case UiPart.Row:
                    return new PartShape(UIOutline.ArrowRight, All(4), 3, size: 26, lineInset: 6, lineWidth: 2);
                case UiPart.Card:
                    return new PartShape(UIOutline.Rounded, All(4), 1.5f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Tip:
                    return new PartShape(UIOutline.ArrowRight, All(4), 2.6f, size: 26, shadowDrop: 3, shadowBlur: 3);
                case UiPart.Alarm:
                    return new PartShape(UIOutline.Triangle, All(8), 6);
                case UiPart.Order:
                    return new PartShape(UIOutline.Ellipse, All(0), 1.5f, lineInset: 4.5f, lineWidth: 1.8f);
                case UiPart.Trial:
                    return new PartShape(UIOutline.Diamond, All(5), 3.4f);
                case UiPart.Ticket:
                    return new PartShape(UIOutline.Perforated, new Vector4(0, 5, 0, 5), 0, size: 15, lineInset: 9, lineWidth: 1.6f, sheen: 0, depth: 0,
                                         shadowDrop: 4, shadowBlur: 3, shadowAlpha: 0.35f);
                default:
                    return new PartShape(UIOutline.Rounded, All(4), 1.5f, shadowDrop: 3, shadowBlur: 3);
            }
        }

        public static PartPaint Paint(KestrelTheme theme, UiPaint paint)
        {
            switch (paint)
            {
                case UiPaint.Board:
                    return new PartPaint(theme.Surface, theme.Surface, theme.Surface, theme.Border, Vector4.Zero, theme.Text);
                case UiPaint.Main:
                    return new PartPaint(theme.ActiveFill, theme.AccentHover, Shade(theme.ActiveFill, 0.7f), theme.ActiveBorder, theme.ActiveText, theme.ActiveText);
                case UiPaint.Map:
                case UiPaint.Trial:
                    return new PartPaint(theme.StateTest, Tint(theme.StateTest, 0.3f), Shade(theme.StateTest, 0.85f), theme.StateTestBorder, Vector4.Zero, theme.IsLight ? theme.Text : theme.TextInverse);
                case UiPaint.Stop:
                    return new PartPaint(theme.StateClosed, Tint(theme.StateClosed, 0.16f), Shade(theme.StateClosed, 0.75f), theme.StateClosedBorder, theme.TextOnState, theme.TextOnState);
                case UiPaint.Go:
                    return new PartPaint(theme.StateOpen, Tint(theme.StateOpen, 0.16f), Shade(theme.StateOpen, 0.75f), theme.StateOpenBorder, theme.TextOnState, theme.TextOnState);
                case UiPaint.Off:
                    return new PartPaint(theme.DisabledFill, theme.DisabledFill, theme.DisabledFill, theme.StateNeutralBorder, Vector4.Zero, theme.TextDisabled);
                default:
                    return new PartPaint(theme.SurfaceRaised, theme.Hover, theme.Pressed, theme.Border, Vector4.Zero, theme.Text);
            }
        }
    }
}
