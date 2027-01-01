using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// The level ground a building or a lift station would stand on (#2157), drawn as a builder
    /// marks it: a string at its height around four stakes. Where the string hangs over the slope
    /// the ground will be filled; where it runs into the slope the ground will be cut away.
    /// </summary>
    internal sealed class PadOutline
    {
        private const float StakeBelow = 6, StakeAbove = 5, StakeWidth = 0.5f, StringWidth = 0.35f;

        private struct Spec
        {
            public Vector3 Center, Size, Rotation;
        }

        private readonly List<Spec> m_Specs = new List<Spec>();
        private readonly List<Entity> m_Boxes = new List<Entity>();

        /// <summary>How many boxes the outline is made of: eight for each pad.</summary>
        internal int Boxes => m_Specs.Count;

        /// <summary>Draws the pads of the native module's last preview; none when it was refused.</summary>
        public void Show(Vector3 worldOrigin, Vector4 color)
        {
            m_Specs.Clear();
            for (int i = 0; InternalCalls.Construction_GetPreviewPad(i, out Vector3 center, out Vector2 size, out float heading); ++i)
                AddPadSpecs(new Vector3(center.X - worldOrigin.X, center.Y - worldOrigin.Y, center.Z - worldOrigin.Z), size, heading);
            Apply(color);
        }

        /// <summary>Draws one outline box directly (e.g. while a preview model is still loading).</summary>
        public void ShowBox(Vector3 localCenter, Vector2 size, float heading, Vector4 color)
        {
            m_Specs.Clear();
            AddPadSpecs(localCenter, size, heading);
            Apply(color);
        }

        /// <summary>Draws pieces of ground that are marked but not levelled, such as a ski school's practice meadow: a
        /// string above the snow from corner to corner and a stake at each. Corners in order round each piece.</summary>
        public void ShowFields(IReadOnlyList<Vector3[]> fields, Vector3 worldOrigin, Vector4 color)
        {
            const float Above = 0.6f, StakeHeight = 2.4f;
            m_Specs.Clear();
            foreach (Vector3[] field in fields)
            {
                for (int i = 0; i < field.Length; ++i)
                {
                    Vector3 here = field[i], next = field[(i + 1) % field.Length];
                    var from = new Vector3(here.X - worldOrigin.X, here.Y - worldOrigin.Y, here.Z - worldOrigin.Z);
                    var way = new Vector3(next.X - here.X, next.Y - here.Y, next.Z - here.Z);
                    float flat = (float)Math.Sqrt(way.X * way.X + way.Z * way.Z);
                    m_Specs.Add(new Spec
                    {
                        Center = from + way * 0.5f + new Vector3(0, Above, 0),
                        Size = new Vector3(StringWidth, StringWidth, (float)Math.Sqrt(flat * flat + way.Y * way.Y)),
                        Rotation = new Vector3(-(float)Math.Atan2(way.Y, flat), (float)Math.Atan2(way.X, way.Z), 0)
                    });
                    m_Specs.Add(new Spec { Center = from, Size = new Vector3(StakeWidth, StakeHeight, StakeWidth) });
                }
            }
            Apply(color);
        }

        private void AddPadSpecs(Vector3 middle, Vector2 size, float heading)
        {
            float cos = (float)Math.Cos(heading), sin = (float)Math.Sin(heading);
            var across = new Vector3(cos, 0, -sin) * (size.X * 0.5f);
            var along = new Vector3(sin, 0, cos) * (size.Y * 0.5f);
            var rotation = new Vector3(0, heading, 0);
            for (int side = -1; side <= 1; side += 2)
            {
                m_Specs.Add(new Spec { Center = middle + along * side, Size = new Vector3(size.X, StringWidth, StringWidth), Rotation = rotation });
                m_Specs.Add(new Spec { Center = middle + across * side, Size = new Vector3(StringWidth, StringWidth, size.Y), Rotation = rotation });
                for (int end = -1; end <= 1; end += 2)
                    m_Specs.Add(new Spec
                    {
                        Center = middle + across * side + along * end + new Vector3(0, (StakeAbove - StakeBelow) * 0.5f, 0),
                        Size = new Vector3(StakeWidth, StakeAbove + StakeBelow, StakeWidth), Rotation = rotation
                    });
            }
        }

        // Queues the missing boxes, which exist from the next frame, and drops the extra ones.
        private void Apply(Vector4 color)
        {
            for (int i = 0; i < m_Specs.Count; ++i)
            {
                Spec spec = m_Specs[i];
                if (i >= m_Boxes.Count)
                {
                    Entity box = Scene.CreateBuildBox("Level ground preview", spec.Center, spec.Size, color, runtimeOwned: true, rotation: spec.Rotation);
                    if (box == null)
                        break;
                    m_Boxes.Add(box);
                    continue;
                }
                Entity entity = m_Boxes[i];
                var transform = entity.GetComponent<TransformComponent>();
                if (transform == null)
                    continue; // still queued
                entity.Translation = spec.Center;
                transform.Scale = spec.Size;
                transform.Rotation = spec.Rotation;
                var material = entity.GetComponent<MaterialComponent>();
                if (material != null)
                    material.AlbedoColor = color;
            }
            while (m_Boxes.Count > m_Specs.Count)
            {
                Entity.Destroy(m_Boxes[m_Boxes.Count - 1]);
                m_Boxes.RemoveAt(m_Boxes.Count - 1);
            }
        }

        public void Hide()
        {
            m_Specs.Clear();
            foreach (Entity box in m_Boxes)
                Entity.Destroy(box);
            m_Boxes.Clear();
        }
    }
}
