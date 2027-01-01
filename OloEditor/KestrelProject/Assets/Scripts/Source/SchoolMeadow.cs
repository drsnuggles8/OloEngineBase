using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string BuildPreview_FindMeadow(ulong school, ulong definition, ref Vector3 absoluteBase, float heading);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool BuildPreview_GetMeadowCorner(uint meadow, uint corner, out Vector3 absolute);
    }

    /// <summary>The ground a ski school's classes practise on, marked on the mountain while the school is placed and while
    /// it is selected. The module finds it, with the search the lessons themselves use (Kestrel::GuestCrowd::MeadowFor).</summary>
    internal sealed class SchoolMeadow
    {
        private const int SelectedFrames = 30;
        private readonly PadOutline m_Outline = new PadOutline();
        private readonly List<Vector3[]> m_Fields = new List<Vector3[]>();
        private string m_Text;
        private ulong m_School, m_Version;
        private Vector3 m_Asked, m_Last;
        private float m_Heading;
        private bool m_Shown;
        private int m_Age;

        /// <summary>Marks the meadow of a school that would stand there, and says in words whether there is one; null
        /// while that is not known. Asked again when the pointer has gone two metres or come to rest, and when anything
        /// was built: the search costs more than the rest of the preview.</summary>
        public string ShowFor(BuildingDefinition definition, Vector3 absoluteBase, float heading, ulong version, Vector3 worldOrigin)
        {
            bool rests = Distance(absoluteBase, m_Last) < 0.01f;
            m_Last = absoluteBase;
            float moved = Distance(absoluteBase, m_Asked);
            if (!m_Shown || m_School != 0 || m_Text == null || version != m_Version || Math.Abs(heading - m_Heading) > 1e-4f || moved > 2 || (rests && moved > 0.01f))
                Ask(0, definition.Reference, absoluteBase, heading, version);
            m_Outline.ShowFields(m_Fields, worldOrigin, KestrelStyle.Preview);
            return m_Text;
        }

        /// <summary>Marks the meadow of a school that stands.</summary>
        public void ShowOf(ulong school, ulong version, Vector3 worldOrigin)
        {
            if (!m_Shown || school != m_School || version != m_Version || ++m_Age >= SelectedFrames)
                Ask(school, 0, Vector3.Zero, 0, version);
            m_Outline.ShowFields(m_Fields, worldOrigin, KestrelStyle.Preview);
        }

        public void Hide()
        {
            if (!m_Shown)
                return;
            m_Shown = false;
            m_Fields.Clear();
            m_Outline.Hide();
        }

        private void Ask(ulong school, ulong definition, Vector3 absoluteBase, float heading, ulong version)
        {
            m_Shown = true;
            m_Age = 0;
            m_School = school;
            m_Asked = absoluteBase;
            m_Heading = heading;
            m_Version = version;
            m_Text = InternalCalls.BuildPreview_FindMeadow(school, definition, ref absoluteBase, heading);
            m_Fields.Clear();
            for (uint meadow = 0; InternalCalls.BuildPreview_GetMeadowCorner(meadow, 0, out Vector3 first); ++meadow)
            {
                var corners = new Vector3[4];
                corners[0] = first;
                for (uint corner = 1; corner < 4; ++corner)
                    InternalCalls.BuildPreview_GetMeadowCorner(meadow, corner, out corners[corner]);
                m_Fields.Add(corners);
            }
        }

        private static float Distance(Vector3 a, Vector3 b) => Math.Max(Math.Abs(a.X - b.X), Math.Abs(a.Z - b.Z));
    }
}
