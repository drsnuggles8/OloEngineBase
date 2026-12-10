#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameCommands.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <cstring>

namespace OloEngine
{
    namespace
    {
        constexpr std::string_view kReplayOwnsReason =
            "a trace replay is driving this world, and supplies its commands from the trace";
        constexpr std::string_view kReplacedWorldReason =
            "the world it was issued against was replaced (a save-game was restored) before it applied";

        GameCommandReceipt RefuseAtSubmit(std::string_view command, std::string reason)
        {
            // Info, not a warning: a refused command is the contract working (the
            // player asked for something the rules do not allow), and the caller
            // holds the reason.
            OLO_CORE_INFO("[GameCommands] '{}' refused: {}", command, reason);
            return { 0, false, std::move(reason) };
        }
    } // namespace

    GameCommandReceipt GameCommandQueue::SubmitBytes(const Scene& scene, std::string_view command,
                                                     std::span<const std::byte> payload)
    {
        return Submit(scene, command, payload, false);
    }

    GameCommandReceipt GameCommandQueue::SubmitReplayed(const Scene& scene, std::string_view command, std::span<const std::byte> payload)
    {
        return Submit(scene, command, payload, true);
    }

    void GameCommandQueue::SetReplayOnly(bool replayOnly)
    {
        std::scoped_lock lock(m_Mutex);
        if (replayOnly && !m_ReplayOnly)
        {
            for (const PendingCommand& pending : m_Pending)
            {
                ++m_RefusedCount;
                RecordOutcome(pending.Id, GameCommandStatus::Refused, std::string(kReplayOwnsReason));
            }
            m_Pending.clear();
        }
        m_ReplayOnly = replayOnly;
    }

    GameCommandReceipt GameCommandQueue::Submit(const Scene& scene, std::string_view command, std::span<const std::byte> payload, bool replayed)
    {
        {
            std::scoped_lock lock(m_Mutex);
            if (m_ReplayOnly && !replayed)
            {
                ++m_RefusedCount;
                return RefuseAtSubmit(command, std::string(kReplayOwnsReason));
            }
        }
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        if (!module)
        {
            std::scoped_lock lock(m_Mutex);
            ++m_RefusedCount;
            return RefuseAtSubmit(command, "no game module is active for the open project, so nothing can handle a command");
        }

        const GameCommandInfo* info = module->FindCommand(command);
        if (!info)
        {
            std::scoped_lock lock(m_Mutex);
            ++m_RefusedCount;
            return RefuseAtSubmit(command, "the game module '" + module->GetModuleName() +
                                               "' registers no command named '" + std::string(command) + "'");
        }
        if (payload.size() != info->PayloadSize)
        {
            // A managed mirror struct that drifted from the native one. Refusing is
            // the only safe answer: reading it would be reading the wrong fields.
            std::scoped_lock lock(m_Mutex);
            ++m_RefusedCount;
            return RefuseAtSubmit(command, "its payload is " + std::to_string(payload.size()) +
                                               " bytes but the command takes " + std::to_string(info->PayloadSize) +
                                               "; the caller's payload struct does not match the module's");
        }

        // Copy into aligned storage before the validator sees it: a caller may
        // hand over any byte pointer.
        TArray<u64> words;
        words.AddZeroed(static_cast<i32>((payload.size() + sizeof(u64) - 1) / sizeof(u64)));
        if (!payload.empty())
            std::memcpy(words.GetData(), payload.data(), payload.size());

        GameCommandVerdict verdict = info->Validate(scene, words.GetData());

        std::scoped_lock lock(m_Mutex);
        if (!verdict.Accepted)
        {
            ++m_RefusedCount;
            if (verdict.Reason.empty())
                verdict.Reason = "the game module refused it without giving a reason";
            return RefuseAtSubmit(command, std::move(verdict.Reason));
        }

        const u64 id = m_NextId++;
        PendingCommand& pending = m_Pending.emplace_back();
        pending.Id = id;
        pending.Name = info->Name;
        pending.Payload = std::move(words);
        pending.PayloadSize = static_cast<u32>(payload.size());
        return { id, true, {} };
    }

    u32 GameCommandQueue::ApplyPending(Scene& scene, bool stepped)
    {
        std::vector<PendingCommand> batch;
        u64 epoch = 0;
        u64 point = 0;
        GameCommandObserver observer;
        {
            std::scoped_lock lock(m_Mutex);
            if (m_Pending.empty())
                return 0;
            batch.swap(m_Pending);
            epoch = m_WorldEpoch;
            point = ++m_CommandPoints;
            m_BatchNext = batch.front().Id;
            m_BatchEnd = batch.back().Id + 1;
            // A copy: an observer may replace itself (a recorder that stops).
            observer = m_Observer;
        }

        const GameModuleRegistry* module = GameModuleHost::GetActive();
        u32 applied = 0;
        for (const PendingCommand& pending : batch)
        {
            GameCommandVerdict verdict;
            bool replaced = false;
            {
                // An earlier command of this batch restored a save-game: the rest
                // were issued against a world that no longer exists.
                std::scoped_lock lock(m_Mutex);
                replaced = m_WorldEpoch != epoch;
            }
            if (replaced)
                verdict = GameCommandVerdict::Refuse(std::string(kReplacedWorldReason));
            else
            {
                const GameCommandInfo* info = module ? module->FindCommand(pending.Name) : nullptr;
                verdict = info ? info->Validate(scene, pending.Payload.GetData())
                               : GameCommandVerdict::Refuse("the game module that accepted it is no longer active");
                if (verdict.Accepted)
                    verdict = info->Apply(scene, pending.Payload.GetData());
                if (!verdict.Accepted)
                {
                    if (verdict.Reason.empty())
                        verdict.Reason = "the game module refused it without giving a reason";
                    // Accepted at submit, refused now: an earlier command of this batch
                    // (or a tick in between) changed what it depended on. The caller
                    // was told "accepted", so this one is a warning.
                    OLO_CORE_WARN("[GameCommands] '{}' (id {}) was accepted when submitted but refused when applied: {}",
                                  pending.Name, pending.Id, verdict.Reason);
                }
            }

            const GameCommandStatus status = verdict.Accepted ? GameCommandStatus::Applied : GameCommandStatus::Refused;
            if (observer)
            {
                GameCommandRecord record;
                record.Id = pending.Id;
                record.Point = point;
                record.Stepped = stepped;
                record.Status = status;
                record.Name = pending.Name;
                record.Payload = std::as_bytes(std::span(pending.Payload.GetData(), static_cast<sizet>(pending.Payload.Num())))
                                     .first(pending.PayloadSize);
                record.Reason = verdict.Reason;
                observer(scene, record);
            }

            std::scoped_lock lock(m_Mutex);
            m_BatchNext = pending.Id + 1;
            if (verdict.Accepted)
            {
                ++applied;
                ++m_AppliedCount;
                RecordOutcome(pending.Id, status, {});
            }
            else
            {
                ++m_RefusedCount;
                RecordOutcome(pending.Id, status, std::move(verdict.Reason));
            }
        }
        {
            std::scoped_lock lock(m_Mutex);
            m_BatchNext = 0;
            m_BatchEnd = 0;
        }
        return applied;
    }

    void GameCommandQueue::SetObserver(GameCommandObserver observer)
    {
        std::scoped_lock lock(m_Mutex);
        m_Observer = std::move(observer);
    }

    bool GameCommandQueue::HasObserver() const
    {
        std::scoped_lock lock(m_Mutex);
        return static_cast<bool>(m_Observer);
    }

    u64 GameCommandQueue::GetWorldEpoch() const
    {
        std::scoped_lock lock(m_Mutex);
        return m_WorldEpoch;
    }

    void GameCommandQueue::DiscardForReplacedWorld()
    {
        std::scoped_lock lock(m_Mutex);
        for (const PendingCommand& pending : m_Pending)
        {
            ++m_RefusedCount;
            RecordOutcome(pending.Id, GameCommandStatus::Refused, std::string(kReplacedWorldReason));
        }
        m_Pending.clear();
        ++m_WorldEpoch;
    }

    void GameCommandQueue::RecordOutcome(u64 id, GameCommandStatus status, std::string reason)
    {
        if (m_Outcomes.empty())
            m_Outcomes.resize(kOutcomeHistory);
        OutcomeRecord& record = m_Outcomes[id % kOutcomeHistory];
        record.Id = id;
        record.Outcome.Status = status;
        record.Outcome.Reason = std::move(reason);
    }

    bool GameCommandQueue::IsQueued(u64 id) const
    {
        if (id >= m_BatchNext && id < m_BatchEnd)
            return true;
        return !m_Pending.empty() && id >= m_Pending.front().Id && id <= m_Pending.back().Id;
    }

    GameCommandOutcome GameCommandQueue::GetOutcome(u64 id) const
    {
        std::scoped_lock lock(m_Mutex);
        if (id == 0)
            return {};
        if (IsQueued(id))
            return { GameCommandStatus::Queued, {} };
        if (m_Outcomes.empty())
            return {};
        const OutcomeRecord& record = m_Outcomes[id % kOutcomeHistory];
        return record.Id == id ? record.Outcome : GameCommandOutcome{};
    }

    u32 GameCommandQueue::GetPendingCount() const
    {
        std::scoped_lock lock(m_Mutex);
        return static_cast<u32>(m_Pending.size());
    }

    u64 GameCommandQueue::GetAppliedCount() const
    {
        std::scoped_lock lock(m_Mutex);
        return m_AppliedCount;
    }

    u64 GameCommandQueue::GetRefusedCount() const
    {
        std::scoped_lock lock(m_Mutex);
        return m_RefusedCount;
    }
} // namespace OloEngine
