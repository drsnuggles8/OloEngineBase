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
        Signs = 1,
        /// <summary>Notice boards of dark larch with a snowy gable, brass knobs and dials, lamps.</summary>
        Boards = 2,
        /// <summary>A walking map, torn notebook pages and luggage tags, written on in pen and pencil.</summary>
        Notebook = 3
    }

    /// <summary>What a part is made of, beyond its paint: a texture that repeats inside its outline.</summary>
    public enum UiMaterial
    {
        None = 0,
        WoodDark = 1,
        WoodLight = 2,
        Parchment = 3,
        /// <summary>The dark boards with their grain running down.</summary>
        WoodUpright = 4,
        Paper = 5,
        /// <summary>The slice valley's own contour lines on a printed map.</summary>
        ContourMap = 6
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
        /// <summary>The date and the weather at the top, the build readout and the notices.</summary>
        Station,
        /// <summary>The beam all readouts stand on, in a form that has one.</summary>
        Beam,
        /// <summary>The board the tools on the left edge stand on, in a form that has one.</summary>
        Rail,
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
        /// <summary>The face of a clock or a gauge.</summary>
        Dial,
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
        /// <summary>The paint's gradient runs from the middle to the edge.</summary>
        public readonly bool Radial;

        public PartShape(UIOutline outline, Vector4 corners, float rim, float size = 0, float lineInset = 0, float lineWidth = 0,
                         float sheen = 1, float depth = 2, float shadowDrop = 6, float shadowBlur = 6, float shadowAlpha = 0.42f, bool radial = false)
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
            Radial = radial;
        }
    }

    /// <summary>What a part is painted with: a state changes the paint, and never only the paint.</summary>
    public enum UiPaint
    {
        /// <summary>A panel.</summary>
        Board,
        /// <summary>A panel's title, and the plates that carry words over the mountain.</summary>
        Title,
        /// <summary>An ordinary plate or button.</summary>
        Plain,
        /// <summary>The main action and whatever is chosen.</summary>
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
        /// <summary>Where the fill's gradient ends, below or at the edge; none with alpha 0.</summary>
        public readonly Vector4 End;
        /// <summary>The fill is then the material's average colour, for whatever has to know it.</summary>
        public readonly UiMaterial Material;

        public PartPaint(Vector4 fill, Vector4 hover, Vector4 pressed, Vector4 rim, Vector4 line, Vector4 ink, Vector4 end = default,
                         UiMaterial material = UiMaterial.None)
        {
            Fill = fill;
            Hover = hover;
            Pressed = pressed;
            Rim = rim;
            Line = line;
            Ink = ink;
            End = end;
            Material = material;
        }

        public bool HasEnd => End.W > 0;
    }

    /// <summary>The materials' textures. The start scene names them on widgets outside its canvases ("UI
    /// Material Wood Dark"), so they load with it and go into a game's asset pack; the HUD binds them once.</summary>
    public static class KestrelMaterials
    {
        private static readonly ulong[] s_Handles = new ulong[8];

        public static void Bind(Func<string, Entity> find)
        {
            void Take(UiMaterial material, string name) =>
                s_Handles[(int)material] = find("UI Material " + name)?.GetComponent<UIPanelComponent>()?.BackgroundTexture ?? 0;
            Take(UiMaterial.WoodDark, "Wood Dark");
            Take(UiMaterial.WoodLight, "Wood Light");
            Take(UiMaterial.Parchment, "Parchment");
            Take(UiMaterial.WoodUpright, "Wood Upright");
            Take(UiMaterial.Paper, "Paper");
            Take(UiMaterial.ContourMap, "Contour Map");
        }

        /// <summary>The texture asset, or 0: the part then shows its plain fill.</summary>
        public static ulong Handle(UiMaterial material) => s_Handles[(int)material];

        /// <summary>How wide one repeat is, in mockup pixels.</summary>
        public static float Tile(UiMaterial material) => material == UiMaterial.ContourMap ? 900 : 700;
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
            KestrelForm.Boards => Board(part),
            KestrelForm.Notebook => Page(part),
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
                case UiPart.Dial:
                    return new PartShape(UIOutline.Ellipse, All(0), 5);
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

        // Smoked larch boards under a gable, trimmed and lettered in brass. What can be used is brass or
        // has a brass edge; what is on glows like a lamp.
        private static PartShape Board(UiPart part)
        {
            switch (part)
            {
                case UiPart.Board: // its lower edge is cut into scallops, as on a chalet's eaves
                    return new PartShape(UIOutline.Scalloped, new Vector4(0, 0, 9, 0), 3, size: 26, sheen: 0.12f, depth: 3, shadowBlur: 9, shadowAlpha: 0.5f);
                case UiPart.Title:
                case UiPart.Subject:
                    return new PartShape(UIOutline.Gabled, All(0), 3, size: 44, sheen: 0.12f, depth: 3);
                case UiPart.Station:
                    return new PartShape(UIOutline.Notched, All(10), 4, sheen: 0.12f, depth: 3);
                case UiPart.Beam:
                    return new PartShape(UIOutline.ArrowRight, All(4), 3, size: 26, lineInset: 7, lineWidth: 1.2f, sheen: 0.15f, depth: 4, shadowBlur: 9);
                case UiPart.Rail:
                    return new PartShape(UIOutline.Rounded, All(4), 3, lineInset: 7, lineWidth: 1.2f, sheen: 0.12f, depth: 4, shadowBlur: 9);
                case UiPart.Figure: // a counter's drums behind their window
                    return new PartShape(UIOutline.Rounded, All(5), 3, sheen: 0, depth: 0, shadowDrop: 2, shadowBlur: 3);
                case UiPart.Arm:
                    return new PartShape(UIOutline.Rounded, All(8), 0, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Disc:
                    return new PartShape(UIOutline.Ellipse, All(0), 2, lineInset: 4.5f, lineWidth: 1.2f, sheen: 0.45f, depth: 2, shadowDrop: 3, shadowBlur: 3, shadowAlpha: 0.55f, radial: true);
                case UiPart.Dial:
                    return new PartShape(UIOutline.Ellipse, All(0), 7, lineInset: 7.5f, lineWidth: 1.5f, sheen: 0.35f, depth: 2, shadowDrop: 4, shadowBlur: 5, shadowAlpha: 0.5f);
                case UiPart.Button:
                    return new PartShape(UIOutline.Cut, All(8), 3, sheen: 0.4f, shadowDrop: 4, shadowBlur: 4);
                case UiPart.Tab:
                    return new PartShape(UIOutline.Cut, new Vector4(0, 0, 10, 10), 2, sheen: 0.35f, depth: 1, shadowDrop: 2, shadowBlur: 3);
                case UiPart.Row: // a cut plank, its end shaped like a tail
                    return new PartShape(UIOutline.Pennant, All(2), 3, size: 9, sheen: 0.25f, shadowDrop: 4, shadowBlur: 4);
                case UiPart.Card:
                    return new PartShape(UIOutline.Cut, All(7), 1.5f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Tip: // a sheet of paper on the boards
                    return new PartShape(UIOutline.Cut, All(11), 1, sheen: 0, depth: 0, shadowDrop: 4, shadowBlur: 4, shadowAlpha: 0.5f);
                case UiPart.Ticket:
                    return new PartShape(UIOutline.Cut, All(11), 1, sheen: 0, depth: 0, shadowDrop: 3, shadowBlur: 3);
                case UiPart.Alarm:
                case UiPart.Order:
                case UiPart.Trial: // lamps: coloured glass in a brass ring
                    return new PartShape(UIOutline.Ellipse, All(0), 5, sheen: 0.55f, depth: 2, shadowDrop: 3, shadowBlur: 4, shadowAlpha: 0.55f, radial: true);
                default:
                    return new PartShape(UIOutline.Cut, All(5), 1.5f, sheen: 0.4f, shadowDrop: 3, shadowBlur: 3);
            }
        }

        // Paper torn or cut by hand, cloth index tabs, and luggage tags with an eyelet for what can be
        // pressed. A pencil ring marks what is chosen, a yellow crayon what the pointer is on.
        private static PartShape Page(UiPart part)
        {
            switch (part)
            {
                case UiPart.Board: // a page torn from its pad along the top
                    return new PartShape(UIOutline.Torn, new Vector4(5, 1, 0, 1), 1, size: 8, sheen: 0, depth: 2, shadowDrop: 8, shadowBlur: 9, shadowAlpha: 0.5f);
                case UiPart.Title:
                case UiPart.Subject: // the tape that holds it
                    return new PartShape(UIOutline.Torn, new Vector4(0, 3, 0, 3), 0, size: 5, sheen: 0, depth: 0, shadowDrop: 1, shadowBlur: 2, shadowAlpha: 0.2f);
                case UiPart.Station:
                case UiPart.Figure:
                    return new PartShape(UIOutline.Torn, new Vector4(0, 4, 0, 4), 1, size: 7, sheen: 0, depth: 0, shadowDrop: 3, shadowBlur: 4, shadowAlpha: 0.35f);
                case UiPart.Beam: // the corner of the map
                    return new PartShape(UIOutline.Torn, new Vector4(0, 12, 0, 0), 1, size: 14, sheen: 0, depth: 0, shadowDrop: 5, shadowBlur: 7, shadowAlpha: 0.45f);
                case UiPart.Arm: // an index tab of book cloth, stitched
                    return new PartShape(UIOutline.Rounded, new Vector4(0, 16, 16, 0), 1.4f, lineInset: 4.5f, lineWidth: 1.2f, sheen: 0.15f, depth: 0, shadowDrop: 4, shadowBlur: 4);
                case UiPart.Disc:
                    return new PartShape(UIOutline.Ellipse, All(0), 2.4f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Dial: // a rubber stamp's ring
                    return new PartShape(UIOutline.Ellipse, All(0), 2.8f, lineInset: 19, lineWidth: 1.4f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Button:
                case UiPart.Order:
                case UiPart.Trial:
                    return new PartShape(UIOutline.Tag, new Vector4(10, 3, 3, 10), 1.8f, size: 7, sheen: 0, depth: 1, shadowDrop: 3, shadowBlur: 3, shadowAlpha: 0.35f);
                case UiPart.Tab:
                    return new PartShape(UIOutline.Cut, new Vector4(11, 11, 0, 0), 1.4f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Row: // only its pencil ring shows, when it is chosen
                    return new PartShape(UIOutline.Rounded, new Vector4(20, 16, 22, 15), 3, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Card:
                    return new PartShape(UIOutline.Rounded, All(0), 1.2f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Tip:
                    return new PartShape(UIOutline.Rounded, All(0), 0, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Alarm:
                    return new PartShape(UIOutline.Ellipse, All(0), 2.8f, sheen: 0, depth: 0, shadowAlpha: 0);
                case UiPart.Ticket:
                    return new PartShape(UIOutline.Perforated, new Vector4(0, 3.5f, 0, 3.5f), 1, size: 13, lineInset: 7, lineWidth: 1.4f, sheen: 0, depth: 0,
                                         shadowDrop: 4, shadowBlur: 3, shadowAlpha: 0.3f);
                default:
                    return new PartShape(UIOutline.Rounded, All(3), 1.6f, sheen: 0, depth: 0, shadowDrop: 2, shadowBlur: 2, shadowAlpha: 0.3f);
            }
        }

        public static PartPaint Paint(KestrelTheme theme, UiPart part, UiPaint paint) => theme.Form switch
        {
            KestrelForm.Boards => BoardPaint(theme, part, paint),
            KestrelForm.Notebook => PagePaint(theme, part, paint),
            _ => SignPaint(theme, part, paint)
        };

        /// <summary>The typeface on a part that is pressed: chosen signs and planks are lettered in the
        /// display face; in the notebook tags are typed, and tabs and rows written by hand.</summary>
        public static string Lettering(KestrelTheme theme, UiPart part, bool on)
        {
            if (theme.Form != KestrelForm.Notebook)
                return on ? theme.DisplayFont : theme.NumericFont;
            return part == UiPart.Button ? theme.NumericFont : part == UiPart.Disc || part == UiPart.Row ? theme.DisplayFont : theme.BodyFont;
        }

        private static PartPaint PagePaint(KestrelTheme theme, UiPart part, UiPaint paint)
        {
            Vector4 none = Vector4.Zero, paper = Rgb(0xF6EED9), card = theme.SurfaceRaised, edge = Rgb(0x8D7F62), crayon = theme.Hover, worn = theme.Pressed;
            Vector4 red = theme.StateClosed, green = theme.StateOpen;
            switch (part)
            {
                case UiPart.Board:
                    return new PartPaint(theme.Surface, theme.Surface, theme.Surface, edge, none, theme.Text, none, UiMaterial.Paper);
                case UiPart.Title:
                case UiPart.Subject:
                    return new PartPaint(Rgb(0xE8DC9C, 0.85f), Rgb(0xE8DC9C), Rgb(0xE8DC9C), none, none, theme.Text);
                case UiPart.Beam:
                    return new PartPaint(Rgb(0xD6D3AD), Rgb(0xD6D3AD), Rgb(0xD6D3AD), edge, none, theme.Text, none, UiMaterial.ContourMap);
                case UiPart.Arm when paint == UiPaint.Main: // the tab of the open page
                    return new PartPaint(paper, card, Rgb(0xE2D5B8), edge, none, theme.Text);
                case UiPart.Arm when paint == UiPaint.Off:
                    return new PartPaint(Rgb(0xB5AF9C), Rgb(0xB5AF9C), Rgb(0xB5AF9C), Rgb(0x57533A), none, Rgb(0x1D1B15));
                case UiPart.Arm when paint == UiPaint.Map:
                    return new PartPaint(Rgb(0x42552D), Rgb(0x4F6636), Rgb(0x2C3A1E), Rgb(0x26331A), Rgb(0xFFF7E4, 0.4f), Rgb(0xFFF7E4));
                case UiPart.Arm:
                    return new PartPaint(Rgb(0x74291E), Rgb(0x96392B), Rgb(0x4E1A12), Rgb(0x3F130C), Rgb(0xFFF7E4, 0.4f), Rgb(0xFFF7E4));
                case UiPart.Dial:
                    return new PartPaint(paper, paper, paper, Rgb(0x8C1D16), Rgb(0x8C1D16), Rgb(0x8C1D16));
                case UiPart.Tip:
                    return new PartPaint(none, none, none, none, none, theme.Text);
                case UiPart.Ticket:
                    return new PartPaint(Rgb(0xCFE0C8), Rgb(0xCFE0C8), Rgb(0xCFE0C8), Rgb(0x5D7A58), Rgb(0x5D7A58), theme.Text);
                case UiPart.Row when paint == UiPaint.Main:
                    return new PartPaint(none, new Vector4(crayon.X, crayon.Y, crayon.Z, 0.55f), worn, red, none, theme.Text);
                case UiPart.Row:
                    return new PartPaint(none, crayon, worn, none, none, paint == UiPaint.Off ? theme.TextDisabled : theme.Text);
                case UiPart.Tab when paint == UiPaint.Plain:
                    return new PartPaint(Rgb(0xE2D5B8), crayon, worn, edge, none, theme.Text);
                case UiPart.Chip when paint == UiPaint.Main:
                    return new PartPaint(card, crayon, worn, red, none, theme.StateClosedText);
                case UiPart.Alarm:
                case UiPart.Disc:
                    if (paint == UiPaint.Trial)
                        return new PartPaint(paper, crayon, worn, theme.StateTest, none, theme.StateTestText);
                    if (paint == UiPaint.Main || paint == UiPaint.Stop)
                        return new PartPaint(paper, crayon, worn, red, none, paint == UiPaint.Main ? theme.Text : theme.StateClosedText);
                    if (paint == UiPaint.Go)
                        return new PartPaint(paper, crayon, worn, green, none, theme.StateOpenText);
                    break;
            }
            switch (paint)
            {
                case UiPaint.Main: // a dark tag, written on in white
                    return new PartPaint(theme.ActiveFill, theme.AccentHover, Rgb(0x10172A), theme.ActiveFill, none, theme.ActiveText);
                case UiPaint.Map:
                    return new PartPaint(crayon, Tint(crayon, 0.3f), worn, edge, none, theme.Text);
                case UiPaint.Stop:
                    return new PartPaint(card, crayon, worn, red, none, theme.StateClosedText);
                case UiPaint.Go:
                    return new PartPaint(card, crayon, worn, green, none, theme.StateOpenText);
                case UiPaint.Off:
                    return new PartPaint(theme.DisabledFill, theme.DisabledFill, theme.DisabledFill, theme.StateNeutralBorder, none, theme.TextDisabled);
                default:
                    return new PartPaint(part == UiPart.Station || part == UiPart.Figure ? paper : card, crayon, worn,
                                         part == UiPart.Station || part == UiPart.Figure || part == UiPart.Card ? edge : theme.Border, none, theme.Text);
            }
        }

        private static Vector4 Rgb(uint rgb, float alpha = 1) =>
            new Vector4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha);

        private static PartPaint BoardPaint(KestrelTheme theme, UiPart part, UiPaint paint)
        {
            Vector4 none = Vector4.Zero, dark = Rgb(0x1A0F06), soot = theme.TextInverse, brassLine = Rgb(0xFFF2C0, 0.7f);
            bool lamp = part == UiPart.Alarm || part == UiPart.Order || part == UiPart.Trial;
            if (lamp || (part == UiPart.Disc && paint != UiPaint.Plain))
            {
                // Glass over a lamp, brightest in the middle.
                PartPaint Glass(uint middle, uint edge, Vector4 ink) =>
                    new PartPaint(Rgb(middle), Tint(Rgb(middle), 0.08f), Shade(Rgb(middle), 0.75f), theme.Border, none, ink, Rgb(edge));
                switch (paint)
                {
                    case UiPaint.Stop:
                        return Glass(0xB5301C, 0x4B0A04, theme.TextOnState);
                    case UiPaint.Go:
                    case UiPaint.Main:
                        return Glass(0x226F30, 0x072911, theme.TextOnState);
                    case UiPaint.Trial:
                        return Glass(0xF4C768, 0xA86D0C, soot);
                    case UiPaint.Off:
                        return new PartPaint(Rgb(0x4A4136), Rgb(0x4A4136), Rgb(0x4A4136), theme.StateNeutralBorder, none, theme.TextDisabled, Rgb(0x2A231B));
                    default: // an unlit lamp: nothing is wrong
                        return new PartPaint(Rgb(0xF3EAD6), Rgb(0xFFFDF2), Rgb(0xD8CDB4), theme.Border, none, soot, Rgb(0xB5AA90));
                }
            }
            switch (part)
            {
                case UiPart.Board:
                    return new PartPaint(theme.Surface, theme.Surface, theme.Surface, dark, none, theme.Text, none, UiMaterial.WoodDark);
                case UiPart.Title:
                case UiPart.Subject:
                    return new PartPaint(Rgb(0x684625), Rgb(0x684625), Rgb(0x684625), dark, none, theme.Text, none, UiMaterial.WoodLight);
                case UiPart.Beam:
                case UiPart.Rail:
                    return new PartPaint(theme.Surface, theme.Surface, theme.Surface, dark, new Vector4(theme.Border.X, theme.Border.Y, theme.Border.Z, 0.7f), theme.Text, none,
                                         part == UiPart.Rail ? UiMaterial.WoodUpright : UiMaterial.WoodDark);
                case UiPart.Station:
                    return new PartPaint(theme.Surface, theme.Hover, theme.Pressed, theme.Border, none, theme.Text, none, UiMaterial.WoodDark);
                case UiPart.Figure:
                    return paint == UiPaint.Main ? new PartPaint(theme.Hover, Tint(theme.Hover, 0.1f), theme.Pressed, theme.BorderStrong, none, theme.Text)
                                                 : new PartPaint(Rgb(0x2B2117), theme.Hover, theme.Pressed, theme.Border, none, theme.Text);
                case UiPart.Arm:
                    return paint == UiPaint.Main ? new PartPaint(Rgb(0xFFE0A0, 0.10f), Rgb(0xFFE0A0, 0.18f), Rgb(0x000000, 0.25f), none, none, Rgb(0xFFE08A))
                                                 : new PartPaint(none, Rgb(0xFFE0A0, 0.14f), Rgb(0x000000, 0.25f), none, none, paint == UiPaint.Off ? theme.TextDisabled : theme.Text);
                case UiPart.Disc: // a brass knob
                    return new PartPaint(Rgb(0xF0CF80), Rgb(0xFFE9A8), Rgb(0xC9A04E), Rgb(0x3D2B0C), brassLine, soot, Rgb(0xA57D34));
                case UiPart.Dial: // a printed face in a brass ring
                    return new PartPaint(Rgb(0xF9F1DC), Rgb(0xFFFAEA), Rgb(0xE4D9BE), theme.Border, Rgb(0x3D2B0C), soot);
                case UiPart.Tip:
                case UiPart.Ticket:
                    return new PartPaint(Rgb(0xE9DBBC), Rgb(0xE9DBBC), Rgb(0xE9DBBC), Rgb(0x8D7446), none, soot, none, UiMaterial.Parchment);
                case UiPart.Chip:
                    return new PartPaint(Rgb(0xE8C97C), Rgb(0xF6DB96), Rgb(0xC9A04E), Rgb(0x3D2B0C), none, soot, Rgb(0xB98F42));
            }
            switch (paint)
            {
                case UiPaint.Go when part == UiPart.Button: // what starts something
                case UiPaint.Main when part != UiPart.Row: // polished brass
                    return new PartPaint(Rgb(0xE8C97C), Rgb(0xF6DB96), Rgb(0xC9A04E), Rgb(0x3D2B0C), brassLine, soot, Rgb(0xB98F42));
                case UiPaint.Main:
                    return new PartPaint(Rgb(0x6B4826), Rgb(0x7A5430), Rgb(0x573A1D), theme.BorderStrong, none, theme.Text);
                case UiPaint.Off:
                    return new PartPaint(theme.DisabledFill, theme.DisabledFill, theme.DisabledFill, theme.StateNeutralBorder, none, theme.TextDisabled);
                default:
                    return new PartPaint(theme.SurfaceRaised, theme.Hover, theme.Pressed, part == UiPart.Row ? dark : theme.Border, none, theme.Text);
            }
        }

        private static PartPaint SignPaint(KestrelTheme theme, UiPart part, UiPaint paint)
        {
            switch (paint)
            {
                case UiPaint.Board:
                    return new PartPaint(theme.Surface, theme.Surface, theme.Surface, theme.Border, Vector4.Zero, theme.Text);
                case UiPaint.Plain when part == UiPart.Ticket: // printed on yellow card
                    return new PartPaint(theme.StateTestSoft, theme.StateTestSoft, theme.StateTestSoft, theme.Border, theme.StateTestText, theme.Text);
                case UiPaint.Title:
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
