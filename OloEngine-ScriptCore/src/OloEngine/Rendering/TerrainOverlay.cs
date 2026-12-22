using System;

namespace OloEngine
{
	/// <summary>A class's fill pattern, value for value TerrainOverlayPattern in TerrainDataOverlay.h.
	/// Every class carries one, so an overlay never depends on colour alone.</summary>
	public enum TerrainOverlayPattern : byte
	{
		Solid,
		Diagonal,
		AntiDiagonal,
		CrossHatch,
		Dots,
		Horizontal,
		Vertical
	}

	/// <summary>One legend class: its colour (linear RGB, 0 to 1) and pattern.</summary>
	public readonly struct TerrainOverlayClass
	{
		public readonly Vector3 Color;
		public readonly TerrainOverlayPattern Pattern;

		public TerrainOverlayClass(Vector3 color, TerrainOverlayPattern pattern)
		{
			Color = color;
			Pattern = pattern;
		}
	}

	/// <summary>
	/// The engine's terrain data overlay (docs/guides/terrain-data-overlay.md): show a class
	/// field the game computed over the whole of a terrain, with each class's colour and
	/// pattern and outlined boundaries. Presentation only: the overlay is never saved and
	/// no simulation reads it.
	/// </summary>
	public static class TerrainOverlay
	{
		/// <summary>A cell holding this leaves the terrain uncovered.</summary>
		public const byte NoData = 255;

		/// <summary>
		/// Show <paramref name="classes"/> (one legend index per cell, row-major over the terrain's
		/// UV square, row 0 along its local z = 0 edge) on <paramref name="terrain"/>, replacing
		/// what it showed. The part the field covers is baked and uploaded now; the overlay appears at the scene's
		/// next structural drain (scripts never change the scene inline), so <see cref="IsShown(Entity)"/>
		/// turns true from then. Returns null when queued, or why the field cannot be shown.
		/// </summary>
		public static string Show(Entity terrain, byte[] classes, int width, int height, TerrainOverlayClass[] legend)
		{
			if (terrain == null)
				throw new ArgumentNullException(nameof(terrain));
			return Show(terrain.ID, classes, width, height, legend);
		}

		/// <summary>As <see cref="Show(Entity, byte[], int, int, TerrainOverlayClass[])"/>, for the terrain
		/// entity with this ID (a game module's state names entities by ID).</summary>
		public static string Show(ulong terrainId, byte[] classes, int width, int height, TerrainOverlayClass[] legend)
		{
			if (classes == null)
				throw new ArgumentNullException(nameof(classes));
			if (legend == null)
				throw new ArgumentNullException(nameof(legend));
			if (width <= 0 || height <= 0)
				throw new ArgumentOutOfRangeException(nameof(width));
			var colors = new float[legend.Length * 3];
			var patterns = new byte[legend.Length];
			for (int i = 0; i < legend.Length; ++i)
			{
				colors[i * 3] = legend[i].Color.X;
				colors[i * 3 + 1] = legend[i].Color.Y;
				colors[i * 3 + 2] = legend[i].Color.Z;
				patterns[i] = (byte)legend[i].Pattern;
			}
			return InternalCalls.TerrainOverlay_Show(terrainId, classes, (uint)width, (uint)height, colors, patterns);
		}

		/// <summary>Remove the overlay <paramref name="terrain"/> shows, if any, at the next structural
		/// drain, after any show requested before it.</summary>
		public static void Hide(Entity terrain)
		{
			if (terrain != null)
				Hide(terrain.ID);
		}

		public static void Hide(ulong terrainId) => InternalCalls.TerrainOverlay_Hide(terrainId);

		public static bool IsShown(Entity terrain) => terrain != null && IsShown(terrain.ID);

		public static bool IsShown(ulong terrainId) => InternalCalls.TerrainOverlay_IsShown(terrainId);
	}
}
