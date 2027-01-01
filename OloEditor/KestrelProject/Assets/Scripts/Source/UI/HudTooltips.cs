using System;
using System.Collections.Generic;
using System.Text;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What a control does, and the keys that do it too (#2207). The pointer resting on the control
    /// shows it; the pause menu's Keys page lists every key (SettingsScreen::Keys).</summary>
    internal readonly struct HudTooltip
    {
        /// <summary>The scene's name of the control. "Build Readout" is the line a tool shows.</summary>
        public readonly string Widget;
        public readonly string Text;
        /// <summary>The keys the text names, as the Keys page writes them.</summary>
        public readonly string[] Keys;
        /// <summary>Optional canvas-to-parent ancestor names for rect hit-testing when the button is disabled.</summary>
        public readonly string[] Ancestors;

        public HudTooltip(string widget, string text, params string[] keys)
            : this(widget, text, keys, null)
        {
        }

        private HudTooltip(string widget, string text, string[] keys, string[] ancestors)
        {
            Widget = widget;
            Text = text;
            Keys = keys;
            Ancestors = ancestors;
        }

        public HudTooltip In(params string[] ancestors) => new HudTooltip(Widget, Text, Keys, ancestors);
    }

    internal static class HudTooltips
    {
        public static readonly HudTooltip Building = new HudTooltip("Build Readout", "1 - 9 another building   R / Shift+R turn   Esc cancels", "1 - 9", "R", "Esc");
        public static readonly HudTooltip Lift = new HudTooltip("Build Readout",
            "L next lift type   [ and ] tower height   Backspace one step back\nShift+click fixes the top station, then pins towers   Esc cancels",
            "L", "[", "]", "Backspace", "Shift+click", "Esc");
        public static readonly HudTooltip Piste = new HudTooltip("Build Readout",
            "Drag a point or a side of the piste   F finishes at the bottom station   Backspace takes the last point back\n" +
            "X next point   Shift+click moves it   Delete removes it   [ and ] width\nR difficulty   F2 name   Enter builds   Esc cancels",
            "F", "Backspace", "X", "Shift+click", "Delete", "[", "]", "R", "F2", "Enter", "Esc");

        public static readonly HudTooltip Signs = new HudTooltip("Build Readout",
            "Delete takes the sign away   R puts all signs back\nEsc leaves the sign where it was, then puts the tool away", "Delete", "R", "Esc");

        /// <summary>Every tooltip that names a key. Moving the camera has no control on the screen: its keys
        /// stand on the Keys page alone.</summary>
        public static readonly HudTooltip[] All = Collect();

        private static HudTooltip[] Collect()
        {
            var all = new List<HudTooltip>
            {
                Building, Lift, Piste, Signs,
                new HudTooltip("Undo Button", "Undo the last step   Ctrl+Z", "Ctrl+Z"),
                new HudTooltip("Redo Button", "Do it again   Ctrl+Y", "Ctrl+Y"),
                new HudTooltip("Dock Build", "Lifts, pistes and buildings\nL a lift   T a piste   1 - 9 a building\nCtrl+M puts the chosen building in the selected one's place",
                               "L", "T", "1 - 9", "Ctrl+M").In("Build Dock"),
                new HudTooltip("Feed Bell", "What happened before   N goes to the newest message", "N").In("HUD Feed"),
                new HudTooltip("Follow Button", "The camera goes with them   C   then through their eyes, or from behind\nMoving the camera ends it", "C").In("Follow Card"),
                new HudTooltip("Speed Button 0", "Pause or go on   Space", "Space").In("HUD Speed"),
                new HudTooltip("Route Close", "Let no more guests in   Ctrl+L", "Ctrl+L").In("Lift Panel", "Lift Panel Body"),
                new HudTooltip("Route Test", "Run it without guests first   Ctrl+T", "Ctrl+T").In("Lift Panel", "Lift Panel Body"),
                new HudTooltip("Route Open", "Let guests in   Ctrl+G", "Ctrl+G").In("Lift Panel", "Lift Panel Body"),
                new HudTooltip("Route Remove", "Take it away   Ctrl+Delete", "Ctrl+Delete").In("Lift Panel", "Lift Panel Body"),
                new HudTooltip("Lift Rename", "Give it another name\nEnter keeps it   Esc keeps the old one", "Enter", "Esc").In("Lift Panel"),
                new HudTooltip("Piste Toggle", "Ctrl+G opens it   Ctrl+L closes it", "Ctrl+G", "Ctrl+L").In("Lift Panel", "Lift Panel Body"),
                new HudTooltip("Piste Demolish", "Take it away   Ctrl+Delete", "Ctrl+Delete").In("Lift Panel")
            };
            for (int speed = 1; speed < HudSpeed.Buttons; ++speed)
                all.Add(new HudTooltip($"Speed Button {speed}", (SimSpeed)speed == SimSpeed.Watch ? "Watch, at the pace of life   - slower   = faster" : $"Speed {speed}   - slower   = faster", "-", "=").In("HUD Speed"));
            return all.ToArray();
        }

        /// <summary>For the native test that compares these with the Keys page: one key a line.</summary>
        public static string DescribeKeys()
        {
            var keys = new SortedSet<string>(StringComparer.Ordinal);
            foreach (HudTooltip tip in All)
                foreach (string key in tip.Keys)
                    keys.Add(key);
            var text = new StringBuilder();
            foreach (string key in keys)
                text.Append(key).Append('\n');
            return text.ToString();
        }
    }

    /// <summary>Which control the pointer has rested on long enough to say what it does.</summary>
    internal sealed class TooltipPointer
    {
        /// <summary>A pointer on its way elsewhere opens nothing.</summary>
        internal const float RestSeconds = 0.4f;

        private readonly List<(Entity Entity, UIButtonComponent Button, Entity[] Ancestors, HudTooltip Tip)> m_Buttons =
            new List<(Entity, UIButtonComponent, Entity[], HudTooltip)>();
        private string m_On;
        private float m_Rested;

        public TooltipPointer(Func<string, Entity> find)
        {
            foreach (HudTooltip tip in HudTooltips.All)
            {
                Entity entity = find(tip.Widget);
                if (entity?.GetComponent<UIButtonComponent>() is UIButtonComponent button)
                {
                    Entity[] ancestors = null;
                    if (tip.Ancestors != null && tip.Ancestors.Length > 0)
                    {
                        ancestors = new Entity[tip.Ancestors.Length];
                        for (int i = 0; i < tip.Ancestors.Length; ++i)
                            ancestors[i] = find(tip.Ancestors[i]);
                    }
                    m_Buttons.Add((entity, button, ancestors, tip));
                }
            }
        }

        /// <summary>Once per frame. <paramref name="tool"/> is the active tool's text while the pointer is on
        /// its line. Null: nothing to show.</summary>
        public string Update(float dt, string tool, Vector2 cursor, Vector2 viewport)
        {
            string widget = tool != null ? HudTooltips.Building.Widget : null, text = tool;
            // Check interactable hovered/pressed buttons first so an active control always takes precedence,
            // then fall back to rect hit-testing for disabled buttons (UIInputSystem skips hit-testing them).
            if (widget == null)
            {
                foreach (var (_, button, _, tip) in m_Buttons)
                {
                    if (button.State != 1 && button.State != 2)
                        continue;
                    widget = tip.Widget;
                    text = tip.Text;
                    break;
                }
            }
            if (widget == null)
            {
                foreach (var (entity, button, ancestors, tip) in m_Buttons)
                {
                    if (!IsHovered(button.State, button.Interactable, () => CanvasRect.Contains(entity, ancestors, cursor, viewport, KestrelStyle.CanvasSize)))
                        continue;
                    widget = tip.Widget;
                    text = tip.Text;
                    break;
                }
            }
            return Rest(dt, widget) ? text : null;
        }

        internal static bool IsHovered(int state, bool interactable, Func<bool> hitTest) =>
            state == 1 || state == 2 || (!interactable && hitTest());

        internal bool Rest(float dt, string widget)
        {
            m_Rested = widget != null && widget == m_On ? m_Rested + dt : 0;
            m_On = widget;
            return widget != null && m_Rested >= RestSeconds;
        }
    }
}
