using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.CompilerServices;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Overlay_GetDescription(uint overlay, ulong rating);
        // Null when built, the reason otherwise.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Overlay_GetField(uint overlay, ulong rating, out byte[] classes, out uint width, out uint height, out ulong terrain);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Overlay_GetRevision(uint overlay);
        // What the picture Overlay_GetField last built for this scene shows at a point (absolute
        // metres), with the numbers of now: up to two lines, or null.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Overlay_GetTextAt(uint overlay, ref Vector3 absolute);
        // The native ID of the lift whose queue or line that picture shows there, or 0.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Overlay_GetLiftAt(uint overlay, ref Vector3 absolute);
        // "why the lift's queue is what it is\nwhat shortens it", or null for a lift that is not operated.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Overlay_GetQueue(ulong lift, out uint onTheirWay, out uint tooLong);
        // The construction record of the lift whose symbol is drawn at a point of the view ((0, 0)
        // top left to (1, 1)), or 0.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Lift_GetSymbolAt(float u, float v);
        // The construction record of the lift whose stations and towers (rope 0) or rope (1) the ray meets first
        // before `farthest`, and how far along; or 0. Absolute metres.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Lift_GetAlong(ref Vector3 origin, ref Vector3 direction, float farthest, uint rope, out float distance);
        // Who the ray meets first before `farthest`, a guest or somebody at work, and on a second line what they are
        // doing or waiting for; or null. Only near the camera. Absolute metres.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string People_GetTextAlong(ref Vector3 origin, ref Vector3 direction, float farthest);
    }
}

namespace Kestrel.UI
{
    /// <summary>The map overlays, value for value Kestrel::Overlays::Kind. Presentation only:
    /// showing one is not a game command and changes no simulation state (G-17).</summary>
    public enum MapOverlay : uint
    {
        None = 0,
        Slope = 1,
        RunDifficulty = 2,
        SnowDepth = 3,
        SnowQuality = 4,
        /// <summary>How full each run is, which way guests move and each lift's queue (#1861).</summary>
        Guests = 5
    }

    /// <summary>One legend row: the class's pattern (in words and drawn), colour and label.
    /// The pattern and label carry the meaning; the colour backs them up (U-21).</summary>
    public readonly struct OverlayLegendEntry
    {
        public readonly TerrainOverlayPattern Kind;
        /// <summary>The pattern in words, for the legend.</summary>
        public readonly string Pattern;
        public readonly Vector4 Color;
        public readonly string Label;

        public OverlayLegendEntry(TerrainOverlayPattern kind, string pattern, Vector4 color, string label)
        {
            Kind = kind;
            Pattern = pattern;
            Color = color;
            Label = label;
        }

        /// <summary>The icon that draws the pattern's marks on the legend's swatch, or none.</summary>
        public string Icon => Kind switch
        {
            TerrainOverlayPattern.Diagonal => "diagonal",
            TerrainOverlayPattern.AntiDiagonal => "antidiagonal",
            TerrainOverlayPattern.CrossHatch => "crosshatch",
            TerrainOverlayPattern.Dots => "dots",
            TerrainOverlayPattern.Horizontal => "horizontal",
            TerrainOverlayPattern.Vertical => "vertical",
            _ => ""
        };

        /// <summary>The marks' colour on the class's own, moved as the map's marks are: towards black, or
        /// towards white on a dark colour (oloDecalPatterned in DecalPattern.glsl).</summary>
        public Vector4 MarkColor
        {
            get
            {
                const float strength = 0.45f;
                bool dark = 0.2126f * Color.X + 0.7152f * Color.Y + 0.0722f * Color.Z < 0.2f;
                float Move(float channel) => dark ? channel + (1 - channel) * strength : channel * (1 - strength);
                return new Vector4(Move(Color.X), Move(Color.Y), Move(Color.Z), 1);
            }
        }
    }

    /// <summary>What the module says an overlay shows: a title, the legend and notes.</summary>
    public sealed class OverlayDescription
    {
        public string Title { get; private set; } = "";
        public OverlayLegendEntry[] Legend { get; private set; } = Array.Empty<OverlayLegendEntry>();
        public string[] Notes { get; private set; } = Array.Empty<string>();

        /// <summary>Parse the module's text: the title, one "pattern index\tpattern\tr g b\tlabel"
        /// line per class, a "--" line, then the notes. Malformed legend lines are kept as notes so
        /// nothing the module said is dropped.</summary>
        public static OverlayDescription Parse(string text)
        {
            var description = new OverlayDescription();
            if (string.IsNullOrEmpty(text))
                return description;
            string[] lines = text.Replace("\r", "").Split('\n');
            description.Title = Unescape(lines[0]);
            var legend = new List<OverlayLegendEntry>();
            var notes = new List<string>();
            bool inNotes = false;
            for (int i = 1; i < lines.Length; ++i)
            {
                string line = lines[i];
                if (!inNotes && line == "--")
                {
                    inNotes = true;
                    continue;
                }
                if (inNotes)
                {
                    if (line.Length > 0)
                        notes.Add(Unescape(line));
                    continue;
                }
                string[] parts = line.Split('\t');
                string[] rgb = parts.Length == 4 ? parts[2].Split(' ') : Array.Empty<string>();
                if (rgb.Length == 3 && byte.TryParse(parts[0], NumberStyles.None, CultureInfo.InvariantCulture, out byte kind) &&
                    Enum.IsDefined(typeof(TerrainOverlayPattern), kind) &&
                    TryParse(rgb[0], out float r) && TryParse(rgb[1], out float g) && TryParse(rgb[2], out float b))
                    legend.Add(new OverlayLegendEntry((TerrainOverlayPattern)kind, parts[1], new Vector4(r, g, b, 1), Unescape(parts[3])));
                else if (line.Length > 0)
                    notes.Add(Unescape(line));
            }
            description.Legend = legend.ToArray();
            description.Notes = notes.ToArray();
            return description;
        }

        /// <summary>Reverse the module's escaping of a label or note: \\ \t \n.</summary>
        public static string Unescape(string text)
        {
            if (string.IsNullOrEmpty(text) || text.IndexOf('\\') < 0)
                return text ?? "";
            var result = new System.Text.StringBuilder(text.Length);
            for (int i = 0; i < text.Length; ++i)
            {
                char c = text[i];
                if (c != '\\' || i + 1 == text.Length)
                {
                    result.Append(c);
                    continue;
                }
                char next = text[++i];
                result.Append(next == 't' ? '\t' : next == 'n' ? '\n' : next);
            }
            return result.ToString();
        }

        /// <summary>Break <paramref name="text"/> into lines of at most <paramref name="columns"/>
        /// characters at spaces, for a text widget that does not wrap. A word longer than a
        /// line is split, and a line break in the text (a run's name may hold one) ends a line,
        /// so every entry is exactly one rendered line.</summary>
        public static List<string> Wrap(string text, int columns)
        {
            var lines = new List<string>();
            foreach (string paragraph in (text ?? "").Replace("\r\n", "\n").Replace('\r', '\n').Split('\n'))
                lines.AddRange(WrapLine(paragraph, columns));
            return lines;
        }

        private static List<string> WrapLine(string text, int columns)
        {
            var lines = new List<string>();
            if (columns <= 0 || string.IsNullOrEmpty(text))
            {
                lines.Add(text ?? "");
                return lines;
            }
            var line = new System.Text.StringBuilder();
            foreach (string word in text.Split(' '))
            {
                string rest = word;
                while (rest.Length > columns)
                {
                    if (line.Length > 0)
                    {
                        lines.Add(line.ToString());
                        line.Clear();
                    }
                    lines.Add(rest.Substring(0, columns));
                    rest = rest.Substring(columns);
                }
                if (line.Length > 0 && line.Length + 1 + rest.Length > columns)
                {
                    lines.Add(line.ToString());
                    line.Clear();
                }
                if (line.Length > 0)
                    line.Append(' ');
                line.Append(rest);
            }
            if (line.Length > 0)
                lines.Add(line.ToString());
            return lines;
        }

        private static bool TryParse(string value, out float result) =>
            float.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out result) && !float.IsNaN(result) && !float.IsInfinity(result);
    }

    /// <summary>What an overlay shows, from the game's authoritative state.</summary>
    public interface IMapOverlaySource
    {
        /// <summary>The module's description text (see <see cref="OverlayDescription.Parse"/>).</summary>
        string Describe(MapOverlay overlay);

        /// <summary>The class field over the terrain entity it covers; null, or why it cannot be built.</summary>
        string GetField(MapOverlay overlay, out byte[] classes, out int width, out int height, out ulong terrain);

        ulong Revision(MapOverlay overlay);
    }

    /// <summary>Where an overlay is drawn: the engine's terrain data overlay.</summary>
    public interface IMapOverlayDisplay
    {
        /// <summary>Null when shown, or why not.</summary>
        string Show(ulong terrain, byte[] classes, int width, int height, TerrainOverlayClass[] legend);

        void Hide(ulong terrain);

        /// <summary>Whether the overlay is on screen now: it is placed at the scene's next
        /// structural drain, so this turns true a frame after a successful Show.</summary>
        bool IsShown(ulong terrain);
    }

    internal sealed class NativeOverlaySource : IMapOverlaySource
    {
        internal ulong Rating { get; set; }
        public string Describe(MapOverlay overlay) => InternalCalls.Overlay_GetDescription((uint)overlay, Rating);

        public string GetField(MapOverlay overlay, out byte[] classes, out int width, out int height, out ulong terrain)
        {
            string reason = InternalCalls.Overlay_GetField((uint)overlay, Rating, out classes, out uint w, out uint h, out terrain);
            width = (int)w;
            height = (int)h;
            return reason;
        }

        public ulong Revision(MapOverlay overlay) => InternalCalls.Overlay_GetRevision((uint)overlay);
    }

    internal sealed class EngineOverlayDisplay : IMapOverlayDisplay
    {
        public string Show(ulong terrain, byte[] classes, int width, int height, TerrainOverlayClass[] legend) =>
            TerrainOverlay.Show(terrain, classes, width, height, legend);

        public void Hide(ulong terrain) => TerrainOverlay.Hide(terrain);

        public bool IsShown(ulong terrain) => TerrainOverlay.IsShown(terrain);
    }

    /// <summary>The overlay on screen. The module computes each overlay from authoritative
    /// state; this only chooses which one shows, hands it to the engine to draw, and asks again
    /// when its revision changes.</summary>
    public sealed class MapOverlayControl
    {
        private const float RevisionCheckSeconds = 1.0f;
        // On a busy mountain some run or queue changes class every simulated minute, a second at
        // speed 3. The picture of a crowd keeps this long; its numbers are read again meanwhile.
        internal const float GuestsPictureSeconds = 4.0f;
        private float m_SinceShow;
        private readonly IMapOverlaySource m_Source;
        private readonly IMapOverlayDisplay m_Display;
        private ulong m_ShownRevision;
        private ulong m_Terrain;
        private float m_SinceCheck;
        // Updates since the last Show: the overlay is placed at a later drain, so it is
        // confirmed on screen a couple of updates later, or reported as not drawn.
        private int m_UpdatesSinceShow = -1;
        private const int ConfirmAfterUpdates = 2;

        public MapOverlayControl() : this(new NativeOverlaySource(), new EngineOverlayDisplay())
        {
        }

        public MapOverlayControl(IMapOverlaySource source, IMapOverlayDisplay display)
        {
            m_Source = source ?? throw new ArgumentNullException(nameof(source));
            m_Display = display ?? throw new ArgumentNullException(nameof(display));
        }

        public MapOverlay Active { get; private set; } = MapOverlay.None;
        public OverlayDescription Description { get; private set; } = new OverlayDescription();

        /// <summary>Why the last overlay could not be shown, or null.</summary>
        public string Problem { get; private set; }

        /// <summary>Counts every change of what the legend shows.</summary>
        public int Version { get; private set; }

        /// <summary>The overlay last asked for, shown or not.</summary>
        public MapOverlay Requested { get; private set; } = MapOverlay.None;

        /// <summary>Show <paramref name="overlay"/>, or hide it if it is the one asked for: pressing
        /// the button again also dismisses the reason it could not be shown.</summary>
        public void Toggle(MapOverlay overlay) => Set(Requested == overlay ? MapOverlay.None : overlay);

        internal void SelectRating(ulong rating)
        {
            if (m_Source is NativeOverlaySource source && source.Rating != rating)
            {
                source.Rating = rating;
                if (Active == MapOverlay.Slope)
                    Set(Active);
            }
        }

        public void Set(MapOverlay overlay)
        {
            Requested = overlay;
            Problem = null;
            // The revision first: anything that changes while the field is built shows as a
            // newer revision at the next poll, so the overlay is redrawn rather than left stale.
            ulong revision = overlay == MapOverlay.None ? 0 : m_Source.Revision(overlay);
            OverlayDescription description = overlay == MapOverlay.None ? new OverlayDescription()
                                                                         : OverlayDescription.Parse(m_Source.Describe(overlay));
            if (overlay != MapOverlay.None)
            {
                Problem = m_Source.GetField(overlay, out byte[] classes, out int width, out int height, out ulong terrain);
                if (Problem == null)
                {
                    var legend = new TerrainOverlayClass[description.Legend.Length];
                    for (int i = 0; i < legend.Length; ++i)
                    {
                        OverlayLegendEntry entry = description.Legend[i];
                        legend[i] = new TerrainOverlayClass(new Vector3(entry.Color.X, entry.Color.Y, entry.Color.Z), entry.Kind);
                    }
                    // Hide first, always: the hide and the show apply at the same drain, in
                    // order, so nothing flickers, and a show the drain refuses leaves no
                    // overlay behind for the confirmation to mistake for the new one.
                    if (m_Terrain != 0)
                        m_Display.Hide(m_Terrain);
                    if (terrain != m_Terrain)
                        m_Display.Hide(terrain);
                    Problem = m_Display.Show(terrain, classes, width, height, legend);
                    if (Problem == null)
                    {
                        m_Terrain = terrain;
                        m_UpdatesSinceShow = 0;
                    }
                }
            }
            if (overlay == MapOverlay.None || Problem != null)
            {
                if (m_Terrain != 0)
                    m_Display.Hide(m_Terrain);
                m_Terrain = 0;
                overlay = MapOverlay.None;
                // No legend rows for an overlay that is not on screen; the reason is enough.
                description = new OverlayDescription();
            }
            Active = overlay;
            Description = description;
            m_SinceCheck = 0;
            m_SinceShow = 0;
            m_ShownRevision = Active == MapOverlay.None ? 0 : revision;
            ++Version;
        }

        /// <summary>Call each frame: about once a second, redraw the overlay if what it shows changed.</summary>
        public void Update(float dt)
        {
            if (Active == MapOverlay.None)
                return;
            if (m_UpdatesSinceShow >= 0 && ++m_UpdatesSinceShow >= ConfirmAfterUpdates)
            {
                m_UpdatesSinceShow = -1;
                if (!m_Display.IsShown(m_Terrain))
                {
                    // Accepted but never placed (the terrain went away before the drain): say so.
                    MapOverlay requested = Requested;
                    Set(MapOverlay.None);
                    Requested = requested;
                    Problem = "The overlay could not be drawn on the terrain (see the log).";
                    ++Version;
                    return;
                }
            }
            m_SinceCheck += dt;
            m_SinceShow += dt;
            if (m_SinceCheck < RevisionCheckSeconds)
                return;
            m_SinceCheck = 0;
            if (Active == MapOverlay.Guests && m_SinceShow < GuestsPictureSeconds)
                RefreshNotes();
            else if (m_Source.Revision(Active) != m_ShownRevision)
                Set(Active);
            else if (Active == MapOverlay.Guests)
                RefreshNotes();
        }

        // Numbers in the notes move while the picture's classes stand still: read the text
        // again without building and uploading the same picture.
        private void RefreshNotes()
        {
            OverlayDescription description = OverlayDescription.Parse(m_Source.Describe(Active));
            if (string.Join("\n", description.Notes) == string.Join("\n", Description.Notes))
                return;
            Description = description;
            ++Version;
        }
    }
}
