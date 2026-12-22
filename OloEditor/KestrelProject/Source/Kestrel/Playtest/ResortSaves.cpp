#include "OloEnginePCH.h"

#include "Kestrel/Playtest/ResortSaves.h"

#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftsComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <filesystem>
#include <format>
#include <optional>
#include <unordered_map>

namespace Kestrel::ResortSaves
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::string_view kSandbox = "sandbox-";
        constexpr std::string_view kLab = "lab-";

        struct Resort
        {
            Kind Of = Kind::Sandbox;
            u32 Number = 0;
        };

        [[nodiscard]] std::optional<Resort> ParseId(const std::string_view id)
        {
            Resort resort;
            std::string_view digits;
            if (id.starts_with(kSandbox))
                digits = id.substr(kSandbox.size());
            else if (id.starts_with(kLab))
            {
                resort.Of = Kind::Lab;
                digits = id.substr(kLab.size());
            }
            const char* const end = digits.data() + digits.size();
            const auto [at, error] = std::from_chars(digits.data(), end, resort.Number);
            if (digits.empty() || error != std::errc{} || at != end)
                return std::nullopt;
            return resort;
        }

        [[nodiscard]] std::string Counted(const sizet count, const std::string_view one)
        {
            return std::format("{} {}{}", count, one, count == 1 ? "" : "s");
        }
    } // namespace

    std::string NewId(const Kind kind, const std::span<const std::string> slots)
    {
        u32 newest = 0;
        for (const auto& slot : slots)
        {
            if (const auto resort = ParseId(SaveGameManager::QuickSaveGroupOf(slot)))
                newest = std::max(newest, resort->Number);
        }
        return std::format("{}{}", kind == Kind::Lab ? kLab : kSandbox, newest + 1);
    }

    std::vector<std::string> SlotsOnDisk()
    {
        std::vector<std::string> slots;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(SaveGameManager::GetSaveDirectory(), ec), end; !ec && it != end; it.increment(ec))
        {
            if (it->path().extension() == SaveGameManager::kSaveFileExtension)
                slots.push_back(it->path().stem().string());
        }
        return slots;
    }

    std::string ResortName(const std::string_view slot)
    {
        const auto resort = ParseId(SaveGameManager::QuickSaveGroupOf(slot));
        if (!resort)
            return "Earlier saves";
        return std::format("{} {}", resort->Of == Kind::Lab ? "First Descent lab" : "Sandbox", resort->Number);
    }

    std::string Progress(const Scene& scene)
    {
        constexpr std::array<const char*, 12> months{ "January", "February", "March", "April", "May", "June", "July",
                                                      "August", "September", "October", "November", "December" };
        std::string text;
        if (const auto* clock = Clock::Find(scene); clock && clock->Pacing.Initialized)
        {
            const auto date = Calendar::DateOf(Clock::Now(scene), Clock::ConfigOf(*clock));
            text = std::format("{} {} {}, {:02}:{:02}", date.Day, months[std::clamp(date.Month, 1u, 12u) - 1], date.Year,
                               date.SecondOfDay / 3600, date.SecondOfDay / 60 % 60);
        }
        if (const auto* lifts = Lifts::Find(scene); lifts && !lifts->Operated.IsEmpty())
            text += (text.empty() ? "" : ", ") + Counted(static_cast<sizet>(lifts->Operated.Num()), "lift");
        return text;
    }

    std::string LocalTime(const i64 utcSeconds)
    {
        constexpr std::array<const char*, 12> months{ "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        const std::time_t time = utcSeconds;
        std::tm local{};
#ifdef OLO_PLATFORM_WINDOWS
        const bool known = utcSeconds > 0 && localtime_s(&local, &time) == 0;
#else
        const bool known = utcSeconds > 0 && localtime_r(&time, &local) != nullptr;
#endif
        if (!known)
            return "unknown time";
        return std::format("{} {} {}, {:02}:{:02}", local.tm_mday, months[static_cast<sizet>(std::clamp(local.tm_mon, 0, 11))], local.tm_year + 1900,
                           local.tm_hour, local.tm_min);
    }

    i64 SavedAt(const SaveFileInfo& save)
    {
        if (save.Metadata.TimestampUTC > 0)
            return save.Metadata.TimestampUTC;
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(save.FilePath, ec);
        if (ec)
            return 0;
        const auto system = std::chrono::clock_cast<std::chrono::system_clock>(written);
        return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
    }

    Row Describe(const SaveFileInfo& save)
    {
        const std::string slot = save.FilePath.stem().string();
        const auto& metadata = save.Metadata;
        // Every slot a KESTREL save uses is a quick-save today; another file is named by its slot.
        const bool quick = slot.starts_with("quicksave_");
        Row row;
        row.Label = std::format("{}, {}", quick ? "Quick save" : slot, LocalTime(SavedAt(save)));
        // The display name repeats the resort for readers without this page (the editor's list).
        const std::string prefix = ResortName(slot) + ": ";
        if (metadata.DisplayName.starts_with(prefix))
            row.Detail = metadata.DisplayName.substr(prefix.size());
        return row;
    }

    void SortByResort(std::vector<SaveFileInfo>& saves)
    {
        std::unordered_map<std::string, i64> newest;
        const auto resort = [](const SaveFileInfo& save)
        { return ResortName(save.FilePath.stem().string()); };
        for (const auto& save : saves)
        {
            i64& at = newest[resort(save)];
            at = std::max(at, SavedAt(save));
        }
        std::ranges::stable_sort(saves, [&](const SaveFileInfo& a, const SaveFileInfo& b)
                                 {
                                     const std::string resortA = resort(a);
                                     const std::string resortB = resort(b);
                                     if (resortA != resortB)
                                     {
                                         const i64 newestA = newest[resortA];
                                         const i64 newestB = newest[resortB];
                                         return newestA != newestB ? newestA > newestB : resortA < resortB;
                                     }
                                     return SavedAt(a) > SavedAt(b); });
    }

    void CurrentResort::StartNew(const Kind kind)
    {
        // The running session's own ID counts too: its first save may not be on disk yet.
        auto slots = SlotsOnDisk();
        if (!m_Id.empty())
            slots.push_back("quicksave_" + m_Id + "_0");
        m_Id = NewId(kind, slots);
        OLO_CORE_INFO("[Playtest] New game: its quick saves are {}", m_Id);
    }

    void CurrentResort::Continue(const std::string& slot)
    {
        const std::string id = SaveGameManager::QuickSaveGroupOf(slot);
        if (!ParseId(id))
        {
            StartNew(Kind::Sandbox);
            return;
        }
        m_Id = id;
    }

    QuickSaveOptions CurrentResort::QuickSave(const Scene& scene) const
    {
        const std::string progress = Progress(scene);
        const std::string name = ResortName("quicksave_" + m_Id + "_0");
        return { m_Id, progress.empty() ? name : name + ": " + progress };
    }

    std::string ResultText(const SaveLoadResult result, const std::string& slot)
    {
        switch (result)
        {
            case SaveLoadResult::Success:
                return "Saved " + ResortName(slot) + ".";
            case SaveLoadResult::IOError:
                return "Not saved: the file could not be written. Check the free disk space and that the game's folder is not read-only.";
            case SaveLoadResult::SerializationFailed:
                return "Not saved: the game's state could not be recorded. See OloEngine.log.";
            default:
                return std::format("Not saved ({}). See OloEngine.log.", ToString(result));
        }
    }

    SaveLoadCompletionCallback Notice::Begin(const Clock::time_point now)
    {
        m_State->Text = "Saving...";
        m_State->Failed = false;
        m_State->Saving = true;
        // Until the result replaces it.
        m_State->Until = now + std::chrono::minutes(1);
        return [state = m_State](const SaveLoadResult result, const std::string& slot)
        {
            const bool failed = result != SaveLoadResult::Success;
            state->Text = ResultText(result, slot);
            state->Failed = failed;
            state->Saving = false;
            state->Until = Clock::now() + std::chrono::seconds(failed ? 10 : 4);
            if (failed)
                OLO_CORE_WARN("[Playtest] Quick save failed ({})", ToString(result));
            else
                OLO_CORE_INFO("[Playtest] Quick save written to {}", slot);
        };
    }

    std::string_view Notice::Text(const Clock::time_point now) const
    {
        return now < m_State->Until ? std::string_view(m_State->Text) : std::string_view{};
    }
} // namespace Kestrel::ResortSaves
