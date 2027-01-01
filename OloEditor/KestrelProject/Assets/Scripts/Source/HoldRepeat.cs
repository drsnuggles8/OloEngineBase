namespace Kestrel
{
    // A key that acts when it is pressed and goes on acting while it is held. Only a press this saw starts it: a key that
    // was already down when the tool came into the hand, or when the interface came back, does nothing until it is let go.
    public sealed class HoldRepeat
    {
        private readonly float m_Delay;
        private readonly float m_Every;
        private float m_Wait;
        private bool m_Held;

        public HoldRepeat(float delay, float every)
        {
            m_Delay = delay;
            m_Every = every;
        }

        // Whether it acts in this frame. `down`: the key is down and the tool listens to it.
        public bool Step(bool pressed, bool down, float dt)
        {
            if (!down)
            {
                m_Held = false;
                return false;
            }
            if (pressed)
            {
                m_Held = true;
                m_Wait = m_Delay + m_Every;
                return true;
            }
            if (!m_Held)
                return false;
            m_Wait -= dt;
            if (m_Wait > 0.0f)
                return false;
            m_Wait += m_Every;
            return true;
        }

        public void Release() => m_Held = false;
    }
}
