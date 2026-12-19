using System;
using System.IO;
using System.Text;

namespace Kestrel.UI
{
    /// <summary>
    /// The player's KESTREL UI theme (#2071). With no path it is the player's settings
    /// (UserSettings' Interface.Theme, per user, never in save games or scene YAML), the one
    /// setting the Settings screen's Interface tab and the HUD's Theme popover both change
    /// (#1759). A path reads and writes a standalone preferences file instead, for checks
    /// that must not touch the player's settings.
    /// </summary>
    public static class KestrelThemePreferences
    {
        private const string ThemeKeyPrefix = "UiTheme:";

        /// <summary>
        /// The saved theme: the player's setting, or the file at <paramref name="path"/>.
        /// Missing, unreadable, or unrecognised files fall back cleanly to Glacier Instrument.
        /// </summary>
        public static KestrelThemeId Load(string path = null)
        {
            if (string.IsNullOrEmpty(path))
                return FromIndex(InternalCalls.Ui_GetThemeId());
            string resolved = path;
            try
            {
                if (!File.Exists(resolved))
                    return KestrelThemePresets.Default.Id;

                string[] lines = File.ReadAllLines(resolved, Encoding.UTF8);
                foreach (string raw in lines)
                {
                    string line = raw.Trim();
                    if (line.Length == 0 || line.StartsWith("#", StringComparison.Ordinal))
                        continue;
                    if (!line.StartsWith(ThemeKeyPrefix, StringComparison.OrdinalIgnoreCase))
                        continue;
                    string value = line.Substring(ThemeKeyPrefix.Length).Trim().Trim('"', '\'');
                    if (KestrelThemePresets.TryParseKey(value, out KestrelThemeId parsed))
                        return parsed;
                }
            }
            catch (Exception)
            {
                // Corrupt or inaccessible prefs must never block HUD startup.
            }
            return KestrelThemePresets.Default.Id;
        }

        /// <summary>
        /// Save the chosen theme: the player's setting, or the file at <paramref name="path"/>.
        /// Returns false on I/O failure without throwing.
        /// </summary>
        public static bool Save(KestrelThemeId id, string path = null)
        {
            if (string.IsNullOrEmpty(path))
                return InternalCalls.Ui_SaveTheme((int)id);
            string resolved = path;
            KestrelTheme theme = KestrelThemePresets.Get(id);
            string content =
                "# KESTREL player UI preferences (not part of save games).\n" +
                "KestrelPreferences:\n" +
                $"  UiTheme: {theme.Key}\n";

            string tempPath = resolved + ".tmp";
            try
            {
                string directory = Path.GetDirectoryName(resolved);
                if (!string.IsNullOrEmpty(directory))
                    Directory.CreateDirectory(directory);

                File.WriteAllText(tempPath, content, new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
                if (File.Exists(resolved))
                    File.Replace(tempPath, resolved, null);
                else
                    File.Move(tempPath, resolved);
                return true;
            }
            catch (Exception)
            {
                try
                {
                    if (File.Exists(tempPath))
                        File.Delete(tempPath);
                }
                catch (Exception)
                {
                    // Best-effort cleanup of temp file on failed save.
                }
                return false;
            }
        }

        /// <summary>The player's setting as it is now: the HUD follows a change made in Settings.</summary>
        public static KestrelThemeId Current => FromIndex(InternalCalls.Ui_GetThemeId());

        private static KestrelThemeId FromIndex(int index) =>
            index >= 0 && index < KestrelThemePresets.All.Count ? KestrelThemePresets.All[index].Id : KestrelThemePresets.Default.Id;
    }
}
