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
        private ulong m_Carried;
        private string m_CarriedName;
        private bool m_Placing;
        private Entity m_Ghost;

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

        // One frame: the cursor's terrain point in absolute metres. Returns the status line.
        public string Update(Vector3? cursor, bool click, bool active, BuildRequest request)
        {
            // A refused move leaves the sign in hand, for another try.
            if (m_Placing && !request.IsPending)
            {
                m_Placing = false;
                if (request.State == BuildRequestState.Applied)
                    PutBack();
            }
            if (active && Input.IsKeyJustPressed(KeyCode.R) && !request.IsPending)
                request.Track(Submit(Action.RestoreAll, 0, Vector3.Zero), "All signs are back in their places");

            if (m_Carried != 0)
            {
                if (!cursor.HasValue)
                {
                    HideGhost();
                    return $"{m_CarriedName}   |   Point at the ground";
                }
                ShowGhost(cursor.Value, KestrelStyle.Selected);
                if (click && !request.IsPending)
                {
                    request.Track(Submit(Action.Move, m_Carried, cursor.Value), $"{m_CarriedName} moved");
                    m_Placing = request.IsPending;
                }
                return $"{m_CarriedName}   |   Click puts it down   Esc leaves it where it was";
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
                return "Signs   |   Point at a marker or a signpost   R puts all signs back   Esc done";
            }
            ShowGhost(place, KestrelStyle.Preview);
            if (click)
            {
                m_Carried = sign;
                m_CarriedName = name;
            }
            else if (active && Input.IsKeyJustPressed(KeyCode.Delete) && !request.IsPending)
                request.Track(Submit(Action.Remove, sign, Vector3.Zero), $"{name} removed");
            return $"{name}   |   Click picks it up   Delete removes it   R puts all signs back";
        }

        private static CommandReceipt Submit(Action action, ulong sign, Vector3 at) =>
            GameCommands.Submit("Kestrel.EditSign", Payload(action, sign, at));

        private void PutBack()
        {
            m_Carried = 0;
            m_CarriedName = null;
            m_Placing = false;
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
