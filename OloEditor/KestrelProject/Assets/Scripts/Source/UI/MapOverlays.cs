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
        internal static extern string Overlay_Show(uint overlay);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Overlay_Describe(uint overlay);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Overlay_GetRevision(uint overlay);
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
        RunDifficulty = 2
    }

    /// <summary>One legend row: the class's pattern (in words and as a glyph), colour and label.
    /// The pattern and label carry the meaning; the colour backs them up (U-21).</summary>
    public readonly struct OverlayLegendEntry
    {
        public readonly string Pattern;
        public readonly Vector4 Color;
        public readonly string Label;

        public OverlayLegendEntry(string pattern, Vector4 color, string label)
        {
            Pattern = pattern;
            Color = color;
            Label = label;
        }

        /// <summary>A few characters that look like the pattern, for the legend's swatch.</summary>
        public string Glyph => Pattern switch
        {
            "solid" => "##",
            "diagonal stripes" => "//",
            "reverse diagonal stripes" => "\\\\",
            "cross-hatch" => "XX",
            "dots" => "::",
            "horizontal stripes" => "==",
            "vertical stripes" => "||",
            _ => "??"
        };
    }

    /// <summary>What the module says an overlay shows: a title, the legend and notes.</summary>
    public sealed class OverlayDescription
    {
        public string Title { get; private set; } = "";
        public OverlayLegendEntry[] Legend { get; private set; } = Array.Empty<OverlayLegendEntry>();
        public string[] Notes { get; private set; } = Array.Empty<string>();

        /// <summary>Parse the module's text: the title, one "pattern\tr g b\tlabel" line per
        /// class, a "--" line, then the notes. Malformed legend lines are kept as notes so
        /// nothing the module said is dropped.</summary>
        public static OverlayDescription Parse(string text)
        {
            var description = new OverlayDescription();
            if (string.IsNullOrEmpty(text))
                return description;
            string[] lines = text.Replace("\r", "").Split('\n');
            description.Title = lines[0];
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
                        notes.Add(line);
                    continue;
                }
                string[] parts = line.Split('\t');
                string[] rgb = parts.Length == 3 ? parts[1].Split(' ') : Array.Empty<string>();
                if (rgb.Length == 3 && TryParse(rgb[0], out float r) && TryParse(rgb[1], out float g) && TryParse(rgb[2], out float b))
                    legend.Add(new OverlayLegendEntry(parts[0], new Vector4(r, g, b, 1), parts[2]));
                else if (line.Length > 0)
                    notes.Add(line);
            }
            description.Legend = legend.ToArray();
            description.Notes = notes.ToArray();
            return description;
        }

        private static bool TryParse(string value, out float result) =>
            float.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out result) && !float.IsNaN(result) && !float.IsInfinity(result);
    }

    /// <summary>The overlay on screen. The module computes each overlay from authoritative
    /// state; this only chooses which one shows and asks again when its revision changes.</summary>
    public sealed class MapOverlayControl
    {
        private const float RevisionCheckSeconds = 1.0f;
        private readonly Func<MapOverlay, string> m_Show;
        private readonly Func<MapOverlay, string> m_Describe;
        private readonly Func<MapOverlay, ulong> m_Revision;
        private ulong m_ShownRevision;
        private float m_SinceCheck;

        public MapOverlayControl() : this(o => InternalCalls.Overlay_Show((uint)o), o => InternalCalls.Overlay_Describe((uint)o),
                                          o => InternalCalls.Overlay_GetRevision((uint)o))
        {
        }

        public MapOverlayControl(Func<MapOverlay, string> show, Func<MapOverlay, string> describe, Func<MapOverlay, ulong> revision)
        {
            m_Show = show ?? throw new ArgumentNullException(nameof(show));
            m_Describe = describe ?? throw new ArgumentNullException(nameof(describe));
            m_Revision = revision ?? throw new ArgumentNullException(nameof(revision));
        }

        public MapOverlay Active { get; private set; } = MapOverlay.None;
        public OverlayDescription Description { get; private set; } = new OverlayDescription();

        /// <summary>Why the last overlay could not be shown, or null.</summary>
        public string Problem { get; private set; }

        /// <summary>Counts every change of what the legend shows.</summary>
        public int Version { get; private set; }

        /// <summary>Show <paramref name="overlay"/>, or hide it if it is the one showing.</summary>
        public void Toggle(MapOverlay overlay) => Set(Active == overlay ? MapOverlay.None : overlay);

        public void Set(MapOverlay overlay)
        {
            Problem = m_Show(overlay);
            Active = Problem == null ? overlay : MapOverlay.None;
            if (Problem != null)
                m_Show(MapOverlay.None);
            Refresh();
        }

        /// <summary>Call each frame: about once a second, redraw the overlay if what it shows changed.</summary>
        public void Update(float dt)
        {
            if (Active == MapOverlay.None)
                return;
            m_SinceCheck += dt;
            if (m_SinceCheck < RevisionCheckSeconds)
                return;
            m_SinceCheck = 0;
            if (m_Revision(Active) != m_ShownRevision)
                Set(Active);
        }

        private void Refresh()
        {
            m_SinceCheck = 0;
            m_ShownRevision = Active == MapOverlay.None ? 0 : m_Revision(Active);
            Description = OverlayDescription.Parse(Active == MapOverlay.None ? null : m_Describe(Active));
            ++Version;
        }
    }
}
