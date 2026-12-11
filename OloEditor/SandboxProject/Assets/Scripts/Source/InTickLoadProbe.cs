using System;

using OloEngine;

namespace Sandbox
{
	/// <summary>
	/// Engine test probe for SaveGameInTickLoadTest (#2001). Its OnUpdate runs inside
	/// a tick, so SaveGame.Load there must return Queued and leave the world as it
	/// was until the tick ends. Check() throws with each expectation that failed.
	/// </summary>
	public class InTickLoadProbe : Entity
	{
		private static bool s_Requested;
		private static int s_LoadResult = -1;
		private static bool s_WorldUnchangedAfterCall;

		void OnCreate()
		{
			Translation = new Vector3(7.0f, 0.0f, 0.0f);
		}

		void OnUpdate(float ts)
		{
			if (!s_Requested)
			{
				s_Requested = true;
				s_LoadResult = (int)SaveGame.Load("intick");
				// Only the world from before the load has this entity.
				s_WorldUnchangedAfterCall = FindEntityByName("After save") != null;
			}
			Translation = new Vector3(8.0f, 0.0f, 0.0f);
		}

		public static void Check()
		{
			string failures = "";
			if (!s_Requested)
				failures += "OnUpdate never ran. ";
			if (s_LoadResult != (int)SaveLoadResult.Queued)
				failures += $"SaveGame.Load returned {(SaveLoadResult)s_LoadResult}, not Queued. ";
			if (!s_WorldUnchangedAfterCall)
				failures += "The world changed before the tick ended. ";
			if (failures.Length > 0)
				throw new Exception(failures);
		}
	}
}
