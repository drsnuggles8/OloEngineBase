using System;
using System.Globalization;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// Floating "Build" / "Change" and "Cancel" buttons at the last point of a piste being drawn (#2287).
    /// Follows the point on the screen, stays inside the room left free by the HUD's bars, rails and open
    /// panels, and shows why building is blocked beside the disabled button (never by colour alone).
    /// </summary>
    internal sealed class TrailBuildSign
    {
        // Metres above the ground so the sign does not hide the last point's handle.
        private const float HeightOffset = 4.0f;
        private const float MaxReasonWidth = 220.0f;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private Entity m_Build, m_BuildIconEntity, m_BuildLabelEntity, m_BuildRuleEntity, m_BuildPriceEntity;
        private Entity m_Cancel, m_CancelIconEntity;
        private Entity m_Reason, m_ReasonIconEntity, m_ReasonTextEntity;
        private Entity m_WidthTag, m_WidthTextEntity;
        private Entity m_FeedEntity, m_HoverEntity;

        private UIButtonComponent m_BuildButton, m_CancelButton;
        private UIImageComponent m_BuildIcon, m_CancelIcon, m_ReasonIcon;
        private UITextComponent m_BuildLabel, m_BuildPrice, m_ReasonText, m_WidthText;
        private UIPanelComponent m_BuildRule, m_ReasonPanel, m_WidthPanel;
        private ButtonClick m_BuildClick, m_CancelClick;

        private bool m_Shown;
        private bool m_ReasonShown;
        private bool m_WidthShown;
        private bool m_LastCanBuild;
        private bool m_LastCancelEnabled;
        private int m_StyledVersion = -1;
        private string m_LastAction, m_LastPrice, m_LastReason, m_LastWidth;
        private Vector4 m_LastButtonsBox, m_LastReasonBox;
        private Vector4 m_PrevButtonsBox, m_PrevReasonBox;
        private Vector4 m_AnchorCursorBox;
        private Vector3 m_LastWorldPoint;
        private bool m_HasLastWorldPoint;
        private Vector2 m_HeldButtonsPos, m_HeldReasonPos;
        private bool m_HasHeldPos;
        private int m_PressedButton; // 0 = none, 1 = Build, 2 = Cancel
        private bool m_PressOriginWasLeftDown;

        public void Find(Func<string, Entity> named)
        {
            m_Build = named("Trail Build Button");
            m_BuildIconEntity = named("Trail Build Icon");
            m_BuildLabelEntity = named("Trail Build Label");
            m_BuildRuleEntity = named("Trail Build Rule");
            m_BuildPriceEntity = named("Trail Build Price");
            m_Cancel = named("Trail Cancel Button");
            m_CancelIconEntity = named("Trail Cancel Icon");
            m_Reason = named("Trail Build Reason");
            m_ReasonIconEntity = named("Trail Build Reason Icon");
            m_ReasonTextEntity = named("Trail Build Reason Text");
            m_WidthTag = named("Trail Width Tag");
            m_WidthTextEntity = named("Trail Width Text");
            m_FeedEntity = named("HUD Feed");
            m_HoverEntity = named("Run Hover");

            m_BuildButton = m_Build?.GetComponent<UIButtonComponent>();
            m_BuildIcon = m_BuildIconEntity?.GetComponent<UIImageComponent>();
            m_BuildLabel = m_BuildLabelEntity?.GetComponent<UITextComponent>();
            m_BuildRule = m_BuildRuleEntity?.GetComponent<UIPanelComponent>();
            m_BuildPrice = m_BuildPriceEntity?.GetComponent<UITextComponent>();
            m_BuildClick = new ButtonClick(m_Build);

            m_CancelButton = m_Cancel?.GetComponent<UIButtonComponent>();
            m_CancelIcon = m_CancelIconEntity?.GetComponent<UIImageComponent>();
            m_CancelClick = new ButtonClick(m_Cancel);

            m_ReasonPanel = m_Reason?.GetComponent<UIPanelComponent>();
            m_ReasonIcon = m_ReasonIconEntity?.GetComponent<UIImageComponent>();
            m_ReasonText = m_ReasonTextEntity?.GetComponent<UITextComponent>();

            m_WidthPanel = m_WidthTag?.GetComponent<UIPanelComponent>();
            m_WidthText = m_WidthTextEntity?.GetComponent<UITextComponent>();

            m_Shown = true;
            m_ReasonShown = true;
            m_WidthShown = true;
            Hide();
            ApplyStyle();
        }

        public bool IsShown => m_Shown;
        public bool IsReasonShown => m_ReasonShown;

        public void Hide()
        {
            if (!m_Shown && !m_ReasonShown && !m_WidthShown)
                return;
            m_Shown = false;
            m_ReasonShown = false;
            m_WidthShown = false;
            m_LastButtonsBox = Vector4.Zero;
            m_LastReasonBox = Vector4.Zero;
            m_PrevButtonsBox = Vector4.Zero;
            m_PrevReasonBox = Vector4.Zero;
            m_AnchorCursorBox = Vector4.Zero;
            m_HasLastWorldPoint = false;
            m_HasHeldPos = false;
            m_PressedButton = 0;
            m_PressOriginWasLeftDown = false;
            m_Visibility.SetShown(m_Build, false);
            m_Visibility.SetShown(m_Cancel, false);
            m_Visibility.SetShown(m_Reason, false);
            m_Visibility.SetShown(m_WidthTag, false);
        }

        public void HideWidth()
        {
            if (!m_WidthShown)
                return;
            m_WidthShown = false;
            m_Visibility.SetShown(m_WidthTag, false);
        }

        private bool IsButtonPressed =>
            (m_BuildButton != null && m_BuildButton.State == 2) ||
            (m_CancelButton != null && m_CancelButton.State == 2) ||
            (m_BuildClick != null && m_BuildClick.IsPressed) ||
            (m_CancelClick != null && m_CancelClick.IsPressed);

        internal static bool PointInBox(Vector2 cursor, Vector2 viewport, Vector4 canvasBox)
        {
            if (canvasBox.Z <= canvasBox.X || canvasBox.W <= canvasBox.Y || viewport.X <= 0 || viewport.Y <= 0)
                return false;
            float scale = CanvasRect.Scale(viewport, KestrelStyle.CanvasSize);
            float px = cursor.X / scale, py = cursor.Y / scale;
            return px >= canvasBox.X && py >= canvasBox.Y && px < canvasBox.Z && py < canvasBox.W;
        }

        internal static Vector4 CursorClearanceBox(Vector2 cursor, Vector2 viewport, float radius)
        {
            if (radius <= 0 || viewport.X <= 0 || viewport.Y <= 0)
                return Vector4.Zero;
            float scale = CanvasRect.Scale(viewport, KestrelStyle.CanvasSize);
            float cx = cursor.X / scale, cy = cursor.Y / scale;
            return new Vector4(cx - radius, cy - radius, cx + radius, cy + radius);
        }

        internal static bool HoldsPosition(bool shown, bool hasHeldPos, bool sameAnchor, bool pointerInside, bool buttonPressed) =>
            shown && hasHeldPos && sameAnchor && (pointerInside || buttonPressed);

        /// <summary>Tracks left-button press/hold/release so a click starting on a UI button
        /// never leaks through to the mountain even if the sign moves or hides during the press.</summary>
        internal static bool PollWorldConfirm(bool leftDown, ref bool wasLeftDown, ref bool capturedByUi, bool overWorld)
        {
            if (leftDown && !wasLeftDown)
            {
                wasLeftDown = true;
                capturedByUi = !overWorld;
                return overWorld;
            }
            if (!leftDown)
            {
                wasLeftDown = false;
                capturedByUi = false;
            }
            return false;
        }

        public bool Contains(Vector2 cursor, Vector2 viewport)
        {
            if (!m_Shown)
                return false;
            if (CanvasRect.Contains(m_Build, cursor, viewport, KestrelStyle.CanvasSize) ||
                CanvasRect.Contains(m_Cancel, cursor, viewport, KestrelStyle.CanvasSize) ||
                PointInBox(cursor, viewport, m_LastButtonsBox) ||
                PointInBox(cursor, viewport, m_PrevButtonsBox))
                return true;
            return m_ReasonShown && (CanvasRect.Contains(m_Reason, cursor, viewport, KestrelStyle.CanvasSize) ||
                                     PointInBox(cursor, viewport, m_LastReasonBox) ||
                                     PointInBox(cursor, viewport, m_PrevReasonBox));
        }

        internal static void UpdatePressOrigin(bool leftDown, ref bool wasLeftDown, ref int pressedButton, bool overBuild, bool overCancel)
        {
            if (leftDown && !wasLeftDown)
                pressedButton = overBuild ? 1 : (overCancel ? 2 : 0);
            wasLeftDown = leftDown;
        }

        internal static bool AcceptButtonClick(bool rawClicked, int pressedButton, int expectedButton) =>
            rawClicked && pressedButton == expectedButton;

        public void Poll(out bool buildClicked, out bool cancelClicked)
        {
            bool leftDown = Input.IsMouseButtonDown(0);
            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();
            bool overBuild = m_Shown && CanvasRect.Contains(m_Build, cursor, viewport, KestrelStyle.CanvasSize);
            bool overCancel = m_Shown && CanvasRect.Contains(m_Cancel, cursor, viewport, KestrelStyle.CanvasSize);
            UpdatePressOrigin(leftDown, ref m_PressOriginWasLeftDown, ref m_PressedButton, overBuild, overCancel);

            int origin = m_PressedButton;
            bool buildReady = m_Shown && m_BuildButton != null && m_BuildButton.Interactable;
            bool cancelReady = m_Shown && m_CancelButton != null && m_CancelButton.Interactable;
            bool rawBuild = m_BuildClick != null && m_BuildClick.Poll(buildReady);
            bool rawCancel = m_CancelClick != null && m_CancelClick.Poll(cancelReady);
            buildClicked = AcceptButtonClick(rawBuild, origin, 1);
            cancelClicked = AcceptButtonClick(rawCancel, origin, 2);
            if (!leftDown && !IsButtonPressed)
                m_PressedButton = 0;
        }

        public void ApplyStyle()
        {
            m_StyledVersion = KestrelStyle.Version;
            StyleBuild(m_LastCanBuild);
            StyleCancel(m_LastCancelEnabled);
            StyleReason();
            StyleWidth();
        }

        /// <summary>The label on the primary button: "Build" for a new piste, "Change" when editing one.</summary>
        internal static string ActionWord(bool editing) => editing ? "Change" : "Build";

        /// <summary>Formats a piste width in centimetres for the small metre sign beside the edge grips.</summary>
        internal static string FormatWidth(uint widthCm)
        {
            double metres = widthCm / 100.0;
            return string.Format(CultureInfo.InvariantCulture, "{0:0.#} m", metres);
        }

        /// <summary>Shows and positions the buttons at <paramref name="worldPoint"/> (scene-local metres).</summary>
        public void Show(Vector3 worldPoint, bool editing, long cost, bool hasCost, bool canBuild, bool cancelEnabled, string blockedReason, Vector4? hudSafeRoom)
        {
            if (m_Build == null || m_Cancel == null)
                return;
            if (!Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 0.5f), out Vector3 eye, out Vector3 ahead) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(1, 0.5f), out _, out Vector3 right) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 1), out _, out Vector3 up))
            {
                Hide();
                return;
            }

            if (m_StyledVersion != KestrelStyle.Version)
                ApplyStyle();

            if (canBuild != m_LastCanBuild)
            {
                m_LastCanBuild = canBuild;
                StyleBuild(canBuild);
            }
            if (cancelEnabled != m_LastCancelEnabled)
            {
                m_LastCancelEnabled = cancelEnabled;
                StyleCancel(cancelEnabled);
            }

            string action = ActionWord(editing);
            string price = hasCost ? KestrelMoney.FormatMoney(cost) : "";
            string reason = !canBuild && !string.IsNullOrEmpty(blockedReason) ? blockedReason : "";

            if (action != m_LastAction)
            {
                m_LastAction = action;
                if (m_BuildLabel != null)
                    m_BuildLabel.Text = action;
            }
            if (price != m_LastPrice)
            {
                m_LastPrice = price;
                if (m_BuildPrice != null)
                    m_BuildPrice.Text = price;
            }
            if (reason != m_LastReason)
            {
                m_LastReason = reason;
                if (m_ReasonText != null)
                    m_ReasonText.Text = reason;
            }

            float g = UiText.Growth;
            float gap = KestrelChrome.Px(9);
            float padX = KestrelChrome.Px(14), padY = KestrelChrome.Px(9);
            // In Map & Notebook, UiPart.Button is a luggage tag with a pointed tip and punched hole on the left.
            float padLeft = padX + (KestrelChrome.IsNotebook ? KestrelChrome.Px(18) : 0);
            float iconSize = KestrelChrome.Px(18) * g;
            float innerGap = KestrelChrome.Px(8);
            float labelW = UiText.Width(m_BuildLabel);
            float labelH = UiText.Line(m_BuildLabel, KestrelChrome.BodyType);
            float priceW = hasCost ? UiText.FigureWidth(m_BuildPrice) : 0;
            float ruleW = hasCost ? Math.Max(1.0f, KestrelChrome.Px(2)) : 0;

            float buildH = Math.Max(KestrelChrome.Px(38) * g, labelH + 2 * padY);
            float buildW = padLeft + iconSize + innerGap + labelW + (hasCost ? innerGap + ruleW + innerGap + priceW : 0) + padX;
            float cancelSide = buildH;

            Vector2 buttonsSize = new Vector2(buildW + gap + cancelSide, buildH);
            Vector4 safeRoom = SafeRoom(hudSafeRoom);
            float safeW = Math.Max(0.0f, safeRoom.Z - safeRoom.X);
            float safeH = Math.Max(0.0f, safeRoom.W - safeRoom.Y);
            // If open panels leave less room than the Build+Cancel group, hide the floating sign
            // rather than covering an open panel (the bottom readout bar still shows Enter/Esc/double-click).
            if (!FitsInRoom(buttonsSize, Vector2.Zero, safeRoom))
            {
                Hide();
                return;
            }

            bool showReason = reason.Length > 0;
            Vector2 reasonSize = Vector2.Zero;
            float reasonIconSize = KestrelChrome.Px(16) * g;
            float reasonPadX = KestrelChrome.Px(16), reasonPadY = KestrelChrome.Px(10);
            float maxReasonBoxW = Math.Min(MaxReasonWidth * Math.Min(g, 1.8f) + 2 * reasonPadX + reasonIconSize + innerGap, safeW);
            float reasonMaxText = Math.Max(40.0f, maxReasonBoxW - 2 * reasonPadX - reasonIconSize - innerGap);
            float reasonTextW = 0, reasonTextH = 0;
            if (showReason)
            {
                float naturalW = UiText.Width(m_ReasonText) + 4;
                reasonTextW = Math.Min(naturalW, reasonMaxText);
                reasonTextH = UiText.Wrap(m_ReasonText, reasonTextW, UiText.Line(m_ReasonText, KestrelChrome.SmallType)) + 4;
                float rh = Math.Max(buildH, reasonTextH + 2 * reasonPadY);
                float rw = reasonPadX + reasonIconSize + innerGap + reasonTextW + reasonPadX;
                if (rw <= safeW + 0.01f && rh <= safeH + 0.01f)
                    reasonSize = new Vector2(rw, rh);
                else
                    showReason = false;
            }

            Vector3 target = new Vector3(worldPoint.X - eye.X, worldPoint.Y + HeightOffset - eye.Y, worldPoint.Z - eye.Z);
            Vector2 seen = ArrivalMarker.Seen(target, ahead, right, up);
            Vector2 canvas = HudLayout.Canvas;
            Vector2 anchor = new Vector2(seen.X * canvas.X, seen.Y * canvas.Y);

            Vector4 feedBox = ReadShownBox(m_FeedEntity);
            if (feedBox.W > feedBox.Y)
                feedBox = new Vector4(feedBox.X, feedBox.Y, feedBox.Z, feedBox.W + KestrelChrome.Px(14));
            Vector4 hoverBox = ReadShownBox(m_HoverEntity);
            Vector2 buttonsPos, reasonPos;
            Vector2 curCursor = Input.GetMousePosition();
            Vector2 curViewport = Input.GetWindowSize();
            float ddx = worldPoint.X - m_LastWorldPoint.X;
            float ddy = worldPoint.Y - m_LastWorldPoint.Y;
            float ddz = worldPoint.Z - m_LastWorldPoint.Z;
            bool sameAnchor = m_Shown && m_HasLastWorldPoint && (ddx * ddx + ddy * ddy + ddz * ddz) <= 0.01f;
            if (!sameAnchor)
            {
                m_LastWorldPoint = worldPoint;
                m_HasLastWorldPoint = true;
                m_AnchorCursorBox = CursorClearanceBox(curCursor, curViewport, KestrelChrome.Px(36));
            }
            if (HoldsPosition(m_Shown, m_HasHeldPos, sameAnchor, Contains(curCursor, curViewport), IsButtonPressed))
            {
                // Keep the buttons stationary while hovered or pressed so hiding Run Hover
                // cannot yank Build/Cancel out from under the pointer mid-click.
                // If the reason plate just appeared (e.g. "Building..." after clicking Build),
                // compute its position beside the held buttons instead of reusing (0, 0).
                buttonsPos = m_HeldButtonsPos;
                reasonPos = showReason && !m_ReasonShown
                    ? PlaceReasonBeside(buttonsPos, buttonsSize, reasonSize, safeRoom, gap)
                    : m_HeldReasonPos;
            }
            else
            {
                (buttonsPos, reasonPos, _) = Place(anchor, buttonsSize, reasonSize, safeRoom, gap, feedBox, hoverBox, m_AnchorCursorBox);
            }
            m_PrevButtonsBox = m_LastButtonsBox;
            m_PrevReasonBox = m_LastReasonBox;
            m_HeldButtonsPos = buttonsPos;
            m_HeldReasonPos = reasonPos;
            m_HasHeldPos = true;
            m_LastButtonsBox = new Vector4(buttonsPos.X, buttonsPos.Y, buttonsPos.X + buttonsSize.X, buttonsPos.Y + buttonsSize.Y);
            m_LastReasonBox = showReason ? new Vector4(reasonPos.X, reasonPos.Y, reasonPos.X + reasonSize.X, reasonPos.Y + reasonSize.Y) : Vector4.Zero;

            m_Shown = true;
            m_ReasonShown = showReason;
            m_Visibility.SetShown(m_Build, true);
            m_Visibility.SetShown(m_Cancel, true);
            m_Visibility.SetShown(m_Reason, showReason);
            m_Visibility.SetShown(m_BuildRuleEntity, hasCost);
            m_Visibility.SetShown(m_BuildPriceEntity, hasCost);

            m_Visibility.Place(m_Build, buttonsPos, new Vector2(buildW, buildH));
            float x = padLeft;
            m_Visibility.Place(m_BuildIconEntity, new Vector2(x, (buildH - iconSize) * 0.5f), new Vector2(iconSize, iconSize));
            x += iconSize + innerGap;
            m_Visibility.Place(m_BuildLabelEntity, new Vector2(x, (buildH - labelH) * 0.5f), new Vector2(labelW, labelH));
            if (hasCost)
            {
                x += labelW + innerGap;
                float ruleH = buildH * 0.55f;
                m_Visibility.Place(m_BuildRuleEntity, new Vector2(x, (buildH - ruleH) * 0.5f), new Vector2(ruleW, ruleH));
                x += ruleW + innerGap;
                m_Visibility.Place(m_BuildPriceEntity, new Vector2(x, (buildH - labelH) * 0.5f), new Vector2(priceW, labelH));
            }

            m_Visibility.Place(m_Cancel, new Vector2(buttonsPos.X + buildW + gap, buttonsPos.Y), new Vector2(cancelSide, cancelSide));
            float cancelIcon = cancelSide * 0.48f;
            m_Visibility.Place(m_CancelIconEntity, new Vector2((cancelSide - cancelIcon) * 0.5f, (cancelSide - cancelIcon) * 0.5f), new Vector2(cancelIcon, cancelIcon));

            if (showReason)
            {
                m_Visibility.Place(m_Reason, reasonPos, reasonSize);
                m_Visibility.Place(m_ReasonIconEntity, new Vector2(reasonPadX, (reasonSize.Y - reasonIconSize) * 0.5f), new Vector2(reasonIconSize, reasonIconSize));
                m_Visibility.Place(m_ReasonTextEntity, new Vector2(reasonPadX + reasonIconSize + innerGap, (reasonSize.Y - reasonTextH) * 0.5f), new Vector2(reasonTextW, reasonTextH));
            }
        }

        /// <summary>Shows the small metre sign beside the selected point's edge grips (scene-local metres).</summary>
        public void ShowWidth(Vector3 gripA, Vector3 gripB, uint widthCm, Vector4? hudSafeRoom)
        {
            if (m_WidthTag == null || widthCm == 0)
            {
                HideWidth();
                return;
            }
            if (!Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 0.5f), out Vector3 eye, out Vector3 ahead) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(1, 0.5f), out _, out Vector3 right) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 1), out _, out Vector3 up))
            {
                HideWidth();
                return;
            }
            if (m_StyledVersion != KestrelStyle.Version)
                ApplyStyle();

            string text = FormatWidth(widthCm);
            if (text != m_LastWidth)
            {
                m_LastWidth = text;
                if (m_WidthText != null)
                    m_WidthText.Text = text;
            }

            float padX = KestrelChrome.Px(11), padY = KestrelChrome.Px(5);
            float textW = UiText.Width(m_WidthText);
            float textH = UiText.Line(m_WidthText, KestrelChrome.SmallType);
            var tagSize = new Vector2(textW + 2 * padX, textH + 2 * padY);

            Vector2 canvas = HudLayout.Canvas;
            Vector2 seenA = ArrivalMarker.Seen(new Vector3(gripA.X - eye.X, gripA.Y + 1.5f - eye.Y, gripA.Z - eye.Z), ahead, right, up);
            Vector2 seenB = ArrivalMarker.Seen(new Vector3(gripB.X - eye.X, gripB.Y + 1.5f - eye.Y, gripB.Z - eye.Z), ahead, right, up);
            Vector2 posA = new Vector2(seenA.X * canvas.X, seenA.Y * canvas.Y);
            Vector2 posB = new Vector2(seenB.X * canvas.X, seenB.Y * canvas.Y);

            Vector4 safeRoom = SafeRoom(hudSafeRoom);
            Vector4 feedBox = ReadShownBox(m_FeedEntity);
            if (feedBox.W > feedBox.Y)
                feedBox = new Vector4(feedBox.X, feedBox.Y, feedBox.Z, feedBox.W + KestrelChrome.Px(14));
            Vector4 hoverBox = ReadShownBox(m_HoverEntity);
            Vector2 pos = PlaceWidthTag(posA, posB, tagSize, safeRoom, m_LastButtonsBox, KestrelChrome.Px(14), m_LastReasonBox, feedBox, hoverBox);

            m_WidthShown = true;
            m_Visibility.SetShown(m_WidthTag, true);
            m_Visibility.Place(m_WidthTag, pos, tagSize);
            m_Visibility.Place(m_WidthTextEntity, new Vector2(padX, padY), new Vector2(textW, textH));
        }

        /// <summary>Places the width metre sign beside the outer right edge grip, clamped inside
        /// <paramref name="safeRoom"/> and nudged clear of <paramref name="avoidBox"/> and any HUD obstacles.</summary>
        internal static Vector2 PlaceWidthTag(Vector2 gripA, Vector2 gripB, Vector2 tagSize, Vector4 safeRoom, Vector4 avoidBox, float gap, params Vector4[] obstacles)
        {
            Vector2 outer = gripA.X >= gripB.X ? gripA : gripB;
            Vector2 inner = gripA.X >= gripB.X ? gripB : gripA;
            float x = outer.X + gap;
            if (x + tagSize.X > safeRoom.Z)
                x = inner.X - gap - tagSize.X;
            x = Clamp(x, safeRoom.X, safeRoom.Z - tagSize.X);
            float y = Clamp(outer.Y - tagSize.Y * 0.5f, safeRoom.Y, safeRoom.W - tagSize.Y);

            var all = new Vector4[1 + (obstacles?.Length ?? 0)];
            all[0] = avoidBox;
            if (obstacles != null)
                Array.Copy(obstacles, 0, all, 1, obstacles.Length);
            Vector2 nudged = DodgeObstacles(new Vector2(x, y), tagSize, safeRoom, KestrelChrome.Px(6), all);
            return nudged;
        }

        private static Vector4 ReadShownBox(Entity entity)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null || rect.AnchoredPosition.X > 50_000f || rect.SizeDelta.X <= 2f || rect.SizeDelta.Y <= 2f)
                return Vector4.Zero;
            var (pos, size) = CanvasRect.Resolve(Vector2.Zero, HudLayout.Canvas, rect.AnchorMin, rect.AnchorMax, rect.AnchoredPosition, rect.SizeDelta, rect.Pivot, rect.Scale);
            if (size.X <= 2f || size.Y <= 2f)
                return Vector4.Zero;
            return new Vector4(pos.X, pos.Y, pos.X + size.X, pos.Y + size.Y);
        }

        private static Vector4 SafeRoom(Vector4? hudSafeRoom)
        {
            float left = HudLayout.RailRight + KestrelStyle.PanelGap;
            float top = Math.Max(HudLayout.LeftTop, HudLayout.RightTop);
            float right = HudLayout.FreeRight;
            float bottom = HudLayout.ReadoutTop - KestrelStyle.PanelGap;
            if (hudSafeRoom is Vector4 room && room.Z > room.X && room.W > room.Y)
            {
                left = Math.Max(left, room.X);
                top = Math.Max(top, room.Y);
                right = Math.Min(right, room.Z);
                bottom = Math.Min(bottom, room.W);
            }
            if (right < left)
                right = left;
            if (bottom < top)
                bottom = top;
            return new Vector4(left, top, right, bottom);
        }

        /// <summary>Places the reason plate beside an already-placed (or held) Build+Cancel group inside
        /// <paramref name="safeRoom"/> so a newly-shown reason (such as "Building...") never jumps to (0, 0).</summary>
        internal static Vector2 PlaceReasonBeside(Vector2 buttonsPos, Vector2 buttonsSize, Vector2 reasonSize, Vector4 safeRoom, float gap)
        {
            if (reasonSize.X <= 0 || reasonSize.Y <= 0)
                return Vector2.Zero;
            float rxRight = buttonsPos.X + buttonsSize.X + gap;
            float rxLeft = buttonsPos.X - gap - reasonSize.X;
            float ryMid = Clamp(buttonsPos.Y + (buttonsSize.Y - reasonSize.Y) * 0.5f, safeRoom.Y, safeRoom.W - reasonSize.Y);
            if (rxRight + reasonSize.X <= safeRoom.Z)
                return new Vector2(rxRight, ryMid);
            if (rxLeft >= safeRoom.X)
                return new Vector2(rxLeft, ryMid);
            float rx = Clamp(buttonsPos.X, safeRoom.X, safeRoom.Z - reasonSize.X);
            float ryBelow = buttonsPos.Y + buttonsSize.Y + gap;
            if (ryBelow + reasonSize.Y <= safeRoom.W)
                return new Vector2(rx, ryBelow);
            return new Vector2(rx, Clamp(buttonsPos.Y - gap - reasonSize.Y, safeRoom.Y, safeRoom.W - reasonSize.Y));
        }

        /// <summary>True when <paramref name="buttonsSize"/> (and <paramref name="reasonSize"/> if present) can fit inside
        /// <paramref name="safeRoom"/> without overflowing onto adjacent panels.</summary>
        internal static bool FitsInRoom(Vector2 buttonsSize, Vector2 reasonSize, Vector4 safeRoom)
        {
            float roomW = Math.Max(0, safeRoom.Z - safeRoom.X);
            float roomH = Math.Max(0, safeRoom.W - safeRoom.Y);
            if (buttonsSize.X > roomW + 0.01f || buttonsSize.Y > roomH + 0.01f)
                return false;
            if (reasonSize.X > 0 && reasonSize.Y > 0 && (reasonSize.X > roomW + 0.01f || reasonSize.Y > roomH + 0.01f))
                return false;
            return true;
        }

        /// <summary>Places the Build+Cancel group (and optional reason plate beside it) near <paramref name="anchor"/>,
        /// clamped strictly inside <paramref name="safeRoom"/> (left, top, right, bottom) and clear of any
        /// <paramref name="obstacles"/> (such as HUD Feed or Run Hover) so it never lies over another panel.</summary>
        internal static (Vector2 ButtonsPos, Vector2 ReasonPos, bool ReasonOnLeft) Place(
            Vector2 anchor, Vector2 buttonsSize, Vector2 reasonSize, Vector4 safeRoom, float gap, params Vector4[] obstacles)
        {
            float roomW = Math.Max(0, safeRoom.Z - safeRoom.X);
            float roomH = Math.Max(0, safeRoom.W - safeRoom.Y);
            // Sketch placement: just above and to the left of the last point.
            float bx = Clamp(anchor.X - buttonsSize.X - gap, safeRoom.X, safeRoom.Z - buttonsSize.X);
            float by = Clamp(anchor.Y - buttonsSize.Y - gap, safeRoom.Y, safeRoom.W - buttonsSize.Y);

            Vector2 buttonsPos = new Vector2(bx, by);
            Vector2 reasonPos = Vector2.Zero;
            bool reasonOnLeft = false;

            if (reasonSize.X > 0 && reasonSize.Y > 0)
            {
                float combinedW = buttonsSize.X + gap + reasonSize.X;
                if (combinedW <= roomW)
                {
                    float rxRight = bx + buttonsSize.X + gap;
                    float rxLeft = bx - gap - reasonSize.X;
                    if (rxRight + reasonSize.X <= safeRoom.Z)
                    {
                        float ry = Clamp(by + (buttonsSize.Y - reasonSize.Y) * 0.5f, safeRoom.Y, safeRoom.W - reasonSize.Y);
                        reasonPos = new Vector2(rxRight, ry);
                    }
                    else if (rxLeft >= safeRoom.X)
                    {
                        float ry = Clamp(by + (buttonsSize.Y - reasonSize.Y) * 0.5f, safeRoom.Y, safeRoom.W - reasonSize.Y);
                        reasonPos = new Vector2(rxLeft, ry);
                        reasonOnLeft = true;
                    }
                    else
                    {
                        float pairLeft = Clamp(bx, safeRoom.X, safeRoom.Z - combinedW);
                        float ryFit = Clamp(by + (buttonsSize.Y - reasonSize.Y) * 0.5f, safeRoom.Y, safeRoom.W - reasonSize.Y);
                        buttonsPos = new Vector2(pairLeft, by);
                        reasonPos = new Vector2(pairLeft + buttonsSize.X + gap, ryFit);
                    }
                }
                else
                {
                    // Room is narrower than buttons + reason side by side: stack reason below (or above) buttons.
                    float stackH = buttonsSize.Y + gap + reasonSize.Y;
                    float topY = stackH <= roomH ? Clamp(by, safeRoom.Y, safeRoom.W - stackH) : safeRoom.Y;
                    float rx = Clamp(bx, safeRoom.X, safeRoom.Z - reasonSize.X);
                    float ryBelow = topY + buttonsSize.Y + gap;
                    if (ryBelow + reasonSize.Y <= safeRoom.W)
                    {
                        buttonsPos = new Vector2(bx, topY);
                        reasonPos = new Vector2(rx, ryBelow);
                    }
                    else
                    {
                        float ryAbove = Clamp(topY - gap - reasonSize.Y, safeRoom.Y, safeRoom.W - reasonSize.Y);
                        buttonsPos = new Vector2(bx, Clamp(ryAbove + reasonSize.Y + gap, safeRoom.Y, safeRoom.W - buttonsSize.Y));
                        reasonPos = new Vector2(rx, ryAbove);
                    }
                }
            }

            if (obstacles != null && obstacles.Length > 0)
            {
                bool hasReason = reasonSize.X > 0 && reasonSize.Y > 0;
                float minX = hasReason ? Math.Min(buttonsPos.X, reasonPos.X) : buttonsPos.X;
                float minY = hasReason ? Math.Min(buttonsPos.Y, reasonPos.Y) : buttonsPos.Y;
                float maxX = hasReason ? Math.Max(buttonsPos.X + buttonsSize.X, reasonPos.X + reasonSize.X) : buttonsPos.X + buttonsSize.X;
                float maxY = hasReason ? Math.Max(buttonsPos.Y + buttonsSize.Y, reasonPos.Y + reasonSize.Y) : buttonsPos.Y + buttonsSize.Y;
                var groupOrigin = new Vector2(minX, minY);
                var groupSize = new Vector2(maxX - minX, maxY - minY);
                Vector2 shifted = DodgeObstacles(groupOrigin, groupSize, safeRoom, gap, obstacles);
                float dx = shifted.X - groupOrigin.X;
                float dy = shifted.Y - groupOrigin.Y;
                buttonsPos = new Vector2(buttonsPos.X + dx, buttonsPos.Y + dy);
                if (hasReason)
                    reasonPos = new Vector2(reasonPos.X + dx, reasonPos.Y + dy);
            }

            return (buttonsPos, reasonPos, reasonOnLeft);
        }

        private static float OverlapArea(Vector2 pos, Vector2 size, Vector4 obs)
        {
            if (obs.Z <= obs.X || obs.W <= obs.Y)
                return 0;
            float ox = Math.Max(0, Math.Min(pos.X + size.X, obs.Z) - Math.Max(pos.X, obs.X));
            float oy = Math.Max(0, Math.Min(pos.Y + size.Y, obs.W) - Math.Max(pos.Y, obs.Y));
            return ox * oy;
        }

        private static Vector2 DodgeObstacles(Vector2 origin, Vector2 size, Vector4 safeRoom, float gap, Vector4[] obstacles)
        {
            float TotalOverlap(Vector2 p)
            {
                float sum = 0;
                foreach (Vector4 o in obstacles)
                    sum += OverlapArea(p, size, o);
                return sum;
            }

            float bestOverlap = TotalOverlap(origin);
            if (bestOverlap <= 0.01f)
                return origin;

            Vector2 best = origin;
            float bestDist = float.MaxValue;
            void TryCandidate(float cx, float cy)
            {
                var p = new Vector2(Clamp(cx, safeRoom.X, safeRoom.Z - size.X), Clamp(cy, safeRoom.Y, safeRoom.W - size.Y));
                float ov = TotalOverlap(p);
                float dx = p.X - origin.X, dy = p.Y - origin.Y;
                float dist = dx * dx + dy * dy;
                if (ov < bestOverlap - 0.01f || (Math.Abs(ov - bestOverlap) <= 0.01f && dist < bestDist))
                {
                    bestOverlap = ov;
                    best = p;
                    bestDist = dist;
                }
            }

            // Build candidate X and Y axes from origin, room edges, and every obstacle edge so
            // diagonal corners clearing two obstacles at once are always considered.
            int cap = 3 + obstacles.Length * 2;
            var xs = new float[cap];
            var ys = new float[cap];
            int nx = 0, ny = 0;
            xs[nx++] = origin.X;
            xs[nx++] = safeRoom.X;
            xs[nx++] = safeRoom.Z - size.X;
            ys[ny++] = origin.Y;
            ys[ny++] = safeRoom.Y;
            ys[ny++] = safeRoom.W - size.Y;
            foreach (Vector4 obs in obstacles)
            {
                if (obs.Z <= obs.X || obs.W <= obs.Y)
                    continue;
                xs[nx++] = obs.Z + gap;
                xs[nx++] = obs.X - gap - size.X;
                ys[ny++] = obs.W + gap;
                ys[ny++] = obs.Y - gap - size.Y;
            }
            for (int ix = 0; ix < nx; ++ix)
                for (int iy = 0; iy < ny; ++iy)
                    TryCandidate(xs[ix], ys[iy]);
            return best;
        }

        private void StyleBuild(bool canBuild)
        {
            if (m_BuildButton != null)
                m_BuildButton.Interactable = canBuild;

            Vector4 ink;
            if (KestrelChrome.HasForm)
            {
                PartPaint paint = KestrelChrome.Paint(UiPart.Button, canBuild ? UiPaint.Go : UiPaint.Off);
                KestrelChrome.Dress(m_BuildButton, UiPart.Button, paint);
                ink = paint.Ink;
            }
            else
            {
                KestrelChrome.Control(m_BuildButton);
                if (m_BuildButton != null)
                {
                    if (canBuild)
                    {
                        Vector4 fill = KestrelStyle.StateOpen;
                        m_BuildButton.NormalColor = fill;
                        m_BuildButton.HoveredColor = KestrelStyle.CompositeOver(new Vector4(1, 1, 1, 0.14f), fill);
                        m_BuildButton.PressedColor = KestrelStyle.CompositeOver(new Vector4(0, 0, 0, 0.18f), fill);
                        m_BuildButton.BorderColor = KestrelStyle.StateOpenBorder;
                    }
                    else
                    {
                        m_BuildButton.BorderColor = KestrelStyle.BorderSubtle;
                    }
                    m_BuildButton.ShadowOffset = new Vector2(0, KestrelChrome.Px(4));
                    m_BuildButton.ShadowBlur = KestrelChrome.Px(14);
                    m_BuildButton.ShadowColor = KestrelChrome.ShadowColor;
                }
                ink = canBuild ? KestrelStyle.ToneGlyph(BadgeTone.Good) : KestrelStyle.TextDisabled;
            }

            KestrelChrome.Icon(m_BuildIcon, canBuild ? "check" : "problems", ink);
            if (m_BuildLabel != null)
            {
                KestrelStyle.Heading(m_BuildLabel, applySize: false);
                m_BuildLabel.FontSize = KestrelChrome.BodyType;
                m_BuildLabel.Color = ink;
                m_BuildLabel.Alignment = 3;
            }
            if (m_BuildPrice != null)
            {
                KestrelStyle.NumericLabel(m_BuildPrice);
                m_BuildPrice.FontSize = KestrelChrome.BodyType;
                m_BuildPrice.Color = ink;
                m_BuildPrice.Alignment = 3;
            }
            if (m_BuildRule != null)
            {
                KestrelChrome.Clear(m_BuildRule);
                m_BuildRule.BackgroundColor = new Vector4(ink.X, ink.Y, ink.Z, 0.45f);
            }
        }

        private void StyleCancel(bool enabled)
        {
            if (m_CancelButton != null)
                m_CancelButton.Interactable = enabled;

            Vector4 ink;
            if (KestrelChrome.HasForm)
            {
                PartPaint paint = KestrelChrome.Paint(UiPart.Disc, enabled ? UiPaint.Stop : UiPaint.Off);
                KestrelChrome.Dress(m_CancelButton, UiPart.Disc, paint);
                ink = paint.Ink;
            }
            else
            {
                KestrelChrome.Control(m_CancelButton, pill: true);
                if (m_CancelButton != null)
                {
                    m_CancelButton.NormalColor = enabled ? KestrelStyle.StateClosedSoft : KestrelStyle.SurfaceRaised;
                    m_CancelButton.BorderColor = enabled ? KestrelStyle.StateClosedBorder : KestrelStyle.BorderSubtle;
                    m_CancelButton.ShadowOffset = new Vector2(0, KestrelChrome.Px(4));
                    m_CancelButton.ShadowBlur = KestrelChrome.Px(14);
                    m_CancelButton.ShadowColor = KestrelChrome.ShadowColor;
                }
                ink = enabled ? KestrelStyle.StateClosedText : KestrelStyle.TextDisabled;
            }
            KestrelChrome.Icon(m_CancelIcon, "close", ink);
        }

        private void StyleReason()
        {
            if (KestrelChrome.HasForm)
                KestrelChrome.Dress(m_ReasonPanel, UiPart.Station, UiPaint.Plain);
            else
                KestrelChrome.Card(m_ReasonPanel);

            Vector4 ink = KestrelChrome.HasForm ? KestrelChrome.Paint(UiPart.Station, UiPaint.Plain).Ink : KestrelStyle.Text;
            KestrelChrome.Icon(m_ReasonIcon, "problems", KestrelStyle.StateClosedText);
            KestrelChrome.Small(m_ReasonText, muted: false);
            if (m_ReasonText != null)
            {
                m_ReasonText.Color = ink;
                m_ReasonText.Alignment = 3;
            }
        }

        private void StyleWidth()
        {
            Vector4 ink;
            if (KestrelChrome.HasForm)
            {
                PartPaint paint = KestrelChrome.Paint(UiPart.Chip, UiPaint.Title);
                KestrelChrome.Dress(m_WidthPanel, UiPart.Chip, paint);
                ink = paint.Ink;
            }
            else
            {
                KestrelChrome.Card(m_WidthPanel);
                ink = KestrelStyle.Text;
            }
            if (m_WidthText != null)
            {
                KestrelStyle.NumericLabel(m_WidthText);
                m_WidthText.FontSize = KestrelChrome.SmallType;
                m_WidthText.Color = ink;
                m_WidthText.Alignment = 4;
            }
        }

        private static float Clamp(float value, float low, float high) => Math.Max(low, Math.Min(value, Math.Max(low, high)));
    }
}
