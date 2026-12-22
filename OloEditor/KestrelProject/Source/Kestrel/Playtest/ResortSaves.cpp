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
#include "OloEngine/Task/NamedThreads.h"
#include "Platform/Windows/WindowsHWrapper.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <format>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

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

        [[nodiscard]] std::filesystem::path MarkerPath(const std::string& name)
        {
            return SaveGameManager::GetSaveDirectory() / "Reserved" / name;
        }

        void RemoveMarker(const std::filesystem::path& marker)
        {
            if (marker.empty())
                return;
            std::error_code ec;
            std::filesystem::remove(marker, ec);
            if (ec)
                OLO_CORE_WARN("[Playtest] {} could not be removed: {}", marker.string(), ec.message());
        }

        enum class Reservation : u8
        {
            Made,
            Taken,
            // The marker could not be made, so another game may hold the name: nothing is saved to it.
            Failed,
        };

        constexpr int kReserveAttempts = 10;

        // Creates Saves/Reserved/`name`, which succeeds for one caller on this machine only.
        [[nodiscard]] Reservation Reserve(const std::string& name)
        {
            const auto marker = MarkerPath(name);
            std::error_code ec;
            std::filesystem::create_directories(marker.parent_path(), ec);
            HANDLE file = INVALID_HANDLE_VALUE;
            DWORD error = ERROR_SUCCESS;
            // Windows refuses access for a moment while another game removes a marker of this name.
            for (int attempt = 0; attempt < kReserveAttempts; ++attempt)
            {
                if (attempt > 0)
                    ReservePause()();
                file = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                error = file == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
                if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)
                    break;
            }
            if (file == INVALID_HANDLE_VALUE)
            {
                if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)
                    return Reservation::Taken;
                OLO_CORE_WARN("[Playtest] {} could not be reserved in {} (error {})", name, marker.parent_path().string(), error);
                return Reservation::Failed;
            }
            CloseHandle(file);
            return Reservation::Made;
        }

        // A file that is there, or that nobody can say is not.
        [[nodiscard]] bool MayExist(const std::string& slot)
        {
            std::error_code ec;
            return std::filesystem::exists(SaveGameManager::GetSaveFilePath(slot), ec) || ec;
        }

        // Whether a resort has this number: by the names its saves can have, whatever a listing of
        // the folder said.
        [[nodiscard]] bool InUse(const u32 number)
        {
            for (const auto kind : { kSandbox, kLab })
            {
                const std::string id = std::format("{}{}", kind, number);
                if (MayExist("quicksave_" + id + "_0") || MayExist("quicksave_" + id + "_1") || MayExist("quicksave_" + id + "_2") ||
                    MayExist(std::string(kNamed) + id + "_1"))
                    return true;
            }
            return false;
        }

        [[nodiscard]] std::string ResortMarker(const u32 number)
        {
            return std::format("resort-{}", number);
        }

        // More than any folder holds; a loop that gets here is not finding free names.
        constexpr u32 kMaxAttempts = 100'000;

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

    u32 NextNumber(const std::span<const std::string> slots)
    {
        u32 newest = 0;
        for (const auto& slot : slots)
        {
            if (const auto resort = ParseId(IdOf(slot)))
                newest = std::max(newest, resort->Number);
        }
        return newest + 1;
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
        return save.ShownTimestampUTC();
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
            row.Detail = "Named save, " + LocalTime(save.ShownTimestampUTC());
            return row;
        }
        // Another file in the folder is named by its slot.
        const bool quick = slot.starts_with("quicksave_");
        row.Label = std::format("{}, {}", quick ? "Quick save" : IsNamed(slot) ? "Named save"
                                                                               : slot,
                                LocalTime(save.ShownTimestampUTC()));
        // The display name repeats the resort for readers without this page (the editor's list).
        const std::string prefix = ResortName(slot) + ": ";
        if (metadata.DisplayName.starts_with(prefix))
            row.Detail = metadata.DisplayName.substr(prefix.size());
        return row;
    }

    void SortByResort(std::vector<SaveFileInfo>& saves)
    {
        const auto isNewer = [](const SaveFileInfo& a, const SaveFileInfo& b)
        {
            const i64 atA = SavedAt(a);
            const i64 atB = SavedAt(b);
            return atA != atB ? atA > atB : a.WrittenAt > b.WrittenAt;
        };
        std::ranges::stable_sort(saves, isNewer);
        // Newest first now, so a resort's place is where its first save is.
        std::unordered_map<std::string, sizet> place;
        const auto resort = [](const SaveFileInfo& save)
        { return ResortName(save.FilePath.stem().string()); };
        for (const auto& save : saves)
            place.try_emplace(resort(save), place.size());
        std::ranges::stable_sort(saves, [&](const SaveFileInfo& a, const SaveFileInfo& b)
                                 { return place[resort(a)] < place[resort(b)]; });
    }

    void CurrentResort::StartNew(const Kind kind)
    {
        m_Kind = kind;
        m_Id.clear();
        m_Held = std::make_shared<bool>(false);
        m_IdMarker.clear();
        m_SlotMarker.clear();
    }

    void CurrentResort::Continue(const std::string& slot)
    {
        StartNew(Kind::Sandbox);
        m_Id = IdOf(slot);
        *m_Held = !m_Id.empty();
    }

    const std::string& CurrentResort::Id()
    {
        if (!m_Id.empty())
            return m_Id;
        // One number for both kinds, so "4" is one resort.
        u32 number = NextNumber(SlotsOnDisk());
        std::error_code ec;
        while (number < kMaxAttempts && (InUse(number) || std::filesystem::exists(MarkerPath(ResortMarker(number)), ec)))
            ++number;
        m_Id = std::format("{}{}", m_Kind == Kind::Lab ? kLab : kSandbox, number);
        return m_Id;
    }

    bool CurrentResort::ReserveId()
    {
        if (*m_Held)
            return true;
        u32 number = ParseId(Id())->Number;
        for (; number < kMaxAttempts; ++number)
        {
            if (InUse(number))
                continue;
            const auto reservation = Reserve(ResortMarker(number));
            if (reservation == Reservation::Taken)
                continue;
            if (reservation == Reservation::Failed)
                return false;
            m_IdMarker = MarkerPath(ResortMarker(number));
            m_Id = std::format("{}{}", m_Kind == Kind::Lab ? kLab : kSandbox, number);
            *m_Held = true;
            OLO_CORE_INFO("[Playtest] This game's saves are {}", m_Id);
            return true;
        }
        OLO_CORE_ERROR("[Playtest] No free number for a new resort");
        m_Id.clear(); // The next try looks at the folder again.
        return false;
    }

    SaveLoadCompletionCallback CurrentResort::WhenEnded(SaveLoadCompletionCallback then)
    {
        return [then = std::move(then), held = m_Held, id = std::exchange(m_IdMarker, {}), slot = std::exchange(m_SlotMarker, {})](
                   const SaveLoadResult result, const std::string& name)
        {
            // The save's own file holds the slot now, or nothing needs it.
            RemoveMarker(slot);
            if (result != SaveLoadResult::Success && !id.empty())
            {
                RemoveMarker(id);
                *held = false;
            }
            if (then)
                then(result, name);
        };
    }

    std::string CurrentResort::Name()
    {
        return ResortName("quicksave_" + Id() + "_0");
    }

    std::optional<QuickSaveOptions> CurrentResort::QuickSave(const Scene& scene)
    {
        if (!ReserveId())
            return std::nullopt;
        const std::string progress = Progress(scene);
        const std::string name = Name();
        return QuickSaveOptions{ Id(), progress.empty() ? name : name + ": " + progress };
    }

    std::string CurrentResort::DefaultName(const Scene& scene)
    {
        const std::string date = GameDate(scene);
        const std::string name = Name();
        return CleanName(date.empty() ? name : name + ", " + date);
    }

    std::optional<SaveFileInfo> CurrentResort::FindNamed(const std::string& name)
    {
        // A resort that never saved has no saves. A save under the ID it was only offered is
        // another game's, and this one gets the next ID when it saves.
        if (!*m_Held)
            return std::nullopt;
        for (auto& save : SaveGameManager::EnumerateSaves())
        {
            const std::string slot = save.FilePath.stem().string();
            if (IsNamed(slot) && IdOf(slot) == Id() && save.Metadata.DisplayName == name)
                return std::move(save);
        }
        return std::nullopt;
    }

    std::string CurrentResort::NewNamedSlot()
    {
        if (!ReserveId())
            return {};
        const std::string prefix = std::string(kNamed) + Id() + "_";
        // Each name is tested itself: a listing that failed or was incomplete would offer the
        // name of an existing save, which would be overwritten without the question.
        for (u32 number = 1; number <= kMaxAttempts; ++number)
        {
            std::string slot = prefix + std::to_string(number);
            if (MayExist(slot))
                continue;
            const auto reservation = Reserve(slot);
            if (reservation == Reservation::Taken)
                continue;
            if (reservation == Reservation::Failed)
                return {};
            // Another game can have reserved the slot, written its save and removed the marker
            // since the test above.
            if (MayExist(slot))
            {
                RemoveMarker(MarkerPath(slot));
                continue;
            }
            m_SlotMarker = MarkerPath(slot);
            return slot;
        }
        OLO_CORE_ERROR("[Playtest] No free slot for a named save of {}", Id());
        return {};
    }

    std::function<void()>& ReservePause()
    {
        static std::function<void()> s_Pause = []()
        { std::this_thread::sleep_for(std::chrono::milliseconds(5)); };
        return s_Pause;
    }

    void Refuse(SaveLoadCompletionCallback ended)
    {
        Tasks::EnqueueGameThreadTask([ended = std::move(ended)]()
                                     { ended(SaveLoadResult::IOError, "no slot"); },
                                     "ResortSaveRefused");
    }

    void QuickSave(Scene& scene, CurrentResort& resort, Notice& notice)
    {
        const auto options = resort.QuickSave(scene);
        if (!options)
        {
            Refuse(resort.WhenEnded(notice.Begin({})));
            return;
        }
        auto ended = resort.WhenEnded(notice.Begin(resort.Name()));
        // Every refusal reaches the callback too, so the notice always ends with a result.
        if (const auto queued = SaveGameManager::QuickSave(scene, {}, std::move(ended), *options); queued != SaveLoadResult::Pending)
            OLO_CORE_WARN("[Playtest] Could not queue quick save ({})", ToString(queued));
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

    namespace
    {
        constexpr std::chrono::seconds kSuccessShown{ 4 };
        constexpr std::chrono::seconds kFailureShown{ 10 };
        // The most one frame adds to the time a failure was on screen.
        constexpr std::chrono::milliseconds kLongestFrame{ 250 };
    } // namespace

    SaveLoadCompletionCallback Notice::Begin(std::string subject)
    {
        m_State->Text = "Saving...";
        m_State->Failed = false;
        m_State->FailureDrawn.reset();
        m_State->FailureSeen = {};
        m_State->Saving = true;
        // Until the result replaces it, however slow the disk is. Every save reports one.
        m_State->Until = Clock::time_point::max();
        return [state = m_State, subject = std::move(subject)](const SaveLoadResult result, const std::string& slot)
        {
            const bool failed = result != SaveLoadResult::Success;
            state->Text = ResultText(result, subject);
            state->Failed = failed;
            state->Saving = false;
            ++state->Finished;
            state->Until = Clock::now() + (failed ? kFailureShown : kSuccessShown);
            if (failed)
                OLO_CORE_WARN("[Playtest] Saving to {} failed ({})", slot, ToString(result));
            else
                OLO_CORE_INFO("[Playtest] Saved to {}", slot);
            if (state->Ended)
                state->Ended();
        };
    }

    void Notice::Drawn(const Clock::time_point now)
    {
        if (!m_State->Failed || Text(now).empty())
            return;
        if (m_State->FailureDrawn)
            m_State->FailureSeen += std::min<Clock::duration>(now - *m_State->FailureDrawn, kLongestFrame);
        m_State->FailureDrawn = now;
    }

    void Notice::Covered()
    {
        m_State->FailureDrawn.reset();
    }

    bool Notice::ShowUnseenFailure(const Clock::time_point now)
    {
        if (!m_State->Failed || m_State->FailureSeen >= kReadTime)
            return false;
        m_State->Until = now + kFailureShown;
        return true;
    }

    std::string_view Notice::Text(const Clock::time_point now) const
    {
        return now < m_State->Until ? std::string_view(m_State->Text) : std::string_view{};
    }
} // namespace Kestrel::ResortSaves
