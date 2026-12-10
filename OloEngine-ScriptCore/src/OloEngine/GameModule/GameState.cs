using System;

namespace OloEngine
{
	/// <summary>
	/// Read-only access to the state views a native game module publishes (issue #1731).
	/// A view is a table: a row count and one array per column. C# reads a whole column
	/// with one call into a buffer it owns and reuses, so reading 20 000 rows costs one
	/// managed/native transition, not 20 000. Nothing here can change the module's state;
	/// that is what <see cref="GameCommands"/> is for.
	///
	/// A column is a copy taken when it is read. Read it again next frame, or compare
	/// <see cref="GetVersion"/> to see whether the module has published since.
	/// </summary>
	public static class GameState
	{
		// Column type codes; values match the native GameViewColumnType.
		private const int TypeF32 = 0;
		private const int TypeI32 = 1;
		private const int TypeU32 = 2;
		private const int TypeU64 = 3;
		private const int TypeVec2 = 4;
		private const int TypeVec3 = 5;
		private const int TypeVec4 = 6;
		private const int TypeI64 = 7;

		// Negative results of the native calls; values match the native GameStateReadError.
		private const int ErrorNoScene = -1;
		private const int ErrorUnknownView = -2;
		private const int ErrorUnknownColumn = -3;
		private const int ErrorTypeMismatch = -4;
		private const int ErrorBufferTooSmall = -5;

		/// <summary>0 until the view is first published, then one more per publish. A save-game
		/// restore drops the views (0 again until the restored world publishes) but the count
		/// continues, so a version a reader cached never matches the restored world's publish.</summary>
		public static ulong GetVersion(string view)
		{
			if (view == null)
				throw new ArgumentNullException(nameof(view));
			return InternalCalls.GameState_GetVersion(view);
		}

		/// <summary>Rows in the latest publish of <paramref name="view"/>; 0 before the first.</summary>
		public static int GetRowCount(string view)
		{
			if (view == null)
				throw new ArgumentNullException(nameof(view));
			int rows = InternalCalls.GameState_GetRowCount(view);
			if (rows < 0)
				throw Failure(rows, view, null);
			return rows;
		}

		/// <summary>
		/// Copy a whole column into <paramref name="buffer"/> and return the number of rows. The
		/// buffer is grown when it is null or too small and otherwise reused, so keep it in a
		/// field; rows beyond the returned count are left as they were.
		/// </summary>
		public static int ReadColumn(string view, string column, ref float[] buffer) => Read(view, column, ref buffer, TypeF32);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref int[] buffer) => Read(view, column, ref buffer, TypeI32);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref uint[] buffer) => Read(view, column, ref buffer, TypeU32);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref ulong[] buffer) => Read(view, column, ref buffer, TypeU64);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref long[] buffer) => Read(view, column, ref buffer, TypeI64);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref Vector2[] buffer) => Read(view, column, ref buffer, TypeVec2);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref Vector3[] buffer) => Read(view, column, ref buffer, TypeVec3);

		/// <inheritdoc cref="ReadColumn(string, string, ref float[])"/>
		public static int ReadColumn(string view, string column, ref Vector4[] buffer) => Read(view, column, ref buffer, TypeVec4);

		private static int Read<T>(string view, string column, ref T[] buffer, int type) where T : struct
		{
			if (view == null)
				throw new ArgumentNullException(nameof(view));
			if (column == null)
				throw new ArgumentNullException(nameof(column));

			int rows = InternalCalls.GameState_GetRowCount(view);
			if (rows < 0)
				throw Failure(rows, view, column);
			if (buffer == null || buffer.Length < rows)
				buffer = new T[rows];

			int copied = InternalCalls.GameState_ReadColumn(view, column, buffer, type);
			if (copied < 0)
				throw Failure(copied, view, column);
			return copied;
		}

		private static Exception Failure(int error, string view, string column)
		{
			switch (error)
			{
				case ErrorNoScene:
					return new InvalidOperationException("GameState: no scene is running, so there is no game state to read.");
				case ErrorUnknownView:
					return new ArgumentException($"GameState: the active game module declares no state view '{view}'.");
				case ErrorUnknownColumn:
					return new ArgumentException($"GameState: state view '{view}' has no column '{column}'.");
				case ErrorTypeMismatch:
					return new ArgumentException($"GameState: column '{column}' of state view '{view}' holds another element type than the buffer passed to ReadColumn.");
				case ErrorBufferTooSmall:
					return new InvalidOperationException($"GameState: state view '{view}' grew while column '{column}' was being read; read it again.");
				default:
					return new InvalidOperationException($"GameState: reading '{view}' failed with code {error}.");
			}
		}
	}
}
