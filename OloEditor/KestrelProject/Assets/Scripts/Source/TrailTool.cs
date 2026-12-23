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
        internal static extern string Trail_GetPreview(byte[] command, out long cost, out ulong terrain, out ulong forest,
                                                      out string assessed, out long credit, out int badPoint);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Trail_GetSnap(ref Vector3 hit, ulong edit = 0);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Trail_GetSketch(ulong id, byte[] command, float[] heights);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Trail_GetAt(ref Vector3 hit);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Construction_GetClosedReturn(ulong id);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string[] Trail_GetNames();
    }

    // One free sketch. The only write to simulation state is BuildTrail.
    internal sealed class TrailTool
    {
        private const int Limit = ConstructionCommands.MaxShapePoints;
        [StructLayout(LayoutKind.Sequential)]
        internal struct Command
        {
            public ulong Work, Advertised, From, To, TerrainSource, ForestSource;
            public long Cost;
            public uint Count;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = Limit * 2)]
            public int[] Points;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = Limit)]
            public uint[] Widths;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 128)]
            public byte[] Name;
            public uint Reserved;
            public ulong Edit;
        }

        private sealed class Point
        {
            public Vector3 Position;
            public ulong Join;
            public int Width;
            public uint ExactWidth;
        }

        private readonly List<Point> m_Line = new List<Point>();
        private readonly List<(Entity Box, TransformComponent Pose, MaterialComponent Material)> m_Ghosts =
            new List<(Entity, TransformComponent, MaterialComponent)>();
        private int m_Selected = -1;
        private ulong m_Edit;
        private int m_BadPoint = -1;
        internal int BadPoint => m_BadPoint;
        internal ulong? SubmittedSubject { get; private set; }
        private long m_Credit;
        private string m_Name = "New piste";
        private string m_Input;
        private string[] m_Ratings = Array.Empty<string>();
        private int m_Rating;
        private string m_Label, m_Region;
        private string m_Title;
        private (int Selection, int Count, int Width, ulong Snap, ulong Join, ulong Rule, string Name) m_TitleKey;
        // Leave lateral room for a short surface lift's towers on a first sketch.
        // A player adjustment persists across the next sketch.
        private int m_DefaultWidth = 12;
        private bool m_Waiting;
        private string m_Problem, m_PreviewRefusal, m_CommandRefusal, m_Assessed;
        internal string Refusal => EditRefusal ?? m_CommandRefusal ?? m_PreviewRefusal;
        private Command m_Quote;
        private int m_Age;
        private static readonly KeyCode[] s_TrackedKeys =
        {
            KeyCode.R, KeyCode.X, KeyCode.LeftBracket, KeyCode.RightBracket,
            KeyCode.Delete, KeyCode.Enter, KeyCode.F2
        };
        private readonly bool[] m_Held = new bool[(int)KeyCode.F2 + 1];
        private const int RefreshTicks = 15;
        public ulong Rating { get; private set; }
        internal string EditRefusal { get; private set; }
        public bool Active { get; private set; }
        public bool Naming => m_Input != null;
        internal bool WantsKeyboard => Naming || (Active && Input.IsKeyJustPressed(KeyCode.F2));
        private Point Selected => m_Selected >= 0 ? m_Line[m_Selected] : null;

        public void Start()
        {
            Cancel();
            Active = true;
            Array.Clear(m_Held, 0, m_Held.Length);
            m_Name = "New piste";
            m_Age = RefreshTicks;
            m_Problem = GameContent.UnavailableReason;
            if (m_Problem != null)
                return;
            m_Ratings = GameContent.GetIds("PisteRule");
            Array.Sort(m_Ratings, (a, b) =>
            {
                int region = string.CompareOrdinal(GameContent.GetString(a, "Convention"), GameContent.GetString(b, "Convention"));
                if (region != 0)
                    return region;
                int rank = GameContent.GetInteger(a, "Rank").CompareTo(GameContent.GetInteger(b, "Rank"));
                return rank != 0 ? rank : string.CompareOrdinal(a, b);
            });
            if (m_Ratings.Length > 0)
                SelectRating(0);
        }

        internal bool Edit(ulong id)
        {
            var bytes = new byte[Marshal.SizeOf<Command>()];
            var heights = new float[Limit];
            if (!InternalCalls.Trail_GetSketch(id, bytes, heights))
                return false;
            var pin = GCHandle.Alloc(bytes, GCHandleType.Pinned);
            Command command;
            try { command = Marshal.PtrToStructure<Command>(pin.AddrOfPinnedObject()); }
            finally { pin.Free(); }
            Start();
            int rating = Array.FindIndex(m_Ratings, r => GameContent.GetReference(r) == command.Advertised);
            if (rating < 0)
            {
                Cancel();
                return false;
            }
            SelectRating(rating);
            m_Edit = id;
            m_Name = Encoding.UTF8.GetString(command.Name, 0, Array.IndexOf(command.Name, (byte)0));
            for (int i = 0; i < command.Count; ++i)
            {
                var point = new Vector3(command.Points[2 * i] / 100f, heights[i], command.Points[2 * i + 1] / 100f);
                m_Line.Add(new Point { Position = point, Width = (int)command.Widths[i] / 100,
                    ExactWidth = command.Widths[i], Join = i == 0 ? command.From : i + 1 == command.Count ? command.To : 0 });
            }
            m_Selected = 0;
            return true;
        }

        private void SketchChanged()
        {
            m_CommandRefusal = null;
            m_Age = RefreshTicks;
        }

        private void SelectRating(int index)
        {
            m_Rating = index;
            string id = m_Ratings[index];
            Rating = GameContent.GetReference(id);
            m_Label = GameContent.GetString(id, "Name");
            m_Region = GameContent.GetString(id, "Convention");
            SketchChanged();
        }

        public void Cancel()
        {
            Active = false;
            m_CommandRefusal = m_PreviewRefusal = EditRefusal = null;
            m_Input = null;
            m_Waiting = false;
            m_Edit = 0;
            m_BadPoint = -1;
            m_Line.Clear();
            m_Selected = -1;
            TrimGhosts(0);
        }

        internal void TrackSubmission(BuildRequest request)
        {
            SubmittedSubject = m_Edit;
            m_Waiting = request.IsPending;
            m_CommandRefusal = request.State == BuildRequestState.Refused ? request.Message : null;
        }

        public void Outcome(BuildRequest request)
        {
            if (m_Waiting && request.State == BuildRequestState.Applied)
                Cancel();
            if (m_Waiting && request.State == BuildRequestState.Refused)
                m_CommandRefusal = request.Message;
            m_Waiting = false;
        }

        internal void Place(Vector3 hit, ulong join, bool move)
        {
            EditRefusal = null;
            if (move && Selected != null)
            {
                Selected.Position = hit;
                Selected.Join = join;
            }
            else if (m_Line.Count < Limit)
            {
                int insert = m_Edit == 0 ? m_Line.Count : m_Selected + 1;
                m_Line.Insert(insert, new Point { Position = hit, Join = join, Width = Selected?.Width ?? m_DefaultWidth });
                m_Selected = insert;
            }
            else
            {
                EditRefusal = $"Limit of {Limit} points. Move or delete a point, or build this run and continue from its end.";
                return;
            }
            SketchChanged();
        }

        internal void Resize(int delta)
        {
            SketchChanged();
            int width = Math.Max(1, Math.Min(200, (Selected?.Width ?? m_DefaultWidth) + delta));
            if (Selected == null)
                m_DefaultWidth = width;
            else
            {
                Selected.Width = width;
                Selected.ExactWidth = 0;
            }
        }

        internal void Delete()
        {
            if (Selected == null)
                return;
            SketchChanged();
            EditRefusal = null;
            m_Line.RemoveAt(m_Selected);
            m_Selected = Math.Min(m_Selected, m_Line.Count - 1);
        }

        internal Command Payload(ulong work, ulong advertised)
        {
            var command = new Command
            {
                Work = work, Advertised = advertised, Edit = m_Edit, Count = (uint)m_Line.Count,
                Points = new int[Limit * 2], Widths = new uint[Limit], Name = new byte[128]
            };
            Encoding.UTF8.GetBytes(m_Name, 0, m_Name.Length, command.Name, 0);
            for (int i = 0; i < m_Line.Count; ++i)
            {
                Point point = m_Line[i];
                command.Points[2 * i] = checked((int)Math.Round(point.Position.X * 100.0));
                command.Points[2 * i + 1] = checked((int)Math.Round(point.Position.Z * 100.0));
                command.Widths[i] = point.ExactWidth != 0 ? point.ExactWidth : (uint)point.Width * 100;
            }
            if (m_Line.Count > 0)
            {
                command.From = m_Line[0].Join;
                command.To = m_Line[m_Line.Count - 1].Join;
            }
            return command;
        }

        internal static string Quote(ref Command command, out string assessed) => Quote(ref command, out assessed, out _, out _);

        private static string Quote(ref Command command, out string assessed, out long credit, out int badPoint)
        {
            var buffer = new byte[Marshal.SizeOf<Command>()];
            GCHandle pin = GCHandle.Alloc(buffer, GCHandleType.Pinned);
            try { Marshal.StructureToPtr(command, pin.AddrOfPinnedObject(), false); }
            finally { pin.Free(); }
            return InternalCalls.Trail_GetPreview(buffer, out command.Cost, out command.TerrainSource,
                                                  out command.ForestSource, out assessed, out credit, out badPoint);
        }

        // A held key can appear both in the event latch and in the next
        // polled frame. Accept one transition, retaining taps between ticks.
        internal static bool Pressed(ref bool held, bool down, bool latched)
        {
            bool fire = !held && (down || latched);
            held = down;
            return fire;
        }

        private bool Press(KeyCode key) =>
            Pressed(ref m_Held[(int)key], Input.IsKeyDown(key), Input.IsKeyJustPressed(key));

        internal static string ApplyNameInput(string current, string input, out char finish)
        {
            finish = '\0';
            if (string.IsNullOrEmpty(input))
                return current;
            var text = new StringBuilder(current);
            // Keep processing edits at the length limit: a later Backspace
            // in the same tick can make space again.
            for (int i = 0; i < input.Length; ++i)
            {
                char next = input[i];
                if (next == '\r' || next == '\u001b')
                {
                    finish = next;
                    break;
                }
                if (next == '\b')
                {
                    if (text.Length > 0)
                        text.Length -= char.IsLowSurrogate(text[text.Length - 1]) ? 2 : 1;
                    continue;
                }
                // 32 UTF-16 units fit the 127-byte UTF-8 field. Neither
                // insertion nor deletion may split a surrogate pair.
                if (char.IsSurrogatePair(input, i))
                {
                    if (text.Length <= 30)
                        text.Append(next).Append(input[i + 1]);
                    ++i;
                }
                else if (text.Length < 32 && !char.IsControl(next) && !char.IsSurrogate(next))
                    text.Append(next);
            }
            return text.ToString();
        }

        private void EditName()
        {
            m_Input = ApplyNameInput(m_Input, Input.GetTypedText(), out char finish);
            if (finish == '\u001b')
                m_Input = null;
            else if (finish == '\r')
            {
                if (!string.IsNullOrWhiteSpace(m_Input))
                {
                    m_Name = m_Input.Trim();
                    SketchChanged();
                }
                m_Input = null;
            }
        }

        public string Update(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            SubmittedSubject = null;
            string status = UpdateSketch(cursor, click, active, request);
            // Sample every tracked shortcut key on every tick so a key held
            // while naming or outside the viewport cannot fire as a new press
            // when its action becomes eligible.
            foreach (KeyCode key in s_TrackedKeys)
                m_Held[(int)key] = Input.IsKeyDown(key);
            return status;
        }

        internal bool Confirm(bool down, bool latched)
        {
            // Consume the edge while the sketch is short, too. Holding
            // Enter when adding the second point must never buy a run.
            bool pressed = Pressed(ref m_Held[(int)KeyCode.Enter], down, latched);
            return pressed && m_Line.Count >= 2;
        }

        internal void RefreshQuote()
        {
            m_Age = 0;
            m_Quote = Payload(GameContent.GetReference("kestrel.work.trail"), Rating);
            m_PreviewRefusal = Quote(ref m_Quote, out m_Assessed, out m_Credit, out m_BadPoint);
            if (m_PreviewRefusal == null || m_BadPoint >= 0)
                return;
            for (int i = 1; i < m_Line.Count; ++i)
            {
                if (m_PreviewRefusal.StartsWith($"Section {i}.", StringComparison.Ordinal))
                {
                    m_BadPoint = i;
                    break;
                }
            }
        }

        private string UpdateSketch(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            if (m_Waiting)
                return $"Building {m_Name}…";
            if (active && !Naming && m_Problem == null && m_Ratings.Length != 0 && Press(KeyCode.F2))
                m_Input = "";
            if (Naming)
            {
                // The viewport only gates starting an edit. Once the field is
                // open it owns typed text wherever the pointer is, or the
                // tick drops characters, Enter and Escape.
                EditName();
                return Naming ? $"Piste name   {m_Input}_     Enter to save   Esc to keep {m_Name}" : m_Name;
            }
            if (m_Problem != null)
                return m_Problem;
            if (m_Ratings.Length == 0)
                return "No piste ratings are loaded.";
            ulong snap = 0;
            Vector3 hit = cursor ?? Vector3.Zero;
            if (cursor.HasValue)
                snap = InternalCalls.Trail_GetSnap(ref hit, m_Edit);
            if (active)
            {
                if (Press(KeyCode.R))
                    SelectRating((m_Rating + 1) % m_Ratings.Length);
                // Tab also gives the editor toolbar keyboard focus in Play.
                if (Press(KeyCode.X) && m_Line.Count > 0)
                    m_Selected = (m_Selected + 1) % m_Line.Count;
                if (Press(KeyCode.LeftBracket))
                    Resize(-2);
                if (Press(KeyCode.RightBracket))
                    Resize(2);
                if (Press(KeyCode.Delete) && !Input.IsKeyDown(KeyCode.LeftControl) && !Input.IsKeyDown(KeyCode.RightControl))
                    Delete();
                if (click && cursor.HasValue)
                    Place(hit, snap, Input.IsKeyDown(KeyCode.LeftShift) || Input.IsKeyDown(KeyCode.RightShift));
            }
            var titleKey = (m_Selected, m_Line.Count, Selected?.Width ?? m_DefaultWidth, snap, Selected?.Join ?? 0, Rating, m_Name);
            if (!m_TitleKey.Equals(titleKey))
            {
                m_TitleKey = titleKey;
                string point = $"Point {m_Selected + 1}/{m_Line.Count}   {m_TitleKey.Width} m";
                if (Selected?.Join > 0 && (m_Selected == 0 || m_Selected + 1 == m_Line.Count))
                    point += $"   Joined #{Selected.Join}";
                if (snap != 0)
                    point += $"   Snap #{snap}";
                m_Title = $"{m_Name}   {point}   Advertise {m_Region} {m_Label}";
            }
            bool build = active && Confirm(Input.IsKeyDown(KeyCode.Enter), Input.IsKeyJustPressed(KeyCode.Enter)) && !request.IsPending;
            if (m_Line.Count < 2)
            {
                Draw(cursor.HasValue ? hit : (Vector3?)null, true);
                return $"{m_Title}\nClick the mountain to {(m_Line.Count == 0 ? "start" : "extend")} the piste";
            }

            if (build)
                m_CommandRefusal = EditRefusal = null;
            if (build || ++m_Age >= RefreshTicks)
                RefreshQuote();
            Draw(cursor.HasValue ? hit : (Vector3?)null, Refusal == null);
            if (build && m_PreviewRefusal == null)
            {
                string result = m_Edit == 0 ? "built" : "edited";
                request.Track(GameCommands.Submit("Kestrel.BuildTrail", m_Quote), $"{m_Name} {result}   Assessed {m_Assessed}   Advertised {m_Label}");
                TrackSubmission(request);
            }
            if (Refusal != null && Refusal.Contains("tower stands inside the trail"))
                return $"{m_Title}\nTower inside piste. Move the marked bend out or use [ to narrow it.";
            string action = m_Edit == 0 ? $"build it for {KestrelMoney.FormatMoney(m_Quote.Cost)}"
                                        : $"replace it for {KestrelMoney.FormatMoney(m_Quote.Cost)}, {KestrelMoney.FormatMoney(m_Credit)} back";
            string verdict = Refusal == null
                ? $"Enter to {action}, or click to extend it"
                : ConstructionCommands.Advice(Refusal);
            return $"{m_Title}   Assessed {m_Assessed ?? "—"}\n{verdict}";
        }

        private void Draw(Vector3? cursor, bool valid)
        {
            int used = 0;
            var localOffset = ConstructionCommands.WorldOrigin * -1 + new Vector3(0, 1, 0);
            var color = valid || m_BadPoint >= 0 ? KestrelStyle.Preview : KestrelStyle.Invalid;
            var active = KestrelStyle.Selected;
            for (int i = 0; i < m_Line.Count; ++i)
            {
                Point p = m_Line[i];
                var center = p.Position + localOffset;
                bool bad = !valid && i == m_BadPoint;
                Box(used++, center, bad ? new Vector3(8, 22, 8) : new Vector3(4, 8, 4),
                    Vector3.Zero, bad ? KestrelStyle.Invalid : i == m_Selected ? active : color);
                if (i == 0)
                    continue;
                Point prev = m_Line[i - 1];
                var along = p.Position + prev.Position * -1;
                float run = (float)Math.Sqrt(along.X * along.X + along.Z * along.Z);
                if (run < 0.01f)
                    continue;
                var normal = new Vector3(-along.Z / run, 0, along.X / run);
                for (int side = -1; side <= 1; side += 2)
                {
                    var end = center + normal * (side * p.Width * 0.5f);
                    var span = along + normal * (side * (p.Width - prev.Width) * 0.5f);
                    float horizontal = (float)Math.Sqrt(span.X * span.X + span.Z * span.Z);
                    float length = (float)Math.Sqrt(horizontal * horizontal + span.Y * span.Y);
                    var rotation = new Vector3(-(float)Math.Atan2(span.Y, horizontal), (float)Math.Atan2(span.X, span.Z), 0);
                    Box(used++, end + span * -0.5f, new Vector3(1.8f, 2.5f, length), rotation, bad ? KestrelStyle.Invalid : color);
                }
            }
            if (cursor.HasValue)
                Box(used++, cursor.Value + localOffset, new Vector3(2, 4, 2), Vector3.Zero, active);
            TrimGhosts(used);
        }

        private void Box(int index, Vector3 position, Vector3 size, Vector3 rotation, Vector4 color)
        {
            if (index > m_Ghosts.Count)
                return; // a previous request could not be queued
            if (index == m_Ghosts.Count || !m_Ghosts[index].Box.IsValid)
            {
                // CreateBuildBox queues the spawn with its full pose. The
                // returned ID is live to scripts immediately, but has no
                // transform until the drain.
                var box = Scene.CreateBuildBox("Trail preview", position, size, color, runtimeOwned: true, rotation: rotation);
                if (box != null)
                {
                    if (index == m_Ghosts.Count)
                        m_Ghosts.Add((box, null, null));
                    else
                        m_Ghosts[index] = (box, null, null);
                }
                return;
            }
            var ghost = m_Ghosts[index];
            if (ghost.Pose == null || ghost.Material == null)
            {
                ghost.Pose = ghost.Box.GetComponent<TransformComponent>();
                ghost.Material = ghost.Box.GetComponent<MaterialComponent>();
                if (ghost.Pose == null || ghost.Material == null)
                    return;
                m_Ghosts[index] = ghost;
            }
            ghost.Box.Translation = position;
            ghost.Pose.Scale = size;
            ghost.Pose.Rotation = rotation;
            ghost.Material.AlbedoColor = color;
        }

        private void TrimGhosts(int keep)
        {
            while (m_Ghosts.Count > keep)
            {
                int last = m_Ghosts.Count - 1;
                Entity.Destroy(m_Ghosts[last].Box);
                m_Ghosts.RemoveAt(last);
            }
        }
    }
}
