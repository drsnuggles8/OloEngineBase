using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel
{
    /// <summary>Kestrel::FollowCamera::Target, field for field. Kind 0: nobody.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct FollowTarget
    {
        public uint Kind;
        public uint Place;
        public ulong Id;

        public const uint Person = 1, Carrier = 2, Coach = 3;

        public bool Is(FollowTarget other) => Kind == other.Kind && Place == other.Place && Id == other.Id;
    }

    internal static partial class InternalCalls
    {
        // Somebody, a coach or a lift's chair along the ray before `farthest`, near the camera. Absolute metres.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Follow_GetAlong(ref Vector3 origin, ref Vector3 direction, float farthest, out FollowTarget target);
        // "who\nwhat they are doing", or null once they are gone.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Follow_GetText(ref FollowTarget target);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Follow_Start(ref FollowTarget target);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void Follow_Stop();
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void Follow_ShowEyes(bool eyes);
        // Whether the camera follows somebody, whom, and whether through their eyes.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Follow_Get(out FollowTarget target, out bool eyes);
    }
}

namespace Kestrel.UI
{
    /// <summary>The card of somebody the player clicked (#2370): who it is, what they are doing, and one button that
    /// takes the camera along, then from behind to their eyes and back. In the middle at the lower edge, out of the
    /// way of what it shows. The camera itself is native (FollowCamera.h).</summary>
    internal sealed class FollowCard
    {
        private const float ReadSeconds = 0.1f;

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Card, m_Button, m_Close;
        private readonly UITextComponent m_Words, m_Label;
        private readonly UIImageComponent m_CloseIcon;
        private readonly ButtonClick m_Click, m_CloseClick;
        private FollowTarget m_Chosen;
        private bool m_Eyes;
        private float m_ReadAgo;
        private (string, string, int, float, int) m_Laid;

        public FollowCard(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Card = find("Follow Card");
            m_Words = find("Follow Words")?.GetComponent<UITextComponent>();
            m_Button = find("Follow Button");
            m_Label = find("Follow Button Label")?.GetComponent<UITextComponent>();
            m_Close = find("Follow Close");
            m_CloseIcon = find("Follow Close Icon")?.GetComponent<UIImageComponent>();
            m_Click = new ButtonClick(m_Button);
            m_CloseClick = new ButtonClick(m_Close);
            m_Visibility.SetShown(m_Card, false);
        }

        public bool IsOpen => m_Chosen.Kind != 0;
        public bool IsFollowing { get; private set; }

        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            IsOpen && CanvasRect.Contains(m_Card, cursor, viewport, KestrelStyle.CanvasSize);

        /// <summary>The player clicked this one. While the camera follows somebody it goes over to them.</summary>
        public void Choose(FollowTarget target)
        {
            if (IsFollowing && !m_Chosen.Is(target))
            {
                IsFollowing = InternalCalls.Follow_Start(ref target);
                m_Eyes = false; // it begins from behind, and C may come in the same frame
            }
            m_Chosen = target;
            m_ReadAgo = ReadSeconds;
        }

        /// <summary>The player clicked something else: the card goes, unless the camera is with them.</summary>
        public void LetGo()
        {
            if (!IsFollowing)
                m_Chosen = default;
        }

        /// <summary>Ends it: the camera is the player's again, where it is. False when there was nothing.</summary>
        public bool Close()
        {
            if (!IsOpen)
                return false;
            if (IsFollowing)
                InternalCalls.Follow_Stop();
            IsFollowing = false;
            m_Chosen = default;
            return true;
        }

        /// <summary>The button and its key: follow them, then from behind or through their eyes.</summary>
        public void Step()
        {
            if (!IsOpen)
                return;
            if (IsFollowing)
                InternalCalls.Follow_ShowEyes(m_Eyes = !m_Eyes);
            else
                IsFollowing = InternalCalls.Follow_Start(ref m_Chosen);
        }

        public void Update(float dt)
        {
            if (m_Click.Poll())
                Step();
            if (m_CloseClick.Poll())
                Close();
            // It ends by itself too: they have gone, or the player moved the camera.
            bool followed = InternalCalls.Follow_Get(out FollowTarget target, out bool eyes);
            if (followed)
                m_Chosen = target;
            else if (IsFollowing)
                m_Chosen = default;
            IsFollowing = followed;
            m_Eyes = eyes;
            m_ReadAgo += dt;
            if (IsOpen && m_ReadAgo >= ReadSeconds)
            {
                m_ReadAgo = 0;
                string text = InternalCalls.Follow_GetText(ref m_Chosen);
                if (text == null)
                {
                    // While the camera is with them it decides when they have gone.
                    if (!IsFollowing)
                        m_Chosen = default;
                }
                else if (m_Words != null && m_Words.Text != text)
                    m_Words.Text = text;
            }
            if (m_Visibility.IsShown(m_Card) != IsOpen)
                m_Visibility.SetShown(m_Card, IsOpen);
            if (IsOpen)
                Lay();
        }

        private string Label()
        {
            if (!IsFollowing)
                return "Follow";
            if (m_Eyes)
                return "From behind";
            return m_Chosen.Kind == FollowTarget.Person ? "Through their eyes" : m_Chosen.Kind == FollowTarget.Carrier ? "From the lift" : "From the front";
        }

        public void ApplyStyle()
        {
            var card = m_Card?.GetComponent<UIPanelComponent>();
            if (KestrelChrome.HasForm)
                KestrelChrome.Dress(card, UiPart.Station, UiPaint.Plain);
            else
                KestrelChrome.Card(card);
            KestrelChrome.Body(m_Words);
            KestrelChrome.Quiet(m_Button?.GetComponent<UIButtonComponent>(), m_Label, false);
            KestrelChrome.IconButton(m_Close?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            m_Laid = default;
        }

        // As wide as the words need, over a tool's line, and between what stands at the two sides.
        private void Lay()
        {
            string label = Label();
            var now = (m_Words?.Text, label, KestrelStyle.Version, UiText.Drawn, HudLayout.Revision);
            if (now.Equals(m_Laid))
                return;
            m_Laid = now;
            if (m_Label != null && m_Label.Text != label)
                m_Label.Text = label;
            const float Pad = 12, Gap = 8, Inset = 7;
            float left = HudLayout.RailRight + KestrelStyle.PanelGap, right = HudLayout.FreeRight;
            float button = UiText.Width(m_Label) + 2 * Pad;
            Vector2 close = KestrelChrome.CloseSize;
            float words = Math.Min(Math.Max(UiText.Width(m_Words), 150), Math.Max(right - left - button - close.X - 2 * Pad - 2 * Gap, 80));
            float tall = UiText.Wrap(m_Words, words);
            float height = Math.Max(tall, Math.Max(28 * UiText.Growth, close.Y)) + 2 * Inset;
            float width = Pad + words + Gap + button + Gap + close.X + Pad;
            float x = Math.Max(left, Math.Min((HudLayout.Canvas.X - width) * 0.5f, right - width));
            m_Visibility.Place(m_Card, new Vector2(x, HudLayout.ReadoutTop - KestrelStyle.PanelGap - height), new Vector2(width, height));
            m_Visibility.Place(m_Words?.Entity, new Vector2(Pad, (height - tall) * 0.5f), new Vector2(words, tall));
            var size = new Vector2(button, height - 2 * Inset);
            m_Visibility.Place(m_Button, new Vector2(Pad + words + Gap, Inset), size);
            m_Visibility.Place(m_Label?.Entity, default, size);
            m_Visibility.Place(m_Close, new Vector2(width - Pad - close.X, (height - close.Y) * 0.5f), close);
            KestrelChrome.FitIcon(m_CloseIcon, close, 1);
        }
    }
}
