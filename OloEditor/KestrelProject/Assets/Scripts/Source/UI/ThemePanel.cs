using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// Compact UI theme switcher popover opened from the top-bar Theme button (#2071).
    /// Lives beside Research until #1759's Settings menu moves it into Settings.
    /// Switching a preset calls KestrelStyle.SelectAndSaveTheme so every panel restyles
    /// immediately without restarting and the choice persists in player preferences.
    /// </summary>
    internal sealed class ThemePanel
    {
        public const int OptionCount = 3;
        private static readonly Vector2 s_Reference = new Vector2(1280, 720);

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly Entity m_OpenButton, m_Panel;
        private readonly UIButtonComponent m_OpenButtonComp, m_CloseButtonComp;
        private readonly UITextComponent m_OpenLabel, m_Title, m_Subtitle, m_CloseLabel;
        private readonly ButtonClick m_OpenClick, m_CloseClick;
        private readonly ButtonClick[] m_OptionClicks = new ButtonClick[OptionCount];
        private readonly UIButtonComponent[] m_OptionButtons = new UIButtonComponent[OptionCount];
        private readonly UITextComponent[] m_OptionLabels = new UITextComponent[OptionCount];
        private readonly UITextComponent[] m_OptionHints = new UITextComponent[OptionCount];
        private readonly string m_PreferencesPath;

        private int m_PresentedVersion = -1;

        public bool IsOpen { get; private set; }
        public bool IsBound => m_Panel != null && m_OpenClick.IsBound;

        public ThemePanel(Func<string, Entity> find, string preferencesPath = null)
        {
            m_PreferencesPath = preferencesPath;
            m_OpenButton = find("Theme Button");
            m_OpenClick = new ButtonClick(m_OpenButton);
            m_OpenButtonComp = m_OpenButton?.GetComponent<UIButtonComponent>();
            m_OpenLabel = find("Theme Button Label")?.GetComponent<UITextComponent>();

            m_Panel = find("Theme Panel");
            m_Title = find("Theme Title")?.GetComponent<UITextComponent>();
            m_Subtitle = find("Theme Subtitle")?.GetComponent<UITextComponent>();
            Entity closeEntity = find("Theme Close");
            m_CloseClick = new ButtonClick(closeEntity);
            m_CloseButtonComp = closeEntity?.GetComponent<UIButtonComponent>();
            m_CloseLabel = find("Theme Close Label")?.GetComponent<UITextComponent>();

            for (int i = 0; i < OptionCount; ++i)
            {
                Entity option = find($"Theme Option {i}");
                m_OptionClicks[i] = new ButtonClick(option);
                m_OptionButtons[i] = option?.GetComponent<UIButtonComponent>();
                m_OptionLabels[i] = find($"Theme Option Label {i}")?.GetComponent<UITextComponent>();
                m_OptionHints[i] = find($"Theme Option Hint {i}")?.GetComponent<UITextComponent>();
            }

            SetText(m_OpenLabel, "Theme");
            SetText(m_Title, "UI Theme");
            SetText(m_CloseLabel, "x");
            SetText(m_Subtitle, "Applies live; saved in player preferences");

            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
        }

        public void SetOpen(bool open)
        {
            IsOpen = open;
            m_Visibility.SetShown(m_Panel, open);
            if (open)
                Present();
        }

        public void Close() => SetOpen(false);

        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            CanvasRect.Contains(m_OpenButton, cursor, viewport, s_Reference) ||
            (IsOpen && CanvasRect.Contains(m_Panel, cursor, viewport, s_Reference));

        /// <summary>Once per frame. Returns true on the frame the popover opened so
        /// KestrelHud can close its other contextual panels.</summary>
        public bool Update()
        {
            bool opened = false;
            if (m_OpenClick.Poll())
            {
                SetOpen(!IsOpen);
                opened = IsOpen;
            }
            if (m_CloseClick.Poll())
                Close();

            // Poll every option button every frame so a press cannot pair with a later hover.
            for (int i = 0; i < OptionCount; ++i)
            {
                if (m_OptionClicks[i].Poll() && IsOpen && i < KestrelThemePresets.All.Count)
                    KestrelStyle.SelectAndSaveTheme(KestrelThemePresets.All[i].Id, m_PreferencesPath);
            }

            if (m_PresentedVersion != KestrelStyle.Version)
                Present();

            return opened;
        }

        public void ApplyStyle()
        {
            KestrelStyle.Panel(m_Panel?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Button(m_CloseButtonComp);
            KestrelStyle.Heading(m_Title);
            KestrelStyle.Label(m_Subtitle, muted: true);
            KestrelStyle.Label(m_CloseLabel);
            Present();
        }

        private void Present()
        {
            m_PresentedVersion = KestrelStyle.Version;
            KestrelStyle.ToggleButton(m_OpenButtonComp, m_OpenLabel, IsOpen);

            KestrelThemeId activeId = KestrelStyle.ActiveId;
            for (int i = 0; i < OptionCount && i < KestrelThemePresets.All.Count; ++i)
            {
                KestrelTheme preset = KestrelThemePresets.All[i];
                bool selected = preset.Id == activeId;
                // Shape/text indicator alongside colour so the active preset never depends on colour alone (U-21).
                SetText(m_OptionLabels[i], (selected ? "> " : "  ") + preset.DisplayName);
                SetText(m_OptionHints[i], preset.Summary);
                KestrelStyle.ToggleButton(m_OptionButtons[i], m_OptionLabels[i], selected);
                if (m_OptionHints[i] != null)
                {
                    if (selected)
                    {
                        m_OptionHints[i].Color = KestrelStyle.ActiveText;
                        m_OptionHints[i].SetFont(KestrelStyle.BodyFont);
                    }
                    else
                    {
                        KestrelStyle.Label(m_OptionHints[i], muted: true);
                    }
                }
            }
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
