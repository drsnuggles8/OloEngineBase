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
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Trail_GetFit(byte[] sketch, int[] points, float[] line, out int knots, out TrailTool.Shown shown, out string assessed);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Trail_GetFinish(ulong from, ref Vector3 last, out Vector3 station);
    }

    // One free sketch: the player clicks where the piste goes, and the module bends it into one that can be
    // built (FitTrail). What is shown and priced is that line. The only write to simulation state is BuildTrail.
    internal sealed class TrailTool
    {
        private const int Limit = ConstructionCommands.MaxShapePoints;
        // The player's own points. The module adds up to two bends at each station.
        internal const int DrawLimit = 12;
        /// <summary>Values a knot of the fitted line: X, height, Z, half width and its section, from 1.</summary>
        internal const int Stride = 5;
        private const int MostKnots = Limit * 16 + 1;
        // TrailFlag in KestrelTrailTool.h.
        private const uint SmoothTrail = 1, ChooseRating = 2;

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
            public uint Flags;
            public ulong Edit;
        }

        // What the module says about the fitted line, field for field Shown in KestrelTrailTool.cpp.
        [StructLayout(LayoutKind.Sequential)]
        internal struct Shown
        {
            public long Cost, Credit;
            public float Length, Drop, Gradient;
            public int BadSection;
            public Vector3 BadPlace, SteepestPlace, Color;
            public uint HasPlace, Reversed;
        }

        private sealed class Point
        {
            public Vector3 Position;
            public ulong Join;
            public uint WidthCm;
        }

        // One difficulty to sign the piste with, or the one the finished line turns out to be.
        private struct Sign
        {
            public ulong Reference;
            public string Name;
            public bool Automatic;
        }

        private enum Drag
        {
            None,
            Point,
            Width
        }

        private readonly List<Point> m_Line = new List<Point>();
        private readonly TrailDrawing m_Drawing = new TrailDrawing();
        private int m_Selected = -1;
        private ulong m_Edit;
        internal ulong? SubmittedSubject { get; private set; }
        private string m_Name = "New piste";
        private string m_Input;
        private readonly List<Sign> m_Signs = new List<Sign>();
        private int m_Sign;
        // A player's change is kept for the next sketch.
        private uint m_DefaultWidthCm = 1200;
        private bool m_Waiting;
        private string m_Problem, m_PreviewRefusal, m_CommandRefusal, m_Note;
        internal string Refusal => EditRefusal ?? m_CommandRefusal ?? m_PreviewRefusal;
        internal string SketchRefusal => m_CommandRefusal ?? m_PreviewRefusal;

        // The last fit: its command, its line and where each drawn point went in it.
        private Command m_Fit;
        private Shown m_Shown;
        private string m_Assessed;
        private readonly int[] m_PointOf = new int[Limit];
        private readonly float[] m_Knots = new float[MostKnots * Stride];
        private int m_KnotCount;
        // The pointer's own place in the fit, when the line still follows it.
        private Vector3? m_Live;
        private ulong m_LiveJoin;
        private bool m_Changed;
        // How many points the last fit knew. m_PointOf belongs to those.
        private int m_FitCount;
        private int m_Age;
        private Drag m_Drag;
        // Where a handle was pressed, until the pointer has left that place: a click only selects.
        private Vector3? m_Grip;
        private ulong m_Finish;
        private Vector3 m_FinishPlace, m_CaughtPlace;
        internal const float DoubleClickSeconds = 0.40f;
        private float m_LastPointClickAge = float.MaxValue;

        private static readonly KeyCode[] s_TrackedKeys =
        {
            KeyCode.R, KeyCode.X, KeyCode.F, KeyCode.LeftBracket, KeyCode.RightBracket,
            KeyCode.Delete, KeyCode.Backspace, KeyCode.Enter, KeyCode.F2
        };
        private readonly bool[] m_Held = new bool[(int)KeyCode.F2 + 1];
        // Ticks between two fits while the pointer moves, and while nothing changes but the world.
        private const int MoveTicks = 5, RefreshTicks = 30;
        /// <summary>The difficulty the slope overlay compares the ground with: the chosen one, or the hardest.</summary>
        public ulong Rating => m_Signs.Count > 0 ? m_Signs[m_Sign].Reference : 0;
        internal string EditRefusal { get; private set; }
        public bool Active { get; private set; }
        public bool Naming => m_Input != null;
        internal bool WantsKeyboard => Naming || (Active && Input.IsKeyJustPressed(KeyCode.F2));
        internal int BadSection => m_Shown.BadSection;
        internal int Count => m_Line.Count;
        internal bool IsEditing => m_Edit != 0;
        internal bool IsWaiting => m_Waiting;
        internal long QuotedCost => m_Shown.Cost;
        internal bool HasCost => m_Line.Count >= 2 && m_KnotCount >= 2 && m_Shown.Cost > 0;
        internal Vector3? LastPoint => m_Line.Count > 0 ? PlaceOf(m_Line.Count - 1) : (Vector3?)null;
        internal uint SelectedWidthCm => Selected?.WidthCm ?? 0;
        internal bool TryGetWidthGrips(out Vector3 left, out Vector3 right)
        {
            if (Selected != null && Side(m_Selected, -1) is Vector3 a && Side(m_Selected, 1) is Vector3 b)
            {
                left = a;
                right = b;
                return true;
            }
            left = right = Vector3.Zero;
            return false;
        }
        internal static bool IsSketchBuildable(bool active, bool naming, bool waiting, int pointCount, string sketchRefusal, string problem, int signCount) =>
            active && !naming && !waiting && pointCount >= 2 && sketchRefusal == null && problem == null && signCount > 0;

        internal bool CanBuild => IsSketchBuildable(Active, Naming, m_Waiting, m_Line.Count, SketchRefusal, m_Problem, m_Signs.Count);
        internal string BuildBlockedReason
        {
            get
            {
                if (m_Waiting)
                    return $"Building {m_Name}...";
                if (m_Problem != null)
                    return m_Problem;
                if (m_Signs.Count == 0)
                    return "This resort has no piste difficulties.";
                if (SketchRefusal != null)
                    return SketchRefusal;
                if (m_Line.Count < 2)
                    return "Click another point to finish the piste.";
                return null;
            }
        }
        /// <summary>Where the camera is, in absolute metres.</summary>
        internal Vector3 Eye { set => m_Drawing.Eye = value; }
        private Point Selected => m_Selected >= 0 ? m_Line[m_Selected] : null;
        private Point Last => m_Line.Count > 0 ? m_Line[m_Line.Count - 1] : null;
        /// <summary>The line ends at a station or at a point of another piste, so a click no longer adds to its end.</summary>
        private bool Finished => m_Line.Count > 1 && Last.Join != 0;

        public void Start()
        {
            Cancel();
            Active = true;
            Array.Clear(m_Held, 0, m_Held.Length);
            m_Name = "New piste";
            m_Problem = GameContent.UnavailableReason;
            m_Signs.Clear();
            m_Sign = 0;
            if (m_Problem == null)
                LoadSigns();
            SketchChanged();
        }

        // R walks through them: first the difficulty the line turns out to be, then each one by name, and the
        // same again for the next region.
        private void LoadSigns()
        {
            string[] ratings = GameContent.GetIds("PisteRule");
            Array.Sort(ratings, (a, b) =>
            {
                int region = string.CompareOrdinal(GameContent.GetString(a, "Convention"), GameContent.GetString(b, "Convention"));
                if (region != 0)
                    return region;
                int rank = GameContent.GetInteger(a, "Rank").CompareTo(GameContent.GetInteger(b, "Rank"));
                return rank != 0 ? rank : string.CompareOrdinal(a, b);
            });
            for (int first = 0; first < ratings.Length;)
            {
                string region = GameContent.GetString(ratings[first], "Convention");
                int end = first;
                while (end < ratings.Length && GameContent.GetString(ratings[end], "Convention") == region)
                    ++end;
                m_Signs.Add(new Sign { Reference = GameContent.GetReference(ratings[end - 1]), Automatic = true });
                for (int i = first; i < end; ++i)
                    m_Signs.Add(new Sign { Reference = GameContent.GetReference(ratings[i]), Name = GameContent.GetString(ratings[i], "Name") });
                first = end;
            }
        }

        internal bool Edit(ulong id)
        {
            var bytes = new byte[Marshal.SizeOf<Command>()];
            var heights = new float[Limit];
            if (!InternalCalls.Trail_GetSketch(id, bytes, heights))
                return false;
            Command command = FromBytes(bytes);
            Start();
            int sign = m_Signs.FindIndex(s => !s.Automatic && s.Reference == command.Advertised);
            if (sign < 0)
            {
                Cancel();
                return false;
            }
            m_Edit = id;
            m_Name = Encoding.UTF8.GetString(command.Name, 0, Array.IndexOf(command.Name, (byte)0));
            for (int i = 0; i < command.Count; ++i)
            {
                m_Line.Add(new Point
                {
                    Position = new Vector3(command.Points[2 * i] / 100f, heights[i], command.Points[2 * i + 1] / 100f), WidthCm = command.Widths[i],
                    Join = i == 0 ? command.From : i + 1 == command.Count ? command.To : 0
                });
            }
            m_Selected = 0;
            // A piste that is signed as what it is goes on being signed so; another sign was the player's wish.
            m_Sign = m_Signs.FindLastIndex(sign, s => s.Automatic);
            Refit(null, 0);
            if (m_PreviewRefusal != null || m_Fit.Advertised != command.Advertised)
                m_Sign = sign;
            SketchChanged();
            return true;
        }

        private void SketchChanged()
        {
            m_CommandRefusal = EditRefusal = m_Note = null;
            m_Changed = true;
        }

        public void Cancel()
        {
            Active = false;
            m_CommandRefusal = m_PreviewRefusal = EditRefusal = m_Note = null;
            m_Input = null;
            m_Waiting = false;
            m_Edit = 0;
            m_Line.Clear();
            m_Selected = -1;
            m_Drag = Drag.None;
            m_Live = null;
            m_LastPointClickAge = float.MaxValue;
            ClearFit();
            m_Drawing.Hide();
        }

        private void ClearFit()
        {
            m_Shown = default;
            m_KnotCount = 0;
            m_Assessed = null;
            m_PreviewRefusal = null;
            m_Finish = 0;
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

        /// <summary>Adds a point at the end, or moves the selected one.</summary>
        internal void Place(Vector3 hit, ulong join, bool move)
        {
            if (move && Selected != null)
            {
                SketchChanged();
                Selected.Position = hit;
                Selected.Join = m_Selected == 0 || m_Selected == m_Line.Count - 1 ? join : 0;
            }
            else if (Finished)
                m_Note = "The piste ends here. Drag a point to move it, or click the piste to add one.";
            else
                Insert(m_Line.Count, hit, join, Selected?.WidthCm ?? m_DefaultWidthCm);
        }

        internal bool Insert(int index, Vector3 hit, ulong join, uint widthCm)
        {
            if (m_Line.Count >= DrawLimit)
            {
                EditRefusal = $"One piste has at most {DrawLimit} points. Build it to here and start the next one from its end.";
                return false;
            }
            SketchChanged();
            m_Line.Insert(index, new Point { Position = hit, Join = join, WidthCm = widthCm });
            m_Selected = index;
            return true;
        }

        internal void Resize(int metres)
        {
            uint width = (uint)Math.Max(400, Math.Min(20_000, (Selected?.WidthCm ?? m_DefaultWidthCm) + 100L * metres));
            SketchChanged();
            if (Selected == null)
                m_DefaultWidthCm = width;
            else
                Selected.WidthCm = width;
        }

        internal void Delete()
        {
            if (Selected == null)
                return;
            SketchChanged();
            m_Line.RemoveAt(m_Selected);
            m_Selected = Math.Min(m_Selected, m_Line.Count - 1);
            m_LastPointClickAge = float.MaxValue;
        }

        /// <summary>Deletes the pointed-at point, or the last point when the pointer is elsewhere (#2287).</summary>
        internal bool DeleteAt(Vector3? pointer)
        {
            if (Naming || m_Waiting || m_Line.Count == 0)
                return false;
            int target = m_Line.Count - 1;
            if (pointer is Vector3 at)
            {
                int handle = HandleAt(at, out _);
                if (handle >= 0)
                    target = handle;
            }
            m_Selected = target;
            m_Drag = Drag.None;
            m_Grip = null;
            Delete();
            return true;
        }

        /// <summary>Returns true on the release of a right-click over the world that did not drag the camera.
        /// Shares the camera's drag threshold (StrategyCamera.ClickShare of viewport height) and honors
        /// StrategyCameraControls.HoldsPointer so a right-drag camera turn never deletes a point.</summary>
        internal static bool PollRightClick(ref bool wasDown, ref bool startedOverWorld, ref bool dragged, ref Vector2 pressPos,
                                            bool down, bool overWorld, Vector2 cursor,
                                            float viewportHeight = 1080.0f, bool cameraHoldsPointer = false)
        {
            float slop = viewportHeight > 0 ? viewportHeight * StrategyCamera.ClickShare : 3.24f;
            if (down && !wasDown)
            {
                startedOverWorld = overWorld;
                dragged = cameraHoldsPointer;
                pressPos = cursor;
            }
            else if (down && wasDown)
            {
                if (startedOverWorld && !dragged)
                {
                    float dx = cursor.X - pressPos.X, dy = cursor.Y - pressPos.Y;
                    if (cameraHoldsPointer || dx * dx + dy * dy >= slop * slop)
                        dragged = true;
                }
            }
            else if (!down && wasDown)
            {
                float dx = cursor.X - pressPos.X, dy = cursor.Y - pressPos.Y;
                if (cameraHoldsPointer || dx * dx + dy * dy >= slop * slop)
                    dragged = true;
                bool fire = startedOverWorld && !dragged && overWorld;
                startedOverWorld = false;
                dragged = false;
                wasDown = false;
                return fire;
            }
            wasDown = down;
            return false;
        }

        // From any point straight to the bottom station: the module's choice of it, with the curve into it.
        internal void Finish()
        {
            if (m_Line.Count == 0 || Finished)
                return;
            FindFinish();
            if (m_Finish == 0)
                m_Note = "No lift starts below here. Build a lift first, or click where the piste ends.";
            else
                Insert(m_Line.Count, m_FinishPlace, m_Finish, Last.WidthCm);
        }

        private void FindFinish()
        {
            Vector3 last = Last?.Position ?? Vector3.Zero;
            m_Finish = m_Line.Count == 0 || Finished ? 0 : InternalCalls.Trail_GetFinish(m_Line[0].Join, ref last, out m_FinishPlace);
        }

        internal Command Payload(ulong work, ulong advertised) => Payload(work, advertised, null, 0);

        private Command Payload(ulong work, ulong advertised, Vector3? live, ulong liveJoin)
        {
            var command = new Command
            {
                Work = work, Advertised = advertised, Edit = m_Edit, Flags = SmoothTrail,
                Points = new int[Limit * 2], Widths = new uint[Limit], Name = new byte[128]
            };
            Encoding.UTF8.GetBytes(m_Name, 0, m_Name.Length, command.Name, 0);
            foreach (Point point in m_Line)
                Append(ref command, point.Position, point.WidthCm);
            if (live.HasValue && command.Count < Limit)
                Append(ref command, live.Value, Last?.WidthCm ?? m_DefaultWidthCm);
            if (m_Line.Count > 0)
            {
                command.From = m_Line[0].Join;
                command.To = live.HasValue ? liveJoin : Last.Join;
                // One point, so its station is the start and not the end.
                if (command.Count == 1)
                    command.To = 0;
            }
            return command;
        }

        private static void Append(ref Command command, Vector3 place, uint widthCm)
        {
            uint i = command.Count++;
            command.Points[2 * i] = checked((int)Math.Round(place.X * 100.0));
            command.Points[2 * i + 1] = checked((int)Math.Round(place.Z * 100.0));
            command.Widths[i] = widthCm;
        }

        /// <summary>The module's own check of one command, as BuildTrail applies it.</summary>
        internal static string Quote(ref Command command, out string assessed) =>
            InternalCalls.Trail_GetPreview(Bytes(command), out command.Cost, out command.TerrainSource, out command.ForestSource, out assessed, out _, out _);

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

        /// <summary>Lets go of what the pointer drags; the line stays. A shortcut that is down now fires nothing
        /// until it was up.</summary>
        internal void LetGo()
        {
            m_Drag = Drag.None;
            m_Grip = null;
            m_LastPointClickAge = float.MaxValue;
            foreach (KeyCode key in s_TrackedKeys)
                m_Held[(int)key] = true;
        }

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

        public string Update(Vector3? cursor, bool click, bool active, BuildRequest request, float dt = 0)
        {
            SubmittedSubject = null;
            if (dt > 0 && m_LastPointClickAge < 10f)
                m_LastPointClickAge = Math.Min(10f, m_LastPointClickAge + dt);
            string status = UpdateSketch(cursor, click, active, request);
            // Sample every tracked shortcut key on every tick so a key held
            // while naming or outside the viewport cannot fire as a new press
            // when its action becomes eligible.
            foreach (KeyCode key in s_TrackedKeys)
                m_Held[(int)key] = Input.IsKeyDown(key);
            return status;
        }

        /// <summary>Submits the current sketch for building or editing, as Enter, the Build button or
        /// double-clicking the last point does. Returns true when a command was submitted.</summary>
        internal bool TryBuild(BuildRequest request)
        {
            if (!Active || Naming || m_Waiting || m_Problem != null || m_Signs.Count == 0 || m_Line.Count < 2 || request == null || request.IsPending)
                return false;
            m_CommandRefusal = EditRefusal = null;
            Refit(null, 0);
            // Said until the sketch changes, or the next look at the open end would replace it at once.
            m_CommandRefusal = m_PreviewRefusal;
            if (m_PreviewRefusal != null)
                return false;
            request.Track(GameCommands.Submit("Kestrel.BuildTrail", m_Fit),
                          m_Edit == 0 ? $"{m_Name} is built. Select it and choose Open." : $"{m_Name} is changed. Choose Open.");
            TrackSubmission(request);
            return true;
        }

        internal bool Confirm(bool down, bool latched)
        {
            // Consume the edge while the sketch is short, too. Holding
            // Enter when adding the second point must never buy a run.
            bool pressed = Pressed(ref m_Held[(int)KeyCode.Enter], down, latched);
            return pressed && m_Line.Count >= 2;
        }

        /// <summary>Fits and prices the points that are clicked, without the pointer's.</summary>
        internal void RefreshQuote() => Refit(null, 0);

        private void Refit(Vector3? live, ulong liveJoin)
        {
            m_Age = 0;
            m_Changed = false;
            m_FitCount = m_Line.Count;
            m_Live = live;
            m_LiveJoin = liveJoin;
            ClearFit();
            FindFinish();
            if (m_Signs.Count == 0 || m_Line.Count + (live.HasValue ? 1 : 0) < 2)
                return;
            Command drawn = Payload(GameContent.GetReference("kestrel.work.trail"), m_Signs[m_Sign].Reference, live, liveJoin);
            if (m_Signs[m_Sign].Automatic)
                drawn.Flags |= ChooseRating;
            byte[] sketch = Bytes(drawn);
            m_PreviewRefusal = InternalCalls.Trail_GetFit(sketch, m_PointOf, m_Knots, out m_KnotCount, out m_Shown, out m_Assessed);
            m_Fit = FromBytes(sketch);
        }

        private string UpdateSketch(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            if (m_Waiting)
                return $"Building {m_Name}...";
            if (active && !Naming && m_Problem == null && m_Signs.Count != 0 && Press(KeyCode.F2))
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
            if (m_Signs.Count == 0)
                return "This resort has no piste difficulties. Choose another scenario.";
            if (active)
            {
                if (Press(KeyCode.R))
                {
                    m_Sign = (m_Sign + 1) % m_Signs.Count;
                    SketchChanged();
                }
                // Tab also gives the editor toolbar keyboard focus in Play.
                if (Press(KeyCode.X) && m_Line.Count > 0)
                    m_Selected = (m_Selected + 1) % m_Line.Count;
                if (Press(KeyCode.F))
                    Finish();
                if (Press(KeyCode.LeftBracket))
                    Resize(-2);
                if (Press(KeyCode.RightBracket))
                    Resize(2);
                if (Press(KeyCode.Delete) && !Input.IsKeyDown(KeyCode.LeftControl) && !Input.IsKeyDown(KeyCode.RightControl))
                    Delete();
                if (Press(KeyCode.Backspace) && m_Line.Count > 0)
                {
                    m_Selected = m_Line.Count - 1;
                    Delete();
                }
            }
            ulong caught = FollowPointer(cursor, click && active, out Vector3? live, out bool doubleClickBuild);

            bool build = (doubleClickBuild || (active && Confirm(Input.IsKeyDown(KeyCode.Enter), Input.IsKeyJustPressed(KeyCode.Enter)))) && !request.IsPending;
            if (build)
            {
                TryBuild(request);
            }
            else
            {
                ++m_Age;
                bool moved = live.HasValue != m_Live.HasValue || (live.HasValue && (caught != m_LiveJoin || TrailDrawing.Distance(live.Value, m_Live.Value) > 0.5f));
                bool soon = m_FitCount != m_Line.Count || (m_Changed && m_Drag == Drag.None);
                if (soon || ((m_Changed || moved) && m_Age >= MoveTicks) || m_Age >= RefreshTicks)
                    Refit(live, caught);
            }
            Draw(live, caught);
            return Words();
        }

        // The pointer: it drags a handle, adds a point to the line or to its end, or leads the open end along.
        // Returns the station or point it has caught, and the place the open end follows it to.
        private ulong FollowPointer(Vector3? cursor, bool click, out Vector3? live, out bool doubleClickBuild)
        {
            live = null;
            doubleClickBuild = false;
            if (!Input.IsMouseButtonDown(0) && !click)
                m_Drag = Drag.None;
            if (!cursor.HasValue)
                return 0;
            Vector3 pointer = cursor.Value;
            if (m_Drag != Drag.None && m_Grip is Vector3 grip)
            {
                if (Flat(grip, pointer) < 0.4f * m_Drawing.HandleRadius(grip))
                    return 0;
                m_Grip = null;
                m_LastPointClickAge = float.MaxValue;
            }
            if (m_Drag == Drag.Point && Selected != null)
                return MoveSelected(pointer);
            if (m_Drag == Drag.Width && Selected != null)
            {
                float half = Across(m_Selected, pointer);
                uint width = (uint)Math.Max(400, Math.Min(20_000, (int)Math.Round(Math.Abs(half) * 4) * 50));
                if (width != Selected.WidthCm)
                {
                    SketchChanged();
                    Selected.WidthCm = width;
                }
                return 0;
            }
            bool move = Input.IsKeyDown(KeyCode.LeftShift) || Input.IsKeyDown(KeyCode.RightShift);
            if (click && move && Selected != null)
            {
                m_LastPointClickAge = float.MaxValue;
                return MoveSelected(pointer);
            }
            int handle = HandleAt(pointer, out bool side);
            if (click && handle >= 0)
            {
                if (!side && handle == m_Line.Count - 1 && m_Line.Count >= 2 && m_LastPointClickAge <= DoubleClickSeconds)
                {
                    m_Selected = handle;
                    m_Drag = Drag.None;
                    m_Grip = null;
                    m_LastPointClickAge = float.MaxValue;
                    doubleClickBuild = true;
                    return 0;
                }
                m_Selected = handle;
                m_Drag = side ? Drag.Width : Drag.Point;
                m_Grip = pointer;
                m_LastPointClickAge = !side && handle == m_Line.Count - 1 ? 0 : float.MaxValue;
                return 0;
            }
            bool open = !Finished && m_Line.Count < DrawLimit;
            if (click && !open && SectionAt(pointer, out int index, out uint widthCm))
            {
                m_LastPointClickAge = float.MaxValue;
                if (Insert(index, pointer, 0, widthCm))
                {
                    m_Drag = Drag.Point;
                    m_Grip = pointer;
                }
                return 0;
            }
            ulong caught = 0;
            if (open)
            {
                caught = Catch(ref pointer, m_Line.Count > 0 ? m_Line[0] : null);
                if (!click && handle < 0 && m_Line.Count > 0 && TrailDrawing.Distance(pointer, Last.Position) > 3)
                    live = pointer;
            }
            if (!click)
                return m_Line.Count == 0 || live.HasValue ? caught : 0;
            int before = m_Line.Count;
            Place(pointer, caught, false);
            m_LastPointClickAge = m_Line.Count > before ? 0 : float.MaxValue;
            return 0;
        }

        private ulong MoveSelected(Vector3 pointer)
        {
            ulong caught = 0;
            if (m_Selected == 0 || m_Selected == m_Line.Count - 1)
                caught = Catch(ref pointer, m_Line.Count > 1 ? m_Line[m_Line.Count - 1 - m_Selected] : null);
            if (TrailDrawing.Distance(pointer, Selected.Position) > 0.05f || caught != Selected.Join)
                Place(pointer, caught, true);
            return 0;
        }

        // A join with this bit is a place along an existing piste (kCorridorSnapFlag), not a station or point.
        private const ulong AlongPiste = 1ul << 63;
        // Two ends on the same piste stand at least this far apart.
        private const float ApartOnPiste = 25;

        // The station, point or piste beside the pointer, but not what the other end already holds. Both ends may be on one
        // piste, a loop beside it, when they are not at the same place.
        private ulong Catch(ref Vector3 pointer, Point other)
        {
            Vector3 place = pointer;
            ulong caught = InternalCalls.Trail_GetSnap(ref place, m_Edit);
            bool samePlace = other != null && caught == other.Join &&
                             ((caught & AlongPiste) == 0 || TrailDrawing.Distance(place, other.Position) < ApartOnPiste);
            if (caught == 0 || samePlace)
                return 0;
            pointer = m_CaughtPlace = place;
            return caught;
        }

        // Where a point is shown: on the fitted line, or where it was clicked when a bend took its place.
        private Vector3 PlaceOf(int point)
        {
            int knot = KnotOf(point);
            return knot < 0 ? m_Line[point].Position : KnotAt(knot);
        }

        private Vector3 KnotAt(int knot) => new Vector3(m_Knots[knot * Stride], m_Knots[knot * Stride + 1], m_Knots[knot * Stride + 2]);

        private int KnotOf(int point)
        {
            if (m_KnotCount < 2 || point >= m_PointOf.Length || m_PointOf[point] < 0)
                return -1;
            if (m_PointOf[point] == 0)
                return 0;
            int knot = -1;
            for (int i = 0; i < m_KnotCount && (int)m_Knots[i * Stride + 4] <= m_PointOf[point]; ++i)
                knot = i;
            return knot;
        }

        // Metres from a point to a place, across the line there.
        private float Across(int point, Vector3 place)
        {
            Vector3 at = PlaceOf(point), normal = Normal(point);
            return (place.X - at.X) * normal.X + (place.Z - at.Z) * normal.Z;
        }

        private Vector3 Normal(int point)
        {
            int knot = KnotOf(point);
            if (knot < 0)
                return new Vector3(1, 0, 0);
            Vector3 a = KnotAt(Math.Max(0, knot - 1)), b = KnotAt(Math.Min(m_KnotCount - 1, knot + 1));
            float x = b.X - a.X, z = b.Z - a.Z, length = (float)Math.Sqrt(x * x + z * z);
            return length < 0.01f ? new Vector3(1, 0, 0) : new Vector3(-z / length, 0, x / length);
        }

        private Vector3? Side(int point, int sign)
        {
            int knot = KnotOf(point);
            if (knot < 0)
                return null;
            return KnotAt(knot) + Normal(point) * (sign * m_Knots[knot * Stride + 3]);
        }

        private int HandleAt(Vector3 pointer, out bool side)
        {
            side = false;
            int nearest = -1;
            float bestCentre = float.MaxValue;
            for (int i = 0; i < m_Line.Count; ++i)
            {
                Vector3 at = PlaceOf(i);
                float distance = Flat(at, pointer);
                if (distance < 1.4f * m_Drawing.HandleRadius(at) && distance < bestCentre)
                {
                    bestCentre = distance;
                    nearest = i;
                }
            }
            float bestSide = float.MaxValue;
            if (Selected != null)
            {
                for (int sign = -1; sign <= 1; sign += 2)
                {
                    if (Side(m_Selected, sign) is Vector3 at)
                    {
                        float distance = Flat(at, pointer);
                        if (distance < 1.2f * m_Drawing.HandleRadius(at) && distance < bestSide)
                            bestSide = distance;
                    }
                }
            }
            // Resolve overlapping hits by distance, giving the point's centre priority on ties
            // so distant cameras (~600 m+) never let width grips swallow the centre.
            if (bestSide < bestCentre)
            {
                side = true;
                return m_Selected;
            }
            return nearest;
        }

        // The place in the drawn line for a new point under the pointer, and the piste's width there.
        private bool SectionAt(Vector3 pointer, out int index, out uint widthCm)
        {
            int section = 0;
            float best = float.MaxValue, half = 0;
            for (int i = 1; i < m_KnotCount; ++i)
            {
                Vector3 a = KnotAt(i - 1), b = KnotAt(i);
                float x = b.X - a.X, z = b.Z - a.Z, square = x * x + z * z;
                float t = square > 0 ? Math.Max(0, Math.Min(1, ((pointer.X - a.X) * x + (pointer.Z - a.Z) * z) / square)) : 0;
                float distance = Flat(new Vector3(a.X + t * x, 0, a.Z + t * z), pointer);
                float width = m_Knots[(i - 1) * Stride + 3] * (1 - t) + m_Knots[i * Stride + 3] * t;
                if (distance > width + 2 || distance >= best)
                    continue;
                best = distance;
                half = width;
                section = (int)m_Knots[i * Stride + 4];
            }
            widthCm = (uint)Math.Round(half * 200);
            index = m_Line.Count - 1;
            if (section == 0)
                return false;
            for (int i = 1; i < m_Line.Count; ++i)
            {
                // The first drawn point beyond this section. A line that was turned round counts backwards.
                if (m_PointOf[i] >= 0 && (m_Shown.Reversed != 0 ? m_PointOf[i] < section : m_PointOf[i] >= section))
                {
                    index = i;
                    break;
                }
            }
            return true;
        }

        private static float Flat(Vector3 a, Vector3 b) => (float)Math.Sqrt((a.X - b.X) * (a.X - b.X) + (a.Z - b.Z) * (a.Z - b.Z));

        /// <summary>Length, drop and steepest place of the line, shown beside the pointer
        /// (or at <see cref="CardPlace"/> when a section is refused; the refusal itself stands once
        /// beside the Build button).</summary>
        internal string Card => m_KnotCount < 2 || m_Shown.Length <= 0 ? null : Facts;
        internal Vector3? CardPlace => Card != null && SketchRefusal != null && m_Shown.HasPlace != 0 ? m_Shown.BadPlace : (Vector3?)null;

        private string Facts => $"{m_Shown.Length:0} m long   {m_Shown.Drop:0} m down   steepest {m_Shown.Gradient:0} %";

        private string Difficulty
        {
            get
            {
                Sign sign = m_Signs[m_Sign];
                if (sign.Automatic)
                    return m_Assessed ?? "";
                return m_Assessed == null || m_Assessed == sign.Name ? sign.Name : $"{sign.Name} (as steep as {m_Assessed})";
            }
        }

        /// <summary>Shows a sketch refusal in the readout's second line when the floating sign cannot display it
        /// (for example when open panels hide the sign), without duplicating it while the sign shows it.</summary>
        internal static string ReadoutWithFallback(string readout, string blockedReason, bool signShowsReason)
        {
            if (signShowsReason || string.IsNullOrEmpty(blockedReason) || string.IsNullOrEmpty(readout))
                return readout;
            int nl = readout.IndexOf('\n');
            return nl >= 0 ? readout.Substring(0, nl + 1) + blockedReason : blockedReason;
        }

        // Two lines for the readout: the piste, and what to do next or what is wrong.
        private string Words()
        {
            bool shown = m_KnotCount > 1;
            string title = m_Name;
            if (shown)
                title += (Difficulty.Length > 0 ? "   " + Difficulty : "") + (m_Shown.Length > 0 ? "   " + Facts : "");
            string next;
            if (EditRefusal != null)
                next = EditRefusal;
            else if (m_Note != null)
                next = m_Note;
            else if (m_Line.Count == 0)
                next = "Click a station, an existing piste, or open snow to start.";
            else if (m_Line.Count == 1)
                next = "Click down the mountain, then a bottom station." + (m_Finish != 0 ? "   F leads it straight to the bottom station." : "");
            else
            {
                string price = KestrelMoney.FormatMoney(m_Shown.Cost);
                next = m_Edit == 0 ? $"{price}   Click Build or double-click the last point" : $"{price}   Click Change or double-click the last point   {KestrelMoney.FormatMoney(m_Shown.Credit)} back for the old one";
                if (Finished)
                    next += "   Drag a point, or click the piste to add one.";
                else if (m_Finish != 0)
                    next += "   F leads it to the bottom station.";
                if (m_Shown.Reversed != 0)
                    next += "   It runs down from your last point.";
            }
            return $"{title}\n{next}";
        }

        private void Draw(Vector3? live, ulong caught)
        {
            var color = m_Assessed == null && m_Signs[m_Sign].Automatic ? KestrelStyle.Preview : new Vector4(m_Shown.Color, 1);
            int sections = m_KnotCount > 1 ? (int)m_Knots[(m_KnotCount - 1) * Stride + 4] : 0;
            // The sections beyond the last clicked point still follow the pointer.
            int set = -1;
            for (int i = m_Live.HasValue ? m_Line.Count - 1 : -1; i >= 0 && set < 0; --i)
                set = m_PointOf[i];
            bool back = m_Shown.Reversed != 0;
            m_Drawing.Bands(m_Knots, m_KnotCount, sections, color, section =>
                m_PreviewRefusal != null && section == m_Shown.BadSection ? TrailDrawing.Look.Bad
                : set >= 0 && (back ? section <= set : section > set) ? TrailDrawing.Look.Loose : TrailDrawing.Look.Set);

            m_Drawing.BeginSpots();
            if (m_PreviewRefusal != null && m_Shown.HasPlace != 0)
                m_Drawing.Bad(m_Shown.BadPlace);
            if (m_Finish != 0 && caught != m_Finish)
                m_Drawing.Ring(m_FinishPlace, false);
            if (caught != 0)
                m_Drawing.Ring(m_CaughtPlace, true);
            for (int i = 0; i < m_Line.Count; ++i)
                m_Drawing.Handle(PlaceOf(i), color, i == m_Selected);
            if (Selected != null)
            {
                for (int sign = -1; sign <= 1; sign += 2)
                    if (Side(m_Selected, sign) is Vector3 at)
                        m_Drawing.WidthGrip(at, m_Drag == Drag.Width);
            }
            if (live.HasValue && caught == 0)
                m_Drawing.SideHandle(live.Value, color);
            m_Drawing.EndSpots();
        }
    }
}
