using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Names_GetRevision();
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Names_GetGiven(ulong record);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Names_GetCanUndo();
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Names_GetUndo(ulong selected);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Names_GetRedo();
    }

    /// <summary>The names the player gives lifts, pistes and buildings (#2286, Kestrel/Names/KestrelNames.h).</summary>
    internal static class GivenNames
    {
        // Names::RenameCommand, field for field (136 bytes).
        [StructLayout(LayoutKind.Sequential)]
        private struct Payload
        {
            public ulong Record;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 128)]
            public byte[] Name;
        }

        /// <summary>Moves with every renaming.</summary>
        public static ulong Revision => InternalCalls.Names_GetRevision();

        /// <summary>The player's name for a record, or the game's own.</summary>
        public static string Of(ulong record, string own) => (record != 0 ? InternalCalls.Names_GetGiven(record) : null) ?? own;

        /// <param name="name">At most 32 characters, as NameField takes them: they fit the command.</param>
        public static CommandReceipt Rename(ulong record, string name)
        {
            var payload = new Payload { Record = record, Name = new byte[128] };
            Encoding.UTF8.GetBytes(name, 0, name.Length, payload.Name, 0);
            return GameCommands.Submit("Kestrel.Rename", payload);
        }

        public static CommandReceipt Undo(ulong record) => GameCommands.Submit("Kestrel.UndoRename", record);
        public static CommandReceipt Redo(ulong record) => GameCommands.Submit("Kestrel.RedoRename", record);
    }
}

namespace Kestrel.UI
{
    /// <summary>Whether a field of the HUD takes what is typed, so that no key means anything else.</summary>
    internal static class HudKeyboard
    {
        public static bool IsTaken => AmountField.HasKeyboard || NameField.HasKeyboard;
    }

    /// <summary>The name in the title of the selection's panel (#2286): a click on it or on its pencil takes the keyboard,
    /// Enter or a click elsewhere keeps what was typed, Esc the old name. The old name stands there, faint, until
    /// something is typed; Backspace takes it up to change it. "&lt;name&gt;" is the button behind the title and
    /// "&lt;name&gt; Icon" its pencil.</summary>
    internal sealed class NameField
    {
        // Held for the rest of the tick the field closed in and the next one: the build tools may
        // read the same Enter after the HUD did.
        private static NameField s_Typing;
        private static int s_Release;
        // The new name is drawn at once; the game has it a tick or two later.
        private const int MostSentFrames = 30;

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Entity;
        private readonly UIButtonComponent m_Button;
        private readonly UIImageComponent m_Pencil;
        private readonly ButtonClick m_Click;
        private string m_Input = "", m_Sent;
        private bool m_Untouched, m_HeldUnseen, m_WasHidden;
        private ulong m_Subject;
        private int m_SentFrames;
        private (bool, string, string) m_Seen;

        public static bool HasKeyboard => s_Typing != null || s_Release > 0;

        public NameField(Func<string, Entity> find, WidgetVisibility visibility, string name)
        {
            m_Visibility = visibility;
            m_Entity = find(name);
            m_Button = m_Entity?.GetComponent<UIButtonComponent>();
            m_Pencil = find(name + " Icon")?.GetComponent<UIImageComponent>();
            m_Click = new ButtonClick(m_Entity);
            // A field of the game before a load is gone, and must not keep the keyboard.
            s_Typing = null;
            s_Release = 0;
        }

        public bool IsTyping => s_Typing == this;

        /// <summary>Once per frame, before Update.</summary>
        public static void Tick() => s_Release = Math.Max(0, s_Release - 1);

        /// <summary>Lets go of the keyboard and forgets what was typed; true when it had it.</summary>
        public bool Cancel()
        {
            if (!IsTyping)
                return false;
            Leave();
            return true;
        }

        private void Leave()
        {
            m_Input = "";
            s_Typing = null;
            s_Release = 2;
        }

        /// <summary>Takes the keyboard for the name of <paramref name="subject"/>.</summary>
        internal void Begin(ulong subject)
        {
            s_Typing = this;
            m_Subject = subject;
            m_Input = "";
            m_Untouched = true;
            m_Sent = null;
            Input.GetTypedText(); // what was typed before belongs to nobody
        }

        /// <summary>Once per frame. The new name when the player has finished one, else null.</summary>
        /// <param name="subject">The selected thing, or 0 for none that can be renamed.</param>
        public string Update(ulong subject, string current)
        {
            bool clicked = m_Click.Poll();
            if (m_Sent != null && (subject != m_Subject || current == m_Sent || --m_SentFrames <= 0))
                m_Sent = null;
            if (IsTyping && subject != m_Subject)
                Leave(); // it is gone, or something else is selected
            if (subject == 0)
                return null;
            if (clicked && !IsTyping && !InterfaceState.Hidden)
            {
                Begin(subject);
                return null;
            }
            if (!IsTyping)
                return null;
            // Nobody sees what they would type (#2347): the field waits as it is, and a mouse button that is still
            // down when it is seen again is no click beside it.
            // Nor is one that went down since the last look at the hidden field.
            m_HeldUnseen = Input.IsMouseButtonDown(0) && (m_HeldUnseen || m_WasHidden || InterfaceState.Hidden);
            m_WasHidden = InterfaceState.Hidden;
            if (InterfaceState.Hidden)
                return null;
            m_Input = Apply(m_Input, current, Input.GetTypedText(), ref m_Untouched, out char finish);
            if (finish == '\u001b')
            {
                Leave();
                return null;
            }
            bool elsewhere = Input.IsMouseButtonDown(0) && !m_HeldUnseen && m_Button != null && m_Button.State != 1 && m_Button.State != 2;
            if (finish != '\r' && !elsewhere)
                return null;
            string name = Accepted(m_Input, current);
            Leave();
            m_Sent = name;
            m_SentFrames = MostSentFrames;
            return name;
        }

        /// <summary>Forgets a name the game did not take.</summary>
        public void Refused() => m_Sent = null;

        internal static string Apply(string text, string current, string typed, ref bool untouched, out char finish)
        {
            if (untouched && !string.IsNullOrEmpty(typed))
            {
                untouched = false;
                if (typed[0] == '\b')
                    text = current ?? "";
            }
            return TrailTool.ApplyNameInput(text, typed, out finish);
        }

        /// <summary>What was typed as a name, or null when the old one stays.</summary>
        internal static string Accepted(string typed, string current)
        {
            string name = typed.Trim();
            return name.Length == 0 || name == current ? null : name;
        }

        /// <summary>The title for a thing called <paramref name="current"/>.</summary>
        public string Shown(ulong subject, string current) =>
            subject == 0 || subject != m_Subject ? current : IsTyping ? m_Input.Length > 0 ? m_Input + "_" : current : m_Sent ?? current;

        /// <summary>True once after anything that Shown and Place draw has changed.</summary>
        public bool TakeChange()
        {
            var now = (IsTyping, m_Input, m_Sent);
            if (now.Equals(m_Seen))
                return false;
            m_Seen = now;
            return true;
        }

        private static float Side(UITextComponent title) => KestrelChrome.RenderedFontSize(title.FontSize) * 0.8f;
        private static float Gap => KestrelChrome.Px(7);
        private static float Edge => KestrelChrome.Px(5);

        /// <summary>The room the pencil needs beside the title.</summary>
        public float Reserve(ulong subject, UITextComponent title) => subject == 0 || title == null || m_Entity == null ? 0 : Gap + Side(title) + Edge;

        /// <summary>Puts the button behind the title, once PanelFrame.Head has placed that.</summary>
        public void Place(ulong subject, UITextComponent title)
        {
            UIRectTransformComponent rect = title?.Entity?.GetComponent<UIRectTransformComponent>();
            m_Visibility.SetShown(m_Entity, subject != 0 && rect != null);
            if (rect == null || m_Button == null)
                return;
            KestrelChrome.PlateTitle(title);
            if (subject == 0)
                return;
            Vector2 at = rect.AnchoredPosition, size = rect.SizeDelta;
            float side = Side(title), edge = Edge, words = Math.Min(size.X, UiText.Measure(title, size.X).X), line = Math.Min(size.Y, UiText.Line(title));
            float width = IsTyping ? size.X + Reserve(subject, title) - edge : words + Gap + side;
            m_Visibility.Place(m_Entity, new Vector2(at.X - edge, at.Y), new Vector2(width + 2 * edge, size.Y));
            m_Visibility.SetShown(m_Pencil?.Entity, !IsTyping);
            m_Visibility.Place(m_Pencil?.Entity, new Vector2(edge + words + Gap, (line - side) * 0.5f), new Vector2(side, side));
            if (IsTyping)
            {
                KestrelChrome.Field(m_Button, null, typing: true);
                // Lines stand close above and below the title: a thinner frame, within the height of its words.
                m_Button.BorderWidth = KestrelChrome.Px(2);
                Vector4 ink = KestrelChrome.InkOver(KestrelStyle.Text, m_Button.NormalColor);
                title.Color = m_Input.Length > 0 ? ink : new Vector4(ink.X, ink.Y, ink.Z, 0.5f);
                return;
            }
            KestrelChrome.Clear(m_Button);
            Vector4 pencil = title.Color;
            KestrelChrome.Icon(m_Pencil, "pencil", new Vector4(pencil.X, pencil.Y, pencil.Z, 0.75f));
        }
    }
}
