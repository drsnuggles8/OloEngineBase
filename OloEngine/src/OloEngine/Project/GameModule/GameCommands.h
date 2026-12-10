#pragma once

// The command half of the game module's authoritative-state contract (issue #1731,
// amendment of 2026-11-28).
//
// A game module owns its authoritative state. Nothing outside it writes that state:
// C# input and presentation code, UI and tools SUBMIT A COMMAND, and the module
// validates it and applies it, or refuses it with a reason. The read side is
// GameStateViews.h.
//
// A command is a named, trivially copyable payload struct. Its life:
//
//   1. Submit: the module's validator runs at once against the current state. A
//      refusal returns its reason to the caller and nothing is queued.
//   2. Queue: an accepted command waits, in submission order.
//   3. Command point: the scene applies the queue on the game thread, in
//      submission order, at the start of every simulation step, and once per frame
//      while the simulation is paused (so a command that unpauses, or one issued
//      while the player builds during a pause, still lands). Each command is
//      validated AGAIN first, because an earlier command of the same batch may
//      have changed what it depends on; a command that no longer passes is
//      refused, counted and logged, and its outcome is kept for GetOutcome().
//
// Commands are for decisions, at the rate a player or a script makes them. They
// are not a per-entity write path: a system that moves 20 000 agents writes its
// own state directly, inside the module.
//
// The command point is also where the JOURNAL watches (issue #1849): an observer
// added with AddObserver sees every queued command as it finishes there, with its
// payload, verdict and the command point it landed on. A trace recorder
// (GameTrace.h) is built on it; nothing else needs to be.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"

#include <cstddef>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace OloEngine
{
    class Scene;

    // What a validator returns.
    struct GameCommandVerdict
    {
        bool Accepted = true;
        // Why not. Written for the player-facing caller: say what is wrong and what
        // would be accepted. Empty when Accepted.
        std::string Reason;

        [[nodiscard]] static GameCommandVerdict Accept()
        {
            return {};
        }
        [[nodiscard]] static GameCommandVerdict Refuse(std::string reason)
        {
            return { false, std::move(reason) };
        }
    };

    // One registered command type, type-erased over its payload struct.
    struct GameCommandInfo
    {
        std::string Name;
        u32 PayloadSize = 0;
        // Reads state, never writes it.
        std::function<GameCommandVerdict(const Scene& scene, const void* payload)> Validate;
        // A transactional apply can still refuse, for example if a ledger posting fails.
        std::function<GameCommandVerdict(Scene& scene, const void* payload)> Apply;
    };

    enum class GameCommandStatus : u8
    {
        // No record: the id was never issued by this scene, or its outcome has left
        // the bounded history.
        Unknown,
        // Accepted at submit, waiting for the next command point.
        Queued,
        Applied,
        // Refused, at submit or at the command point. Reason says why.
        Refused,
    };

    struct GameCommandOutcome
    {
        GameCommandStatus Status = GameCommandStatus::Unknown;
        std::string Reason;
    };

    // One queued command as it finished at a command point, for the journal
    // observer. The views are valid only during the observer call.
    struct GameCommandRecord
    {
        // The queue's id for it: submission order.
        u64 Id = 0;
        // The command point it finished at: 1 for the scene's first command point
        // that had work, counting up. Commands that share it were applied as one
        // batch, in Id order.
        u64 Point = 0;
        // Whether the command point ran at the start of a simulation step (the
        // step's systems ran after it), or in a paused frame (no system ran).
        bool Stepped = true;
        // Applied or Refused.
        GameCommandStatus Status = GameCommandStatus::Applied;
        std::string_view Name;
        std::span<const std::byte> Payload;
        // Why it was refused; empty when applied.
        std::string_view Reason;
    };

    // Called on the game thread from the command point, once per finished
    // command, after its verdict. It must not submit to or apply the queue.
    using GameCommandObserver = std::function<void(const Scene& scene, const GameCommandRecord& record)>;

    // What Submit returns. Id is 0 exactly when the command was refused at submit.
    struct GameCommandReceipt
    {
        u64 Id = 0;
        bool Accepted = false;
        std::string Reason;
    };

    // The per-scene command queue. A runtime scene owns one (Scene::GetGameState).
    class GameCommandQueue
    {
      public:
        // How many finished outcomes GetOutcome can still answer for.
        static constexpr u32 kOutcomeHistory = 1024;

        // Validate against `scene` and queue. Thread-safe; the validator runs on the
        // calling thread, so call it from the game thread (C# scripts and UI do).
        template<typename T>
        GameCommandReceipt Submit(const Scene& scene, std::string_view command, const T& payload)
        {
            static_assert(std::is_trivially_copyable_v<T>, "a command payload is a trivially copyable struct");
            return SubmitBytes(scene, command, std::span<const std::byte>(std::as_bytes(std::span<const T, 1>(&payload, 1))));
        }

        // The same, for a payload that arrives as bytes (the C# glue). A separate
        // name, not an overload of Submit: a fixed-extent byte span is not
        // std::span<const std::byte>, so an overload would bind it to the template
        // above and treat the span object itself as the payload.
        GameCommandReceipt SubmitBytes(const Scene& scene, std::string_view command, std::span<const std::byte> payload);

        // While a trace replay drives the world, the replay is its only source of
        // commands: SubmitBytes refuses everything else (a script that submits from
        // OnCreate or OnUpdate would otherwise add commands the trace already
        // holds), and the replay submits with SubmitReplayed. Turning it on refuses
        // whatever is already queued, for the same reason. Game thread only.
        void SetReplayOnly(bool replayOnly);
        GameCommandReceipt SubmitReplayed(const Scene& scene, std::string_view command, std::span<const std::byte> payload);

        // The command point. Game thread only. Returns how many commands applied.
        // `stepped` says whether a simulation step's systems run after it (false
        // for the command point of a paused frame); the journal records it.
        u32 ApplyPending(Scene& scene, bool stepped = true);

        // The journal hook (issue #1849). Any number of observers (a recorder, a
        // replay, the fixture runner), each told after the command's outcome is
        // committed. AddObserver returns the handle RemoveObserver takes. Game
        // thread only.
        [[nodiscard]] u64 AddObserver(GameCommandObserver observer);
        void RemoveObserver(u64 handle);
        void ClearObservers();
        [[nodiscard]] bool HasObserver() const;

        // Refuses every queued command with `reason`.
        void RefusePending(std::string_view reason);

        // The scene's world was replaced (a save-game restore). Every queued command
        // is refused with that reason, and so is the rest of a batch ApplyPending is
        // applying when this runs (a command's apply may itself restore a save):
        // none of them may land on the restored world. Game thread only.
        void DiscardForReplacedWorld();

        // Queued for every accepted command that has not finished, however many
        // there are; the bounded history holds only finished outcomes.
        [[nodiscard]] GameCommandOutcome GetOutcome(u64 id) const;
        [[nodiscard]] u32 GetPendingCount() const;
        // Bumped by every DiscardForReplacedWorld: a recorder that sees it change
        // knows the world it started on is gone.
        [[nodiscard]] u64 GetWorldEpoch() const;
        // Lifetime totals for this scene, for tests and diagnostics.
        [[nodiscard]] u64 GetAppliedCount() const;
        [[nodiscard]] u64 GetRefusedCount() const;

      private:
        struct PendingCommand
        {
            u64 Id = 0;
            std::string Name;
            // u64 words, so the payload a handler reads is 8-byte aligned.
            TArray<u64> Payload;
            // The payload's size in bytes; Payload is rounded up to whole words.
            u32 PayloadSize = 0;
        };
        struct OutcomeRecord
        {
            u64 Id = 0;
            GameCommandOutcome Outcome;
        };

        void RecordOutcome(u64 id, GameCommandStatus status, std::string reason);
        [[nodiscard]] bool IsQueued(u64 id) const;
        GameCommandReceipt Submit(const Scene& scene, std::string_view command, std::span<const std::byte> payload, bool replayed);

        mutable std::mutex m_Mutex;
        // Accepted ids are consecutive, so the queued ones are two ranges: the
        // pending vector, and what is left of the batch ApplyPending is working
        // through ([m_BatchNext, m_BatchEnd)). Neither needs the outcome ring.
        std::vector<PendingCommand> m_Pending;
        u64 m_BatchNext = 0;
        u64 m_BatchEnd = 0;
        // Finished outcomes only: a ring, indexed by id % kOutcomeHistory.
        std::vector<OutcomeRecord> m_Outcomes;
        u64 m_NextId = 1;
        // Command points that had work, for GameCommandRecord::Point.
        u64 m_CommandPoints = 0;
        // std::vector: the entries hold std::function.
        std::vector<std::pair<u64, GameCommandObserver>> m_Observers;
        u64 m_NextObserver = 1;
        // Bumped by DiscardForReplacedWorld; ApplyPending stops applying its batch
        // when it changes underneath it.
        u64 m_WorldEpoch = 0;
        u64 m_AppliedCount = 0;
        u64 m_RefusedCount = 0;
        bool m_ReplayOnly = false;
    };
} // namespace OloEngine
