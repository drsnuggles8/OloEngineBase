#include "OloEnginePCH.h"

#include "Kestrel/Playtest/ResortSaves.h"

#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftsComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/UTF8.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/NamedThreads.h"
#include "Platform/Windows/WindowsHWrapper.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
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
        // Every new resort's ID, and the two kinds there were before #2208, which no new resort gets.
        // One row of numbers for all three, so "4" is one resort.
        constexpr std::string_view kResort = "resort-";
        constexpr std::array<std::string_view, 3> kIdKinds{ kResort, "sandbox-", "lab-" };
        constexpr std::string_view kNamed = "save_";
        // Between the parts of a Caption.
        constexpr std::string_view kCaptionBreak = ": ";

        struct ResortId
        {
            u32 Number = 0;
            bool IsNewId = false;
        };

        [[nodiscard]] std::optional<ResortId> ParseId(const std::string_view id)
        {
            const auto kind = std::ranges::find_if(kIdKinds, [id](const std::string_view known)
                                                   { return id.starts_with(known); });
            if (kind == kIdKinds.end())
                return std::nullopt;
            ResortId resort;
            resort.IsNewId = *kind == kResort;
            const std::string_view digits = id.substr(kind->size());
            const char* const end = digits.data() + digits.size();
            const auto [at, error] = std::from_chars(digits.data(), end, resort.Number);
            if (digits.empty() || error != std::errc{} || at != end)
                return std::nullopt;
            return resort;
        }

        [[nodiscard]] std::string NumberedName(const u32 number)
        {
            return std::format("Resort {}", number);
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
            for (const auto kind : kIdKinds)
            {
                const std::string id = std::format("{}{}", kind, number);
                for (const char* rotating : { "quicksave_", "autosave_" })
                    for (const char* slot : { "_0", "_1", "_2" })
                        if (MayExist(rotating + id + slot))
                            return true;
                if (MayExist(std::string(kNamed) + id + "_1"))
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

        // The next number no resort on this machine has or is about to save under.
        [[nodiscard]] u32 FreeNumber()
        {
            u32 number = NextNumber(SlotsOnDisk());
            std::error_code ec;
            while (number < kMaxAttempts && (InUse(number) || std::filesystem::exists(MarkerPath(ResortMarker(number)), ec)))
                ++number;
            return number;
        }

        // `typed` without what a menu cannot show or a player cannot see, at most `most` characters.
        [[nodiscard]] std::string Clean(const std::string_view typed, const u32 most)
        {
            std::string name;
            u32 length = 0;
            for (sizet at = 0; at < typed.size() && length < most;)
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

        // The time a file says its resort was played, or 0.
        [[nodiscard]] f32 PlayedSecondsOf(const SaveFileInfo& save)
        {
            const f32 seconds = save.Metadata.PlaytimeSeconds;
            return std::isfinite(seconds) ? std::max(seconds, 0.0f) : 0.0f;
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
        std::string id = SaveGameManager::RotatingSaveGroupOf(slot);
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

    std::string DefaultName(const std::string_view slot)
    {
        const auto resort = ParseId(IdOf(slot));
        return resort ? NumberedName(resort->Number) : std::string("Earlier saves");
    }

    std::string NextDefaultName()
    {
        return NumberedName(FreeNumber());
    }

    std::string ToDisplayName(const Caption& caption)
    {
        std::string text = caption.Resort;
        if (!caption.State.empty() || !caption.Name.empty())
            text += std::string(kCaptionBreak) + caption.State;
        if (!caption.Name.empty())
            text += std::string(kCaptionBreak) + caption.Name;
        return text;
    }

    Caption CaptionOf(const SaveFileInfo& save)
    {
        const std::string slot = save.FilePath.stem().string();
        const std::string_view text = save.Metadata.DisplayName;
        const bool named = IsNamed(slot);
        Caption caption;
        caption.Resort = DefaultName(slot);
        const auto resort = ParseId(IdOf(slot));
        if (!resort)
        {
            if (named)
                caption.Name = text;
            return caption;
        }
        // A save of another format has no text; its resort and its kind still tell it apart.
        if (text.empty())
            return caption;

        const auto first = text.find(kCaptionBreak);
        const std::string_view rest = first == std::string_view::npos ? std::string_view{} : text.substr(first + kCaptionBreak.size());
        // As ToDisplayName wrote it. A resort from before #2208 can hold both: what it saves now
        // starts with its name of today.
        if (resort->IsNewId || text.substr(0, first) == caption.Resort)
        {
            const auto second = named ? rest.find(kCaptionBreak) : std::string_view::npos;
            if (!named || second != std::string_view::npos)
            {
                if (first != 0)
                    caption.Resort = text.substr(0, first);
                caption.State = rest.substr(0, second);
                if (named)
                    caption.Name = rest.substr(second + kCaptionBreak.size());
                return caption;
            }
        }
        // Before #2208 a quick save said "Sandbox 4: 3 January 1950, 09:20", and a named save was
        // offered "Sandbox 4, 3 January 1950, 09:20". What the player typed is kept as it is.
        std::string kept(text);
        for (const std::string_view kind : { "Sandbox", "First Descent lab" })
        {
            const std::string old = std::format("{} {}", kind, resort->Number);
            if (kept == old)
                kept = caption.Resort;
            else if (kept.starts_with(old + ", ") || kept.starts_with(old + std::string(kCaptionBreak)))
                kept.erase(0, old.size() + 2);
        }
        (named ? caption.Name : caption.State) = std::move(kept);
        return caption;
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
        return Clean(typed, kMaxNameCharacters);
    }

    std::string CleanResortName(const std::string_view typed)
    {
        std::string text(typed);
        std::erase(text, ':');
        return Clean(text, kMaxResortNameCharacters);
    }

    std::string PlayedText(const f32 seconds)
    {
        if (!std::isfinite(seconds) || seconds < 1.0f)
            return {};
        constexpr f32 longest = 1.0e8f; // Three years: beyond it the file is wrong, not the player.
        const u32 minutes = static_cast<u32>(std::min(seconds, longest)) / 60;
        if (minutes == 0)
            return "less than a minute played";
        return minutes < 60 ? std::format("{} min played", minutes) : std::format("{} h {} min played", minutes / 60, minutes % 60);
    }

    Row Describe(const SaveFileInfo& save)
    {
        const std::string slot = save.FilePath.stem().string();
        Caption caption = CaptionOf(save);
        const std::string time = LocalTime(save.ShownTimestampUTC());
        Row row;
        if (!caption.Name.empty())
        {
            row.Label = std::move(caption.Name);
            row.Detail = std::format("Named save, {}{}{}", time, caption.State.empty() ? "" : ". ", caption.State);
            return row;
        }
        // Another file in the folder is named by its slot.
        const char* kind = slot.starts_with("quicksave_") ? "Quick save" : slot.starts_with("autosave_") ? "Autosave"
                                                                       : IsNamed(slot)                   ? "Named save"
                                                                                                         : nullptr;
        row.Label = std::format("{}, {}", kind ? std::string(kind) : slot, time);
        row.Detail = std::move(caption.State);
        return row;
    }

    std::vector<Resort> ByResort(std::vector<SaveFileInfo> saves)
    {
        const auto isNewer = [](const SaveFileInfo& a, const SaveFileInfo& b)
        {
            const i64 atA = SavedAt(a);
            const i64 atB = SavedAt(b);
            return atA != atB ? atA > atB : a.WrittenAt > b.WrittenAt;
        };
        std::ranges::stable_sort(saves, isNewer);
        // Newest first now, so a resort's place is where its first save is. By ID: two resorts can
        // have the same name.
        std::vector<Resort> resorts;
        std::unordered_map<std::string, sizet> place;
        for (auto& save : saves)
        {
            const std::string slot = save.FilePath.stem().string();
            const std::string id = IdOf(slot);
            const auto [at, added] = place.try_emplace(id, resorts.size());
            if (added)
                resorts.push_back({ id, DefaultName(slot), {}, 0.0f, {} });
            Resort& resort = resorts[at->second];
            // The saves from before the IDs are of any number of games.
            if (!id.empty())
            {
                Caption caption = CaptionOf(save);
                if (resort.Name == DefaultName(slot))
                    resort.Name = std::move(caption.Resort);
                if (resort.State.empty())
                    resort.State = std::move(caption.State);
                if (resort.PlayedSeconds <= 0.0f)
                    resort.PlayedSeconds = PlayedSecondsOf(save);
            }
            resort.Saves.push_back(std::move(save));
        }
        return resorts;
    }

    void CurrentResort::StartNew(const std::string_view name)
    {
        m_Name = CleanResortName(name);
        m_PlayedSeconds = 0.0;
        m_Id.clear();
        m_Held = std::make_shared<bool>(false);
        // A new one: what an earlier game saved, or a save of it that ends later, is not this one's.
        m_Saved = std::make_shared<std::optional<WorldMark>>();
        m_IdMarker.clear();
        m_SlotMarker.clear();
    }

    void CurrentResort::Continue(const std::string& slot)
    {
        StartNew();
        m_Id = IdOf(slot);
        *m_Held = !m_Id.empty();
        SaveFileInfo save;
        if (!SaveGameManager::GetSaveInfo(slot, save))
            return;
        m_PlayedSeconds = PlayedSecondsOf(save);
        // A resort called by its number keeps following it, as one without a name does.
        if (const Caption caption = CaptionOf(save); !m_Id.empty() && caption.Resort != DefaultName(slot))
            m_Name = CleanResortName(caption.Resort);
    }

    void CurrentResort::AddPlayed(const f64 seconds)
    {
        if (std::isfinite(seconds) && seconds > 0.0)
            m_PlayedSeconds += seconds;
    }

    const std::string& CurrentResort::Id()
    {
        if (!m_Id.empty())
            return m_Id;
        m_Id = std::format("{}{}", kResort, FreeNumber());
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
            m_Id = std::format("{}{}", kResort, number);
            *m_Held = true;
            OLO_CORE_INFO("[Playtest] This game's saves are {}", m_Id);
            return true;
        }
        OLO_CORE_ERROR("[Playtest] No free number for a new resort");
        m_Id.clear(); // The next try looks at the folder again.
        return false;
    }

    CurrentResort::WorldMark CurrentResort::MarkOf(Scene& scene)
    {
        const auto& commands = scene.GetGameState().Commands;
        return { Clock::Find(scene) ? Clock::Now(scene) : 0, commands.GetAppliedCount(), commands.GetWorldEpoch() };
    }

    bool CurrentResort::ChangedSinceSave(Scene& scene) const
    {
        return !*m_Saved || **m_Saved != MarkOf(scene);
    }

    void CurrentResort::Loaded(Scene& scene)
    {
        *m_Saved = MarkOf(scene);
    }

    SaveLoadCompletionCallback CurrentResort::WhenEnded(Scene& scene, SaveLoadCompletionCallback then)
    {
        return [then = std::move(then), held = m_Held, id = std::exchange(m_IdMarker, {}), slot = std::exchange(m_SlotMarker, {}),
                saved = m_Saved, mark = MarkOf(scene)](const SaveLoadResult result, const std::string& name)
        {
            // The save's own file holds the slot now, or nothing needs it.
            RemoveMarker(slot);
            if (result != SaveLoadResult::Success && !id.empty())
            {
                RemoveMarker(id);
                *held = false;
            }
            if (result == SaveLoadResult::Success)
                *saved = mark;
            if (then)
                then(result, name);
        };
    }

    std::string CurrentResort::Name()
    {
        return m_Name.empty() ? DefaultName("quicksave_" + Id() + "_0") : m_Name;
    }

    std::optional<RotatingSaveOptions> CurrentResort::RotatingSave(const Scene& scene)
    {
        if (!ReserveId())
            return std::nullopt;
        return RotatingSaveOptions{ Id(), ToDisplayName({ Name(), Progress(scene), {} }), PlayedSeconds() };
    }

    std::string CurrentResort::OfferedSaveName(const Scene& scene)
    {
        const std::string date = GameDate(scene);
        return CleanName(date.empty() ? Name() : date);
    }

    std::string CurrentResort::NamedSaveText(const Scene& scene, const std::string& name)
    {
        return ToDisplayName({ Name(), Progress(scene), name });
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
            if (IsNamed(slot) && IdOf(slot) == Id() && CaptionOf(save).Name == name)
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

    namespace
    {
        void SaveRotating(Scene& scene, CurrentResort& resort, Notice& notice, const bool automatic)
        {
            const auto options = resort.RotatingSave(scene);
            if (!options)
            {
                Refuse(resort.WhenEnded(scene, notice.Begin({}, automatic)));
                return;
            }
            auto ended = resort.WhenEnded(scene, notice.Begin(resort.Name(), automatic));
            // Every refusal reaches the callback too, so the notice always ends with a result.
            const auto queued = automatic ? SaveGameManager::AutoSave(scene, {}, std::move(ended), *options)
                                          : SaveGameManager::QuickSave(scene, {}, std::move(ended), *options);
            if (queued != SaveLoadResult::Pending)
                OLO_CORE_WARN("[Playtest] Could not queue {} ({})", automatic ? "autosave" : "quick save", ToString(queued));
        }
    } // namespace

    void QuickSave(Scene& scene, CurrentResort& resort, Notice& notice)
    {
        SaveRotating(scene, resort, notice, false);
    }

    void AutoSave(Scene& scene, CurrentResort& resort, Notice& notice)
    {
        SaveRotating(scene, resort, notice, true);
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

    SaveLoadCompletionCallback Notice::Begin(std::string subject, const bool automatic)
    {
        m_State->Text = automatic ? "Autosaving..." : "Saving...";
        m_State->Failed = false;
        m_State->FailureDrawn.reset();
        m_State->FailureSeen = {};
        m_State->Saving = true;
        // Until the result replaces it, however slow the disk is. Every save reports one.
        m_State->Until = Clock::time_point::max();
        return [state = m_State, subject = std::move(subject), automatic](const SaveLoadResult result, const std::string& slot)
        {
            const bool failed = result != SaveLoadResult::Success;
            state->Text = failed      ? (automatic ? "Autosave failed. " : "") + ResultText(result, subject)
                          : automatic ? std::string("Autosaved.")
                                      : ResultText(result, subject);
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
