using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// A bus over the stop where guests get off the coach (#2209). It is there while the lift tool is open and
    /// no lift starts yet where they can walk to. Out of the picture it waits at the edge, with an arrow that points
    /// the way. The owner chose it: no plate, no words, the same in every theme.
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
        // The pictures (Tools/ArtPipeline/build_arrival_icon.py): 256 pixels a side with the bus, 152 wide, in the
        // middle. It is 76 pixels wide on a screen of 1080 lines.
        private const float Unit = 76 * KestrelChrome.PxToCanvas / 152, Side = 256;
        // Half of what is drawn, outline and arrow included.
        private const float HalfWide = 84, HalfHigh = 57, HalfWithArrowWide = 126, HalfWithArrowHigh = 100;

        private static readonly string[] s_Names = { "Arrival Bus", "Arrival Bus Left", "Arrival Bus Right", "Arrival Bus Up", "Arrival Bus Down" };
        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly Entity[] m_Pictures = new Entity[5];
        // Which picture is shown; -2 until the first Hide has put away what a save had shown.
        private int m_Shown = -2;

        public void Find(Func<string, Entity> named)
        {
            for (int i = 0; i < m_Pictures.Length; ++i)
                m_Pictures[i] = named(s_Names[i]);
            m_Shown = -2;
            Hide();
        }

        public void Hide() => ShowOnly(-1);

        private void ShowOnly(int picture)
        {
            if (picture == m_Shown)
                return;
            m_Shown = picture;
            for (int i = 0; i < m_Pictures.Length; ++i)
                m_Visibility.SetShown(m_Pictures[i], i == picture);
        }

        /// <summary>Shows it for a place on the ground, in metres from the scene's origin.</summary>
        public void Show(Vector3 place)
        {
            if (!Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 0.5f), out Vector3 eye, out Vector3 ahead) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(1, 0.5f), out _, out Vector3 right) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 1), out _, out Vector3 up))
            {
                Hide();
                return;
            }
            var target = new Vector3(place.X - eye.X, place.Y + Over - eye.Y, place.Z - eye.Z);
            Vector2 seen = Seen(target, ahead, right, up), canvas = HudLayout.Canvas;
            // The room the HUD leaves.
            var low = new Vector2(HudLayout.RailRight + KestrelStyle.PanelGap, HudLayout.LeftTop);
            var high = new Vector2(HudLayout.FreeRight, HudLayout.ReadoutTop - KestrelStyle.PanelGap);
            Way way = WayTo(seen, canvas, low, high);
            float unit = Unit * UiText.Growth;
            Vector2 size = SizeOf(way, unit), at = Place(seen, canvas, size, low, high, out _);
            // At the largest text a build card can take all the room there is.
            if (high.Y - low.Y < size.Y)
            {
                Hide();
                return;
            }
            ShowOnly((int)way);
            m_Visibility.Place(m_Pictures[(int)way], new Vector2(at.X + (size.X - Side * unit) * 0.5f, at.Y + (size.Y - Side * unit) * 0.5f), new Vector2(Side * unit, Side * unit));
        }

        /// <summary>What a picture takes up, its middle in the middle.</summary>
        internal static Vector2 SizeOf(Way way, float unit) =>
            new Vector2(2 * unit * (way == Way.Left || way == Way.Right ? HalfWithArrowWide : HalfWide), 2 * unit * (way == Way.Up || way == Way.Down ? HalfWithArrowHigh : HalfHigh));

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

        /// <summary>The picture's upper left corner: standing on the place, or at the edge of the room the HUD leaves,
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
