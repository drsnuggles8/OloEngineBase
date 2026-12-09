using System;

namespace OloEngine
{
	/// <summary>
	/// Read-only access to the active game module's content definitions (issue #1843):
	/// the validated, fingerprinted data the project's <c>.olocontent</c> files declare.
	/// Every definition has a stable ID (<c>kestrel.building.hut</c>) and typed fields.
	/// Content is project-wide, so no scene needs to be running.
	///
	/// A getter throws when content is unavailable (refused or absent; <see cref="UnavailableReason"/>
	/// says why), when the ID or field does not exist, or when the field is another kind.
	///
	/// <see cref="GetIds"/>, <see cref="UnavailableReason"/> and <see cref="Fingerprint"/> check the
	/// definition files again and see an edit at once; the field getters read the content those
	/// calls last saw, so start a read with one of them. Read definitions once (in OnCreate) rather
	/// than every frame.
	/// </summary>
	public static class GameContent
	{
		// Result codes of the native getters; values match the native GameContentReadResult.
		private const int Ok = 0;
		private const int Unavailable = 1;
		private const int UnknownDefinition = 2;
		private const int UnknownField = 3;
		private const int KindMismatch = 4;

		/// <summary>Null when content is available; otherwise why not, as a full sentence.</summary>
		public static string UnavailableReason => InternalCalls.GameContent_GetUnavailableReason();

		/// <summary>
		/// Changes whenever the content is built again after a definition file was added, removed or
		/// edited (refused content included). Checks the files, so poll it at most about once a second
		/// and read again when it changes.
		/// </summary>
		public static ulong Revision => InternalCalls.GameContent_GetRevision();

		/// <summary>True when the active module's content loaded and validated.</summary>
		public static bool IsAvailable => UnavailableReason == null;

		/// <summary>
		/// The content fingerprint in its printed form, <c>scheme-vversion:value</c> (16 hex digits),
		/// the same string logs and reports carry. Throws when content is unavailable.
		/// </summary>
		public static string Fingerprint
		{
			get
			{
				string scheme = InternalCalls.GameContent_GetFingerprint(out ulong value, out uint version, out uint _);
				if (scheme == null)
					throw new InvalidOperationException($"GameContent: {UnavailableReason}");
				return $"{scheme}-v{version}:{value:x16}";
			}
		}

		/// <summary>The IDs of every definition of <paramref name="type"/>, ascending. Throws when content is unavailable.</summary>
		public static string[] GetIds(string type)
		{
			if (type == null)
				throw new ArgumentNullException(nameof(type));
			RequireAvailable();
			return InternalCalls.GameContent_GetIds(type);
		}

		/// <summary>Derives a stable command handle from a definition ID.</summary>
		public static ulong GetReference(string id) => InternalCalls.GameContent_GetReference(Arg(id, nameof(id)));

		/// <summary>A String, Enum or Reference field.</summary>
		public static string GetString(string id, string field)
		{
			Check(InternalCalls.GameContent_GetString(Arg(id, nameof(id)), Arg(field, nameof(field)), out string value), id, field);
			return value;
		}

		/// <summary>An Integer field.</summary>
		public static long GetInteger(string id, string field)
		{
			Check(InternalCalls.GameContent_GetInteger(Arg(id, nameof(id)), Arg(field, nameof(field)), out long value), id, field);
			return value;
		}

		/// <summary>A Number field.</summary>
		public static double GetNumber(string id, string field)
		{
			Check(InternalCalls.GameContent_GetNumber(Arg(id, nameof(id)), Arg(field, nameof(field)), out double value), id, field);
			return value;
		}

		/// <summary>A Bool field.</summary>
		public static bool GetBool(string id, string field)
		{
			Check(InternalCalls.GameContent_GetBool(Arg(id, nameof(id)), Arg(field, nameof(field)), out int value), id, field);
			return value != 0;
		}

		/// <summary>A Vec3 field, narrowed to floats.</summary>
		public static Vector3 GetVector3(string id, string field)
		{
			Check(InternalCalls.GameContent_GetVector3(Arg(id, nameof(id)), Arg(field, nameof(field)), out Vector3 value), id, field);
			return value;
		}

		/// <summary>A Vec4 field, narrowed to floats.</summary>
		public static Vector4 GetVector4(string id, string field)
		{
			Check(InternalCalls.GameContent_GetVector4(Arg(id, nameof(id)), Arg(field, nameof(field)), out Vector4 value), id, field);
			return value;
		}

		/// <summary>A ReferenceList field: the referenced IDs, ascending.</summary>
		public static string[] GetReferences(string id, string field)
		{
			Check(InternalCalls.GameContent_GetReferences(Arg(id, nameof(id)), Arg(field, nameof(field)), out string[] value), id, field);
			return value;
		}

		private static string Arg(string value, string name) => value ?? throw new ArgumentNullException(name);

		private static void RequireAvailable()
		{
			string reason = UnavailableReason;
			if (reason != null)
				throw new InvalidOperationException($"GameContent: {reason}");
		}

		private static void Check(int result, string id, string field)
		{
			switch (result)
			{
				case Ok:
					return;
				case Unavailable:
					throw new InvalidOperationException($"GameContent: {UnavailableReason}");
				case UnknownDefinition:
					throw new ArgumentException($"GameContent: no content definition has the ID '{id}'.");
				case UnknownField:
					throw new ArgumentException($"GameContent: definition '{id}' has no field '{field}'.");
				case KindMismatch:
					throw new ArgumentException($"GameContent: field '{field}' of '{id}' is another kind than the getter asked for.");
				default:
					throw new InvalidOperationException($"GameContent: reading '{id}.{field}' failed with code {result}.");
			}
		}
	}
}
