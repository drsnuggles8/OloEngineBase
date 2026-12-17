using OloEngine;

namespace UIData
{
    // One instance per HUD. Its public property is read by name on the
    // native UI pass. No managed calls per record or retained delegates.
    public class Counter : Entity
    {
        private float elapsed;
        public string Caption { get; private set; } = "Network   /   0 s";
        public int Sample { get; private set; } = 42;
        public int Unsafe { get { throw new System.InvalidOperationException("A binding invoked a getter"); } }

        public void OnCreate()
        {
            var data = GetComponent<UIDataComponent>();
            data.Property = HasComponent<UITextComponent>() ? nameof(Caption) : nameof(Sample);
        }

        public void ReadTraffic()
        {
            var data = GetComponent<UIDataComponent>();
            data.Source = "TestGame.Counters";
            data.Columns = "Total";
        }

        public void OnUpdate(float dt)
        {
            int before = (int)elapsed;
            elapsed += dt;
            if ((int)elapsed == before)
                return;
            Caption = "Network   /   " + (int)elapsed + " s";
            Sample++;
        }
    }
}
