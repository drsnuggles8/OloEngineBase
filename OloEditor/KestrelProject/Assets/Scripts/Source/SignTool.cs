using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Signs_GetAt(ref Vector3 hit, out Vector3 place, out string name);
    }

    // Picks a marker or signpost up and puts it down elsewhere, or takes it away (#2186). The game
    // places every sign by itself; this is for a player who wants one somewhere else. The only write
    // to the game is Kestrel.EditSign.
    internal sealed class SignTool
    {
        // SignCommand and EditAction in Source/Kestrel/Signs/SignEdits.h, field for field.
        internal enum Action : uint
        {
            Move = 0,
            Remove = 1,
            RestoreAll = 2
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct Command
        {
            public ulong Sign;
            public int X, Z;
            public uint Action;
            public uint Reserved;
        }

        private static readonly Vector3 s_GhostSize = new Vector3(0.6f, 2.8f, 0.6f);
        private ulong m_Carried, m_Target;
        private string m_CarriedName;
        // A command is on its way; a move that is carried out empties the hand.
        private bool m_Waiting, m_Placing;
        private Entity m_Ghost;

        /// <summary>Why the last command was refused, until the player does something else.</summary>
        internal string Refusal { get; private set; }
        /// <summary>Update has sent a command, and the tool's own line says how it ends.</summary>
        internal bool Submitted { get; private set; }

        public bool Active { get; private set; }

        public void Start()
        {
            Cancel();
            Active = true;
        }

        public void Cancel()
        {
            Active = false;
            PutBack();
            HideGhost();
        }

        // Escape: first the sign in hand, then the tool.
        public void StepBack()
        {
            if (m_Carried != 0)
                PutBack();
            else
                Cancel();
        }

        internal static Command Payload(Action action, ulong sign, Vector3 at) => new Command
        {
            Action = (uint)action,
            Sign = action == Action.RestoreAll ? 0 : sign,
            X = action == Action.Move ? checked((int)Math.Round(at.X * 100.0)) : 0,
            Z = action == Action.Move ? checked((int)Math.Round(at.Z * 100.0)) : 0
        };

        // One frame: the cursor's terrain point in absolute metres. Returns the tool's line.
        public string Update(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            Submitted = false;
            Outcome(request);
            if (active && Input.IsKeyJustPressed(KeyCode.R) && !request.IsPending)
                Sent(request, Submit(Action.RestoreAll, 0, Vector3.Zero), "All signs are back in their places", false);

            if (m_Carried != 0)
            {
                if (!cursor.HasValue)
                {
                    HideGhost();
                    return $"{m_CarriedName}: point at the ground where it should stand";
                }
                ShowGhost(cursor.Value, KestrelStyle.Selected);
                if (click && !request.IsPending)
                {
                    Sent(request, Submit(Action.Move, m_Carried, cursor.Value), $"{m_CarriedName} moved", true);
                }
                return Refusal == null ? $"{m_CarriedName}: click puts it down here" : $"{m_CarriedName}: {Refusal}";
            }

            ulong sign = 0;
            Vector3 place = Vector3.Zero;
            string name = null;
            if (cursor.HasValue)
            {
                Vector3 hit = cursor.Value;
                sign = InternalCalls.Signs_GetAt(ref hit, out place, out name);
            }
            if (sign == 0)
            {
                HideGhost();
                return Refusal ?? "Point at a marker or a signpost";
            }
            // The reason was about another sign.
            if (sign != m_Target)
                Refusal = null;
            m_Target = sign;
            ShowGhost(place, KestrelStyle.Preview);
            if (click)
            {
                m_Carried = sign;
                m_CarriedName = name;
                Refusal = null;
            }
            else if (active && Input.IsKeyJustPressed(KeyCode.Delete) && !request.IsPending)
                Sent(request, Submit(Action.Remove, sign, Vector3.Zero), $"{name} removed", false);
            return Refusal == null ? $"{name}: click picks it up, Delete takes it away" : $"{name}: {Refusal}";
        }

        internal void Sent(BuildRequest request, CommandReceipt receipt, string completion, bool placing)
        {
            if (!request.Track(receipt, completion))
                return;
            Submitted = m_Waiting = true;
            m_Placing = placing;
            Refusal = null;
            // A refusal at submission is an outcome already.
            Outcome(request);
        }

        // A refused move leaves the sign in hand, for another try.
        internal void Outcome(BuildRequest request)
        {
            if (!m_Waiting || request.IsPending)
                return;
            m_Waiting = false;
            if (request.State == BuildRequestState.Refused)
                Refusal = request.Message;
            else if (m_Placing)
                PutBack();
            m_Placing = false;
        }

        private static CommandReceipt Submit(Action action, ulong sign, Vector3 at) =>
            GameCommands.Submit("Kestrel.EditSign", Payload(action, sign, at));

        private void PutBack()
        {
            m_Carried = 0;
            m_CarriedName = null;
            m_Placing = m_Waiting = false;
            Refusal = null;
        }

        private void ShowGhost(Vector3 ground, Vector4 color)
        {
            Vector3 center = ground + ConstructionCommands.WorldOrigin * -1 + new Vector3(0, s_GhostSize.Y * 0.5f, 0);
            if (m_Ghost == null)
            {
                m_Ghost = Scene.CreateBuildBox("Sign in hand", center, s_GhostSize, color, runtimeOwned: true);
                return;
            }
            m_Ghost.Translation = center;
            m_Ghost.GetComponent<MaterialComponent>().AlbedoColor = color;
        }

        private void HideGhost()
        {
            Entity.Destroy(m_Ghost);
            m_Ghost = null;
        }
    }
}
