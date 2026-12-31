using System;
using System.Collections.Generic;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    // The picture of a piste while it is drawn (#2206): a soft band on the snow in the difficulty colour with
    // a thin line along each edge, round handles on its points, two smaller ones at the sides of the selected
    // point, and a ring at the station F leads to. All of it lies on the ground (GroundMark), above the marks
    // of built pistes. Places are absolute metres.
    internal sealed class TrailDrawing
    {
        // Above PisteMarks' 1 to 3.
        private const byte BandOrder = 10, RingOrder = 12, HandleOrder = 14, BadOrder = 16;

        private sealed class Section
        {
            public readonly GroundMark Mark = new GroundMark();
            public long Key;
        }

        private sealed class Spot
        {
            public readonly GroundMark Mark = new GroundMark();
            public Vector3 At;
            public float Radius;
            public GroundDiscStyle Style;
        }

        private readonly List<Section> m_Sections = new List<Section>();
        private readonly List<Spot> m_Spots = new List<Spot>();
        private int m_Used;
        private bool m_SaidWhy;
        private float[] m_Local = Array.Empty<float>(), m_Along = Array.Empty<float>();

        /// <summary>Where the camera is. Handles and edge lines are drawn larger the farther away it is, so they
        /// stay as easy to see and to hit.</summary>
        public Vector3 Eye;

        /// <summary>A handle's radius in metres at a place: about a dozen pixels on a 1080p screen.</summary>
        public float HandleRadius(Vector3 at) => Math.Max(1.2f, Math.Min(40.0f, 0.009f * Distance(at, Eye)));

        /// <summary>How each section of the line is drawn.</summary>
        public enum Look
        {
            Set,
            /// <summary>Follows the pointer: not clicked yet.</summary>
            Loose,
            /// <summary>What is wrong lies here.</summary>
            Bad
        }

        // `line` holds TrailTool.Stride values a knot: X, height, Z, half width and the section, from 1.
        public void Bands(float[] line, int knots, int sections, Vector4 color, Func<int, Look> look)
        {
            Vector3 origin = ConstructionCommands.WorldOrigin;
            if (m_Local.Length != knots * 3)
            {
                m_Local = new float[knots * 3];
                m_Along = new float[knots];
            }
            float[] along = m_Along;
            for (int i = 0; i < knots; ++i)
            {
                int k = i * TrailTool.Stride;
                m_Local[3 * i] = line[k] - origin.X;
                m_Local[3 * i + 1] = line[k + 2] - origin.Z;
                m_Local[3 * i + 2] = line[k + 3];
                if (i > 0)
                {
                    float x = line[k] - line[k - TrailTool.Stride], z = line[k + 2] - line[k + 2 - TrailTool.Stride];
                    along[i] = along[i - 1] + (float)Math.Sqrt(x * x + z * z);
                }
            }
            int first = 0;
            for (int section = 1; section <= sections; ++section)
            {
                int last = first;
                while (last + 1 < knots && (int)line[(last + 1) * TrailTool.Stride + 4] <= section)
                    ++last;
                if (section > m_Sections.Count)
                    m_Sections.Add(new Section());
                Section shown = m_Sections[section - 1];
                if (last == first)
                {
                    shown.Mark.Hide();
                    shown.Key = 0;
                    continue;
                }
                float low = float.MaxValue, high = float.MinValue, near = float.MaxValue;
                for (int i = first; i <= last; ++i)
                {
                    int k = i * TrailTool.Stride;
                    low = Math.Min(low, line[k + 1]);
                    high = Math.Max(high, line[k + 1]);
                    near = Math.Min(near, Distance(new Vector3(line[k], line[k + 1], line[k + 2]), Eye));
                }
                // In steps, so a slow zoom does not draw everything again every frame.
                int step = 0;
                while (step < 5 && near > 250 * (1 << step))
                    ++step;
                Look how = look(section);
                // A section's outline depends on the knots beside it, too. Only one that changed is drawn again.
                long key = Hash(line, Math.Max(0, first - 1), Math.Min(knots - 1, last + 1), color, how, step);
                if (key != shown.Key || !shown.Mark.IsShown)
                {
                    shown.Key = key;
                    Say(shown.Mark.DrawBand(m_Local, first, last, StyleOf(color, how, 1 << step), along[first], low - origin.Y, high - origin.Y, GroundMarkBlend.Paint, BandOrder));
                }
                first = last;
            }
            TrimSections(sections);
        }

        private static GroundBandStyle StyleOf(Vector4 color, Look look, float scale)
        {
            Vector4 hue = look == Look.Bad ? KestrelStyle.Invalid : color;
            float strength = look == Look.Loose ? 0.55f : 1;
            var style = GroundBandStyle.Plain(With(hue, 0.34f * strength));
            style.CentreFill = 0.6f;
            style.FillFalloff = 5;
            style.Edge = With(hue, 0.95f * strength);
            style.EdgeWidth = Math.Min(0.35f * scale, 3);
            if (look == Look.Loose)
            {
                style.EdgeDash = 8 * scale;
                style.EdgeGap = 5 * scale;
            }
            style.Texel = Math.Min(0.25f * scale, 1.5f);
            return style;
        }

        public void BeginSpots() => m_Used = 0;

        public void Handle(Vector3 at, Vector4 color, bool selected) =>
            Add(at, HandleRadius(at) * (selected ? 1.2f : 1), selected ? KestrelStyle.Selected : new Vector4(1, 1, 1, 0.95f), With(color, 1), 0.3f, HandleOrder);

        public void SideHandle(Vector3 at, Vector4 color) =>
            Add(at, HandleRadius(at) * 0.65f, With(color, 1), new Vector4(1, 1, 1, 0.95f), 0.3f, HandleOrder);

        /// <summary>Width grip on one edge of the selected point: yellow with a dark rim (#2287).</summary>
        public void WidthGrip(Vector3 at, bool dragging) =>
            Add(at, HandleRadius(at) * (dragging ? 1.0f : 0.85f), KestrelStyle.Selected, new Vector4(0.08f, 0.10f, 0.12f, 0.95f), 0.35f, HandleOrder);

        /// <summary>Round a station: the pointer has caught it, or F leads there.</summary>
        public void Ring(Vector3 at, bool caught) =>
            Add(at, Math.Max(12, HandleRadius(at) * 2), With(KestrelStyle.Selected, caught ? 0.25f : 0), With(KestrelStyle.Selected, caught ? 1 : 0.7f), 0.14f, RingOrder);

        public void Bad(Vector3 at) =>
            Add(at, Math.Max(7, HandleRadius(at) * 1.6f), With(KestrelStyle.Invalid, 0.3f), With(KestrelStyle.Invalid, 1), 0.2f, BadOrder);

        private void Add(Vector3 at, float radius, Vector4 fill, Vector4 rim, float rimWidth, byte order)
        {
            if (m_Used == m_Spots.Count)
                m_Spots.Add(new Spot());
            Spot spot = m_Spots[m_Used++];
            var style = new GroundDiscStyle { Fill = fill, Rim = rim, RimWidth = rimWidth };
            // The engine moves its entities when the world's origin moves, so a spot that stays needs nothing.
            if (spot.Mark.IsShown && Distance(spot.At, at) < 0.02f && Math.Abs(spot.Radius - radius) < 0.03f * radius && Same(spot.Style.Fill, fill) && Same(spot.Style.Rim, rim))
                return;
            spot.At = at;
            spot.Radius = radius;
            spot.Style = style;
            Say(spot.Mark.DrawDisc(at + ConstructionCommands.WorldOrigin * -1, radius, style, GroundMarkBlend.Paint, order));
        }

        public void EndSpots()
        {
            for (int i = m_Used; i < m_Spots.Count; ++i)
                m_Spots[i].Mark.Hide();
        }

        public void Hide()
        {
            TrimSections(0);
            m_Used = 0;
            EndSpots();
        }

        private void TrimSections(int keep)
        {
            for (int i = keep; i < m_Sections.Count; ++i)
                m_Sections[i].Mark.Hide();
        }

        private void Say(string refusal)
        {
            if (refusal == null || m_SaidWhy)
                return;
            m_SaidWhy = true;
            Debug.LogError($"[Kestrel] The piste being drawn is not shown on the ground: {refusal}");
        }

        internal static Vector4 With(Vector4 color, float alpha) => new Vector4(color.X, color.Y, color.Z, alpha);

        internal static float Distance(Vector3 a, Vector3 b)
        {
            float x = a.X - b.X, y = a.Y - b.Y, z = a.Z - b.Z;
            return (float)Math.Sqrt(x * x + y * y + z * z);
        }

        private static bool Same(Vector4 a, Vector4 b) => a.X.Equals(b.X) && a.Y.Equals(b.Y) && a.Z.Equals(b.Z) && a.W.Equals(b.W);

        private static long Hash(float[] line, int from, int to, Vector4 color, Look look, int step)
        {
            unchecked
            {
                long hash = 8 * step + (int)look + 1;
                foreach (float channel in new[] { color.X, color.Y, color.Z })
                    hash = hash * 1099511628211 + channel.GetHashCode();
                for (int i = from * TrailTool.Stride; i < (to + 1) * TrailTool.Stride; ++i)
                    hash = hash * 1099511628211 + line[i].GetHashCode();
                return hash;
            }
        }
    }
}
