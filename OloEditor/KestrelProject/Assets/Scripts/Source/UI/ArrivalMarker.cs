using System;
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

        public void Find(Func<string, Entity> named)
        {
            m_Plate = named("Arrival Marker")?.GetComponent<UIPanelComponent>();
            m_Icon = named("Arrival Marker Icon")?.GetComponent<UIImageComponent>();
            m_Label = named("Arrival Marker Label")?.GetComponent<UITextComponent>();
            m_Pointer = named("Arrival Marker Pointer")?.GetComponent<UIImageComponent>();
            Hide();
        }

        public void ApplyStyle()
        {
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
            foreach (Component part in new Component[] { m_Plate, m_Icon, m_Label, m_Pointer })
                m_Visibility.SetShown(part?.Entity, false);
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
            Vector2 seen = Seen(target, ahead, right, up, out bool behind);

            float g = UiText.Growth, pad = 8 * g, side = 16 * g, chevron = 11 * g;
            Vector2 canvas = HudLayout.Canvas;
            // The room the HUD leaves; the plate is laid out for the way it points, which depends on its size.
            var low = new Vector2(HudLayout.RailRight + KestrelStyle.PanelGap, HudLayout.LeftTop);
            var high = new Vector2(HudLayout.FreeRight, HudLayout.ReadoutTop - KestrelStyle.PanelGap);
            m_Label.WordWrap = false;
            Text("Guests arrive here");
            float words = UiText.Width(m_Label), line = Math.Max(side, UiText.Measure(m_Label).Y);
            var size = new Vector2(pad + side + 6 * g + words + pad, 5 * g + line + chevron + 3 * g);
            Vector2 at = Place(seen, behind, canvas, size, low, high, out Way way);
            if (way == Way.Up)
            {
                // The icons have no arrow up, so the words say it.
                Text("Guests arrive further up");
                words = UiText.Width(m_Label);
                size.X = pad + side + 6 * g + words + pad;
                at = Place(seen, behind, canvas, size, low, high, out way);
            }
            foreach (Component part in new Component[] { m_Plate, m_Icon, m_Label })
                m_Visibility.SetShown(part?.Entity, true);
            m_Visibility.SetShown(m_Pointer?.Entity, way != Way.Up);
            KestrelChrome.Icon(m_Icon, "guests", Ink);
            KestrelChrome.Icon(m_Pointer, way == Way.Left ? "left" : way == Way.Right ? "right" : "down", Ink);
            m_Visibility.Place(m_Plate.Entity, at, size);
            m_Visibility.Place(m_Icon?.Entity, new Vector2(at.X + pad, at.Y + 5 * g + (line - side) * 0.5f), new Vector2(side, side));
            m_Visibility.Place(m_Label.Entity, new Vector2(at.X + pad + side + 6 * g, at.Y + 5 * g), new Vector2(words, line));
            float x = way == Way.Left ? pad : way == Way.Right ? size.X - pad - chevron : Clamp(seen.X * canvas.X - at.X - chevron * 0.5f, pad, size.X - pad - chevron);
            m_Visibility.Place(m_Pointer?.Entity, new Vector2(at.X + x, at.Y + 5 * g + line), new Vector2(chevron, chevron));
        }

        private void Text(string text)
        {
            if (m_Label.Text != text)
                m_Label.Text = text;
        }

        /// <summary>Where a direction from the eye lies in the picture, 0 to 1 from its upper left corner. The rays
        /// through the middle, the right and the upper edge tell the camera's axes and its angle of view.</summary>
        internal static Vector2 Seen(Vector3 target, Vector3 ahead, Vector3 right, Vector3 up, out bool behind)
        {
            float deep = Dot(target, ahead);
            behind = deep <= 0.01f;
            deep = Math.Max(Math.Abs(deep), 0.01f);
            float Along(Vector3 edge)
            {
                float share = Dot(edge, ahead);
                if (share <= 0.0001f)
                    return 0;
                var axis = new Vector3(edge.X / share - ahead.X, edge.Y / share - ahead.Y, edge.Z / share - ahead.Z);
                return Dot(target, axis) / Math.Max(Dot(axis, axis), 0.000001f) / deep;
            }
            return new Vector2(0.5f + 0.5f * Along(right), 0.5f - 0.5f * Along(up));
        }

        /// <summary>The plate's upper left corner: standing on the place, or at the edge of the room the HUD leaves,
        /// on the side where the place is.</summary>
        internal static Vector2 Place(Vector2 seen, bool behind, Vector2 canvas, Vector2 size, Vector2 low, Vector2 high, out Way way)
        {
            float x = seen.X * canvas.X, y = seen.Y * canvas.Y;
            way = Way.Here;
            // What is behind the camera of a map that looks down lies below the picture.
            if (behind)
                y = canvas.Y * 2;
            float left = low.X - x, over = x - high.X, above = low.Y - y, below = y - high.Y;
            float most = Math.Max(Math.Max(left, over), Math.Max(above, below));
            if (most > 0)
                way = below >= most ? Way.Down : above >= most ? Way.Up : left >= most ? Way.Left : Way.Right;
            return new Vector2(Clamp(x - size.X * 0.5f, low.X, high.X - size.X), Clamp(y - size.Y, low.Y, high.Y - size.Y));
        }

        private static float Clamp(float value, float low, float high) => Math.Max(low, Math.Min(value, Math.Max(low, high)));
        private static float Dot(Vector3 a, Vector3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    }
}
