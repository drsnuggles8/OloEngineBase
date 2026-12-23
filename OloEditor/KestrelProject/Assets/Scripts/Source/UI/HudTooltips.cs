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

        public HudTooltip(string widget, string text, params string[] keys)
        {
            Widget = widget;
            Text = text;
            Keys = keys;
        }
    }

    internal static class HudTooltips
    {
        public static readonly HudTooltip Building = new HudTooltip("Build Readout", "1 - 9 another building   Esc cancels", "1 - 9", "Esc");
        public static readonly HudTooltip Lift = new HudTooltip("Build Readout",
            "L next lift type   [ and ] tower height   Backspace one step back\nShift+click fixes the top station, then pins towers   Esc cancels",
            "L", "[", "]", "Backspace", "Shift+click", "Esc");
        public static readonly HudTooltip Piste = new HudTooltip("Build Readout",
            "X next point   Shift+click moves it   Delete removes it   [ and ] width\nR rating   F2 name   Enter builds   Esc cancels",
            "X", "Shift+click", "Delete", "[", "]", "R", "F2", "Enter", "Esc");

        /// <summary>Every tooltip that names a key. Moving the camera has no control on the screen: its keys
        /// stand on the Keys page alone.</summary>
        public static readonly HudTooltip[] All = Collect();

        private static HudTooltip[] Collect()
        {
            var all = new List<HudTooltip>
            {
                Building, Lift, Piste,
                new HudTooltip("Undo Button", "Undo the last step   Ctrl+Z", "Ctrl+Z"),
                new HudTooltip("Redo Button", "Do it again   Ctrl+Y", "Ctrl+Y"),
                new HudTooltip("Dock Build", "Lifts, pistes and buildings\nL a lift   T a piste   1 - 9 a building\nCtrl+M puts the chosen building in the selected one's place",
                               "L", "T", "1 - 9", "Ctrl+M"),
                new HudTooltip("Speed Button 0", "Pause or go on   Space", "Space"),
                new HudTooltip("Route Close", "Let no more guests in   Ctrl+L", "Ctrl+L"),
                new HudTooltip("Route Test", "Run it without guests first   Ctrl+T", "Ctrl+T"),
                new HudTooltip("Route Open", "Let guests in   Ctrl+G", "Ctrl+G"),
                new HudTooltip("Route Remove", "Take it away   Ctrl+Delete", "Ctrl+Delete")
            };
            for (int speed = 1; speed < HudSpeed.Buttons; ++speed)
                all.Add(new HudTooltip($"Speed Button {speed}", $"Speed {speed}   - slower   = faster", "-", "="));
            for (int row = 0; row < KestrelHud.FeedRows; ++row)
                all.Add(new HudTooltip($"Feed Row {row}", "Click to go there   N opens the newest", "N"));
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

        private readonly List<(UIButtonComponent Button, HudTooltip Tip)> m_Buttons = new List<(UIButtonComponent, HudTooltip)>();
        private string m_On;
        private float m_Rested;

        public TooltipPointer(Func<string, Entity> find)
        {
            foreach (HudTooltip tip in HudTooltips.All)
                if (find(tip.Widget)?.GetComponent<UIButtonComponent>() is UIButtonComponent button)
                    m_Buttons.Add((button, tip));
        }

        /// <summary>Once per frame. <paramref name="tool"/> is the active tool's text while the pointer is on
        /// its line. Null: nothing to show.</summary>
        public string Update(float dt, string tool)
        {
            string widget = tool != null ? HudTooltips.Building.Widget : null, text = tool;
            foreach (var (button, tip) in m_Buttons)
            {
                if (widget != null)
                    break;
                // 1 hovered, 2 pressed.
                if (button.State != 1 && button.State != 2)
                    continue;
                widget = tip.Widget;
                text = tip.Text;
            }
            return Rest(dt, widget) ? text : null;
        }

        internal bool Rest(float dt, string widget)
        {
            m_Rested = widget != null && widget == m_On ? m_Rested + dt : 0;
            m_On = widget;
            return widget != null && m_Rested >= RestSeconds;
        }
    }
}
