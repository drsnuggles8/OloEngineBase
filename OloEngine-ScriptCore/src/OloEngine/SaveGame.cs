namespace OloEngine
{
	public enum SaveLoadResult
	{
		Success = 0,
		FileNotFound,
		CorruptedFile,
		ChecksumMismatch,
		DecompressionFailed,
		SerializationFailed,
		NoActiveScene,
		IOError,
		InvalidInput,
		Pending,
		UnsupportedVersion,
		// Load or QuickLoad called during a tick (OnUpdate, a dialogue action, a
		// visual-script node, a physics contact): the save passed its checks and is
		// restored when the tick ends. Restored state is visible from the next tick.
		Queued
	}

	public static class SaveGame
	{
		public static SaveLoadResult Save(string slotName, string displayName = null)
		{
			if (string.IsNullOrEmpty(slotName))
				throw new System.ArgumentException("slotName cannot be null or empty", nameof(slotName));
			return (SaveLoadResult)InternalCalls.SaveGame_Save(slotName, displayName ?? slotName);
		}

		/// <summary>
		/// Loads a save into the running scene. From OnCreate, or between ticks, the
		/// restore happens before the call returns. From OnUpdate, a dialogue action, a
		/// visual-script node or a physics contact, the save is checked and the call
		/// returns <see cref="SaveLoadResult.Queued"/>: the scene restores it when the
		/// tick ends, so the restored state is readable from the next tick, not on the
		/// next line. The save is staged and checked before it is queued, so one that
		/// would be refused still returns its error at once (see LastLoadFailureMessage).
		/// </summary>
		public static SaveLoadResult Load(string slotName)
		{
			if (string.IsNullOrEmpty(slotName))
				throw new System.ArgumentException("slotName cannot be null or empty", nameof(slotName));
			return (SaveLoadResult)InternalCalls.SaveGame_Load(slotName);
		}

		public static SaveLoadResult QuickSave()
			=> (SaveLoadResult)InternalCalls.SaveGame_QuickSave();

		/// <summary>Loads the newest quick-save, with the same timing as <see cref="Load"/>.</summary>
		public static SaveLoadResult QuickLoad()
			=> (SaveLoadResult)InternalCalls.SaveGame_QuickLoad();

		public static bool DeleteSave(string slotName)
		{
			if (string.IsNullOrEmpty(slotName))
				throw new System.ArgumentException("slotName cannot be null or empty", nameof(slotName));
			return InternalCalls.SaveGame_DeleteSave(slotName);
		}

		/// <summary>
		/// Why the last Load or QuickLoad failed: Success after one that succeeded
		/// or was queued. A queued load was already checked, so it restores at the
		/// end of the tick unless the world is being stopped.
		/// </summary>
		public static SaveLoadResult LastLoadResult
			=> (SaveLoadResult)InternalCalls.SaveGame_GetLastLoadFailureResult();

		/// <summary>The last failed load's explanation for the player, naming any backup copy; empty after a success.</summary>
		public static string LastLoadFailureMessage
			=> InternalCalls.SaveGame_GetLastLoadFailureMessage() ?? string.Empty;

		public static bool ValidateSave(string slotName)
		{
			if (string.IsNullOrEmpty(slotName))
				throw new System.ArgumentException("slotName cannot be null or empty", nameof(slotName));
			return InternalCalls.SaveGame_ValidateSave(slotName);
		}
	}
}
