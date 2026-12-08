#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameCommands.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <cstring>

namespace OloEngine
{
    namespace
    {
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
        RecordOutcome(id, GameCommandStatus::Queued, {});
        return { id, true, {} };
    }

    u32 GameCommandQueue::ApplyPending(Scene& scene)
    {
        std::vector<PendingCommand> batch;
        u64 epoch = 0;
        {
            std::scoped_lock lock(m_Mutex);
            if (m_Pending.empty())
                return 0;
            batch.swap(m_Pending);
            epoch = m_WorldEpoch;
        }

        const GameModuleRegistry* module = GameModuleHost::GetActive();
        u32 applied = 0;
        for (const PendingCommand& pending : batch)
        {
            {
                // An earlier command of this batch restored a save-game: the rest
                // were issued against a world that no longer exists.
                std::scoped_lock lock(m_Mutex);
                if (m_WorldEpoch != epoch)
                {
                    ++m_RefusedCount;
                    RecordOutcome(pending.Id, GameCommandStatus::Refused, std::string(kReplacedWorldReason));
                    continue;
                }
            }
            const GameCommandInfo* info = module ? module->FindCommand(pending.Name) : nullptr;
            GameCommandVerdict verdict = info ? info->Validate(scene, pending.Payload.GetData())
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

            std::scoped_lock lock(m_Mutex);
            if (verdict.Accepted)
            {
                ++applied;
                ++m_AppliedCount;
                RecordOutcome(pending.Id, GameCommandStatus::Applied, {});
            }
            else
            {
                ++m_RefusedCount;
                RecordOutcome(pending.Id, GameCommandStatus::Refused, std::move(verdict.Reason));
            }
        }
        return applied;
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

    GameCommandOutcome GameCommandQueue::GetOutcome(u64 id) const
    {
        std::scoped_lock lock(m_Mutex);
        if (id == 0 || m_Outcomes.empty())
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
