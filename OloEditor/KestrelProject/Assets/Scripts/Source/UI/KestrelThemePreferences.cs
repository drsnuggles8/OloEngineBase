using System;
using System.IO;
using System.Text;

namespace Kestrel.UI
{
    /// <summary>
    /// Persists player UI preferences (starting with the active KESTREL UI theme, #2071)
    /// to a standalone user-preference file beside config/display.yaml, deliberately
    /// separate from save games and scene YAML. #1759's Settings menu will reuse this store.
    /// </summary>
    public static class KestrelThemePreferences
    {
        public const string DefaultRelativePath = "config/kestrel-preferences.yaml";
        private const string ThemeKeyPrefix = "UiTheme:";

        /// <summary>
        /// Load the saved theme ID from <paramref name="path"/> (or <see cref="DefaultRelativePath"/>).
        /// Missing, unreadable, or unrecognised files fall back cleanly to Glacier Instrument.
        /// </summary>
        public static KestrelThemeId Load(string path = null)
        {
            string resolved = string.IsNullOrEmpty(path) ? DefaultRelativePath : path;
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
        /// Save the chosen theme ID to <paramref name="path"/> (or <see cref="DefaultRelativePath"/>).
        /// Returns false on I/O failure without throwing.
        /// </summary>
        public static bool Save(KestrelThemeId id, string path = null)
        {
            string resolved = string.IsNullOrEmpty(path) ? DefaultRelativePath : path;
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
    }
}
