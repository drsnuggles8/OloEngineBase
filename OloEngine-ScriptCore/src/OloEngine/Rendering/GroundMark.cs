using System;
using System.Runtime.InteropServices;

namespace OloEngine
{
	/// <summary>How a mark meets the ground, value for value GroundMarkBlend in GroundMark.h.</summary>
	public enum GroundMarkBlend : byte
	{
		/// <summary>Laid over the lit picture and not lit itself: a tool's drawing.</summary>
		Paint,
		/// <summary>Tints the ground, which keeps its own light and shadow. It can only darken.</summary>
		Dye
	}

	/// <summary>A band's look, field for field GroundBandStyle in GroundMark.h. Colours are linear RGB and
	/// coverage, lengths are metres. Start from <see cref="Plain"/>.</summary>
	[StructLayout(LayoutKind.Sequential)]
	public struct GroundBandStyle
	{
		public Vector4 Fill;
		public float CentreFill, FillFalloff;
		public Vector4 Edge;
		public float EdgeWidth, EdgeDash, EdgeGap;
		public Vector4 Lane;
		public float LaneWidth, LaneSeam;
		public Vector4 Arrow;
		public float ArrowSpacing, ArrowSize, ArrowStroke;
		public uint ArrowCount;
		public float Texel;

		/// <summary>One colour from edge to edge, without a line, lanes or arrows.</summary>
		public static GroundBandStyle Plain(Vector4 fill) =>
			new GroundBandStyle { Fill = fill, CentreFill = 1, ArrowCount = 1, Texel = 0.25f };
	}

	/// <summary>A round spot's look: its fill, and a rim whose width is a share of the radius.</summary>
	[StructLayout(LayoutKind.Sequential)]
	public struct GroundDiscStyle
	{
		public Vector4 Fill, Rim;
		public float RimWidth;
	}

	/// <summary>
	/// One mark on the ground (docs/guides/ground-marks.md): a piece of a band along a line, or a round
	/// spot. It lies on whatever faces up below it, on every render path. Presentation only: never saved, and
	/// no simulation reads it. Changes appear at the scene's next structural drain, in the same frame.
	/// </summary>
	public sealed class GroundMark
	{
		private ulong m_Id;
		private GroundDiscStyle m_Disc;
		private GroundMarkBlend m_Blend;
		private bool m_IsDisc;

		public bool IsShown => m_Id != 0;

		/// <summary>Draws the piece of a line from point <paramref name="first"/> to point <paramref name="last"/>.
		/// <paramref name="line"/> holds X, Z and the half width of every point, in the scene's coordinates; the
		/// points outside the piece shape its outline, so the pieces of one line join without a seam.
		/// <paramref name="start"/> is the distance along the line at the first point, and
		/// <paramref name="low"/> and <paramref name="high"/> are the ground's heights under the piece. Marks of
		/// a higher <paramref name="order"/> lie on top. Returns null, or why it cannot be drawn.</summary>
		public string DrawBand(float[] line, int first, int last, GroundBandStyle style, float start, float low, float high,
		                       GroundMarkBlend blend = GroundMarkBlend.Paint, byte order = 0)
		{
			if (line == null)
				throw new ArgumentNullException(nameof(line));
			if (first < 0 || last < 0)
				throw new ArgumentOutOfRangeException(nameof(first));
			m_IsDisc = false;
			return Queued(InternalCalls.GroundMark_SetBand(Id, line, (uint)first, (uint)last, ref style, start, (byte)blend, order, low, high));
		}

		/// <summary>Draws a round spot, or moves and scales the one this mark shows. Its image is made again
		/// only when the style changes, so it can follow the pointer every frame.</summary>
		public string DrawDisc(Vector3 centre, float radius, GroundDiscStyle style, GroundMarkBlend blend = GroundMarkBlend.Paint, byte order = 0)
		{
			bool repaint = m_Id == 0 || !m_IsDisc || blend != m_Blend || !Same(style, m_Disc);
			string refusal = Queued(InternalCalls.GroundMark_SetDisc(Id, ref centre, radius, ref style, repaint, (byte)blend, order));
			if (refusal == null)
			{
				m_IsDisc = true;
				m_Disc = style;
				m_Blend = blend;
			}
			return refusal;
		}

		public void Hide()
		{
			if (m_Id == 0)
				return;
			InternalCalls.GroundMark_Remove(m_Id);
			m_Id = 0;
		}

		private bool m_Fresh;

		private ulong Id
		{
			get
			{
				m_Fresh = m_Id == 0;
				if (m_Fresh)
					m_Id = InternalCalls.GroundMark_NewId();
				return m_Id;
			}
		}

		// A mark that was never accepted has nothing to hide or to keep.
		private string Queued(string refusal)
		{
			if (refusal != null && m_Fresh)
				m_Id = 0;
			return refusal;
		}

		private static bool Same(GroundDiscStyle a, GroundDiscStyle b) => Same(a.Fill, b.Fill) && Same(a.Rim, b.Rim) && a.RimWidth.Equals(b.RimWidth);

		private static bool Same(Vector4 a, Vector4 b) => a.X.Equals(b.X) && a.Y.Equals(b.Y) && a.Z.Equals(b.Z) && a.W.Equals(b.W);
	}
}
