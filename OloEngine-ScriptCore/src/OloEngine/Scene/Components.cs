using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text;
using System.Threading.Tasks;

namespace OloEngine
{
	public abstract class Component
	{
		public Entity Entity { get; internal set; }
	}

	// `partial` so this hand-written impulse API merges with the generated
	// property surface emitted by OloHeaderTool from the C++ OLO_PROPERTY
	// annotations on Rigidbody2DComponent (Type / FixedRotation / velocities).
	public partial class Rigidbody2DComponent : Component
	{

		public void ApplyLinearImpulse(Vector2 impulse, Vector2 worldPosition, bool wake)
		{
			InternalCalls.Rigidbody2DComponent_ApplyLinearImpulse(Entity.ID, ref impulse, ref worldPosition, wake);
		}

		public void ApplyLinearImpulse(Vector2 impulse, bool wake)
		{
			InternalCalls.Rigidbody2DComponent_ApplyLinearImpulseToCenter(Entity.ID, ref impulse, wake);
		}

	}

	// Clip requests and the clip clock (issue #1559), merged with the generated
	// PlaybackSpeed. PlayClip files a request the animation system blends to on
	// its next update; an unknown name is refused and logged there.
	public partial class AnimationStateComponent : Component
	{
		public void PlayClip(string name, bool loop = true)
		{
			InternalCalls.AnimationStateComponent_PlayClip(Entity.ID, name, loop);
		}

		public string CurrentClip => InternalCalls.AnimationStateComponent_GetCurrentClip(Entity.ID);
		public float CurrentTime => InternalCalls.AnimationStateComponent_GetCurrentTime(Entity.ID);
		public float ClipDuration => InternalCalls.AnimationStateComponent_GetClipDuration(Entity.ID);
		public float NormalizedTime
		{
			get
			{
				float duration = ClipDuration;
				return duration > 0.0f ? System.Math.Min(System.Math.Max(CurrentTime / duration, 0.0f), 1.0f) : 0.0f; // net481 has no Math.Clamp
			}
		}
	}

	// Bones by name (issue #1559): IK and attachments take bone indices.
	public class SkeletonComponent : Component
	{
		/// <summary>The index of the bone called <paramref name="name"/>, or -1.</summary>
		public int GetBoneIndex(string name)
		{
			return InternalCalls.SkeletonComponent_GetBoneIndex(Entity.ID, name);
		}
	}

	// The LIVE Jolt body (issue #1559), merged with the generated authored-field
	// surface (BodyType, Mass, ...). Every call goes through the same native API
	// the Lua glue uses; a call that does nothing (no body yet, a static body, a
	// non-finite value) returns false and the engine logs why, once.
	public partial class Rigidbody3DComponent : Component
	{
		/// <summary>Linear impulse through the centre of mass, in N*s. Dynamic bodies only.</summary>
		public bool ApplyLinearImpulse(Vector3 impulse)
		{
			return InternalCalls.Rigidbody3DComponent_ApplyLinearImpulse(Entity.ID, ref impulse) == 0;
		}

		/// <summary>The body's velocity in m/s; a carried body reports the speed it is carried at.</summary>
		public Vector3 LinearVelocity
		{
			get
			{
				InternalCalls.Rigidbody3DComponent_GetLinearVelocity(Entity.ID, out Vector3 velocity);
				return velocity;
			}
			set
			{
				InternalCalls.Rigidbody3DComponent_SetLinearVelocity(Entity.ID, ref value);
			}
		}

		/// <summary>The body's angular velocity in rad/s.</summary>
		public Vector3 AngularVelocity
		{
			get
			{
				InternalCalls.Rigidbody3DComponent_GetAngularVelocity(Entity.ID, out Vector3 velocity);
				return velocity;
			}
			set
			{
				InternalCalls.Rigidbody3DComponent_SetAngularVelocity(Entity.ID, ref value);
			}
		}
	}

    public partial class AudioSourceComponent : Component
	{
		/// <summary>
		/// Distance v Gain curve
		/// <br/>None: No attenuation is calculated
		/// <br/>Inverse: Inverse curve (Realistic and most suitable for games)
		/// <br/>Linear: Linear attenuation
		/// <br/>Exponential: Exponential curve
		/// </summary>
		public enum AttenuationModelType
		{
			None = 0,
			Inverse,
			Linear,
			Exponential
		};

		/// <summary>
		/// Is the clip playing right now?
		/// </summary>
		/// <returns>Playing status</returns>
		public bool IsPlaying()
		{
			InternalCalls.AudioSourceComponent_IsPlaying(Entity.ID, out bool v);
			return v;
		}

		/// <summary>
		/// Plays the clip.
		/// </summary>
		public void Play()
		{
			InternalCalls.AudioSourceComponent_Play(Entity.ID);
		}

		/// <summary>
		/// 	Pauses playing the clip.
		/// </summary>
		public void Pause()
		{
			InternalCalls.AudioSourceComponent_Pause(Entity.ID);
		}

		/// <summary>
		/// Unpause the paused playback of this AudioSource.
		/// </summary>
		public void UnPause()
		{
			InternalCalls.AudioSourceComponent_UnPause(Entity.ID);
		}

		/// <summary>
		/// Stops playing the clip.
		/// </summary>
		public void Stop()
		{
			InternalCalls.AudioSourceComponent_Stop(Entity.ID);
		}
	}

	public partial class AudioSoundGraphComponent : Component
	{
		/// <summary>
		/// Is the sound graph currently producing audio?
		/// </summary>
		public bool IsPlaying()
		{
			InternalCalls.AudioSoundGraphComponent_IsPlaying(Entity.ID, out bool v);
			return v;
		}

		/// <summary>
		/// Starts (or restarts) the sound graph.
		/// </summary>
		public void Play()
		{
			InternalCalls.AudioSoundGraphComponent_Play(Entity.ID);
		}

		/// <summary>
		/// Stops the sound graph.
		/// </summary>
		public void Stop()
		{
			InternalCalls.AudioSoundGraphComponent_Stop(Entity.ID);
		}

		/// <summary>
		/// Pauses the sound graph. Call Play() to resume.
		/// </summary>
		public void Pause()
		{
			InternalCalls.AudioSoundGraphComponent_Pause(Entity.ID);
		}

		/// <summary>
		/// Sets a named float input parameter on the graph. Returns false when the graph has
		/// not yet been instantiated (e.g. PlayOnAwake was false and Play has not been called)
		/// or when the named parameter does not exist on the graph.
		/// </summary>
		public bool SetParameter(string name, float value)
		{
			return InternalCalls.AudioSoundGraphComponent_SetParameterFloat(Entity.ID, name, value);
		}

		/// <summary>
		/// Sets a named int input parameter on the graph.
		/// </summary>
		public bool SetParameter(string name, int value)
		{
			return InternalCalls.AudioSoundGraphComponent_SetParameterInt(Entity.ID, name, value);
		}

		/// <summary>
		/// Sets a named bool input parameter on the graph.
		/// </summary>
		public bool SetParameter(string name, bool value)
		{
			return InternalCalls.AudioSoundGraphComponent_SetParameterBool(Entity.ID, name, value);
		}
	}

	// ── UI Components ────────────────────────────────────────────────────
	// (Generated UI properties live in Components.Generated.cs; hand-written
	// asset/font helpers merge into the partial classes below.)
	public partial class UITextComponent : Component
	{
		/// <summary>The loaded font file path, or empty when none is loaded.</summary>
		public string FontPath
		{
			get => InternalCalls.UITextComponent_GetFont(Entity.ID);
			set => InternalCalls.UITextComponent_SetFont(Entity.ID, value);
		}

		/// <summary>Assign a font asset by path (engine-relative or project-asset-relative).
		/// Passing null or empty restores the engine default font.</summary>
		public bool SetFont(string fontPath) => InternalCalls.UITextComponent_SetFont(Entity.ID, fontPath);

		/// <summary>The canvas units this text takes at the size it is drawn, after the player's UI
		/// text scale. With a <paramref name="maxWidth"/> above 0 its lines break there, as they do
		/// when <c>WordWrap</c> is on and the rect is that wide.</summary>
		public Vector2 Measure(float maxWidth = 0)
		{
			InternalCalls.UITextComponent_Measure(Entity.ID, maxWidth, out Vector2 size);
			return size;
		}
	}

	/// <summary>What a panel's or button's <c>Outline</c> is cut to (docs/guides/ui-shapes.md).</summary>
	public enum UIOutline
	{
		Rounded = 0,
		Notched,
		Cut,
		ArrowRight,
		ArrowLeft,
		Pennant,
		Triangle,
		Diamond,
		Ellipse,
		Arc,
		Needle,
		Line,
		Arched,
		Gabled,
		Scalloped,
		Perforated,
		Torn,
		Tag
	}

	public partial class UIPanelComponent : Component
	{
		/// <summary>The handle of the background texture, or 0. Setting a handle that is not a
		/// texture asset changes nothing. <c>TextureTile</c> says how it is drawn.</summary>
		public ulong BackgroundTexture
		{
			get => InternalCalls.UIPanelComponent_GetBackgroundTexture(Entity.ID);
			set => InternalCalls.UIPanelComponent_SetBackgroundTexture(Entity.ID, value);
		}
	}

	public partial class LightProbeVolumeComponent : Component
	{
		public void Dirty()
		{
			InternalCalls.LightProbeVolumeComponent_Dirty(Entity.ID);
		}

		public int GetTotalProbeCount()
		{
			InternalCalls.LightProbeVolumeComponent_GetTotalProbeCount(Entity.ID, out int count);
			return count;
		}
	}

	/// <summary>
	/// Stub for the native WaterComponent. No scripting bindings yet.
	/// </summary>
	public class WaterComponent : Component
	{
	}

	/// <summary>
	/// Provides access to scene-level wind settings.
	/// Not a component — use the static members directly.
	/// </summary>
	public static class Wind
	{
		public static bool Enabled
		{
			get { InternalCalls.Scene_GetWindEnabled(out bool v); return v; }
			set => InternalCalls.Scene_SetWindEnabled(ref value);
		}

		public static Vector3 Direction
		{
			get { InternalCalls.Scene_GetWindDirection(out Vector3 v); return v; }
			set => InternalCalls.Scene_SetWindDirection(ref value);
		}

		public static float Speed
		{
			get { InternalCalls.Scene_GetWindSpeed(out float v); return v; }
			set => InternalCalls.Scene_SetWindSpeed(ref value);
		}

		public static float GustStrength
		{
			get { InternalCalls.Scene_GetWindGustStrength(out float v); return v; }
			set => InternalCalls.Scene_SetWindGustStrength(ref value);
		}

		public static float TurbulenceIntensity
		{
			get { InternalCalls.Scene_GetWindTurbulenceIntensity(out float v); return v; }
			set => InternalCalls.Scene_SetWindTurbulenceIntensity(ref value);
		}
	}

	public partial class StreamingVolumeComponent : Component
	{
		public bool IsLoaded
		{
			get
			{
				InternalCalls.StreamingVolumeComponent_GetIsLoaded(Entity.ID, out bool v);
				return v;
			}
		}
	}

	/// <summary>
	/// Provides access to scene-level streaming.
	/// Not a component — use the static members directly.
	/// </summary>
	public static class SceneStreaming
	{
		public static bool Enabled
		{
			get { InternalCalls.Scene_GetStreamingEnabled(out bool v); return v; }
			set => InternalCalls.Scene_SetStreamingEnabled(ref value);
		}

		public static void LoadRegion(ulong regionId)
		{
			InternalCalls.Scene_LoadRegion(regionId);
		}

		public static void UnloadRegion(ulong regionId)
		{
			InternalCalls.Scene_UnloadRegion(regionId);
		}
	}

	public class DialogueComponent : Component
	{
		public ulong DialogueTree
		{
			get => InternalCalls.DialogueComponent_GetDialogueTree(Entity.ID);
			set => InternalCalls.DialogueComponent_SetDialogueTree(Entity.ID, value);
		}

		public bool AutoTrigger
		{
			get => InternalCalls.DialogueComponent_GetAutoTrigger(Entity.ID);
			set => InternalCalls.DialogueComponent_SetAutoTrigger(Entity.ID, value);
		}

		public float TriggerRadius
		{
			get => InternalCalls.DialogueComponent_GetTriggerRadius(Entity.ID);
			set => InternalCalls.DialogueComponent_SetTriggerRadius(Entity.ID, value);
		}

		public bool TriggerOnce
		{
			get => InternalCalls.DialogueComponent_GetTriggerOnce(Entity.ID);
			set => InternalCalls.DialogueComponent_SetTriggerOnce(Entity.ID, value);
		}

		public bool HasTriggered
		{
			get => InternalCalls.DialogueComponent_GetHasTriggered(Entity.ID);
			set => InternalCalls.DialogueComponent_SetHasTriggered(Entity.ID, value);
		}

		public void StartDialogue()
			=> InternalCalls.DialogueComponent_StartDialogue(Entity.ID);

		public void AdvanceDialogue()
			=> InternalCalls.DialogueComponent_AdvanceDialogue(Entity.ID);

		public void SelectChoice(int choiceIndex)
			=> InternalCalls.DialogueComponent_SelectChoice(Entity.ID, choiceIndex);

		public bool IsActive
			=> InternalCalls.DialogueComponent_IsDialogueActive(Entity.ID);

		public void EndDialogue()
			=> InternalCalls.DialogueComponent_EndDialogue(Entity.ID);
	}

	public static class DialogueVariables
	{
		public static bool GetBool(string key, bool defaultValue = false)
			=> InternalCalls.DialogueVariables_GetBool(key, defaultValue);
		public static void SetBool(string key, bool value)
			=> InternalCalls.DialogueVariables_SetBool(key, value);
		public static int GetInt(string key, int defaultValue = 0)
			=> InternalCalls.DialogueVariables_GetInt(key, defaultValue);
		public static void SetInt(string key, int value)
			=> InternalCalls.DialogueVariables_SetInt(key, value);
		public static float GetFloat(string key, float defaultValue = 0f)
			=> InternalCalls.DialogueVariables_GetFloat(key, defaultValue);
		public static void SetFloat(string key, float value)
			=> InternalCalls.DialogueVariables_SetFloat(key, value);
		public static string GetString(string key, string defaultValue = "")
			=> InternalCalls.DialogueVariables_GetString(key, defaultValue);
		public static void SetString(string key, string value)
			=> InternalCalls.DialogueVariables_SetString(key, value);
		public static bool Has(string key)
			=> InternalCalls.DialogueVariables_Has(key);
		public static void Clear()
			=> InternalCalls.DialogueVariables_Clear();
	}

	public partial class MaterialComponent : Component
	{
		public ulong ShaderGraphHandle
		{
			get => InternalCalls.MaterialComponent_GetShaderGraphHandle(Entity.ID);
			set => InternalCalls.MaterialComponent_SetShaderGraphHandle(Entity.ID, value);
		}
	}

	// `partial` so this hand-written Regenerate() trigger merges with the generated
	// procedural-param property surface (Seed / Octaves / Frequency / RidgeBlend / …)
	// emitted by OloHeaderTool from the C++ OLO_PROPERTY annotations on TerrainComponent.
	// Setting a param only takes effect on the next regeneration; call Regenerate() after
	// changing seed/shaping to rebuild the height field at runtime (e.g. on a level
	// transition or to pick a fresh seed per run).
	public partial class TerrainComponent : Component
	{
		/// <summary>
		/// Re-run procedural generation using the current parameter values. Drops the
		/// cached terrain data so the next engine tick rebuilds the height field, chunks,
		/// and auto-material splatmap from the latest Seed / Octaves / shaping settings.
		/// </summary>
		public void Regenerate() => InternalCalls.TerrainComponent_Regenerate(Entity.ID);
	}

	// Scripted surface for InstancedMeshComponent. The C++ component holds the
	// authoritative mesh source and material refs (asset handles); scripts can't
	// reassign those today (mirrors how MeshComponent is exposed: properties +
	// behaviours only, no resource swaps from script). What scripts CAN do is
	// drive the per-instance placement at runtime — populate / clear instances
	// and read the current count for procedural placement systems written in C#.
	public class InstancedMeshComponent : Component
	{
		public int InstanceCount => InternalCalls.InstancedMeshComponent_GetInstanceCount(Entity.ID);

		// Append a single placement. `eulerRotation` is in radians. `color`
		// becomes the per-instance tint sent to shaders via InstanceData.Color;
		// pass Vector4(1,1,1,1) for no tint. `custom` is the per-instance free
		// float (e.g. wind sway phase, health-bar fill, hash for vegetation
		// variation). `instanceEntityID` is what editor picking returns when
		// this specific instance is clicked; -1 means "unselectable".
		public void AddInstance(Vector3 position, Vector3 eulerRotation, Vector3 scale,
			Vector4 color, float custom = 0.0f, int instanceEntityID = -1)
		{
			InternalCalls.InstancedMeshComponent_AddInstance(Entity.ID,
				ref position, ref eulerRotation, ref scale, ref color, custom, instanceEntityID);
		}

		public void AddInstance(Vector3 position) =>
			AddInstance(position, Vector3.Zero, new Vector3(1.0f, 1.0f, 1.0f), new Vector4(1.0f, 1.0f, 1.0f, 1.0f));

		public void ClearInstances() => InternalCalls.InstancedMeshComponent_ClearInstances(Entity.ID);

		/// <summary>Set an inline crowd member's clip and phase offset in cycles. Clip -1 inherits the owner's clip.</summary>
		public bool SetInstanceAnimation(int index, int clipIndex, float phase) =>
			InternalCalls.InstancedMeshComponent_SetInstanceAnimation(Entity.ID, index, clipIndex, phase);

		public bool CastShadows
		{
			get => InternalCalls.InstancedMeshComponent_GetCastShadows(Entity.ID);
			set => InternalCalls.InstancedMeshComponent_SetCastShadows(Entity.ID, value);
		}
	}

	public partial class NavAgentComponent : Component
	{
		public bool HasPath => InternalCalls.NavAgentComponent_HasPath(Entity.ID);

		// True when the current target cannot be reached (no path, or only a partial
		// path to the nearest reachable point). Poll this alongside HasPath: a partial
		// path reports HasPath == true forever without arriving, so HasPath alone spins.
		public bool IsTargetUnreachable => InternalCalls.NavAgentComponent_IsTargetUnreachable(Entity.ID);

		public void ClearTarget() => InternalCalls.NavAgentComponent_ClearTarget(Entity.ID);
	}

	public partial class UIWorldAnchorComponent : Component
	{
		public ulong TargetEntity
		{
			get => InternalCalls.UIWorldAnchorComponent_GetTargetEntity(Entity.ID);
			set => InternalCalls.UIWorldAnchorComponent_SetTargetEntity(Entity.ID, value);
		}
	}

	public class IKTargetComponent : Component
	{
		public bool AimIKEnabled
		{
			get => InternalCalls.IKTargetComponent_GetAimIKEnabled(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetAimIKEnabled(Entity.ID, value);
		}

		public uint AimBoneIndex
		{
			get => InternalCalls.IKTargetComponent_GetAimBoneIndex(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetAimBoneIndex(Entity.ID, value);
		}

		public Vector3 AimTarget
		{
			get
			{
				InternalCalls.IKTargetComponent_GetAimTarget(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetAimTarget(Entity.ID, ref value);
		}

		public Vector3 AimAxis
		{
			get
			{
				InternalCalls.IKTargetComponent_GetAimAxis(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetAimAxis(Entity.ID, ref value);
		}

		public Vector3 AimOffset
		{
			get
			{
				InternalCalls.IKTargetComponent_GetAimOffset(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetAimOffset(Entity.ID, ref value);
		}

		public Vector3 AimPoleVector
		{
			get
			{
				InternalCalls.IKTargetComponent_GetAimPoleVector(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetAimPoleVector(Entity.ID, ref value);
		}

		public uint AimChainLength
		{
			get => InternalCalls.IKTargetComponent_GetAimChainLength(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetAimChainLength(Entity.ID, value);
		}

		public float AimChainFactor
		{
			get => InternalCalls.IKTargetComponent_GetAimChainFactor(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetAimChainFactor(Entity.ID, value);
		}

		public ulong AimTargetEntity
		{
			get => InternalCalls.IKTargetComponent_GetAimTargetEntity(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetAimTargetEntity(Entity.ID, value);
		}

		public float AimWeight
		{
			get => InternalCalls.IKTargetComponent_GetAimWeight(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetAimWeight(Entity.ID, value);
		}

		public bool LimbIKEnabled
		{
			get => InternalCalls.IKTargetComponent_GetLimbIKEnabled(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetLimbIKEnabled(Entity.ID, value);
		}

		public uint LimbBoneIndex
		{
			get => InternalCalls.IKTargetComponent_GetLimbBoneIndex(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetLimbBoneIndex(Entity.ID, value);
		}

		public Vector3 LimbTarget
		{
			get
			{
				InternalCalls.IKTargetComponent_GetLimbTarget(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetLimbTarget(Entity.ID, ref value);
		}

		public uint LimbChainLength
		{
			get => InternalCalls.IKTargetComponent_GetLimbChainLength(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetLimbChainLength(Entity.ID, value);
		}

		public ulong LimbTargetEntity
		{
			get => InternalCalls.IKTargetComponent_GetLimbTargetEntity(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetLimbTargetEntity(Entity.ID, value);
		}

		public float LimbWeight
		{
			get => InternalCalls.IKTargetComponent_GetLimbWeight(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetLimbWeight(Entity.ID, value);
		}

		public bool ChainIKEnabled
		{
			get => InternalCalls.IKTargetComponent_GetChainIKEnabled(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainIKEnabled(Entity.ID, value);
		}

		public uint ChainBoneIndex
		{
			get => InternalCalls.IKTargetComponent_GetChainBoneIndex(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainBoneIndex(Entity.ID, value);
		}

		public Vector3 ChainTarget
		{
			get
			{
				InternalCalls.IKTargetComponent_GetChainTarget(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetChainTarget(Entity.ID, ref value);
		}

		public Vector3 ChainPoleVector
		{
			get
			{
				InternalCalls.IKTargetComponent_GetChainPoleVector(Entity.ID, out Vector3 v);
				return v;
			}
			set => InternalCalls.IKTargetComponent_SetChainPoleVector(Entity.ID, ref value);
		}

		public uint ChainLength
		{
			get => InternalCalls.IKTargetComponent_GetChainLength(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainLength(Entity.ID, value);
		}

		public uint ChainIterations
		{
			get => InternalCalls.IKTargetComponent_GetChainIterations(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainIterations(Entity.ID, value);
		}

		public float ChainTolerance
		{
			get => InternalCalls.IKTargetComponent_GetChainTolerance(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainTolerance(Entity.ID, value);
		}

		public float ChainWeight
		{
			get => InternalCalls.IKTargetComponent_GetChainWeight(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainWeight(Entity.ID, value);
		}

		public ulong ChainTargetEntity
		{
			get => InternalCalls.IKTargetComponent_GetChainTargetEntity(Entity.ID);
			set => InternalCalls.IKTargetComponent_SetChainTargetEntity(Entity.ID, value);
		}
	}

	public class AnimationGraphComponent : Component
	{
		public void SetFloat(string paramName, float value)
			=> InternalCalls.AnimationGraphComponent_SetFloat(Entity.ID, paramName, value);

		public void SetBool(string paramName, bool value)
			=> InternalCalls.AnimationGraphComponent_SetBool(Entity.ID, paramName, value);

		public void SetInt(string paramName, int value)
			=> InternalCalls.AnimationGraphComponent_SetInt(Entity.ID, paramName, value);

		public void SetTrigger(string paramName)
			=> InternalCalls.AnimationGraphComponent_SetTrigger(Entity.ID, paramName);

		public float GetFloat(string paramName)
			=> InternalCalls.AnimationGraphComponent_GetFloat(Entity.ID, paramName);

		public bool GetBool(string paramName)
			=> InternalCalls.AnimationGraphComponent_GetBool(Entity.ID, paramName);

		public int GetInt(string paramName)
			=> InternalCalls.AnimationGraphComponent_GetInt(Entity.ID, paramName);

		public string GetCurrentState(int layerIndex = 0)
			=> InternalCalls.AnimationGraphComponent_GetCurrentState(Entity.ID, layerIndex);
	}

	public class MorphTargetComponent : Component
	{
		public void SetWeight(string targetName, float weight)
			=> InternalCalls.MorphTargetComponent_SetWeight(Entity.ID, targetName, weight);

		public float GetWeight(string targetName)
			=> InternalCalls.MorphTargetComponent_GetWeight(Entity.ID, targetName);

		public void ResetAll()
			=> InternalCalls.MorphTargetComponent_ResetAll(Entity.ID);

		public int TargetCount => InternalCalls.MorphTargetComponent_GetTargetCount(Entity.ID);

		public void ApplyExpression(string expressionName, float blend = 1.0f)
			=> InternalCalls.MorphTargetComponent_ApplyExpression(Entity.ID, expressionName, blend);
	}

	public class BehaviorTreeComponent : Component
	{
		public void SetBlackboardBool(string key, bool value)
			=> InternalCalls.BehaviorTreeComponent_SetBlackboardBool(Entity.ID, key, value);

		public bool GetBlackboardBool(string key)
			=> InternalCalls.BehaviorTreeComponent_GetBlackboardBool(Entity.ID, key);

		public void SetBlackboardInt(string key, int value)
			=> InternalCalls.BehaviorTreeComponent_SetBlackboardInt(Entity.ID, key, value);

		public int GetBlackboardInt(string key)
			=> InternalCalls.BehaviorTreeComponent_GetBlackboardInt(Entity.ID, key);

		public void SetBlackboardFloat(string key, float value)
			=> InternalCalls.BehaviorTreeComponent_SetBlackboardFloat(Entity.ID, key, value);

		public float GetBlackboardFloat(string key)
			=> InternalCalls.BehaviorTreeComponent_GetBlackboardFloat(Entity.ID, key);

		public void SetBlackboardString(string key, string value)
			=> InternalCalls.BehaviorTreeComponent_SetBlackboardString(Entity.ID, key, value);

		public string GetBlackboardString(string key)
			=> InternalCalls.BehaviorTreeComponent_GetBlackboardString(Entity.ID, key);

		public void SetBlackboardVec3(string key, Vector3 value)
			=> InternalCalls.BehaviorTreeComponent_SetBlackboardVec3(Entity.ID, key, ref value);

		public Vector3 GetBlackboardVec3(string key)
		{
			InternalCalls.BehaviorTreeComponent_GetBlackboardVec3(Entity.ID, key, out Vector3 result);
			return result;
		}

		public void RemoveBlackboardKey(string key)
			=> InternalCalls.BehaviorTreeComponent_RemoveBlackboardKey(Entity.ID, key);

		public bool HasBlackboardKey(string key)
			=> InternalCalls.BehaviorTreeComponent_HasBlackboardKey(Entity.ID, key);

		public bool IsRunning => InternalCalls.BehaviorTreeComponent_IsRunning(Entity.ID);
	}

	public class StateMachineComponent : Component
	{
		public void SetBlackboardBool(string key, bool value)
			=> InternalCalls.StateMachineComponent_SetBlackboardBool(Entity.ID, key, value);

		public bool GetBlackboardBool(string key)
			=> InternalCalls.StateMachineComponent_GetBlackboardBool(Entity.ID, key);

		public void SetBlackboardInt(string key, int value)
			=> InternalCalls.StateMachineComponent_SetBlackboardInt(Entity.ID, key, value);

		public int GetBlackboardInt(string key)
			=> InternalCalls.StateMachineComponent_GetBlackboardInt(Entity.ID, key);

		public void SetBlackboardFloat(string key, float value)
			=> InternalCalls.StateMachineComponent_SetBlackboardFloat(Entity.ID, key, value);

		public float GetBlackboardFloat(string key)
			=> InternalCalls.StateMachineComponent_GetBlackboardFloat(Entity.ID, key);

		public void SetBlackboardString(string key, string value)
			=> InternalCalls.StateMachineComponent_SetBlackboardString(Entity.ID, key, value);

		public string GetBlackboardString(string key)
			=> InternalCalls.StateMachineComponent_GetBlackboardString(Entity.ID, key);

		public void SetBlackboardVec3(string key, Vector3 value)
			=> InternalCalls.StateMachineComponent_SetBlackboardVec3(Entity.ID, key, ref value);

		public Vector3 GetBlackboardVec3(string key)
		{
			InternalCalls.StateMachineComponent_GetBlackboardVec3(Entity.ID, key, out Vector3 result);
			return result;
		}

		public void RemoveBlackboardKey(string key)
			=> InternalCalls.StateMachineComponent_RemoveBlackboardKey(Entity.ID, key);

		public bool HasBlackboardKey(string key)
			=> InternalCalls.StateMachineComponent_HasBlackboardKey(Entity.ID, key);

		public string CurrentState => InternalCalls.StateMachineComponent_GetCurrentState(Entity.ID);

		public void ForceTransition(string stateId)
			=> InternalCalls.StateMachineComponent_ForceTransition(Entity.ID, stateId);
	}

	public class InventoryComponent : Component
	{
		public bool AddItem(string itemId, int count = 1)
		{
			if (string.IsNullOrWhiteSpace(itemId) || count <= 0) return false;
			return InternalCalls.InventoryComponent_AddItem(Entity.ID, itemId, count);
		}

		public bool RemoveItem(string itemId, int count = 1)
		{
			if (string.IsNullOrWhiteSpace(itemId) || count <= 0) return false;
			return InternalCalls.InventoryComponent_RemoveItem(Entity.ID, itemId, count);
		}

		public bool HasItem(string itemId, int count = 1)
		{
			if (string.IsNullOrWhiteSpace(itemId) || count <= 0) return false;
			return InternalCalls.InventoryComponent_HasItem(Entity.ID, itemId, count);
		}

		public int CountItem(string itemId)
		{
			if (string.IsNullOrWhiteSpace(itemId)) return 0;
			return InternalCalls.InventoryComponent_CountItem(Entity.ID, itemId);
		}

		public int Currency
		{
			get => InternalCalls.InventoryComponent_GetCurrency(Entity.ID);
			set => InternalCalls.InventoryComponent_SetCurrency(Entity.ID, value);
		}
	}

	public class ItemPickupComponent : Component { }
	public class ItemContainerComponent : Component { }

	public class QuestJournalComponent : Component
	{
		public bool AcceptQuest(string questId)
		{
			if (string.IsNullOrWhiteSpace(questId)) return false;
			return InternalCalls.QuestJournalComponent_AcceptQuest(Entity.ID, questId);
		}

		public bool AbandonQuest(string questId)
		{
			if (string.IsNullOrWhiteSpace(questId)) return false;
			return InternalCalls.QuestJournalComponent_AbandonQuest(Entity.ID, questId);
		}

		public bool CompleteQuest(string questId, string branchChoice = "")
		{
			if (string.IsNullOrWhiteSpace(questId)) return false;
			return InternalCalls.QuestJournalComponent_CompleteQuest(Entity.ID, questId, branchChoice ?? "");
		}

		public bool IsQuestActive(string questId)
		{
			if (string.IsNullOrWhiteSpace(questId)) return false;
			return InternalCalls.QuestJournalComponent_IsQuestActive(Entity.ID, questId);
		}

		public bool HasCompletedQuest(string questId)
		{
			if (string.IsNullOrWhiteSpace(questId)) return false;
			return InternalCalls.QuestJournalComponent_HasCompletedQuest(Entity.ID, questId);
		}

		public void IncrementObjective(string questId, string objectiveId, int amount = 1)
		{
			if (string.IsNullOrWhiteSpace(questId) || string.IsNullOrWhiteSpace(objectiveId)) return;
			if (amount <= 0) return;
			InternalCalls.QuestJournalComponent_IncrementObjective(Entity.ID, questId, objectiveId, amount);
		}

		public void NotifyKill(string targetTag)
		{
			if (string.IsNullOrWhiteSpace(targetTag)) return;
			InternalCalls.QuestJournalComponent_NotifyKill(Entity.ID, targetTag);
		}

		public void NotifyCollect(string itemId, int count = 1)
		{
			if (string.IsNullOrWhiteSpace(itemId)) return;
			if (count <= 0) return;
			InternalCalls.QuestJournalComponent_NotifyCollect(Entity.ID, itemId, count);
		}

		public void NotifyInteract(string interactableId)
		{
			if (string.IsNullOrWhiteSpace(interactableId)) return;
			InternalCalls.QuestJournalComponent_NotifyInteract(Entity.ID, interactableId);
		}

		public void NotifyReachLocation(string locationId)
		{
			if (string.IsNullOrWhiteSpace(locationId)) return;
			InternalCalls.QuestJournalComponent_NotifyReachLocation(Entity.ID, locationId);
		}

		public void SetPlayerLevel(int level)
		{
			InternalCalls.QuestJournalComponent_SetPlayerLevel(Entity.ID, level);
		}

		public int GetPlayerLevel()
		{
			return InternalCalls.QuestJournalComponent_GetPlayerLevel(Entity.ID);
		}

		public void SetReputation(string factionId, int value)
		{
			if (string.IsNullOrWhiteSpace(factionId)) return;
			InternalCalls.QuestJournalComponent_SetReputation(Entity.ID, factionId, value);
		}

		public int GetReputation(string factionId)
		{
			if (string.IsNullOrWhiteSpace(factionId)) return 0;
			return InternalCalls.QuestJournalComponent_GetReputation(Entity.ID, factionId);
		}

		public void SetItemCount(string itemId, int count)
		{
			if (string.IsNullOrWhiteSpace(itemId)) return;
			InternalCalls.QuestJournalComponent_SetItemCount(Entity.ID, itemId, count);
		}

		public int GetItemCount(string itemId)
		{
			if (string.IsNullOrWhiteSpace(itemId)) return 0;
			return InternalCalls.QuestJournalComponent_GetItemCount(Entity.ID, itemId);
		}

		public void SetStat(string statName, int value)
		{
			if (string.IsNullOrWhiteSpace(statName)) return;
			InternalCalls.QuestJournalComponent_SetStat(Entity.ID, statName, value);
		}

		public int GetStat(string statName)
		{
			if (string.IsNullOrWhiteSpace(statName)) return 0;
			return InternalCalls.QuestJournalComponent_GetStat(Entity.ID, statName);
		}

		public void SetPlayerClass(string className)
		{
			if (string.IsNullOrWhiteSpace(className)) return;
			InternalCalls.QuestJournalComponent_SetPlayerClass(Entity.ID, className);
		}

		public string GetPlayerClass()
		{
			return InternalCalls.QuestJournalComponent_GetPlayerClass(Entity.ID);
		}

		public void SetPlayerFaction(string factionName)
		{
			if (string.IsNullOrWhiteSpace(factionName)) return;
			InternalCalls.QuestJournalComponent_SetPlayerFaction(Entity.ID, factionName);
		}

		public string GetPlayerFaction()
		{
			return InternalCalls.QuestJournalComponent_GetPlayerFaction(Entity.ID);
		}
	}

	public class QuestGiverComponent : Component { }

	public class AbilityComponent : Component
	{
		public float GetAttribute(string name)
		{
			if (string.IsNullOrWhiteSpace(name)) return 0.0f;
			return InternalCalls.AbilityComponent_GetAttribute(Entity.ID, name);
		}

		public void SetAttribute(string name, float value)
		{
			if (string.IsNullOrWhiteSpace(name)) return;
			InternalCalls.AbilityComponent_SetAttribute(Entity.ID, name, value);
		}

		public float GetCurrentAttribute(string name)
		{
			if (string.IsNullOrWhiteSpace(name)) return 0.0f;
			return InternalCalls.AbilityComponent_GetCurrentAttribute(Entity.ID, name);
		}

		public bool TryActivateAbility(string abilityTag)
		{
			if (string.IsNullOrWhiteSpace(abilityTag)) return false;
			return InternalCalls.AbilityComponent_TryActivateAbility(Entity.ID, abilityTag);
		}

		public bool HasTag(string tag)
		{
			if (string.IsNullOrWhiteSpace(tag)) return false;
			return InternalCalls.AbilityComponent_HasTag(Entity.ID, tag);
		}

		public void AddTag(string tag)
		{
			if (string.IsNullOrWhiteSpace(tag)) return;
			InternalCalls.AbilityComponent_AddTag(Entity.ID, tag);
		}

		public void RemoveTag(string tag)
		{
			if (string.IsNullOrWhiteSpace(tag)) return;
			InternalCalls.AbilityComponent_RemoveTag(Entity.ID, tag);
		}

		/// <summary>
		/// Apply calculated damage from this entity to a target entity.
		/// Uses the DamageCalculation pipeline (attack power, crit, defense, resistance).
		/// Returns the final damage dealt after all calculations.
		/// </summary>
		public float ApplyDamageToTarget(ulong targetEntityID, float rawDamage, string damageType = null, bool isCritical = false)
		{
			return InternalCalls.AbilityComponent_ApplyDamageToTarget(Entity.ID, targetEntityID, rawDamage, string.IsNullOrWhiteSpace(damageType) ? "Physical" : damageType, isCritical);
		}

		/// <summary>
		/// Activate an ability on this entity (checks cooldowns/costs) but apply its effects to the target.
		/// </summary>
		public bool TryActivateAbilityOnTarget(string abilityTag, ulong targetEntityID)
		{
			if (string.IsNullOrWhiteSpace(abilityTag)) return false;
			return InternalCalls.AbilityComponent_TryActivateAbilityOnTarget(Entity.ID, abilityTag, targetEntityID);
		}
	}

	/// <summary>
	/// RPG character progression: XP, level, attribute/skill point pools and
	/// skill-tree unlocks. XP is queued via GrantExperience and resolved by the
	/// engine's Progression system tick (level-ups, point grants, stat growth).
	/// XPBounty / HealOnLevelUp properties live in the generated partial class.
	/// </summary>
	public partial class ProgressionComponent : Component
	{
		public void GrantExperience(int amount)
		{
			if (amount <= 0) return;
			InternalCalls.ProgressionComponent_GrantExperience(Entity.ID, amount);
		}

		public int Level => InternalCalls.ProgressionComponent_GetLevel(Entity.ID);

		public int XP => InternalCalls.ProgressionComponent_GetXP(Entity.ID);

		public int XPToNextLevel => InternalCalls.ProgressionComponent_GetXPToNextLevel(Entity.ID);

		public int MaxLevel => InternalCalls.ProgressionComponent_GetMaxLevel(Entity.ID);

		public int AttributePoints => InternalCalls.ProgressionComponent_GetAttributePoints(Entity.ID);

		public int SkillPoints => InternalCalls.ProgressionComponent_GetSkillPoints(Entity.ID);

		public bool SpendAttributePoint(string attribute, int count = 1)
		{
			if (string.IsNullOrWhiteSpace(attribute) || count <= 0) return false;
			return InternalCalls.ProgressionComponent_SpendAttributePoint(Entity.ID, attribute, count);
		}

		public bool RefundAttributePoint(string attribute, int count = 1)
		{
			if (string.IsNullOrWhiteSpace(attribute) || count <= 0) return false;
			return InternalCalls.ProgressionComponent_RefundAttributePoint(Entity.ID, attribute, count);
		}

		public int Respec()
		{
			return InternalCalls.ProgressionComponent_Respec(Entity.ID);
		}

		public bool UnlockSkillNode(string nodeId)
		{
			if (string.IsNullOrWhiteSpace(nodeId)) return false;
			return InternalCalls.ProgressionComponent_UnlockSkillNode(Entity.ID, nodeId);
		}

		public bool RefundSkillNode(string nodeId)
		{
			if (string.IsNullOrWhiteSpace(nodeId)) return false;
			return InternalCalls.ProgressionComponent_RefundSkillNode(Entity.ID, nodeId);
		}

		public int RespecSkills()
		{
			return InternalCalls.ProgressionComponent_RespecSkills(Entity.ID);
		}

		public bool CanUnlockSkillNode(string nodeId)
		{
			if (string.IsNullOrWhiteSpace(nodeId)) return false;
			return InternalCalls.ProgressionComponent_CanUnlockSkillNode(Entity.ID, nodeId);
		}

		public bool IsNodeUnlocked(string nodeId)
		{
			if (string.IsNullOrWhiteSpace(nodeId)) return false;
			return InternalCalls.ProgressionComponent_IsNodeUnlocked(Entity.ID, nodeId);
		}

		/// <summary>
		/// (Re)initialize this entity from a class definition. An empty classId
		/// re-initializes from the component's stored ClassID.
		/// </summary>
		public bool InitializeFromClass(string classId = "")
		{
			return InternalCalls.ProgressionComponent_InitializeFromClass(Entity.ID, classId ?? "");
		}

		public string ClassID => InternalCalls.ProgressionComponent_GetClassID(Entity.ID);
	}

}
