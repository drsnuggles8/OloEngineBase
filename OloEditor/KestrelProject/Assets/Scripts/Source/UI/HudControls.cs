using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>On or off, in words and with a knob that lies on the side of the word (#2288). The scene names its
    /// parts after it: "&lt;name&gt; Knob" and "&lt;name&gt; State".</summary>
    internal sealed class SwitchControl
    {
        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Entity, m_Knob;
        private readonly UIButtonComponent m_Button;
        private readonly UITextComponent m_State;
        private readonly ButtonClick m_Click;

        public SwitchControl(Func<string, Entity> find, WidgetVisibility visibility, string name)
        {
            m_Visibility = visibility;
            m_Entity = find(name);
            m_Button = m_Entity?.GetComponent<UIButtonComponent>();
            m_Knob = find(name + " Knob");
            m_State = find(name + " State")?.GetComponent<UITextComponent>();
            m_Click = new ButtonClick(m_Entity);
        }

        public bool Poll() => m_Click.Poll();

        public void Show(bool shown) => m_Visibility.SetShown(m_Entity, shown);

        public static float Height => KestrelChrome.Px(34) * UiText.Growth;
        public float Width => Height + UiText.Width(m_State) + KestrelChrome.Px(20);

        public void Set(bool on)
        {
            if (m_State != null && m_State.Text != (on ? "On" : "Off"))
                m_State.Text = on ? "On" : "Off";
            KestrelChrome.Switch(m_Button, m_Knob?.GetComponent<UIPanelComponent>(), m_State, on);
        }

        /// <summary>Puts it at its right edge; the width is that of the longer word.</summary>
        public void Place(float right, float y, float width, bool on)
        {
            float height = Height, knob = height * 0.76f, edge = (height - knob) * 0.5f, word = width - height;
            m_Visibility.Place(m_Entity, new Vector2(right - width, y), new Vector2(width, height));
            m_Visibility.Place(m_Knob, new Vector2(on ? width - edge - knob : edge, edge), new Vector2(knob, knob));
            m_Visibility.Place(m_State?.Entity, new Vector2(on ? edge : height - edge, 0), new Vector2(word, height));
        }
    }

    /// <summary>A box that is ticked or not, and its words, which can be pressed too: "&lt;name&gt; Tick" and
    /// "&lt;name&gt; Label".</summary>
    internal sealed class CheckControl
    {
        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Entity, m_Box;
        private readonly UIImageComponent m_Tick;
        private readonly UITextComponent m_Label;
        private readonly ButtonClick m_Click;

        public CheckControl(Func<string, Entity> find, WidgetVisibility visibility, string name)
        {
            m_Visibility = visibility;
            m_Entity = find(name);
            m_Box = find(name + " Box");
            m_Tick = find(name + " Tick")?.GetComponent<UIImageComponent>();
            m_Label = find(name + " Label")?.GetComponent<UITextComponent>();
            m_Click = new ButtonClick(m_Entity);
        }

        public bool Poll() => m_Click.Poll();

        public void Show(bool shown) => m_Visibility.SetShown(m_Entity, shown);

        public void ApplyStyle()
        {
            KestrelChrome.Bare(m_Entity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_Label, muted: false);
        }

        public void Set(bool on, string words)
        {
            if (m_Label != null && m_Label.Text != words)
                m_Label.Text = words;
            KestrelChrome.CheckBox(m_Box?.GetComponent<UIPanelComponent>(), m_Tick, on);
        }

        private static float Side => KestrelChrome.Px(25) * UiText.Growth;
        private static float Gap => KestrelChrome.Px(10);

        /// <summary>The width with its words on one line.</summary>
        public float Width => Side + Gap + UiText.Width(m_Label);

        /// <summary>Places it and returns its height; the words wrap within <paramref name="width"/>.</summary>
        public float Place(float x, float y, float width)
        {
            float side = Side, room = Math.Max(side, width - side - Gap), words = UiText.Wrap(m_Label, room), height = Math.Max(side, words);
            m_Visibility.Place(m_Entity, new Vector2(x, y), new Vector2(width, height));
            m_Visibility.Place(m_Box, new Vector2(0, (height - side) * 0.5f), new Vector2(side, side));
            m_Visibility.Place(m_Tick?.Entity, new Vector2(side * 0.15f, side * 0.15f), new Vector2(side * 0.7f, side * 0.7f));
            m_Visibility.Place(m_Label?.Entity, new Vector2(side + Gap, 0), new Vector2(room, height));
            return height;
        }
    }

    /// <summary>An amount of money the player types: a click takes the keyboard, Enter or a click elsewhere keeps
    /// what stands there, Esc brings the old one back. "&lt;name&gt; Text" is its number.</summary>
    internal sealed class AmountField
    {
        private const int MostDigits = 8;
        // The one that has the keyboard, and for how many more ticks it keeps the others off it: the build tools may
        // read the same Enter after the HUD did.
        private static AmountField s_Typing;
        private static int s_Release;

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Entity;
        private readonly UIButtonComponent m_Button;
        private readonly UITextComponent m_Text;
        private readonly ButtonClick m_Click;
        private string m_Input;
        private bool m_HeldUnseen, m_WasHidden;

        /// <summary>Whether digits are being typed, so that no key means anything else.</summary>
        public static bool HasKeyboard => s_Typing != null || s_Release > 0;

        public AmountField(Func<string, Entity> find, WidgetVisibility visibility, string name)
        {
            m_Visibility = visibility;
            m_Entity = find(name);
            m_Button = m_Entity?.GetComponent<UIButtonComponent>();
            m_Text = find(name + " Text")?.GetComponent<UITextComponent>();
            m_Click = new ButtonClick(m_Entity);
            // A field of the game before a load is gone, and must not keep the keyboard.
            s_Typing = null;
            s_Release = 0;
        }

        public bool IsTyping => s_Typing == this;

        /// <summary>Once per frame for all of them, before their Update.</summary>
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
            m_Input = null;
            s_Typing = null;
            s_Release = 2;
        }

        /// <summary>Once per frame. The amount in the ledger's hundredths when the player has finished one.</summary>
        public long? Update(bool available)
        {
            bool clicked = m_Click.Poll();
            if (!available)
            {
                Cancel();
                return null;
            }
            if (clicked && !IsTyping)
            {
                s_Typing?.Leave();
                s_Typing = this;
                m_Input = "";
                Input.GetTypedText(); // what was typed before belongs to nobody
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
            m_Input = Apply(m_Input, Input.GetTypedText(), out char finish);
            bool elsewhere = Input.IsMouseButtonDown(0) && !m_HeldUnseen && m_Button != null && m_Button.State != 1 && m_Button.State != 2;
            if (finish == '\u001b')
            {
                Leave();
                return null;
            }
            if (finish != '\r' && !elsewhere)
                return null;
            long? amount = Amount(m_Input);
            Leave();
            return amount;
        }

        internal static string Apply(string text, string typed, out char finish)
        {
            finish = '\0';
            foreach (char next in typed ?? "")
            {
                if (next == '\r' || next == '\n' || next == '\u001b')
                {
                    finish = next == '\n' ? '\r' : next;
                    break;
                }
                if (next == '\b')
                    text = text.Length > 0 ? text.Substring(0, text.Length - 1) : text;
                else if (next >= '0' && next <= '9' && text.Length < MostDigits)
                    text += next;
            }
            return text;
        }

        internal static long? Amount(string typed) => long.TryParse(typed, out long whole) ? whole * 100 : (long?)null;

        private string Shown(long amount) => IsTyping ? (Amount(m_Input) is long typed ? KestrelMoney.FormatMoney(typed) : "") + "_" : KestrelMoney.FormatMoney(amount);

        public void Set(long amount)
        {
            string shown = Shown(amount);
            if (m_Text != null && m_Text.Text != shown)
                m_Text.Text = shown;
            KestrelChrome.Field(m_Button, m_Text, IsTyping);
        }

        public float Width => Math.Max(KestrelChrome.Px(74) * UiText.Growth, UiText.Width(m_Text) + KestrelChrome.Px(22));
        public float Height => UiText.Line(m_Text) + KestrelChrome.Px(6);

        public void Place(float x, float y, float width)
        {
            m_Visibility.Place(m_Entity, new Vector2(x, y), new Vector2(width, Height));
            m_Visibility.Place(m_Text?.Entity, Vector2.Zero, new Vector2(width, Height));
        }
    }

    /// <summary>What a press on a crew row asks for.</summary>
    internal enum CrewStep
    {
        None,
        Fewer,
        More,
        Automatic
    }

    /// <summary>How many people work somewhere: one fewer, one more, or as many as are needed. The parts:
    /// "&lt;name&gt; Name", "Note", "Fewer", "More", "Automatic" and the labels of the buttons.</summary>
    internal sealed class CrewRow
    {
        private readonly WidgetVisibility m_Visibility;
        private readonly UITextComponent m_Name, m_Note, m_AutomaticLabel;
        private readonly Entity m_Fewer, m_More, m_Automatic;
        private readonly UIImageComponent m_FewerIcon, m_MoreIcon;
        private readonly ButtonClick m_FewerClick, m_MoreClick, m_AutomaticClick;
        private bool m_IsAutomatic;

        public CrewRow(Func<string, Entity> find, WidgetVisibility visibility, string name)
        {
            m_Visibility = visibility;
            UITextComponent Text(string part) => find($"{name} {part}")?.GetComponent<UITextComponent>();
            m_Name = Text("Name");
            m_Note = Text("Note");
            m_Fewer = find(name + " Fewer");
            m_More = find(name + " More");
            m_Automatic = find(name + " Automatic");
            m_FewerIcon = find(name + " Fewer Icon")?.GetComponent<UIImageComponent>();
            m_MoreIcon = find(name + " More Icon")?.GetComponent<UIImageComponent>();
            m_AutomaticLabel = Text("Automatic Label");
            m_FewerClick = new ButtonClick(m_Fewer);
            m_MoreClick = new ButtonClick(m_More);
            m_AutomaticClick = new ButtonClick(m_Automatic);
            if (m_AutomaticLabel != null)
                m_AutomaticLabel.Text = "As many as needed";
        }

        public CrewStep Poll()
        {
            bool fewer = m_FewerClick.Poll(), more = m_MoreClick.Poll(), automatic = m_AutomaticClick.Poll();
            return fewer ? CrewStep.Fewer : more ? CrewStep.More : automatic && !m_IsAutomatic ? CrewStep.Automatic : CrewStep.None;
        }

        public void Show(bool shown)
        {
            foreach (Entity part in new[] { m_Name?.Entity, m_Note?.Entity, m_Fewer, m_More })
                m_Visibility.SetShown(part, shown);
            m_Visibility.SetShown(m_Automatic, shown && !m_IsAutomatic);
        }

        public void ApplyStyle()
        {
            KestrelChrome.Strong(m_Name);
            KestrelChrome.Small(m_Note);
            foreach (var (button, icon, sign) in new[] { (m_Fewer, m_FewerIcon, "minus"), (m_More, m_MoreIcon, "plus") })
            {
                KestrelChrome.IconButton(button?.GetComponent<UIButtonComponent>());
                KestrelChrome.Icon(icon, sign, KestrelChrome.KnobInk);
            }
            KestrelChrome.Control(m_Automatic?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_AutomaticLabel, muted: false);
        }

        /// <summary>Shows and places the row; returns its height.</summary>
        public float Place(string name, string note, bool automatic, bool canBeFewer, bool canBeMore, float x, float y, float width)
        {
            m_IsAutomatic = automatic;
            Show(true);
            SetText(m_Name, name);
            SetText(m_Note, note);
            foreach (var (entity, can) in new[] { (m_Fewer, canBeFewer), (m_More, canBeMore) })
            {
                var button = entity?.GetComponent<UIButtonComponent>();
                if (button == null || button.Interactable == can)
                    continue;
                button.Interactable = can;
                KestrelChrome.IconButton(button);
            }
            float side = KestrelChrome.Px(38) * UiText.Growth, gap = KestrelChrome.Px(8), icon = side * 0.5f;
            float room = width - 2 * side - 2 * gap, head = UiText.Wrap(m_Name, room), words = UiText.Wrap(m_Note, room), height = Math.Max(side, head + words);
            m_Visibility.Place(m_Name?.Entity, new Vector2(x, y), new Vector2(room, head));
            m_Visibility.Place(m_Note?.Entity, new Vector2(x, y + head), new Vector2(room, words));
            m_Visibility.Place(m_Fewer, new Vector2(x + width - 2 * side - gap, y + (height - side) * 0.5f), new Vector2(side, side));
            m_Visibility.Place(m_More, new Vector2(x + width - side, y + (height - side) * 0.5f), new Vector2(side, side));
            foreach (UIImageComponent sign in new[] { m_FewerIcon, m_MoreIcon })
                m_Visibility.Place(sign?.Entity, new Vector2((side - icon) * 0.5f, (side - icon) * 0.5f), new Vector2(icon, icon));
            if (automatic)
                return height;
            float line = UiText.Line(m_AutomaticLabel) + KestrelChrome.Px(12), wide = Math.Min(width, UiText.Width(m_AutomaticLabel) + KestrelChrome.Px(30));
            m_Visibility.Place(m_Automatic, new Vector2(x, y + height + KestrelChrome.Px(5)), new Vector2(wide, line));
            m_Visibility.Place(m_AutomaticLabel?.Entity, Vector2.Zero, new Vector2(wide, line));
            return height + KestrelChrome.Px(5) + line;
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
