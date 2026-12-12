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
		/// Loads a save into the running scene.
		/// <para>
		/// From an OnCreate run when the scene starts, or between ticks, the restore
		/// happens before the call returns. Everywhere inside a tick (OnUpdate, a
		/// dialogue action, a visual-script node, a physics contact, and the OnCreate
		/// of an entity spawned during the tick) the call returns
		/// <see cref="SaveLoadResult.Queued"/>: the scene restores the save when the
		/// tick ends, so the restored state is readable from the next tick, not on the
		/// next line.
		/// </para>
		/// <para>
		/// The save is read, staged and checked before it is queued, and the checked
		/// copy is what the tick's end restores (the file is not read again), so a save
		/// that would be refused returns its error here (see LastLoadFailureMessage).
		/// Two things can still stop a queued load: a scene load, a reload or another
		/// Load asked for later in the same tick replaces it (the last request wins),
		/// and a script's ISaveable reader can refuse its own block after the world was
		/// replaced. The second is reported through LastLoadResult and
		/// LastLoadFailureMessage.
		/// </para>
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
		/// or was queued. A queued load that then does not complete at the end of the
		/// tick (see <see cref="Load"/>) sets it then; one that completes leaves it as
		/// a later call set it. A queued load replaced by a later request is not a
		/// failure and does not set it.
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
