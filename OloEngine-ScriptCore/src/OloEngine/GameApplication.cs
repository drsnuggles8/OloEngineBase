namespace OloEngine
{
	public static class GameApplication
	{
		public static float TimeScale
		{
			get => InternalCalls.Application_GetTimeScale();
			set
			{
				float v = value;
				if (float.IsNaN(v) || float.IsInfinity(v))
					v = 1.0f;
				if (v < 0.0f)
					v = 0.0f;
				InternalCalls.Application_SetTimeScale(v);
			}
		}

		public static void Quit()
		{
			InternalCalls.Application_QuitGame();
		}
	}

	/// <summary>
	/// The player's own settings that a game's scripts read and write (OloEngine UserSettings,
	/// per user, never in a save game). Today the interface settings: the UI theme.
	/// </summary>
	public static class PlayerSettings
	{
		/// <summary>The player's UI theme, by the game's own key; empty for the game's default.</summary>
		public static string UiTheme => InternalCalls.UserSettings_GetInterfaceTheme() ?? string.Empty;

		/// <summary>
		/// Changes each time the interface settings change (in a settings screen, through
		/// SaveUiTheme, at start-up). Poll it each frame and read UiTheme only when it moved.
		/// </summary>
		public static uint Revision => InternalCalls.UserSettings_GetInterfaceRevision();

		/// <summary>
		/// Make <paramref name="key"/> the player's UI theme and save it, alone: nothing else in the
		/// settings file changes. False when it could not be saved. A host that keeps no player
		/// settings (the editor) stores nothing and answers true.
		/// </summary>
		public static bool SaveUiTheme(string key)
		{
			return InternalCalls.UserSettings_SaveInterfaceTheme(key ?? string.Empty);
		}
	}

	public static class SceneManager
	{
		public static void ReloadCurrentScene()
		{
			InternalCalls.Scene_ReloadCurrentScene();
		}

		/// <summary>
		/// Switch to another scene — the main-menu -> level -> next-level primitive.
		/// </summary>
		/// <param name="path">
		/// The scene to load. A bare name ("Level2"), a file name ("Level2.olo") or a
		/// path relative to the game's scene directory ("Scenes/Level2.olo") all work.
		/// </param>
		/// <remarks>
		/// DEFERRED, like <see cref="ReloadCurrentScene"/>: the request is recorded and
		/// applied after the current tick finishes, because the scene being torn down is
		/// the one your script is running in. Everything after this call still runs on the
		/// old scene, and any script state that isn't serialized into the new scene is gone
		/// once the swap happens. Calling it more than once in a tick keeps the last request.
		/// The switch is a hard cut — there is no fade or loading screen.
		/// </remarks>
		public static void LoadScene(string path)
		{
			if (string.IsNullOrWhiteSpace(path))
				return;

			InternalCalls.Scene_LoadScene(path);
		}

		/// <summary>
		/// Switch to an authored scene and restore a save into it before runtime startup.
		/// </summary>
		public static void LoadSceneFromSave(string path, string saveSlot)
		{
			if (string.IsNullOrWhiteSpace(path) || string.IsNullOrWhiteSpace(saveSlot))
				return;

			InternalCalls.Scene_LoadSceneFromSave(path, saveSlot);
		}
	}
}
