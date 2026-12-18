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
        internal const string SavedSubtitle = "Applies live; saved in player preferences";
        internal const string SaveFailedSubtitle = "Applied live; could not save preferences";
        private const float PanelWidth = 292.0f;
        private const float CloseButtonWidth = 24.0f;
        private const float CloseButtonHeight = 22.0f;
        private const float TitleHeight = 24.0f;
        private const float SubtitleHeight = 16.0f;
        private const float OptionHeight = 36.0f;
        private const float OptionTextInsetX = 8.0f;
        private const float OptionLabelY = 2.0f;
        private const float OptionLabelHeight = 17.0f;
        private const float OptionHintY = 18.0f;
        private const float OptionHintHeight = 14.0f;
        private static readonly Vector2 s_Reference = new Vector2(1280, 720);

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly Entity m_OpenButton, m_Panel, m_TitleEntity, m_SubtitleEntity, m_CloseEntity;
        private readonly Entity[] m_OptionEntities = new Entity[OptionCount];
        private readonly Entity[] m_OptionLabelEntities = new Entity[OptionCount];
        private readonly Entity[] m_OptionHintEntities = new Entity[OptionCount];
        private readonly UIButtonComponent m_OpenButtonComp, m_CloseButtonComp;
        private readonly UITextComponent m_OpenLabel, m_Title, m_Subtitle, m_CloseLabel;
        private readonly ButtonClick m_OpenClick, m_CloseClick;
        private readonly ButtonClick[] m_OptionClicks = new ButtonClick[OptionCount];
        private readonly UIButtonComponent[] m_OptionButtons = new UIButtonComponent[OptionCount];
        private readonly UITextComponent[] m_OptionLabels = new UITextComponent[OptionCount];
        private readonly UITextComponent[] m_OptionHints = new UITextComponent[OptionCount];
        private readonly string m_PreferencesPath;

        private int m_PresentedVersion = -1;
        private bool m_LastSaveFailed;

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
            m_TitleEntity = find("Theme Title");
            m_Title = m_TitleEntity?.GetComponent<UITextComponent>();
            m_SubtitleEntity = find("Theme Subtitle");
            m_Subtitle = m_SubtitleEntity?.GetComponent<UITextComponent>();
            m_CloseEntity = find("Theme Close");
            m_CloseClick = new ButtonClick(m_CloseEntity);
            m_CloseButtonComp = m_CloseEntity?.GetComponent<UIButtonComponent>();
            m_CloseLabel = find("Theme Close Label")?.GetComponent<UITextComponent>();

            for (int i = 0; i < OptionCount; ++i)
            {
                Entity option = find($"Theme Option {i}");
                Entity optionLabel = find($"Theme Option Label {i}");
                Entity optionHint = find($"Theme Option Hint {i}");
                m_OptionEntities[i] = option;
                m_OptionLabelEntities[i] = optionLabel;
                m_OptionHintEntities[i] = optionHint;
                m_OptionClicks[i] = new ButtonClick(option);
                m_OptionButtons[i] = option?.GetComponent<UIButtonComponent>();
                m_OptionLabels[i] = optionLabel?.GetComponent<UITextComponent>();
                m_OptionHints[i] = optionHint?.GetComponent<UITextComponent>();
            }

            SetText(m_OpenLabel, "Theme");
            SetText(m_Title, "UI Theme");
            SetText(m_CloseLabel, "x");
            SetText(m_Subtitle, SavedSubtitle);

            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
        }

        public void SetOpen(bool open)
        {
            IsOpen = open;
            m_Visibility.SetShown(m_Panel, open);
            if (open)
                Present();
            else
                StyleOpenButton();
        }

        // The top-bar Theme button is a small floating card like the bar beside it.
        private void StyleOpenButton()
        {
            KestrelChrome.Toggle(m_OpenButtonComp, m_OpenLabel, IsOpen);
            if (m_OpenButtonComp != null)
            {
                if (!IsOpen)
                    m_OpenButtonComp.NormalColor = KestrelStyle.Surface;
                m_OpenButtonComp.CornerRadii = new Vector4(KestrelChrome.PanelRadius);
                m_OpenButtonComp.ShadowBlur = KestrelChrome.Px(18);
                m_OpenButtonComp.ShadowOffset = new Vector2(0, KestrelChrome.Px(6));
                m_OpenButtonComp.ShadowColor = KestrelChrome.ShadowColor;
            }
            if (m_OpenLabel != null)
                m_OpenLabel.FontSize = KestrelChrome.BodyType;
        }

        public void Close() => SetOpen(false);

        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            CanvasRect.Contains(m_OpenButton, cursor, viewport, s_Reference) ||
            (IsOpen && CanvasRect.Contains(m_Panel, cursor, viewport, s_Reference));

        /// <summary>Select a preset option and persist it, updating the save status notice.</summary>
        internal bool SelectOption(int index, string preferencesPathOverride = null)
        {
            if (index < 0 || index >= KestrelThemePresets.All.Count)
                return false;
            bool saved = KestrelStyle.SelectAndSaveTheme(KestrelThemePresets.All[index].Id, preferencesPathOverride ?? m_PreferencesPath);
            m_LastSaveFailed = !saved;
            Present();
            return saved;
        }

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
                    SelectOption(i);
            }

            if (m_PresentedVersion != KestrelStyle.Version)
                Present();

            return opened;
        }

        public void ConsumeClicks()
        {
            m_OpenClick?.Poll(false);
            m_CloseClick?.Poll(false);
            for (int i = 0; i < OptionCount; ++i)
                m_OptionClicks[i]?.Poll(false);
        }

        public void ApplyStyle()
        {
            KestrelChrome.Card(m_Panel?.GetComponent<UIPanelComponent>());
            KestrelChrome.IconButton(m_CloseButtonComp);
            KestrelChrome.Title(m_Title);
            KestrelChrome.Body(m_CloseLabel, muted: true);
            ApplyLayout();
            Present();
        }

        private void ApplyLayout()
        {
            float pad = KestrelStyle.PanelPadding;
            float rowGap = KestrelStyle.RowGap;
            float sectionGap = KestrelStyle.SectionGap;
            float innerWidth = Math.Max(60.0f, PanelWidth - 2.0f * pad);
            float topY = Math.Max(6.0f, pad * 0.6f);

            SetChildRect(m_TitleEntity, pad, topY, Math.Max(40.0f, innerWidth - CloseButtonWidth - rowGap), TitleHeight);
            SetChildRect(m_CloseEntity, PanelWidth - pad - CloseButtonWidth, topY, CloseButtonWidth, CloseButtonHeight);

            float subtitleY = topY + TitleHeight;
            SetChildRect(m_SubtitleEntity, pad, subtitleY, innerWidth, SubtitleHeight);

            float optionY = subtitleY + SubtitleHeight + Math.Max(4.0f, sectionGap * 0.5f);
            float optionTextWidth = Math.Max(40.0f, innerWidth - 2.0f * OptionTextInsetX);
            for (int i = 0; i < OptionCount; ++i)
            {
                SetChildRect(m_OptionEntities[i], pad, optionY, innerWidth, OptionHeight);
                SetChildRect(m_OptionLabelEntities[i], OptionTextInsetX, OptionLabelY, optionTextWidth, OptionLabelHeight);
                SetChildRect(m_OptionHintEntities[i], OptionTextInsetX, OptionHintY, optionTextWidth, OptionHintHeight);
                optionY += OptionHeight + rowGap;
            }

            // Update only SizeDelta on m_Panel (WidgetVisibility owns m_Panel's AnchoredPosition).
            var panelRect = m_Panel?.GetComponent<UIRectTransformComponent>();
            if (panelRect != null)
            {
                float panelHeight = optionY - rowGap + pad;
                panelRect.SizeDelta = new Vector2(PanelWidth, panelHeight);
            }
        }

        private static void SetChildRect(Entity entity, float x, float y, float width, float height)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            rect.AnchoredPosition = new Vector2(x, y);
            rect.SizeDelta = new Vector2(width, height);
        }

        private void Present()
        {
            m_PresentedVersion = KestrelStyle.Version;
            StyleOpenButton();

            SetText(m_Subtitle, m_LastSaveFailed ? SaveFailedSubtitle : SavedSubtitle);
            KestrelStyle.MicroLabel(m_Subtitle, muted: true);
            if (m_Subtitle != null)
                m_Subtitle.FontSize = KestrelChrome.SmallType;
            if (m_Subtitle != null && m_LastSaveFailed)
                m_Subtitle.Color = KestrelStyle.ToneText(BadgeTone.Caution);

            KestrelThemeId activeId = KestrelStyle.ActiveId;
            for (int i = 0; i < OptionCount && i < KestrelThemePresets.All.Count; ++i)
            {
                KestrelTheme preset = KestrelThemePresets.All[i];
                bool selected = preset.Id == activeId;
                // Shape/text indicator alongside colour so the active preset never depends on colour alone (U-21).
                SetText(m_OptionLabels[i], (selected ? "> " : "  ") + preset.DisplayName);
                SetText(m_OptionHints[i], preset.Summary);
                KestrelChrome.Toggle(m_OptionButtons[i], m_OptionLabels[i], selected);
                if (m_OptionLabels[i] != null)
                    m_OptionLabels[i].FontSize = KestrelChrome.BodyType;
                if (m_OptionHints[i] != null)
                {
                    KestrelStyle.MicroLabel(m_OptionHints[i], muted: true);
                    m_OptionHints[i].FontSize = KestrelChrome.SmallType;
                    if (selected)
                        m_OptionHints[i].Color = KestrelStyle.ActiveText;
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
