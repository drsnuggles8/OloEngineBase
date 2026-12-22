using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // Small helpers over today's runtime UI widgets, for what the engine does not
    // offer scripts yet (#1929 tracks the engine side): a click event, showing and
    // hiding a subtree, and asking whether the pointer is over a widget.

    /// <summary>A button click: pressed, then released while still over it.</summary>
    public sealed class ButtonClick
    {
        private readonly UIButtonComponent m_Button;
        private int m_LastState;

        public ButtonClick(Entity entity)
        {
            m_Button = entity?.GetComponent<UIButtonComponent>();
        }

        public bool IsBound => m_Button != null;

        /// <summary>Whether the button was held down at the last poll.</summary>
        public bool IsPressed => m_LastState == 2;

        /// <summary>Call once per frame; true on the frame the click completes.</summary>
        public bool Poll(bool enabled = true) => m_Button != null && Advance(ref m_LastState, m_Button.State, enabled);

        internal static bool Advance(ref int last, int state, bool enabled)
        {
            // 0 Normal, 1 Hovered, 2 Pressed, 3 Disabled. Consume the release
            // even while its action is blocked by a text field.
            bool clicked = enabled && last == 2 && state == 1;
            last = state;
            return clicked;
        }
    }

    /// <summary>Clicks on the rows of a list that can change its order while the button is down: a click
    /// means what the row showed when it was pressed, not what has moved there since.</summary>
    internal sealed class RowClicks<T> where T : struct
    {
        private readonly T?[] m_Held;
        private readonly bool[] m_IsHeld;

        public RowClicks(int rows)
        {
            m_Held = new T?[rows];
            m_IsHeld = new bool[rows];
        }

        /// <summary>Call once per frame and row with what the row shows. The item that was pressed, on the
        /// frame the click completes; else null.</summary>
        public T? Poll(int row, ButtonClick click, T? shown)
        {
            bool clicked = click.Poll();
            return Note(row, click.IsPressed, m_IsHeld[row] && !click.IsPressed && Input.IsMouseButtonDown(0), clicked, shown);
        }

        // With the mouse button still down the pointer can leave the row's button and come back: that is
        // the same press, so it keeps its item until the mouse is up.
        internal T? Note(int row, bool pressed, bool dragged, bool clicked, T? shown)
        {
            if (pressed && !m_IsHeld[row])
            {
                m_Held[row] = shown;
                m_IsHeld[row] = true;
            }
            T? result = clicked ? m_Held[row] : null;
            if (!pressed && !dragged)
                m_IsHeld[row] = false;
            return result;
        }
    }

    /// <summary>Shows and hides a widget subtree. The runtime UI has no visibility
    /// flag, so a hidden widget's anchored position is parked far outside the
    /// canvas; children follow their parent, and an off-screen button can be
    /// neither hovered nor clicked.</summary>
    public sealed class WidgetVisibility
    {
        private const float ParkedOffset = 100000.0f;
        private const float Tolerance = 0.01f;
        private readonly Dictionary<ulong, Vector2> m_Authored = new Dictionary<ulong, Vector2>();

        public void SetShown(Entity entity, bool shown)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            if (!m_Authored.TryGetValue(entity.ID, out Vector2 authored))
            {
                authored = rect.AnchoredPosition;
                // A save captures a hidden widget at its parked position. After a
                // load the new script instance sees that first, so un-park it here
                // or the widget could never be shown again.
                if (authored.X > ParkedOffset * 0.5f)
                    authored = new Vector2(authored.X - ParkedOffset, authored.Y);
                m_Authored[entity.ID] = authored;
            }
            Vector2 target = shown ? authored : new Vector2(authored.X + ParkedOffset, authored.Y);
            Vector2 current = rect.AnchoredPosition;
            if (Math.Abs(current.X - target.X) > Tolerance || Math.Abs(current.Y - target.Y) > Tolerance)
                rect.AnchoredPosition = target;
        }

        /// <summary>Moves and sizes a widget a script lays out at run time. Its new position becomes
        /// the one SetShown restores; a hidden widget stays parked, offset from it.</summary>
        public void Place(Entity entity, Vector2 position, Vector2 size)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            bool shown = IsShown(entity);
            m_Authored[entity.ID] = position;
            Vector2 target = shown ? position : new Vector2(position.X + ParkedOffset, position.Y);
            Vector2 current = rect.AnchoredPosition;
            if (Math.Abs(current.X - target.X) > Tolerance || Math.Abs(current.Y - target.Y) > Tolerance)
                rect.AnchoredPosition = target;
            Vector2 oldSize = rect.SizeDelta;
            if (Math.Abs(oldSize.X - size.X) > Tolerance || Math.Abs(oldSize.Y - size.Y) > Tolerance)
                rect.SizeDelta = size;
        }

        /// <summary>Moves a placed widget by an offset, once, after Place put it somewhere.</summary>
        public void Nudge(Entity entity, float x, float y)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null || !m_Authored.TryGetValue(entity.ID, out Vector2 authored))
                return;
            Place(entity, new Vector2(authored.X + x, authored.Y + y), rect.SizeDelta);
        }

        public bool IsShown(Entity entity)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            return rect != null && (!m_Authored.TryGetValue(entity.ID, out Vector2 authored) ||
                                    Math.Abs(rect.AnchoredPosition.X - authored.X) < ParkedOffset * 0.5f);
        }
    }

    /// <summary>The pixel rect of a widget parented directly under a
    /// ScaleWithScreenSize canvas, computed the way UILayoutSystem resolves it.</summary>
    public static class CanvasRect
    {
        public static float Scale(Vector2 viewport, Vector2 reference)
        {
            if (reference.X <= 0 || reference.Y <= 0 || viewport.X <= 0 || viewport.Y <= 0)
                return 1.0f;
            return Math.Min(viewport.X / reference.X, viewport.Y / reference.Y);
        }

        public static bool Contains(Entity widget, Vector2 cursor, Vector2 viewport, Vector2 reference)
        {
            var rect = widget?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return false;
            float scale = Scale(viewport, reference);
            var canvas = new Vector2(viewport.X / scale, viewport.Y / scale);
            Vector2 anchorMin = rect.AnchorMin, anchorMax = rect.AnchorMax, pivot = rect.Pivot, size = rect.SizeDelta;
            Vector2 localScale = rect.Scale;
            float minX = anchorMin.X * canvas.X, minY = anchorMin.Y * canvas.Y;
            float maxX = anchorMax.X * canvas.X, maxY = anchorMax.Y * canvas.Y;
            Vector2 offset = rect.AnchoredPosition;
            float x0, y0, w, h;
            if (Math.Abs(anchorMin.X - anchorMax.X) < 1e-5f && Math.Abs(anchorMin.Y - anchorMax.Y) < 1e-5f)
            {
                w = size.X * localScale.X;
                h = size.Y * localScale.Y;
                x0 = minX + offset.X - pivot.X * w;
                y0 = minY + offset.Y - pivot.Y * h;
            }
            else
            {
                // Stretched: resolve, then scale around the pivot, as ResolveRect does.
                x0 = minX + offset.X - size.X * pivot.X;
                y0 = minY + offset.Y - size.Y * pivot.Y;
                float uw = maxX + offset.X + size.X * (1 - pivot.X) - x0;
                float uh = maxY + offset.Y + size.Y * (1 - pivot.Y) - y0;
                w = uw * localScale.X;
                h = uh * localScale.Y;
                x0 += (uw - w) * pivot.X;
                y0 += (uh - h) * pivot.Y;
            }
            float px = cursor.X / scale, py = cursor.Y / scale;
            return px >= x0 && py >= y0 && px < x0 + w && py < y0 + h;
        }
    }
}
