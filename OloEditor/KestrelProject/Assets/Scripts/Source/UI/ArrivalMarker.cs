using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// "Guests arrive here", floating over the one place where they do, until they arrive by road (#2209). It is
    /// there while the lift tool is open and no lift starts there yet. Out of the picture it waits at the edge and
    /// points the way.
    /// </summary>
    internal sealed class ArrivalMarker
    {
        internal enum Way
        {
            Here,
            Left,
            Right,
            Up,
            Down
        }

        // Metres over the ground, so that it does not hide the place.
        private const float Over = 6;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private UIPanelComponent m_Plate;
        private UIImageComponent m_Icon, m_Pointer;
        private UITextComponent m_Label;
        private bool m_Shown = true; // until the first Hide has put a saved one away
        // The size of each text it shows, measured once for the player's text settings.
        private readonly Dictionary<string, Vector2> m_Sizes = new Dictionary<string, Vector2>();
        private float m_Drawn;

        public void Find(Func<string, Entity> named)
        {
            m_Plate = named("Arrival Marker")?.GetComponent<UIPanelComponent>();
            m_Icon = named("Arrival Marker Icon")?.GetComponent<UIImageComponent>();
            m_Label = named("Arrival Marker Label")?.GetComponent<UITextComponent>();
            m_Pointer = named("Arrival Marker Pointer")?.GetComponent<UIImageComponent>();
            m_Shown = true;
            Hide();
        }

        public void ApplyStyle()
        {
            m_Sizes.Clear();
            if (KestrelChrome.HasForm)
                KestrelChrome.Dress(m_Plate, UiPart.Station, UiPaint.Title);
            else
                KestrelChrome.Card(m_Plate);
            KestrelChrome.Strong(m_Label);
            if (KestrelChrome.HasForm && m_Label != null)
                m_Label.Color = Ink;
        }

        private static Vector4 Ink => KestrelChrome.HasForm ? KestrelChrome.Paint(UiPart.Station, UiPaint.Title).Ink : KestrelStyle.Text;

        public void Hide()
        {
            if (!m_Shown)
                return;
            m_Shown = false;
            SetShown(false, false);
        }

        private void SetShown(bool shown, bool pointer)
        {
            m_Visibility.SetShown(m_Plate?.Entity, shown);
            m_Visibility.SetShown(m_Icon?.Entity, shown);
            m_Visibility.SetShown(m_Label?.Entity, shown);
            m_Visibility.SetShown(m_Pointer?.Entity, pointer);
        }

        /// <summary>Shows it for a place on the ground, in metres from the scene's origin.</summary>
        public void Show(Vector3 place)
        {
            if (m_Plate == null || m_Label == null || !Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 0.5f), out Vector3 eye, out Vector3 ahead) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(1, 0.5f), out _, out Vector3 right) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 1), out _, out Vector3 up))
            {
                Hide();
                return;
            }
            var target = new Vector3(place.X - eye.X, place.Y + Over - eye.Y, place.Z - eye.Z);
            Vector2 seen = Seen(target, ahead, right, up);

            float g = UiText.Growth, pad = 8 * g, side = 16 * g, chevron = 11 * g;
            Vector2 canvas = HudLayout.Canvas;
            // The room the HUD leaves; the plate is laid out for the way it points, which depends on its size.
            var low = new Vector2(HudLayout.RailRight + KestrelStyle.PanelGap, HudLayout.LeftTop);
            var high = new Vector2(HudLayout.FreeRight, HudLayout.ReadoutTop - KestrelStyle.PanelGap);
            // The icons have no arrow up, so the words say it.
            string text = WayTo(seen, canvas, low, high) == Way.Up ? "Guests arrive further up" : "Guests arrive here";
            Vector2 written = SizeOf(text);
            float words = written.X, line = Math.Max(side, written.Y);
            var size = new Vector2(pad + side + 6 * g + words + pad, 5 * g + line + chevron + 3 * g);
            Vector2 at = Place(seen, canvas, size, low, high, out Way way);
            Text(text);
            m_Shown = true;
            SetShown(true, way != Way.Up);
            Vector4 ink = Ink;
            KestrelChrome.Icon(m_Icon, "guests", ink);
            m_Visibility.Place(m_Plate.Entity, at, size);
            m_Visibility.Place(m_Icon?.Entity, new Vector2(at.X + pad, at.Y + 5 * g + (line - side) * 0.5f), new Vector2(side, side));
            m_Visibility.Place(m_Label.Entity, new Vector2(at.X + pad + side + 6 * g, at.Y + 5 * g), new Vector2(words, line));
            if (way == Way.Up)
                return;
            KestrelChrome.Icon(m_Pointer, way == Way.Left ? "left" : way == Way.Right ? "right" : "down", ink);
            float x = way == Way.Left ? pad : way == Way.Right ? size.X - pad - chevron : Clamp(seen.X * canvas.X - at.X - chevron * 0.5f, pad, size.X - pad - chevron);
            m_Visibility.Place(m_Pointer?.Entity, new Vector2(at.X + x, at.Y + 5 * g + line), new Vector2(chevron, chevron));
        }

        private Vector2 SizeOf(string text)
        {
            if (Math.Abs(m_Drawn - UiText.Drawn) > 0.01f)
                m_Sizes.Clear();
            m_Drawn = UiText.Drawn;
            if (m_Sizes.TryGetValue(text, out Vector2 size))
                return size;
            m_Label.WordWrap = false;
            Text(text);
            return m_Sizes[text] = new Vector2(UiText.Width(m_Label), UiText.Measure(m_Label).Y);
        }

        private void Text(string text)
        {
            if (m_Label.Text != text)
                m_Label.Text = text;
        }

        /// <summary>Where a direction from the eye lies in the picture, 0 to 1 from its upper left corner. The rays
        /// through the middle, the right and the upper edge tell the camera's axes and its angle of view. What is not
        /// in front of the camera lies far outside, on the side one would turn to: a wide angle has no place in a
        /// picture, and dividing by a depth near zero would throw it from one side to the other.</summary>
        internal static Vector2 Seen(Vector3 target, Vector3 ahead, Vector3 right, Vector3 up)
        {
            float deep = Dot(target, ahead);
            float Along(Vector3 edge, out float half)
            {
                float share = Math.Max(Dot(edge, ahead), 0.0001f);
                var axis = new Vector3(edge.X / share - ahead.X, edge.Y / share - ahead.Y, edge.Z / share - ahead.Z);
                half = (float)Math.Sqrt(Math.Max(Dot(axis, axis), 0.000001f));
                return Dot(target, axis) / half;
            }
            float x = Along(right, out float wide), y = Along(up, out float high);
            float most = Math.Max(Math.Abs(x), Math.Abs(y));
            // Beyond four half pictures from the middle the direction is all that matters.
            if (deep <= most / 4 / Math.Max(wide, high))
                return most <= 0.001f ? new Vector2(0.5f, 100) : new Vector2(0.5f + 100 * x / most, 0.5f - 100 * y / most);
            return new Vector2(0.5f + 0.5f * x / wide / deep, 0.5f - 0.5f * y / high / deep);
        }

        internal static Way WayTo(Vector2 seen, Vector2 canvas, Vector2 low, Vector2 high)
        {
            float x = seen.X * canvas.X, y = seen.Y * canvas.Y;
            float left = low.X - x, over = x - high.X, above = low.Y - y, below = y - high.Y;
            float most = Math.Max(Math.Max(left, over), Math.Max(above, below));
            return most <= 0 ? Way.Here : below >= most ? Way.Down : above >= most ? Way.Up : left >= most ? Way.Left : Way.Right;
        }

        /// <summary>The plate's upper left corner: standing on the place, or at the edge of the room the HUD leaves,
        /// on the side where the place is.</summary>
        internal static Vector2 Place(Vector2 seen, Vector2 canvas, Vector2 size, Vector2 low, Vector2 high, out Way way)
        {
            float x = seen.X * canvas.X, y = seen.Y * canvas.Y;
            way = WayTo(seen, canvas, low, high);
            return new Vector2(Clamp(x - size.X * 0.5f, low.X, high.X - size.X), Clamp(y - size.Y, low.Y, high.Y - size.Y));
        }

        private static float Clamp(float value, float low, float high) => Math.Max(low, Math.Min(value, Math.Max(low, high)));
        private static float Dot(Vector3 a, Vector3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    }
}
