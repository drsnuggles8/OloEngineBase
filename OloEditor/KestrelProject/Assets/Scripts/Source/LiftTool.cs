using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Construction_GetLiftQuote(ulong type, float bottomX, float bottomZ, float topX, float topZ, float margin,
                                                                float pin0, float pin1, float pin2, float pin3, int pinCount, out long cost,
                                                                out long earthworks, out long clearing, out float halfWidth, out float length, out float rise, out int capacity,
                                                                out int towers, out float leastClearance, out int refusal,
                                                                out ulong terrainSource, out ulong forestSource);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int Construction_GetLiftGuestsADay(ulong type, float lengthMetres);
        // Days a winter on which the wind would stop it, or -1 where there is no weather, and in the windiest winter.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern float Construction_GetLiftWindDays(ulong type, float bottomX, float bottomZ, float topX, float topZ, out int most);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Construction_GetLiftPreviewSupport(int index, out Vector3 pivot, out float height, out float heading);
    }

    /// <summary>One lift type the lift tool can build: a LiftType content definition (#1843).</summary>
    internal sealed class LiftTypeDefinition
    {
        public string Id { get; }
        public string Name { get; }
        public ulong Reference { get; }

        public LiftTypeDefinition(string id, string name, ulong reference)
        {
            Id = id;
            Name = name;
            Reference = reference;
        }
    }

    /// <summary>
    /// The lift tool (#1741). Press L to pick a lift type (again for the next one, past the last
    /// to put the tool away), click the bottom station, then click the top station to build. While
    /// the line follows the cursor the native engineering places the towers and the status line
    /// shows the line's length, rise, capacity, towers, least clearance and price, or why it cannot
    /// be built; a line that cannot be built is never sent. C-03's optional fine-tuning: Shift+click
    /// fixes the top station instead of building, after which each Shift+click pins a tower where
    /// the cursor meets the line (up to four) and a plain click builds; ] and [ raise and lower every
    /// tower a metre at a time; Backspace takes back the last pin, then the
    /// fixed top station, then the bottom station. The tool only previews and submits Kestrel.BuildLift; the module builds the
    /// record, the stations in the piste network and the operated lift in one transaction.
    /// </summary>
    internal sealed class LiftTool
    {
        public const string BuildCommand = "Kestrel.BuildLift";
        private const int MaxPins = 4;
        private const float MaxMargin = 30.0f;

        private readonly IBuildAvailability m_Availability;
        private LiftTypeDefinition[] m_Types = Array.Empty<LiftTypeDefinition>();
        private ulong m_ContentRevision = ulong.MaxValue;
        private ulong m_AvailabilityRevision = ulong.MaxValue;
        private int m_Selected = -1;
        private bool m_HasBottom;
        private Vector3 m_Bottom; // absolute world position
        private bool m_HasTop;
        private Vector3 m_Top;
        // The pinned towers by distance along the line (what is engineered and sent),
        // and the same distances in the order they were pinned (what Backspace takes back).
        private readonly List<float> m_Pins = new List<float>();
        private readonly List<float> m_PinOrder = new List<float>();
        private float m_Margin;
        private readonly List<Entity> m_Ghosts = new List<Entity>();
        private readonly PadOutline m_Pads = new PadOutline();
        /// <summary>The boxes around the level ground of both stations.</summary>
        internal int PadBoxes => m_Pads.Boxes;

        // What each preview box should be. A box is queued and exists a frame later,
        // so the boxes are brought to these every frame, not only when re-quoted.
        private struct GhostSpec
        {
            public Vector3 Center, Size, Rotation;
            public Vector4 Color;
        }
        private readonly List<GhostSpec> m_Specs = new List<GhostSpec>();

        // The last native quote and what it was asked for. The engineering samples the whole line and
        // bisects each tower's height, so the tool asks again only when the line, its pins, the raise
        // or the type change, a click is about to submit it, or RequoteFrames have passed (the world
        // around the line may have changed).
        private const int RequoteFrames = 30;
        private struct Quote
        {
            public string Refusal;
            public long Cost, Earthworks, Clearing;
            public float HalfWidth, Length, Rise, Least, WindDays;
            public int Capacity, Towers, Kind, WindMost;
            public ulong Terrain, Forest;
        }
        private Quote m_Quote;
        private string m_QuotedFor;
        private int m_FramesSinceQuote;

        public LiftTool(IBuildAvailability availability)
        {
            m_Availability = availability ?? AllBuildable.Instance;
        }

        internal bool NeedsBottom => !m_HasBottom;
        /// <summary>The bottom station the line starts at, or null while it is still to be placed.</summary>
        internal Vector3? Bottom => m_HasBottom ? m_Bottom : (Vector3?)null;
        /// <summary>The top station stays where it is, wherever the pointer goes.</summary>
        internal bool TopIsFixed => m_HasTop;

        /// <summary>The line under the pointer cannot be built, so a click there would do nothing.</summary>
        internal bool ClickRefused { get; private set; }
        public bool IsActive => m_Selected >= 0 && m_Selected < m_Types.Length;
        /// <summary>The pinned towers' distances along the line, nearest the bottom station first.</summary>
        internal IReadOnlyList<float> Pins => m_Pins;
        /// <summary>How many preview boxes the tool is drawing.</summary>
        internal int PreviewBoxes => m_Specs.Count;
        /// <summary>The selected lift type's index in <see cref="Types"/>, or -1.</summary>
        public int SelectedIndex => IsActive ? m_Selected : -1;
        public LiftTypeDefinition Selected => IsActive ? m_Types[m_Selected] : null;

        /// <summary>The unlocked lift types, cheapest first.</summary>
        public LiftTypeDefinition[] Types
        {
            get
            {
                RefreshIfStale();
                return m_Types;
            }
        }

        private void RefreshIfStale()
        {
            if (GameContent.Revision == m_ContentRevision && m_Availability.Revision == m_AvailabilityRevision)
                return;
            m_ContentRevision = GameContent.Revision;
            m_AvailabilityRevision = m_Availability.Revision;
            string selected = Selected?.Id;
            var types = new List<(long Cost, LiftTypeDefinition Type)>();
            try
            {
                foreach (string id in GameContent.GetIds("LiftType"))
                {
                    if (m_Availability.LockedReason(id) != null)
                        continue;
                    types.Add((GameContent.GetInteger(id, "BaseCost"), new LiftTypeDefinition(id, GameContent.GetString(id, "Name"), GameContent.GetReference(id))));
                }
            }
            catch (InvalidOperationException e)
            {
                Debug.LogError($"[Kestrel] The lift tool has no lift types: {GameContent.UnavailableReason ?? e.Message}");
            }
            types.Sort((a, b) => a.Cost != b.Cost ? a.Cost.CompareTo(b.Cost) : string.CompareOrdinal(a.Type.Id, b.Type.Id));
            m_Types = types.ConvertAll(entry => entry.Type).ToArray();
            m_Selected = selected == null ? -1 : Array.FindIndex(m_Types, type => type.Id == selected);
        }

        /// <summary>L: the next unlocked lift type, or the tool put away after the last. Returns the
        /// hint to show when no lift type is unlocked.</summary>
        public string Cycle()
        {
            RefreshIfStale();
            if (m_Types.Length == 0)
            {
                Cancel();
                return "No lift type is unlocked yet: research one first.";
            }
            m_Selected = m_Selected + 1 < m_Types.Length ? m_Selected + 1 : -1;
            if (!IsActive)
                Cancel();
            return null;
        }

        /// <summary>Select the lift type with this content ID. False when it is not offered.</summary>
        public bool Select(string definitionId)
        {
            RefreshIfStale();
            int index = Array.FindIndex(m_Types, type => type.Id == definitionId);
            if (index < 0)
                return false;
            m_Selected = index;
            return true;
        }

        public void Cancel()
        {
            m_Selected = -1;
            m_HasBottom = false;
            m_HasTop = false;
            m_Pins.Clear();
            m_PinOrder.Clear();
            m_Margin = 0;
            HideGhosts();
        }

        /// <summary>Backspace: the last pinned tower, then the fixed top station, then the bottom station.</summary>
        public void StepBack()
        {
            if (m_PinOrder.Count > 0)
            {
                float latest = m_PinOrder[m_PinOrder.Count - 1];
                m_PinOrder.RemoveAt(m_PinOrder.Count - 1);
                m_Pins.Remove(latest);
            }
            else if (m_HasTop)
                m_HasTop = false;
            else
                m_HasBottom = false;
        }

        public void RaiseClearance(float metres) => m_Margin = Math.Max(0, Math.Min(MaxMargin, m_Margin + metres));

        /// <summary>What the cursor shows and what a click does, for one frame. `hit` is the cursor's
        /// absolute terrain point, or null off the terrain. Returns the status line; a confirmed build
        /// comes back as `receipt`.</summary>
        public string Update(Vector3? hit, Vector3 worldOrigin, bool click, bool pin, bool requestPending, out CommandReceipt? receipt,
                             out string completion)
        {
            receipt = null;
            completion = null;
            ClickRefused = false;
            RefreshIfStale();
            LiftTypeDefinition type = Selected;
            if (type == null)
            {
                HideGhosts();
                return "";
            }
            string margin = m_Margin > 0 ? $"   Towers +{m_Margin:0} m" : "";
            if (!m_HasBottom)
            {
                HideGhosts();
                if (hit.HasValue && click)
                {
                    m_Bottom = hit.Value;
                    m_HasBottom = true;
                    m_Pins.Clear();
                }
                string there = hit.HasValue ? ValleyWalk.Note(hit.Value.X, hit.Value.Z) : "";
                return $"{type.Name}{margin}\n{type.Name}: click where the bottom station stands" + (there.Length > 0 ? $"   ·   {there}" : "");
            }
            if (!m_HasTop && !hit.HasValue)
            {
                HideGhosts();
                return $"{type.Name}{margin}\nPoint at the ground for the top station";
            }
            if (!m_HasTop && click && pin && hit.HasValue)
            {
                // Shift+click fixes the top station: the line stays put while towers are pinned.
                m_Top = hit.Value;
                m_HasTop = true;
                click = false;
            }
            else if (m_HasTop && click && pin)
            {
                if (hit.HasValue && m_Pins.Count < MaxPins)
                    PinAtCursorOnLine(hit.Value);
                click = false;
            }

            Vector3 top = m_HasTop ? m_Top : hit.Value;
            float spanX = top.X - m_Bottom.X, spanZ = top.Z - m_Bottom.Z;
            if (spanX * spanX + spanZ * spanZ < 0.01f)
            {
                HideGhosts();
                return $"{type.Name}{margin}\nMove up to where the top station stands";
            }

            Quote quote = QuoteLine(type, top, worldOrigin, click);
            ApplyGhosts();
            m_Pads.Show(worldOrigin, quote.Refusal == null ? KestrelStyle.Preview : KestrelStyle.Invalid);
            string refusal = quote.Refusal;
            ClickRefused = refusal != null;
            long cost = quote.Cost;
            float halfWidth = quote.HalfWidth, length = quote.Length, rise = quote.Rise, least = quote.Least;
            int capacity = quote.Capacity, towers = quote.Towers;
            ulong terrain = quote.Terrain, forest = quote.Forest;

            if (click && refusal == null && !requestPending)
            {
                receipt = Submit(type, top, cost, halfWidth, terrain, forest);
                completion = $"{type.Name} built: {length:0} m, {towers} towers";
                m_HasBottom = false;
                m_HasTop = false;
                m_Pins.Clear();
                m_PinOrder.Clear();
                HideGhosts();
            }

            string pinsNote = m_HasTop ? $"   Pinned {m_Pins.Count}/{MaxPins} (Shift+click the line)" : "";
            // A line refused before its towers were placed (towers -1) has no towers,
            // clearance or price yet: say so rather than show zeros.
            bool engineered = towers >= 0;
            string stats = $"{type.Name}   Length {length:0} m   Rise {rise:0} m   Capacity {capacity}/h   " +
                           (engineered ? $"Towers {towers}   Clearance {least:0.0} m" : "Towers -   Clearance -") + $"{margin}{pinsNote}\n" +
                           // On a line of its own: with the earthworks and the clearing it is as long as the rest.
                           (engineered && cost > 0 ? ConstructionCommands.PriceText(cost, quote.Earthworks, quote.Clearing) : "Cost -");
            string walk = ValleyWalk.Note(m_Bottom.X, m_Bottom.Z);
            string wind = WindNote(quote.WindDays, quote.WindMost);
            if (walk.Length > 0)
                stats += $"\n{walk}";
            // The last line is the one that always shows; the rest is under the pointer.
            if (refusal == null)
                return $"{stats}\nClick to build it for {KestrelMoney.FormatMoney(cost)}   ·   {length:0} m, {rise:0} m up, {capacity}/h{(wind.Length > 0 ? "   ·   " : "")}{wind}";
            return $"{stats}{(wind.Length > 0 ? "\n" : "")}{wind}\n{refusal}";
        }

        /// <summary>How exposed the line is (#1864), from many winters of this climate; empty for none.</summary>
        internal static string WindNote(float days, int most = 0)
        {
            if (days < 0)
                return "";
            if (days < 0.5f)
                return "Sheltered: the wind hardly ever stops it";
            int whole = (int)(days + 0.5f);
            // A winter's own number only where it is far from the usual one.
            string windy = most >= whole + 3 ? $", up to {most} in a windy one" : "";
            return $"The wind stops it on about {whole} {(whole == 1 ? "day" : "days")} a winter{windy}";
        }

        private Quote QuoteLine(LiftTypeDefinition type, Vector3 top, Vector3 worldOrigin, bool fresh)
        {
            string key = $"{type.Reference}|{m_Bottom.X:F2},{m_Bottom.Z:F2}|{top.X:F2},{top.Z:F2}|{string.Join(",", m_Pins)}|{m_Margin}";
            if (!fresh && key == m_QuotedFor && ++m_FramesSinceQuote < RequoteFrames)
                return m_Quote;
            float[] pins = new float[MaxPins];
            for (int i = 0; i < m_Pins.Count; ++i)
                pins[i] = m_Pins[i];
            var quote = new Quote();
            quote.Refusal = InternalCalls.Construction_GetLiftQuote(type.Reference, m_Bottom.X, m_Bottom.Z, top.X, top.Z, m_Margin, pins[0], pins[1],
                                                                    pins[2], pins[3], m_Pins.Count, out quote.Cost, out quote.Earthworks, out quote.Clearing, out quote.HalfWidth,
                                                                    out quote.Length, out quote.Rise, out quote.Capacity, out quote.Towers,
                                                                    out quote.Least, out quote.Kind, out quote.Terrain, out quote.Forest);
            quote.WindDays = InternalCalls.Construction_GetLiftWindDays(type.Reference, m_Bottom.X, m_Bottom.Z, top.X, top.Z, out quote.WindMost);
            m_Quote = quote;
            m_QuotedFor = key;
            m_FramesSinceQuote = 0;
            ShowGhosts(worldOrigin, quote.Refusal == null);
            return quote;
        }

        // Pins a tower where the cursor meets the fixed line: its distance from the bottom station
        // along the line, kept in order. A cursor past either station pins nothing.
        private void PinAtCursorOnLine(Vector3 cursor)
        {
            float dx = m_Top.X - m_Bottom.X, dz = m_Top.Z - m_Bottom.Z;
            float horizontal = (float)Math.Sqrt(dx * dx + dz * dz);
            if (horizontal <= 0)
                return;
            float along = ((cursor.X - m_Bottom.X) * dx + (cursor.Z - m_Bottom.Z) * dz) / horizontal;
            if (along <= 0 || along >= horizontal || m_Pins.Contains(along))
                return;
            m_Pins.Add(along);
            m_Pins.Sort();
            m_PinOrder.Add(along);
        }

        private CommandReceipt Submit(LiftTypeDefinition type, Vector3 top, long cost, float halfWidth, ulong terrain, ulong forest)
        {
            var placement = new ConstructionCommands.Placement
            {
                Definition = type.Reference, Object = 0, Support = 0, TerrainSource = terrain, ForestSource = forest, QuotedCost = cost,
                Kind = (uint)ConstructionCommands.Kind.Lift, HalfWidth = halfWidth, TargetHeight = m_Margin,
                Points = new float[ConstructionCommands.MaxShapePoints * 2]
            };
            float dx = top.X - m_Bottom.X, dz = top.Z - m_Bottom.Z;
            float horizontal = (float)Math.Sqrt(dx * dx + dz * dz);
            int count = 0;
            placement.Points[count * 2] = m_Bottom.X;
            placement.Points[count * 2 + 1] = m_Bottom.Z;
            ++count;
            foreach (float pin in m_Pins)
            {
                if (horizontal <= 0 || pin <= 0 || pin >= horizontal)
                    continue;
                placement.Points[count * 2] = m_Bottom.X + dx * (pin / horizontal);
                placement.Points[count * 2 + 1] = m_Bottom.Z + dz * (pin / horizontal);
                ++count;
            }
            placement.Points[count * 2] = top.X;
            placement.Points[count * 2 + 1] = top.Z;
            ++count;
            placement.PointCount = (uint)count;
            return GameCommands.Submit(BuildCommand, placement);
        }

        // The stand-in preview: a box for each station and tower the engineering placed, and the rope
        // as straight pieces between their tops; green when the line can be built, red when not.
        private void ShowGhosts(Vector3 worldOrigin, bool valid)
        {
            m_Specs.Clear();
            var color = valid ? KestrelStyle.Preview : KestrelStyle.Invalid;
            var tops = new List<Vector3>();
            for (int i = 0; InternalCalls.Construction_GetLiftPreviewSupport(i, out Vector3 pivot, out float height, out float heading); ++i)
            {
                var local = new Vector3(pivot.X - worldOrigin.X, pivot.Y - worldOrigin.Y, pivot.Z - worldOrigin.Z);
                m_Specs.Add(new GhostSpec { Center = new Vector3(local.X, local.Y + height * 0.5f, local.Z), Size = new Vector3(0.8f, height, 0.8f),
                                            Rotation = new Vector3(0, heading, 0), Color = color });
                tops.Add(new Vector3(local.X, local.Y + height, local.Z));
            }
            for (int i = 1; i < tops.Count; ++i)
            {
                Vector3 from = tops[i - 1], to = tops[i];
                var along = new Vector3(to.X - from.X, to.Y - from.Y, to.Z - from.Z);
                float run = (float)Math.Sqrt(along.X * along.X + along.Z * along.Z);
                float length = (float)Math.Sqrt(run * run + along.Y * along.Y);
                if (length <= 0)
                    continue;
                // Pitch about X tilts +Z up, then yaw about Y turns it onto the span.
                var rotation = new Vector3(-(float)Math.Atan2(along.Y, run), (float)Math.Atan2(along.X, along.Z), 0);
                m_Specs.Add(new GhostSpec { Center = (from + to) * 0.5f, Size = new Vector3(0.15f, 0.15f, length), Rotation = rotation, Color = color });
            }
            ApplyGhosts();
        }

        // Brings the boxes to their specs: queues the missing ones (they exist from the next frame,
        // when this places and turns them) and destroys the extra ones.
        private void ApplyGhosts()
        {
            for (int i = 0; i < m_Specs.Count; ++i)
            {
                GhostSpec spec = m_Specs[i];
                if (i >= m_Ghosts.Count)
                {
                    Entity ghost = Scene.CreateBuildBox("Lift preview", spec.Center, spec.Size, spec.Color, runtimeOwned: true);
                    if (ghost == null)
                        break;
                    m_Ghosts.Add(ghost);
                    continue;
                }
                Entity entity = m_Ghosts[i];
                var transform = entity.GetComponent<TransformComponent>();
                if (transform == null)
                    continue; // still queued
                entity.Translation = spec.Center;
                transform.Scale = spec.Size;
                transform.Rotation = spec.Rotation;
                var material = entity.GetComponent<MaterialComponent>();
                if (material != null)
                    material.AlbedoColor = spec.Color;
            }
            while (m_Ghosts.Count > m_Specs.Count)
            {
                Entity.Destroy(m_Ghosts[m_Ghosts.Count - 1]);
                m_Ghosts.RemoveAt(m_Ghosts.Count - 1);
            }
        }

        /// <summary>Removes the preview and forgets the quote it showed, so the next frame quotes and
        /// draws again even at the same point.</summary>
        public void HideGhosts()
        {
            m_Specs.Clear();
            m_QuotedFor = null;
            foreach (Entity ghost in m_Ghosts)
                Entity.Destroy(ghost);
            m_Ghosts.Clear();
            m_Pads.Hide();
        }
    }
}
