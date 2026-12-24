using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// The player's KESTREL UI theme (#2071): UserSettings' Interface.Theme, per user, never in save
    /// games or the scene. The Settings screen's Interface tab changes it (#1759, #2207); the HUD reads it.
    /// </summary>
    public static class KestrelThemePreferences
    {
        /// <summary>The player's theme, or Glacier Instrument where none, or an unknown one, is chosen.</summary>
        public static KestrelThemeId Load() =>
            KestrelThemePresets.TryParseKey(PlayerSettings.UiTheme, out KestrelThemeId saved) ? saved : KestrelThemePresets.Default.Id;

        /// <summary>Moves each time the player's interface settings change: the HUD reads the theme again then.</summary>
        public static uint Revision => PlayerSettings.Revision;
    }
}
