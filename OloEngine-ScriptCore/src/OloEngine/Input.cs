namespace OloEngine
{
	// Named input contexts. Only one is active at a time; switching contexts swaps
	// which action map drives IsActionPressed/GetActionAxisValue. Mirrors the C++
	// OloEngine::InputContextType enum — keep the values in sync.
	public enum InputContext
	{
		Gameplay = 0,
		Menu = 1,
		Vehicle = 2,
		Custom = 3
	}

	// How the OS cursor behaves. Mirrors the C++ OloEngine::CursorMode enum.
	public enum CursorMode
	{
		Normal = 0, // visible, moves freely (pointing, petting, throwing)
		Hidden = 1, // hidden over the window, not locked
		Locked = 2  // hidden and locked: mouse-look
	}

	public class Input
	{
		public static bool IsKeyDown(KeyCode keycode)
		{
			return InternalCalls.Input_IsKeyDown(keycode);
		}

		/// <summary>True if the key went down during the current simulation step: since the
		/// previous step ended, not since this script last ran. Scripts run on the fixed step, so
		/// a tap between two steps still counts once and is never seen twice. The edge is global
		/// and clears when the step ends; a script that skipped that step does not see it later.
		/// A tap made while Play is paused (with no single step) is dropped.</summary>
		public static bool IsKeyJustPressed(KeyCode keycode)
		{
			return InternalCalls.Input_IsKeyJustPressed(keycode);
		}

		/// <summary>True if the key went up during the current simulation step, with the same
		/// rules as <see cref="IsKeyJustPressed"/>: global, cleared when the step ends, and
		/// dropped while Play is paused with no single step.</summary>
		public static bool IsKeyJustReleased(KeyCode keycode)
		{
			return InternalCalls.Input_IsKeyJustReleased(keycode);
		}

		/// <summary>Say that this script acted on this step's press of <paramref name="keycode"/>,
		/// so the game's front end around the scene leaves it alone: a panel that closes on
		/// Escape consumes it, and the pause menu then opens only on an Escape no panel used.
		/// Other scripts still see the press with <see cref="IsKeyJustPressed"/>.</summary>
		public static void ConsumeKeyPress(KeyCode keycode)
		{
			InternalCalls.Input_ConsumeKeyPress(keycode);
		}

		/// <summary>Ordered text entered since the last script tick, including
		/// repeats and the active keyboard layout. Backspace, Enter and Escape
		/// appear as U+0008, U+000D and U+001B in order. Up to 1024 codepoints.</summary>
		public static string GetTypedText() => InternalCalls.Input_GetTypedText() ?? string.Empty;

		public static Vector2 GetMousePosition()
		{
			InternalCalls.Input_GetMousePosition(out Vector2 position);
			return position;
		}

		public static bool IsMouseButtonDown(int button)
		{
			return InternalCalls.Input_IsMouseButtonDown(button);
		}

		public static Vector2 GetWindowSize()
		{
			InternalCalls.Input_GetWindowSize(out Vector2 size);
			return size;
		}

		/// <summary>The mouse wheel's motion this frame in notches; Y &gt; 0 is away from the user.</summary>
		public static Vector2 GetMouseScrollDelta()
		{
			InternalCalls.Input_GetMouseScrollDelta(out Vector2 delta);
			return delta;
		}

		/// <summary>Read the signed cumulative wheel position. Fixed-step consumers can subtract
		/// their previous reading to use each scroll event once even across skipped input frames.</summary>
		public static double GetMouseScrollYTotal() => InternalCalls.Input_GetMouseScrollYTotal();

		/// <summary>Show one of the game's own pointers until another is asked for. The game's front end
		/// says which picture each number has (GamePointer::SetPictures); without one, and over the
		/// editor's own panels, this changes nothing.</summary>
		public static void ShowPointer(int shape) => InternalCalls.Input_ShowPointer(shape);

		public static void SetCursorMode(CursorMode mode)
		{
			InternalCalls.Input_SetCursorMode((int)mode);
		}

		public static CursorMode GetCursorMode()
		{
			return (CursorMode)InternalCalls.Input_GetCursorMode();
		}

		public static bool IsActionPressed(string actionName)
		{
			return InternalCalls.Input_IsActionPressed(actionName);
		}

		public static bool IsActionJustPressed(string actionName)
		{
			return InternalCalls.Input_IsActionJustPressed(actionName);
		}

		public static bool IsActionJustReleased(string actionName)
		{
			return InternalCalls.Input_IsActionJustReleased(actionName);
		}

		public static float GetActionAxisValue(string actionName)
		{
			return InternalCalls.Input_GetActionAxisValue(actionName);
		}

		// Hard switch of the active action-map context. A key held across the switch
		// does not register as "just pressed" in the newly-activated context.
		public static void SetInputContext(InputContext context)
		{
			InternalCalls.Input_SetInputContext((int)context);
		}

		public static InputContext GetInputContext()
		{
			return (InputContext)InternalCalls.Input_GetInputContext();
		}

		// Push a context onto the stack (e.g. a menu over gameplay), making it active.
		public static void PushInputContext(InputContext context)
		{
			InternalCalls.Input_PushInputContext((int)context);
		}

		// Pop the active context, restoring the one beneath. Returns false if only the
		// base context remains (it is never popped).
		public static bool PopInputContext()
		{
			return InternalCalls.Input_PopInputContext();
		}

		public static int GetInputContextDepth()
		{
			return InternalCalls.Input_GetInputContextDepth();
		}

		// --- Gamepad ---

		public static bool IsGamepadButtonPressed(GamepadButton button, int gamepadIndex = 0)
		{
			return InternalCalls.Input_IsGamepadButtonPressed((byte)button, gamepadIndex);
		}

		public static bool IsGamepadButtonJustPressed(GamepadButton button, int gamepadIndex = 0)
		{
			return InternalCalls.Input_IsGamepadButtonJustPressed((byte)button, gamepadIndex);
		}

		public static bool IsGamepadButtonJustReleased(GamepadButton button, int gamepadIndex = 0)
		{
			return InternalCalls.Input_IsGamepadButtonJustReleased((byte)button, gamepadIndex);
		}

		public static float GetGamepadAxis(GamepadAxis axis, int gamepadIndex = 0)
		{
			return InternalCalls.Input_GetGamepadAxis((byte)axis, gamepadIndex);
		}

		public static Vector2 GetGamepadLeftStick(int gamepadIndex = 0)
		{
			InternalCalls.Input_GetGamepadLeftStick(gamepadIndex, out Vector2 stick);
			return stick;
		}

		public static Vector2 GetGamepadRightStick(int gamepadIndex = 0)
		{
			InternalCalls.Input_GetGamepadRightStick(gamepadIndex, out Vector2 stick);
			return stick;
		}

		public static bool IsGamepadConnected(int gamepadIndex = 0)
		{
			return InternalCalls.Input_IsGamepadConnected(gamepadIndex);
		}

		public static int GetGamepadConnectedCount()
		{
			return InternalCalls.Input_GetGamepadConnectedCount();
		}
	}
}
