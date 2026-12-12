using System;
using System.Runtime.InteropServices;

namespace OloEngine
{
	/// <summary>What <see cref="GameCommands.Submit{T}"/> returns.</summary>
	public readonly struct CommandReceipt
	{
		/// <summary>Identifies the queued command for <see cref="GameCommands.GetStatus"/>; 0 when refused.</summary>
		public readonly ulong Id;

		/// <summary>Why the command was refused, written for the player; null when it was accepted.</summary>
		public readonly string Reason;

		public bool Accepted => Reason == null;

		/// <summary>A receipt as the queue returns it. Scripts receive these from <see cref="GameCommands.Submit{T}"/>;
		/// constructing one is for tests and for adapters that follow another queue's ids.</summary>
		public CommandReceipt(ulong id, string reason)
		{
			Id = id;
			Reason = reason;
		}
	}

	/// <summary>Where a submitted command stands. Values match the native GameCommandStatus.</summary>
	public enum CommandStatus
	{
		/// <summary>No record: never issued by this scene, or older than the bounded history.</summary>
		Unknown = 0,
		/// <summary>Accepted, waiting for the next command point.</summary>
		Queued = 1,
		Applied = 2,
		/// <summary>Refused when it came to be applied; see <see cref="GameCommands.GetRefusalReason"/>.</summary>
		Refused = 3
	}

	/// <summary>
	/// The only way C# changes a native game module's state (issue #1731). Input, UI and
	/// scenario scripts submit a command; the module validates it against its authoritative
	/// state and applies it at the next command point (the start of the next simulation
	/// step, or the next frame while paused), or refuses it and says why.
	///
	/// Commands are for decisions, at the rate a player or a script makes them. Read state
	/// back through <see cref="GameState"/>.
	/// </summary>
	public static class GameCommands
	{
		/// <summary>
		/// Submit <paramref name="command"/> with <paramref name="payload"/>. The payload struct must
		/// mirror the module's C++ payload struct field for field: declare it
		/// <c>[StructLayout(LayoutKind.Sequential)]</c> with blittable fields only. A size
		/// mismatch is refused, not reinterpreted.
		/// </summary>
		public static CommandReceipt Submit<T>(string command, T payload) where T : struct
		{
			if (command == null)
				throw new ArgumentNullException(nameof(command));

			byte[] bytes = new byte[Marshal.SizeOf<T>()];
			GCHandle pinned = GCHandle.Alloc(bytes, GCHandleType.Pinned);
			try
			{
				Marshal.StructureToPtr(payload, pinned.AddrOfPinnedObject(), false);
			}
			finally
			{
				pinned.Free();
			}

			string reason = InternalCalls.GameCommands_Submit(command, bytes, out ulong id);
			return new CommandReceipt(id, reason);
		}

		/// <summary>Where the command with this receipt id stands.</summary>
		public static CommandStatus GetStatus(ulong id)
		{
			return (CommandStatus)InternalCalls.GameCommands_GetOutcomeStatus(id);
		}

		/// <summary>Why a command was refused when it came to be applied; empty for any other status.</summary>
		public static string GetRefusalReason(ulong id)
		{
			return InternalCalls.GameCommands_GetOutcomeReason(id);
		}
	}
}
