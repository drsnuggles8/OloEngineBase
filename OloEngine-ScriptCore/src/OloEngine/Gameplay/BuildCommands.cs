using System;

namespace OloEngine
{
    /// <summary>
    /// Whether a footprint fits the ground. Geometry only: whether the player can pay, holds the
    /// land or has unlocked the definition is the game's rule, and the game's command reports it as
    /// a refusal reason (<see cref="CommandReceipt.Reason"/>, <see cref="GameCommands.GetRefusalReason"/>).
    /// </summary>
    public enum FootprintFit
    {
        Fits,
        NoGround,
        TooSteep,
        Occupied
    }

    /// <summary>Where a build request tracked by <see cref="BuildRequest"/> stands.</summary>
    public enum BuildRequestState
    {
        /// <summary>Nothing submitted yet.</summary>
        Idle,
        /// <summary>Accepted by the queue, waiting for the module's next command point.</summary>
        Pending,
        Applied,
        /// <summary>Refused at submission or when it came to be applied. <see cref="BuildRequest.Message"/> says why.</summary>
        Refused
    }

    /// <summary>
    /// One build command in flight, followed from its receipt: submitted, then pending, then applied
    /// or refused with the module's reason. A build tool or menu submits a decision through
    /// <see cref="GameCommands.Submit{T}"/>, hands the receipt to <see cref="Track"/> and calls
    /// <see cref="Poll"/> each frame; it never changes the world itself. History, undo, redo and
    /// payments belong to the module that applies the command, so they are journalled, saved and
    /// replayed with the rest of its state.
    /// </summary>
    public sealed class BuildRequest
    {
        private readonly Func<ulong, CommandStatus> m_Status;
        private readonly Func<ulong, string> m_RefusalReason;
        private ulong m_Id;
        private string m_Completion;

        /// <summary>Follows commands submitted to the active scene's game module.</summary>
        public BuildRequest() : this(GameCommands.GetStatus, GameCommands.GetRefusalReason)
        {
        }

        /// <summary>Follows commands through the given status and reason lookups (tests, other queues).</summary>
        public BuildRequest(Func<ulong, CommandStatus> status, Func<ulong, string> refusalReason)
        {
            m_Status = status ?? throw new ArgumentNullException(nameof(status));
            m_RefusalReason = refusalReason ?? throw new ArgumentNullException(nameof(refusalReason));
        }

        public BuildRequestState State { get; private set; } = BuildRequestState.Idle;

        /// <summary>For the player: the completion text once applied, the reason once refused, or that it is queued.</summary>
        public string Message { get; private set; } = "";

        public bool IsPending => State == BuildRequestState.Pending;

        /// <summary>The receipt id while pending, otherwise 0.</summary>
        public ulong PendingId => IsPending ? m_Id : 0;

        /// <summary>
        /// Follow <paramref name="receipt"/>. <paramref name="completion"/> becomes the message when the
        /// module applies it. A receipt refused at submission is refused at once, with its reason.
        /// Returns false, and changes nothing, while an earlier request is still pending: a tool
        /// submits one decision at a time so each outcome reaches the player.
        /// </summary>
        public bool Track(CommandReceipt receipt, string completion)
        {
            if (IsPending)
                return false;
            if (!receipt.Accepted)
            {
                m_Id = 0;
                State = BuildRequestState.Refused;
                Message = receipt.Reason;
                return true;
            }
            m_Id = receipt.Id;
            m_Completion = completion ?? "";
            State = BuildRequestState.Pending;
            Message = "Queued";
            return true;
        }

        /// <summary>Read the module's outcome. True on the call that saw the request leave Pending.</summary>
        public bool Poll()
        {
            if (!IsPending)
                return false;
            switch (m_Status(m_Id))
            {
                case CommandStatus.Queued:
                    return false;
                case CommandStatus.Applied:
                    State = BuildRequestState.Applied;
                    Message = m_Completion;
                    break;
                case CommandStatus.Refused:
                    State = BuildRequestState.Refused;
                    string reason = m_RefusalReason(m_Id);
                    Message = string.IsNullOrEmpty(reason) ? "Refused" : reason;
                    break;
                default:
                    // Unknown: the scene was replaced, or the bounded outcome history dropped it.
                    State = BuildRequestState.Refused;
                    Message = "The command's outcome is no longer available";
                    break;
            }
            m_Id = 0;
            return true;
        }
    }

    /// <summary>One axis-aligned piece of a build footprint on the XZ plane.</summary>
    public readonly struct BuildFootprint
    {
        public readonly Vector2 Center;
        public readonly Vector2 HalfSize;

        public BuildFootprint(Vector2 center, Vector2 halfSize)
        {
            if (!Finite(center.X) || !Finite(center.Y) ||
                !Finite(halfSize.X) || !Finite(halfSize.Y) || halfSize.X <= 0 || halfSize.Y <= 0)
                throw new ArgumentOutOfRangeException(nameof(halfSize));
            Center = center;
            HalfSize = halfSize;
        }

        public bool Overlaps(BuildFootprint other)
        {
            return Math.Abs(Center.X - other.Center.X) < HalfSize.X + other.HalfSize.X &&
                   Math.Abs(Center.Y - other.Center.Y) < HalfSize.Y + other.HalfSize.Y;
        }

        /// <summary>Check the footprint against the ground and existing footprints: <see cref="FootprintFit.Occupied"/>
        /// when it overlaps any of <paramref name="others"/>, otherwise <see cref="CheckSlope"/>.</summary>
        public FootprintFit Check(Func<Vector2, Vector3?> sampleNormal, float minimumUpDot, params BuildFootprint[] others)
        {
            if (others != null)
            {
                foreach (BuildFootprint other in others)
                {
                    if (Overlaps(other))
                        return FootprintFit.Occupied;
                }
            }
            return CheckSlope(sampleNormal, minimumUpDot);
        }

        /// <summary>Validate the centre and four corners against a terrain normal sampler.</summary>
        public FootprintFit CheckSlope(Func<Vector2, Vector3?> sampleNormal, float minimumUpDot)
        {
            if (sampleNormal == null)
                throw new ArgumentNullException(nameof(sampleNormal));
            FootprintFit center = CheckNormal(sampleNormal(Center), minimumUpDot);
            if (center != FootprintFit.Fits)
                return center;

            for (int x = -1; x <= 1; x += 2)
            {
                for (int z = -1; z <= 1; z += 2)
                {
                    var point = new Vector2(Center.X + x * HalfSize.X, Center.Y + z * HalfSize.Y);
                    FootprintFit corner = CheckNormal(sampleNormal(point), minimumUpDot);
                    if (corner != FootprintFit.Fits)
                        return corner;
                }
            }
            return FootprintFit.Fits;
        }

        private static FootprintFit CheckNormal(Vector3? normal, float minimumUpDot)
        {
            if (!normal.HasValue || !Finite(normal.Value.Y))
                return FootprintFit.NoGround;
            return normal.Value.Y >= minimumUpDot ? FootprintFit.Fits : FootprintFit.TooSteep;
        }

        private static bool Finite(float value) => !float.IsNaN(value) && !float.IsInfinity(value);
    }
}
