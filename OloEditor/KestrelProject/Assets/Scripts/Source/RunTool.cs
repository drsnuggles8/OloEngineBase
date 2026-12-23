using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string FunRun_GetPreview(byte[] command, long[] numbers, out string warning);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int FunRun_ReadPreviewLine(float[] values);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool FunRun_GetSketch(ulong id, byte[] command, float[] heights);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong FunRun_GetAt(ref Vector3 hit);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string[] FunRun_GetNames();
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string FunRun_DescribeWarning(uint warning);
    }

    /// <summary>
    /// The toboggan run tool (#2185). Click the start, a few points down the hill and the finish; the module
    /// rounds the corners, lays the line on the snow and says how fast it gets, and the line shows it in
    /// colour while it follows the pointer. Drag a point to make a curve wider, pull its outer handle to make
    /// its wall higher, V puts waves on the stretch after it. A run that is too fast can be built; one a sled
    /// cannot ride at all cannot. The tool only previews and submits Kestrel.BuildFunRun.
    /// </summary>
    internal sealed class RunTool
    {
        private const int Limit = ConstructionCommands.MaxShapePoints;
        /// <summary>Values a step of the previewed line: X, height, Z, pace, speed in m/s.</summary>
        internal const int Stride = 5;
        private const int MostSteps = 400;
        private const int DefaultWallCm = 75, WallStepCm = 25;
        // The wall's handle stands this far from the middle of the bed, and a metre farther for each of these.
        private const float WallFrom = 4, WallCmPerMetre = 15;
        private static readonly uint[] s_Waves = { 0, 30, 50 };

        // FunRuns::BuildCommand, field for field (432 bytes).
        [StructLayout(LayoutKind.Sequential)]
        internal struct Command
        {
            public ulong Definition, TerrainSource, ForestSource;
            public long Cost;
            public uint Count, Reserved;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = Limit * 2)]
            public int[] Points;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = Limit)]
            public uint[] Walls;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = Limit)]
            public uint[] Waves;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 128)]
            public byte[] Name;
            public ulong Edit;
        }

        // The order of FunRun_GetPreview's numbers (GetPreview in KestrelFunRuns.cpp).
        internal enum Number
        {
            Cost, Credit, Terrain, Forest, BadPoint, BadStep, LengthCm, DropCm, SteepestPermille, Curves, Waves, Fun,
            FallsInTen, Seconds, TopSpeed, ClimbSeconds, SnowWallCm, Warning, WarningStep, Families, WalkSeconds, Lift, Count
        }

        private sealed class Point
        {
            public Vector3 Position;
            public uint WallCm = DefaultWallCm;
            public uint WavesCm;
        }

        private enum Drag { None, Point, Wall }

        private readonly List<Point> m_Line = new List<Point>();
        private readonly TrailDrawing m_Spots = new TrailDrawing();
        private readonly RunDrawing m_Bed = new RunDrawing();
        private readonly bool[] m_Held = new bool[(int)KeyCode.F2 + 1];
        private static readonly KeyCode[] s_TrackedKeys =
        {
            KeyCode.X, KeyCode.V, KeyCode.LeftBracket, KeyCode.RightBracket, KeyCode.Delete, KeyCode.Backspace, KeyCode.Enter, KeyCode.F2
        };
        private readonly long[] m_Numbers = new long[(int)Number.Count];
        private readonly float[] m_Steps = new float[MostSteps * Stride];
        private int m_StepCount;
        private string m_Definition, m_Problem, m_Kind = "Toboggan run";
        private uint m_MaxWallCm = 150, m_MaxWaveCm = 60;
        private string m_Name = "New toboggan run", m_Input, m_Warning, m_PreviewRefusal, m_CommandRefusal, m_Note;
        private Command m_Quote;
        private Vector3? m_Live;
        private int m_Selected = -1, m_Age;
        private bool m_Changed, m_Waiting;
        private ulong m_Edit;
        private Drag m_Drag;
        private const int MoveTicks = 5, RefreshTicks = 30;

        public bool Active { get; private set; }
        public bool Naming => m_Input != null;
        internal bool WantsKeyboard => Naming || (Active && Input.IsKeyJustPressed(KeyCode.F2));
        internal ulong? SubmittedSubject { get; private set; }
        internal Vector3 Eye { set => m_Spots.Eye = m_Bed.Eye = value; }
        internal string Refusal => m_CommandRefusal ?? m_PreviewRefusal;
        internal int Count => m_Line.Count;
        internal string DefinitionId => Active ? m_Definition : null;
        private Point Selected => m_Selected >= 0 && m_Selected < m_Line.Count ? m_Line[m_Selected] : null;

        /// <summary>The kinds of run the content offers, by name.</summary>
        internal static string[] Kinds()
        {
            if (GameContent.UnavailableReason != null)
                return Array.Empty<string>();
            string[] ids = GameContent.GetIds("FunRun");
            Array.Sort(ids, (a, b) => string.CompareOrdinal(GameContent.GetString(a, "Name"), GameContent.GetString(b, "Name")));
            return ids;
        }

        public void Start(string definitionId)
        {
            Cancel();
            Active = true;
            Array.Clear(m_Held, 0, m_Held.Length);
            m_Definition = definitionId;
            m_Problem = GameContent.UnavailableReason;
            if (m_Problem == null)
            {
                m_Kind = GameContent.GetString(definitionId, "Name");
                m_MaxWallCm = (uint)GameContent.GetInteger(definitionId, "MaxWallCm");
                m_MaxWaveCm = (uint)GameContent.GetInteger(definitionId, "MaxWaveCm");
            }
            m_Name = "New " + m_Kind.ToLowerInvariant();
            Changed();
        }

        /// <summary>Takes a built run up again. False when it is gone.</summary>
        internal bool Edit(ulong id)
        {
            var bytes = new byte[Marshal.SizeOf<Command>()];
            var heights = new float[Limit];
            if (!InternalCalls.FunRun_GetSketch(id, bytes, heights))
                return false;
            Command command = FromBytes(bytes);
            string kind = Array.Find(Kinds(), k => GameContent.GetReference(k) == command.Definition);
            if (kind == null)
                return false;
            Start(kind);
            m_Edit = id;
            m_Name = Encoding.UTF8.GetString(command.Name, 0, Array.IndexOf(command.Name, (byte)0));
            for (int i = 0; i < command.Count; ++i)
            {
                m_Line.Add(new Point
                {
                    Position = new Vector3(command.Points[2 * i] / 100f, heights[i], command.Points[2 * i + 1] / 100f),
                    WallCm = command.Walls[i], WavesCm = command.Waves[i]
                });
            }
            m_Selected = m_Line.Count > 2 ? 1 : 0;
            Changed();
            return true;
        }

        public void Cancel()
        {
            Active = false;
            m_Input = m_Warning = m_PreviewRefusal = m_CommandRefusal = m_Note = null;
            m_Waiting = false;
            m_Edit = 0;
            m_Line.Clear();
            m_Selected = -1;
            m_StepCount = 0;
            m_Live = null;
            m_Drag = Drag.None;
            m_Bed.Hide();
            m_Spots.Hide();
        }

        public void Outcome(BuildRequest request)
        {
            if (m_Waiting && request.State == BuildRequestState.Applied)
                Cancel();
            if (m_Waiting && request.State == BuildRequestState.Refused)
                m_CommandRefusal = request.Message;
            m_Waiting = false;
        }

        private void Changed()
        {
            m_CommandRefusal = m_Note = null;
            m_Changed = true;
        }

        internal void Place(Vector3 at)
        {
            if (m_Line.Count >= Limit)
            {
                m_Note = $"A run has at most {Limit} points. Move one, or press Enter to build.";
                return;
            }
            m_Line.Add(new Point { Position = at, WallCm = Math.Min(DefaultWallCm, m_MaxWallCm) });
            m_Selected = m_Line.Count - 1;
            Changed();
        }

        internal void Delete()
        {
            if (Selected == null)
                return;
            m_Line.RemoveAt(m_Selected);
            m_Selected = Math.Min(m_Selected, m_Line.Count - 1);
            Changed();
        }

        internal void RaiseWall(int cm)
        {
            if (Selected == null || m_MaxWallCm == 0)
                return;
            if (m_Selected == 0 || m_Selected == m_Line.Count - 1)
            {
                m_Note = "The start and the finish have no curve. Press X for a point between them.";
                return;
            }
            Selected.WallCm = (uint)Math.Max(0, Math.Min((int)m_MaxWallCm, (int)Selected.WallCm + cm));
            Changed();
        }

        /// <summary>None, low or high waves on the stretch after the selected point.</summary>
        internal void CycleWaves()
        {
            if (Selected == null || m_MaxWaveCm == 0)
                return;
            // The finish has no stretch after it: the one before it is meant.
            Point point = m_Line[Math.Max(0, Math.Min(m_Selected, m_Line.Count - 2))];
            int now = Array.IndexOf(s_Waves, point.WavesCm);
            point.WavesCm = Math.Min(s_Waves[(now + 1) % s_Waves.Length], m_MaxWaveCm);
            Changed();
        }

        /// <summary>The command for the points as they are, the pointer's included. Whoever draws from the
        /// bottom up means the same run: it always goes down.</summary>
        internal Command Payload(ulong definition, Vector3? live = null)
        {
            var points = new List<Point>(m_Line);
            if (live.HasValue && points.Count < Limit)
                points.Add(new Point { Position = live.Value, WallCm = Math.Min(DefaultWallCm, m_MaxWallCm) });
            int count = points.Count;
            bool upwards = count > 1 && points[0].Position.Y < points[count - 1].Position.Y;
            var command = new Command
            {
                Definition = definition, Edit = m_Edit, Count = (uint)count, Points = new int[Limit * 2],
                Walls = new uint[Limit], Waves = new uint[Limit], Name = new byte[128]
            };
            Encoding.UTF8.GetBytes(m_Name, 0, m_Name.Length, command.Name, 0);
            for (int i = 0; i < count; ++i)
            {
                Point point = points[upwards ? count - 1 - i : i];
                command.Points[2 * i] = checked((int)Math.Round(point.Position.X * 100.0));
                command.Points[2 * i + 1] = checked((int)Math.Round(point.Position.Z * 100.0));
                bool end = i == 0 || i == count - 1;
                command.Walls[i] = end ? 0 : point.WallCm;
                // Waves belong to the stretch after a point; turned round, that is the point beyond it.
                if (i < count - 1)
                    command.Waves[i] = upwards ? points[count - 2 - i].WavesCm : point.WavesCm;
            }
            return command;
        }

        private static byte[] Bytes(Command command)
        {
            var buffer = new byte[Marshal.SizeOf<Command>()];
            GCHandle pin = GCHandle.Alloc(buffer, GCHandleType.Pinned);
            try { Marshal.StructureToPtr(command, pin.AddrOfPinnedObject(), false); }
            finally { pin.Free(); }
            return buffer;
        }

        private static Command FromBytes(byte[] buffer)
        {
            GCHandle pin = GCHandle.Alloc(buffer, GCHandleType.Pinned);
            try { return Marshal.PtrToStructure<Command>(pin.AddrOfPinnedObject()); }
            finally { pin.Free(); }
        }

        internal long Get(Number number) => m_Numbers[(int)number];

        internal void Quote(Vector3? live)
        {
            m_Age = 0;
            m_Changed = false;
            m_Live = live;
            m_StepCount = 0;
            m_PreviewRefusal = m_Warning = null;
            Array.Clear(m_Numbers, 0, m_Numbers.Length);
            if (m_Line.Count + (live.HasValue ? 1 : 0) < 2)
                return;
            m_Quote = Payload(GameContent.GetReference(m_Definition), live);
            m_PreviewRefusal = InternalCalls.FunRun_GetPreview(Bytes(m_Quote), m_Numbers, out m_Warning);
            m_Quote.Cost = Get(Number.Cost);
            m_Quote.TerrainSource = (ulong)Get(Number.Terrain);
            m_Quote.ForestSource = (ulong)Get(Number.Forest);
            m_StepCount = InternalCalls.FunRun_ReadPreviewLine(m_Steps);
        }

        private bool Press(KeyCode key) => TrailTool.Pressed(ref m_Held[(int)key], Input.IsKeyDown(key), Input.IsKeyJustPressed(key));

        public string Update(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            SubmittedSubject = null;
            string status = UpdateSketch(cursor, click, active, request);
            foreach (KeyCode key in s_TrackedKeys)
                m_Held[(int)key] = Input.IsKeyDown(key);
            return status;
        }

        private string UpdateSketch(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            if (m_Waiting)
                return $"Building {m_Name}…";
            if (active && !Naming && m_Problem == null && Press(KeyCode.F2))
                m_Input = "";
            if (Naming)
            {
                m_Input = TrailTool.ApplyNameInput(m_Input, Input.GetTypedText(), out char finish);
                if (finish == '\r' && !string.IsNullOrWhiteSpace(m_Input))
                {
                    m_Name = m_Input.Trim();
                    Changed();
                }
                if (finish != '\0')
                    m_Input = null;
                return Naming ? $"Name of the run   {m_Input}_     Enter to save   Esc to keep {m_Name}" : m_Name;
            }
            if (m_Problem != null)
                return m_Problem;
            bool build = false;
            if (active)
            {
                if (Press(KeyCode.X) && m_Line.Count > 0)
                    m_Selected = (m_Selected + 1) % m_Line.Count;
                if (Press(KeyCode.LeftBracket))
                    RaiseWall(-WallStepCm);
                if (Press(KeyCode.RightBracket))
                    RaiseWall(WallStepCm);
                if (Press(KeyCode.V))
                    CycleWaves();
                if (Press(KeyCode.Delete) && !Input.IsKeyDown(KeyCode.LeftControl) && !Input.IsKeyDown(KeyCode.RightControl))
                    Delete();
                if (Press(KeyCode.Backspace) && m_Line.Count > 0)
                {
                    m_Selected = m_Line.Count - 1;
                    Delete();
                }
                build = Press(KeyCode.Enter) && m_Line.Count >= 2 && !request.IsPending;
            }
            Vector3? live = FollowPointer(cursor, click && active);
            if (build)
            {
                Quote(null);
                m_CommandRefusal = m_PreviewRefusal;
                if (m_PreviewRefusal == null)
                {
                    request.Track(GameCommands.Submit("Kestrel.BuildFunRun", m_Quote),
                                  m_Edit == 0 ? $"{m_Name} is built. Select it and send a test rider." : $"{m_Name} is changed. Send a test rider.");
                    SubmittedSubject = m_Edit;
                    m_Waiting = request.IsPending;
                    if (request.State == BuildRequestState.Refused)
                        m_CommandRefusal = request.Message;
                }
            }
            else
            {
                ++m_Age;
                bool moved = live.HasValue != m_Live.HasValue || (live.HasValue && TrailDrawing.Distance(live.Value, m_Live.Value) > 0.5f);
                if ((m_Changed && m_Drag == Drag.None) || ((m_Changed || moved) && m_Age >= MoveTicks) || m_Age >= RefreshTicks)
                    Quote(live);
            }
            Draw();
            return Words();
        }

        // Drags a handle, adds a point, or leads the open end along: the place it follows to.
        private Vector3? FollowPointer(Vector3? cursor, bool click)
        {
            if (!Input.IsMouseButtonDown(0) && !click)
                m_Drag = Drag.None;
            if (!cursor.HasValue)
                return null;
            Vector3 pointer = cursor.Value;
            if (m_Drag == Drag.Point && Selected != null)
            {
                if (TrailDrawing.Distance(pointer, Selected.Position) > 0.05f)
                {
                    Selected.Position = pointer;
                    Changed();
                }
                return null;
            }
            if (m_Drag == Drag.Wall && Selected != null && Outside(m_Selected) is Vector3 way)
            {
                Vector3 at = Selected.Position;
                float out_ = (pointer.X - at.X) * way.X + (pointer.Z - at.Z) * way.Z;
                uint wall = (uint)Math.Max(0, Math.Min((int)m_MaxWallCm, (int)Math.Round((out_ - WallFrom) * WallCmPerMetre / 5) * 5));
                if (wall != Selected.WallCm)
                {
                    Selected.WallCm = wall;
                    Changed();
                }
                return null;
            }
            if (Selected != null && WallHandle(m_Selected) is Vector3 handle && Near(handle, pointer, 1))
            {
                if (click)
                    m_Drag = Drag.Wall;
                return null;
            }
            for (int i = 0; i < m_Line.Count; ++i)
            {
                if (!Near(m_Line[i].Position, pointer, 1.4f))
                    continue;
                if (click)
                {
                    m_Selected = i;
                    m_Drag = Drag.Point;
                }
                return null;
            }
            // A run that is changed keeps its ends: a click takes hold of a point, it adds none beyond the finish.
            if (m_Edit != 0)
            {
                if (click)
                    InsertAt(pointer);
                return null;
            }
            if (click)
            {
                Place(pointer);
                return null;
            }
            return m_Line.Count > 0 && m_Line.Count < Limit && TrailDrawing.Distance(pointer, m_Line[m_Line.Count - 1].Position) > 3 ? pointer : (Vector3?)null;
        }

        // A new point where the player clicks on the drawn line.
        private bool InsertAt(Vector3 pointer)
        {
            if (m_Line.Count >= Limit)
                return false;
            int after = -1;
            float best = 12;
            for (int i = 1; i < m_Line.Count; ++i)
            {
                Vector3 a = m_Line[i - 1].Position, b = m_Line[i].Position;
                float x = b.X - a.X, z = b.Z - a.Z, square = x * x + z * z;
                float t = square > 0 ? Math.Max(0, Math.Min(1, ((pointer.X - a.X) * x + (pointer.Z - a.Z) * z) / square)) : 0;
                float dx = a.X + t * x - pointer.X, dz = a.Z + t * z - pointer.Z, distance = (float)Math.Sqrt(dx * dx + dz * dz);
                if (distance < best)
                {
                    best = distance;
                    after = i;
                }
            }
            if (after < 0)
                return false;
            m_Line.Insert(after, new Point { Position = pointer, WallCm = Math.Min(DefaultWallCm, m_MaxWallCm) });
            m_Selected = after;
            m_Drag = Drag.Point;
            Changed();
            return true;
        }

        private bool Near(Vector3 handle, Vector3 pointer, float times)
        {
            float x = handle.X - pointer.X, z = handle.Z - pointer.Z, radius = times * m_Spots.HandleRadius(handle);
            return x * x + z * z < radius * radius;
        }

        /// <summary>The way to the outside of the curve at a point, on the flat; nothing at the ends.</summary>
        internal Vector3? Outside(int point)
        {
            if (point <= 0 || point >= m_Line.Count - 1)
                return null;
            Vector3 a = m_Line[point - 1].Position, b = m_Line[point].Position, c = m_Line[point + 1].Position;
            Vector3 mine = Flat(a, b), next = Flat(b, c);
            // Away from where the line turns to.
            var outward = new Vector3(mine.X - next.X, 0, mine.Z - next.Z);
            float length = (float)Math.Sqrt(outward.X * outward.X + outward.Z * outward.Z);
            return length < 0.14f ? (Vector3?)null : new Vector3(outward.X / length, 0, outward.Z / length);
        }

        private static Vector3 Flat(Vector3 a, Vector3 b)
        {
            float x = b.X - a.X, z = b.Z - a.Z, length = Math.Max((float)Math.Sqrt(x * x + z * z), 0.001f);
            return new Vector3(x / length, 0, z / length);
        }

        private Vector3? WallHandle(int point) =>
            m_MaxWallCm > 0 && Outside(point) is Vector3 way ? m_Line[point].Position + way * (WallFrom + m_Line[point].WallCm / WallCmPerMetre) : (Vector3?)null;

        /// <summary>The numbers beside the pointer, and what is wrong with the line.</summary>
        internal string Card => !Active || Naming || m_Line.Count == 0 || m_StepCount < 2 ? null : (Refusal ?? m_Warning ?? "") + ((Refusal ?? m_Warning) == null ? "" : "\n") + Facts;

        /// <summary>Where that is, or nothing when it is everywhere.</summary>
        internal Vector3? CardPlace
        {
            get
            {
                long step = Refusal != null ? Get(Number.BadStep) : m_Warning != null ? Get(Number.WarningStep) : -1;
                int row = (int)step / 2;
                return step >= 0 && row < m_StepCount ? new Vector3(m_Steps[row * Stride], m_Steps[row * Stride + 1], m_Steps[row * Stride + 2]) : (Vector3?)null;
            }
        }

        private string Facts => $"{Get(Number.LengthCm) / 100} m long   {Get(Number.DropCm) / 100} m down   up to {Speed(Get(Number.TopSpeed))} km/h";

        internal static long Speed(long cmPerSecond) => (long)Math.Round(cmPerSecond * 0.036);

        private string Words()
        {
            if (m_Line.Count == 0)
                return $"{m_Name}\nClick where the run starts, high on the hill.";
            string title = m_Name;
            if (m_StepCount > 1)
            {
                title += $"   {Facts}   fun {Get(Number.Fun)}   {Get(Number.Seconds)} s down, {(Get(Number.ClimbSeconds) + 30) / 60} min up on foot";
                if (Get(Number.Lift) != 0)
                    title += " or by lift";
            }
            string next = m_Note ?? Refusal;
            if (next == null && m_Line.Count == 1)
                next = "Click down the hill for each curve, then the finish.";
            if (next == null)
            {
                next = m_Edit == 0 ? $"{KestrelMoney.FormatMoney(Get(Number.Cost))}   Enter builds it"
                                   : $"{KestrelMoney.FormatMoney(Math.Max(0, Get(Number.Cost) - Get(Number.Credit)))} more   Enter changes it";
                next += m_Warning != null ? $"   {m_Warning}" : Get(Number.FallsInTen) > 1 ? $"   {Get(Number.FallsInTen)} of 10 tip over." : "";
                if (Get(Number.Families) == 0)
                    next += "   Families stay away.";
                if (Get(Number.WalkSeconds) < 0)
                    next += "   Nobody walks this far: let it end nearer to the coach stop.";
                else if (Selected != null && Outside(m_Selected) != null)
                    next += $"   Wall {Selected.WallCm} cm" + (Get(Number.SnowWallCm) < Selected.WallCm ? $", today's snow is enough for {Get(Number.SnowWallCm)}." : ".");
            }
            return $"{title}\n{next}";
        }

        private void Draw()
        {
            Vector4 color = Refusal != null ? KestrelStyle.Invalid : KestrelStyle.Preview;
            if (m_StepCount > 1)
                m_Bed.Show(m_Steps, m_StepCount);
            else
                m_Bed.Hide();
            m_Spots.BeginSpots();
            if (CardPlace is Vector3 place)
                m_Spots.Bad(place);
            for (int i = 0; i < m_Line.Count; ++i)
                m_Spots.Handle(m_Line[i].Position, color, i == m_Selected);
            if (WallHandle(m_Selected) is Vector3 wall)
                m_Spots.SideHandle(wall, color);
            if (m_Live.HasValue)
                m_Spots.SideHandle(m_Live.Value, color);
            m_Spots.EndSpots();
        }
    }

    // The line of a toboggan run while it is drawn: its bed on the snow, turquoise where it is easy, yellow
    // where it is fast and red where it is too fast or too steep, one ground mark for each stretch of one colour.
    internal sealed class RunDrawing
    {
        private const byte Order = 11; // over a piste being drawn, under the handles (TrailDrawing)
        private const float HalfWidth = 2.2f;
        private static readonly Vector4[] s_Paces = { new Vector4(0.02f, 0.45f, 0.42f, 1), new Vector4(0.90f, 0.52f, 0.03f, 1), new Vector4(0.85f, 0.05f, 0.03f, 1) };

        private readonly List<GroundMark> m_Marks = new List<GroundMark>();
        private float[] m_Local = Array.Empty<float>();
        private long m_Shown;
        private bool m_SaidWhy;
        public Vector3 Eye;

        /// <summary>The first and last step of each stretch of one pace, sharing their ends.</summary>
        internal static List<(int First, int Last, int Pace)> Stretches(float[] steps, int count)
        {
            var out_ = new List<(int, int, int)>();
            int first = 0;
            for (int i = 1; i < count; ++i)
            {
                int pace = (int)steps[first * RunTool.Stride + 3];
                if (i + 1 < count && (int)steps[i * RunTool.Stride + 3] == pace)
                    continue;
                out_.Add((first, i, pace));
                first = i;
            }
            return out_;
        }

        public void Show(float[] steps, int count)
        {
            float near = float.MaxValue;
            unchecked
            {
                long key = count;
                for (int i = 0; i < count * RunTool.Stride; ++i)
                    if (i % RunTool.Stride != 4)
                        key = key * 1099511628211 + steps[i].GetHashCode();
                for (int i = 0; i < count; i += 8)
                    near = Math.Min(near, TrailDrawing.Distance(new Vector3(steps[i * RunTool.Stride], steps[i * RunTool.Stride + 1], steps[i * RunTool.Stride + 2]), Eye));
                int step = 0;
                while (step < 4 && near > 250 * (1 << step))
                    ++step;
                key = key * 31 + step;
                if (key == m_Shown && m_Marks.Count > 0 && m_Marks[0].IsShown)
                    return;
                m_Shown = key;
                Paint(steps, count, 1 << step);
            }
        }

        private void Paint(float[] steps, int count, float scale)
        {
            Vector3 origin = ConstructionCommands.WorldOrigin;
            if (m_Local.Length != count * 3)
                m_Local = new float[count * 3];
            var along = new float[count];
            for (int i = 0; i < count; ++i)
            {
                int k = i * RunTool.Stride;
                m_Local[3 * i] = steps[k] - origin.X;
                m_Local[3 * i + 1] = steps[k + 2] - origin.Z;
                m_Local[3 * i + 2] = Math.Max(HalfWidth, 0.8f * scale);
                if (i > 0)
                {
                    float x = steps[k] - steps[k - RunTool.Stride], z = steps[k + 2] - steps[k + 2 - RunTool.Stride];
                    along[i] = along[i - 1] + (float)Math.Sqrt(x * x + z * z);
                }
            }
            int used = 0;
            foreach (var (first, last, pace) in Stretches(steps, count))
            {
                if (used == m_Marks.Count)
                    m_Marks.Add(new GroundMark());
                float low = float.MaxValue, high = float.MinValue;
                for (int i = first; i <= last; ++i)
                {
                    low = Math.Min(low, steps[i * RunTool.Stride + 1]);
                    high = Math.Max(high, steps[i * RunTool.Stride + 1]);
                }
                Vector4 hue = s_Paces[Math.Max(0, Math.Min(pace, 2))];
                var style = GroundBandStyle.Plain(TrailDrawing.With(hue, 0.55f));
                style.Edge = TrailDrawing.With(hue, 1);
                style.EdgeWidth = Math.Min(0.3f * scale, 2);
                style.Texel = Math.Min(0.25f * scale, 1.5f);
                // Red also has arrow heads, so it does not depend on colour alone.
                if (pace == 2)
                {
                    style.Arrow = new Vector4(1, 1, 1, 0.9f);
                    style.ArrowSpacing = 8 * scale;
                    style.ArrowSize = 1.6f * scale;
                    style.ArrowStroke = 0.4f * scale;
                }
                string refusal = m_Marks[used++].DrawBand(m_Local, first, last, style, along[first], low - origin.Y, high - origin.Y, GroundMarkBlend.Paint, Order);
                if (refusal != null && !m_SaidWhy)
                {
                    m_SaidWhy = true;
                    Debug.LogError($"[Kestrel] The toboggan run being drawn is not shown on the ground: {refusal}");
                }
            }
            for (int i = used; i < m_Marks.Count; ++i)
                m_Marks[i].Hide();
        }

        public void Hide()
        {
            foreach (GroundMark mark in m_Marks)
                mark.Hide();
            m_Shown = 0;
        }
    }
}
