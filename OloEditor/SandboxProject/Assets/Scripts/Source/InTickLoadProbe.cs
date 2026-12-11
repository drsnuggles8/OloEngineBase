using System;

using OloEngine;

namespace Sandbox
{
	/// <summary>
	/// Quick-loads from inside a tick (#2001): press L in Play, or set
	/// LoadOnFirstUpdate to load on the first update. OnUpdate runs inside the
	/// tick, so SaveGame.QuickLoad returns Queued and the restore lands when the
	/// tick ends; the world is unchanged until then. Used by SaveLoadTest.olo for
	/// the live check and by SaveGameInTickLoadTest, whose Check() reads what the
	/// first load saw and throws with each expectation that failed.
	/// </summary>
	public class InTickLoadProbe : Entity
	{
		public bool LoadOnFirstUpdate = false;

		// Static: the restore replaces this instance, and the load must not repeat.
		private static bool s_Requested;
		private static int s_LoadResult = -1;
		private static bool s_WorldUnchangedAfterCall;

		void OnUpdate(float ts)
		{
			bool firstUpdateLoad = LoadOnFirstUpdate && !s_Requested;
			if (!firstUpdateLoad && !Input.IsKeyJustPressed(KeyCode.L))
				return;
			s_Requested = true;
			// "After save" exists only in SaveGameInTickLoadTest's world from before the load.
			bool before = FindEntityByName("After save") != null;
			s_LoadResult = (int)SaveGame.QuickLoad();
			s_WorldUnchangedAfterCall = before && FindEntityByName("After save") != null;
			Console.WriteLine($"InTickLoadProbe: SaveGame.QuickLoad returned {(SaveLoadResult)s_LoadResult}");
		}

		public static void Check()
		{
			string failures = "";
			if (!s_Requested)
				failures += "OnUpdate never asked for the load. ";
			if (s_LoadResult != (int)SaveLoadResult.Queued)
				failures += $"SaveGame.QuickLoad returned {(SaveLoadResult)s_LoadResult}, not Queued. ";
			if (!s_WorldUnchangedAfterCall)
				failures += "The world changed before the tick ended. ";
			if (failures.Length > 0)
				throw new Exception(failures);
		}
	}
}
