#include "OloEnginePCH.h"

#include "Kestrel/Playtest/ResortSaves.h"

#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftsComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/UTF8.h"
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
        constexpr std::string_view kNamed = "save_";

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

    bool IsNamed(const std::string_view slot)
    {
        return slot.starts_with(kNamed);
    }

    std::string IdOf(const std::string_view slot)
    {
        std::string id = SaveGameManager::QuickSaveGroupOf(slot);
        if (IsNamed(slot))
        {
            const std::string_view rest = slot.substr(kNamed.size());
            const auto separator = rest.rfind('_');
            id = separator == std::string_view::npos ? std::string{} : std::string(rest.substr(0, separator));
        }
        return ParseId(id) ? id : std::string{};
    }

    std::string NewId(const Kind kind, const std::span<const std::string> slots)
    {
        u32 newest = 0;
        for (const auto& slot : slots)
        {
            if (const auto resort = ParseId(IdOf(slot)))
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
        const auto resort = ParseId(IdOf(slot));
        if (!resort)
            return "Earlier saves";
        return std::format("{} {}", resort->Of == Kind::Lab ? "First Descent lab" : "Sandbox", resort->Number);
    }

    std::string GameDate(const Scene& scene)
    {
        constexpr std::array<const char*, 12> months{ "January", "February", "March", "April", "May", "June", "July",
                                                      "August", "September", "October", "November", "December" };
        const auto* clock = Clock::Find(scene);
        if (!clock || !clock->Pacing.Initialized)
            return {};
        const auto date = Calendar::DateOf(Clock::Now(scene), Clock::ConfigOf(*clock));
        return std::format("{} {} {}, {:02}:{:02}", date.Day, months[std::clamp(date.Month, 1u, 12u) - 1], date.Year,
                           date.SecondOfDay / 3600, date.SecondOfDay / 60 % 60);
    }

    std::string Progress(const Scene& scene)
    {
        std::string text = GameDate(scene);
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

    std::string CleanName(const std::string_view typed)
    {
        std::string name;
        u32 length = 0;
        for (sizet at = 0; at < typed.size() && length < kMaxNameCharacters;)
        {
            u32 codepoint = 0;
            sizet advance = 1;
            UTF8::DecodeCodepoint(typed, at, codepoint, advance);
            at += std::max<sizet>(advance, 1);
            const bool control = codepoint < 0x20 || (codepoint >= 0x7F && codepoint <= 0x9F) || codepoint == 0xFFFD;
            if (control || (codepoint == ' ' && name.empty()))
                continue;
            UTF8::EncodeCodepoint(codepoint, name);
            ++length;
        }
        while (name.ends_with(' '))
            name.pop_back();
        return name;
    }

    Row Describe(const SaveFileInfo& save)
    {
        const std::string slot = save.FilePath.stem().string();
        const auto& metadata = save.Metadata;
        Row row;
        // A save of another format has no readable name; its kind and time still tell it apart.
        if (IsNamed(slot) && !metadata.DisplayName.empty())
        {
            row.Label = metadata.DisplayName;
            row.Detail = "Named save, " + LocalTime(SavedAt(save));
            return row;
        }
        // Another file in the folder is named by its slot.
        const bool quick = slot.starts_with("quicksave_");
        row.Label = std::format("{}, {}", quick ? "Quick save" : IsNamed(slot) ? "Named save" : slot, LocalTime(SavedAt(save)));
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
        m_LastNamed = 0;
        OLO_CORE_INFO("[Playtest] New game: its quick saves are {}", m_Id);
    }

    void CurrentResort::Continue(const std::string& slot)
    {
        const std::string id = IdOf(slot);
        if (id.empty())
        {
            StartNew(Kind::Sandbox);
            return;
        }
        m_Id = id;
        m_LastNamed = 0;
    }

    std::string CurrentResort::DefaultName(const Scene& scene) const
    {
        const std::string date = GameDate(scene);
        const std::string name = ResortName("quicksave_" + m_Id + "_0");
        return CleanName(date.empty() ? name : name + ", " + date);
    }

    std::optional<SaveFileInfo> CurrentResort::FindNamed(const std::string& name) const
    {
        for (auto& save : SaveGameManager::EnumerateSaves())
        {
            const std::string slot = save.FilePath.stem().string();
            if (IsNamed(slot) && IdOf(slot) == m_Id && save.Metadata.DisplayName == name)
                return std::move(save);
        }
        return std::nullopt;
    }

    std::string CurrentResort::NewNamedSlot()
    {
        const std::string prefix = std::string(kNamed) + m_Id + "_";
        for (const auto& slot : SlotsOnDisk())
        {
            if (!slot.starts_with(prefix))
                continue;
            u32 number = 0;
            const char* const end = slot.data() + slot.size();
            if (const auto [at, error] = std::from_chars(slot.data() + prefix.size(), end, number); error == std::errc{} && at == end)
                m_LastNamed = std::max(m_LastNamed, number);
        }
        return prefix + std::to_string(++m_LastNamed);
    }

    QuickSaveOptions CurrentResort::QuickSave(const Scene& scene) const
    {
        const std::string progress = Progress(scene);
        const std::string name = ResortName("quicksave_" + m_Id + "_0");
        return { m_Id, progress.empty() ? name : name + ": " + progress };
    }

    std::string ResultText(const SaveLoadResult result, const std::string_view subject)
    {
        switch (result)
        {
            case SaveLoadResult::Success:
                return std::format("Saved {}.", subject);
            case SaveLoadResult::IOError:
                return "Not saved: the file could not be written. Check the free disk space and that the game's folder is not read-only.";
            case SaveLoadResult::SerializationFailed:
                return "Not saved: the game's state could not be recorded. See OloEngine.log.";
            default:
                return std::format("Not saved ({}). See OloEngine.log.", ToString(result));
        }
    }

    SaveLoadCompletionCallback Notice::Begin(std::string subject, const Clock::time_point now)
    {
        m_State->Text = "Saving...";
        m_State->Failed = false;
        m_State->Saving = true;
        // Until the result replaces it.
        m_State->Until = now + std::chrono::minutes(1);
        return [state = m_State, subject = std::move(subject)](const SaveLoadResult result, const std::string& slot)
        {
            const bool failed = result != SaveLoadResult::Success;
            state->Text = ResultText(result, subject);
            state->Failed = failed;
            state->Saving = false;
            state->Until = Clock::now() + std::chrono::seconds(failed ? 10 : 4);
            if (failed)
                OLO_CORE_WARN("[Playtest] Saving to {} failed ({})", slot, ToString(result));
            else
                OLO_CORE_INFO("[Playtest] Saved to {}", slot);
        };
    }

    std::string_view Notice::Text(const Clock::time_point now) const
    {
        return now < m_State->Until ? std::string_view(m_State->Text) : std::string_view{};
    }
} // namespace Kestrel::ResortSaves
