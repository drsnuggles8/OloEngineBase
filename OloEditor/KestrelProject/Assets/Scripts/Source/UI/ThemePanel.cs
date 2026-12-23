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
        /// <summary>One row per theme.</summary>
        public static int OptionCount => KestrelThemePresets.All.Count;
        internal const string SavedSubtitle = "Applies live; saved in player preferences";
        internal const string SaveFailedSubtitle = "Applied live; could not save preferences";
        private const float PanelWidth = 292.0f;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly PanelFrame m_Frame;
        private readonly Entity m_OpenButton, m_Panel, m_CloseEntity;
        private readonly Entity[] m_OptionEntities = new Entity[OptionCount];
        private readonly UIButtonComponent m_CloseButtonComp;
        private readonly UIImageComponent m_CloseIcon;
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
        public PanelFrame Frame => m_Frame;

        public ThemePanel(Func<string, Entity> find, string preferencesPath = null)
        {
            m_PreferencesPath = preferencesPath;
            m_OpenButton = find("Theme Button");
            m_OpenClick = new ButtonClick(m_OpenButton);
            m_OpenLabel = find("Theme Button Label")?.GetComponent<UITextComponent>();

            m_Panel = find("Theme Panel");
            m_Frame = new PanelFrame(find, m_Visibility, "Theme Panel");
            m_Title = find("Theme Title")?.GetComponent<UITextComponent>();
            m_Subtitle = find("Theme Subtitle")?.GetComponent<UITextComponent>();
            m_CloseIcon = find("Theme Close Icon")?.GetComponent<UIImageComponent>();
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

            m_Frame.Update();
            if (m_PresentedVersion != KestrelStyle.Version)
                Present();
            else if (IsOpen && (m_LaidLayout != HudLayout.Revision || Math.Abs(m_LaidGrowth - UiText.Growth) > 0.001f))
                ApplyLayout();

            return opened;
        }

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.IconButton(m_CloseButtonComp);
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.Body(m_CloseLabel, muted: true);
            Present();
        }

        // Title, where the choice is kept, then a row per theme: its name over what it looks like.
        private void ApplyLayout()
        {
            m_LaidLayout = HudLayout.Revision;
            m_LaidGrowth = UiText.Growth;
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, width = HudLayout.Grow(form ? 330 : PanelWidth, 0.5f), pad = form ? PanelFrame.Pad : KestrelStyle.PanelPadding;
            Vector2 close = form ? KestrelChrome.CloseSize : new Vector2(24, 22);
            float head = m_Frame.Head(width, null, m_Title, m_Subtitle, m_CloseEntity, close, "theme");
            m_Visibility.SetShown(m_CloseIcon?.Entity, form);
            m_Visibility.SetShown(m_CloseLabel?.Entity, !form);
            KestrelChrome.FitIcon(m_CloseIcon, close, g);
            m_Visibility.Place(m_CloseLabel?.Entity, Vector2.Zero, close * g);
            float inner = width - 2 * pad, inset = form ? KestrelChrome.Px(16) : 8, tip = form ? KestrelChrome.Px(30) : 0, y = 0;
            for (int i = 0; i < OptionCount; ++i)
            {
                float text = inner - 2 * inset - tip, padY = form ? KestrelChrome.Px(9) : 2;
                float label = UiText.Wrap(m_OptionLabels[i], text, 17), hint = UiText.Wrap(m_OptionHints[i], text, 14);
                float height = Math.Max(36, label + hint + 2 * padY);
                m_Visibility.Place(m_OptionEntities[i], new Vector2(pad, y), new Vector2(inner, height));
                m_Visibility.Place(m_OptionLabels[i]?.Entity, new Vector2(inset, padY), new Vector2(text, label));
                m_Visibility.Place(m_OptionHints[i]?.Entity, new Vector2(inset, padY + label), new Vector2(text, hint));
                y += height + KestrelStyle.RowGap * (form ? KestrelChrome.PxToCanvas : 1);
            }
            float left = Math.Min(544, HudLayout.Canvas.X - HudLayout.Margin - width), top = form ? HudLayout.LeftTop : Math.Max(46, HudLayout.LeftTop - 6);
            if (form)
                left = HudLayout.RailRight + KestrelChrome.Px(24);
            m_Frame.Fit(head, y, form ? KestrelChrome.Px(24) : pad - KestrelStyle.RowGap, HudLayout.RoomBelow(top));
            m_Frame.MoveTo(left, top);
        }

        private int m_LaidLayout;
        private float m_LaidGrowth;

        private void Present()
        {
            m_PresentedVersion = KestrelStyle.Version;
            SetText(m_Subtitle, m_LastSaveFailed ? SaveFailedSubtitle : SavedSubtitle);
            if (KestrelChrome.HasForm)
                KestrelChrome.PlateSmall(m_Subtitle);
            else
                KestrelStyle.MicroLabel(m_Subtitle, muted: true);
            if (m_Subtitle != null)
            {
                m_Subtitle.FontSize = KestrelChrome.SmallType;
                m_Subtitle.Kerning = KestrelStyle.MicroLabelTracking;
            }
            // On a title plate the words alone say it: the caution ink would not read on cobalt.
            if (m_Subtitle != null && m_LastSaveFailed && !KestrelChrome.HasForm)
                m_Subtitle.Color = KestrelStyle.ToneText(BadgeTone.Caution);

            KestrelThemeId activeId = KestrelStyle.ActiveId;
            for (int i = 0; i < OptionCount && i < KestrelThemePresets.All.Count; ++i)
            {
                KestrelTheme preset = KestrelThemePresets.All[i];
                bool selected = preset.Id == activeId;
                // Shape/text indicator alongside colour so the active preset never depends on colour alone (U-21).
                SetText(m_OptionLabels[i], (selected ? "> " : "  ") + preset.DisplayName);
                SetText(m_OptionHints[i], preset.Summary);
                if (KestrelChrome.HasForm)
                    KestrelChrome.Part(m_OptionButtons[i], m_OptionLabels[i], UiPart.Row, selected);
                else
                    KestrelChrome.Toggle(m_OptionButtons[i], m_OptionLabels[i], selected);
                if (m_OptionLabels[i] != null)
                    m_OptionLabels[i].FontSize = KestrelChrome.BodyType;
                if (m_OptionHints[i] != null)
                {
                    KestrelStyle.MicroLabel(m_OptionHints[i], muted: true);
                    m_OptionHints[i].FontSize = KestrelChrome.SmallType;
                    if (selected)
                        m_OptionHints[i].Color = KestrelChrome.ChosenRowInk;
                }
            }
            ApplyLayout();
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
