#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

// Which resort a save belongs to, and what the menus say about it (issues #2163, #2208).
//
// Every new game gets a resort ID ("resort-4"), and its F5 rotates over that resort's own
// three slots, quicksave_<id>_0 to _2 (SaveGameManager's RotatingSaveOptions). So a throwaway
// game never replaces another resort's saves. Its autosaves rotate over three slots of their
// own, autosave_<id>_0 to _2 (#2164), and never replace a quick or a named save. A save the player names (the pause menu's Save)
// goes to a slot of its own, save_<id>_<n>: the name is only text in the save's metadata,
// never a file name, and nothing but the player's yes replaces or deletes it.
//
// The ID is in the slot name, not in the save: the save format does not know it. A save from
// before the IDs (quicksave_0) still loads; the game continued from it gets a new ID, and the
// old file stays. Until #2208 the IDs were "sandbox-4" and "lab-5", numbered in one row: those
// resorts keep their files and are shown as Resort 4 and Resort 5.
//
// The resort's name and what is in it travel in the save's display name (Caption), and the
// time played in its PlaytimeSeconds. Both are header data a list can read without loading the
// world, and neither is part of the world, so they change no save version and no digest.
namespace Kestrel::ResortSaves
{
    // The number after every resort that `slots` (slot names) still holds.
    [[nodiscard]] u32 NextNumber(std::span<const std::string> slots);
    // The slots in the save folder.
    [[nodiscard]] std::vector<std::string> SlotsOnDisk();

    // The resort ID in a slot's name; empty for a slot without one.
    [[nodiscard]] std::string IdOf(std::string_view slot);
    // Whether the player named the save in this slot.
    [[nodiscard]] bool IsNamed(std::string_view slot);

    // The name of the resort in `slot` when the player gave none: "Resort 4"; "Earlier saves"
    // for a slot without an ID.
    [[nodiscard]] std::string DefaultName(std::string_view slot);
    // What New game offers as the name: "Resort 4", after every resort in the save folder.
    [[nodiscard]] std::string NextDefaultName();

    // What a save says about itself, kept as its display name: "Falkenalm: 3 January 1950,
    // 09:20, 2 lifts", with the player's own name for a named save after it. A list without this
    // code (the editor's) shows that line as it is.
    struct Caption
    {
        // The resort's name; never empty for a save this build can read.
        std::string Resort;
        // The simulated date and what is built (Progress); empty when the save does not say.
        std::string State;
        // A named save's name; empty for a quick save.
        std::string Name;
    };
    [[nodiscard]] Caption CaptionOf(const OloEngine::SaveFileInfo& save);
    [[nodiscard]] std::string ToDisplayName(const Caption& caption);
    // The simulated date: "3 January 1950, 09:20"; empty for a scene without a clock.
    [[nodiscard]] std::string GameDate(const OloEngine::Scene& scene);
    // The simulated date and what is built: "3 January 1950, 09:20, 2 lifts".
    [[nodiscard]] std::string Progress(const OloEngine::Scene& scene);
    // A UTC timestamp in this computer's time zone: "22 Dec 2026, 11:02".
    [[nodiscard]] std::string LocalTime(i64 utcSeconds);
    // Where the save stands among the others; its file's time when the header does not say. The
    // menus show SaveFileInfo::ShownTimestampUTC, which a clock set back does not move.
    [[nodiscard]] i64 SavedAt(const OloEngine::SaveFileInfo& save);

    // The longest name a player can give a save, and a resort.
    inline constexpr u32 kMaxNameCharacters = 60;
    inline constexpr u32 kMaxResortNameCharacters = 40;
    // A typed name as it is kept: no spaces around it, no control characters, no broken UTF-8,
    // at most kMaxNameCharacters. Empty when nothing is left.
    [[nodiscard]] std::string CleanName(std::string_view typed);
    // The same for a resort's name, at most kMaxResortNameCharacters and without a colon, which
    // ends the resort's name in a Caption.
    [[nodiscard]] std::string CleanResortName(std::string_view typed);
    // "6 h 20 min played"; empty when a save does not say (`seconds` is read from a file).
    [[nodiscard]] std::string PlayedText(f32 seconds);

    // One line of the Load page.
    struct Row
    {
        // A named save's name; else the kind and time, "Quick save, 22 Dec 2026, 11:02".
        std::string Label;
        // What is in the resort, "3 January 1950, 09:20, 2 lifts", after a named save's kind and
        // time; empty when the save does not say.
        std::string Detail;
    };
    [[nodiscard]] Row Describe(const OloEngine::SaveFileInfo& save);

    // One resort in the save folder, as Continue and Load show it.
    struct Resort
    {
        // Empty for the saves from before the IDs, which are listed together.
        std::string Id;
        std::string Name;
        // Of the newest save that says it.
        std::string State;
        f32 PlayedSeconds = 0.0f;
        // Newest first; never empty.
        std::vector<OloEngine::SaveFileInfo> Saves;
    };
    // The saves by resort: the resort saved last first.
    [[nodiscard]] std::vector<Resort> ByResort(std::vector<OloEngine::SaveFileInfo> saves);

    // The running game's resort: set when a game starts, read when it saves.
    //
    // A new game's ID is chosen when a menu first names it and reserved when the game first
    // saves, by a marker file in Saves/Reserved that only one process can create: two games
    // running from one folder never start the same resort. A save that fails gives it back, so
    // neither a cancelled nor a failed save takes a number. A named save's slot is reserved the
    // same way while the save is written. Two games that both continue one resort share it.
    class CurrentResort
    {
      public:
        // `name` is what the player typed. Empty: the resort is called by its number.
        void StartNew(std::string_view name = {});
        // Continues the resort of `slot`, with the name and the time played its save says. A
        // slot without an ID starts a new resort.
        void Continue(const std::string& slot);
        // The resort's ID. Until the game first saves it is only the next free one.
        [[nodiscard]] const std::string& Id();
        // The player's name for it, else "Resort 4".
        [[nodiscard]] std::string Name();
        // Counts time the player spent in this resort; every save says the sum.
        void AddPlayed(f64 seconds);
        [[nodiscard]] f32 PlayedSeconds() const
        {
            return static_cast<f32>(m_PlayedSeconds);
        }
        // The group and the display name of a quick-save or an autosave of `scene` now. Reserves
        // the ID. Empty when it could not be reserved: another game could have the same one, so
        // nothing may be written then (Refuse reports it).
        [[nodiscard]] std::optional<OloEngine::RotatingSaveOptions> RotatingSave(const OloEngine::Scene& scene);
        // The callback for the save of `scene` that RotatingSave or NewNamedSlot was just called
        // for: it settles what they reserved, remembers what was saved when the save succeeded,
        // then calls `then`. It may outlive this object.
        [[nodiscard]] OloEngine::SaveLoadCompletionCallback WhenEnded(OloEngine::Scene& scene, OloEngine::SaveLoadCompletionCallback then);
        // Whether `scene` has moved on since this resort's last save that succeeded: its clock, or
        // a command the world applied (a lift placed while paused counts). True before any save.
        [[nodiscard]] bool ChangedSinceSave(OloEngine::Scene& scene) const;
        // `scene` was just loaded from this resort's save: it holds nothing unsaved.
        void Loaded(OloEngine::Scene& scene);

        // What the Save page offers: the simulated date, "3 January 1950, 09:20"; the resort's
        // name in a scene without a clock.
        [[nodiscard]] std::string OfferedSaveName(const OloEngine::Scene& scene);
        // The display name of a save of `scene` that the player calls `name`.
        [[nodiscard]] std::string NamedSaveText(const OloEngine::Scene& scene, const std::string& name);
        // The save this resort already has under `name`, a name CleanName returned.
        [[nodiscard]] std::optional<OloEngine::SaveFileInfo> FindNamed(const std::string& name);
        // A slot reserved for one new save, and the ID: no file has its name. Empty when none could be
        // reserved and proven free, and nothing may be written then (Refuse reports it).
        [[nodiscard]] std::string NewNamedSlot();

      private:
        // Where a world stands, to tell whether it changed since it was saved.
        struct WorldMark
        {
            u64 Second = 0;
            u64 Applied = 0;
            u64 Epoch = 0;
            [[nodiscard]] bool operator==(const WorldMark&) const = default;
        };
        [[nodiscard]] static WorldMark MarkOf(OloEngine::Scene& scene);
        [[nodiscard]] bool ReserveId();

        std::string m_Id;
        // The world as the last save that succeeded left it; shared with the saves' callbacks.
        std::shared_ptr<std::optional<WorldMark>> m_Saved = std::make_shared<std::optional<WorldMark>>();
        // Empty: the resort is called by its number, which can still change until it is reserved.
        std::string m_Name;
        f64 m_PlayedSeconds = 0.0;
        // Whether the ID is this game's for good: shared with the callback of the save that
        // reserved it, which takes it back when that save fails.
        std::shared_ptr<bool> m_Held = std::make_shared<bool>(false);
        // The markers made for the save about to be queued.
        std::filesystem::path m_IdMarker;
        std::filesystem::path m_SlotMarker;
    };

    // The 5 ms between the at most ten tries to make a marker that Windows refuses. A test replaces it.
    [[nodiscard]] std::function<void()>& ReservePause();
    // Ends a save that got no slot of its own: `ended` is called with an I/O error on the game
    // thread's queue, where the save manager reports its own refusals.
    void Refuse(OloEngine::SaveLoadCompletionCallback ended);

    // What F5 did, shown for a few seconds over any screen. A save finishes on a later frame,
    // and may finish after the session that asked for it: the callback shares this state and
    // never reaches the session.
    class Notice
    {
      public:
        using Clock = std::chrono::steady_clock;

        // Shows "Saving" and returns the callback for SaveGameManager. `subject` is what is
        // saved, as the result names it (the resort's or the save's name). An autosave shows
        // the quieter "Autosaving" and "Autosaved", and a failure as loudly as any other.
        [[nodiscard]] OloEngine::SaveLoadCompletionCallback Begin(std::string subject, bool automatic = false);
        // The text to draw at `now`; empty when there is nothing to say.
        [[nodiscard]] std::string_view Text(Clock::time_point now = Clock::now()) const;
        [[nodiscard]] bool Failed() const
        {
            return m_State->Failed;
        }
        // Whether a save is still being written: another save, and a delete, wait for it.
        [[nodiscard]] bool Saving() const
        {
            return m_State->Saving;
        }
        // How many saves have ended, for a menu that lists them.
        [[nodiscard]] u32 Finished() const
        {
            return m_State->Finished;
        }
        // Called on the game thread after each save has ended, with its result readable here. It
        // may be called after this object is gone.
        void OnEnded(std::function<void()> ended)
        {
            m_State->Ended = std::move(ended);
        }
        // The player could read the text at `now`: a failure counts as seen after kReadTime of
        // frames that showed it. A minimized window draws none, and the feedback form can cover
        // it, so neither counts.
        void Drawn(Clock::time_point now = Clock::now());
        // Drawn, but something lay over it: what was read before still counts.
        void Covered();
        // Whether the last save failed and the player has not had the time to read it. If so, the
        // reason is shown again, however long ago the save failed.
        [[nodiscard]] bool ShowUnseenFailure(Clock::time_point now = Clock::now());

        static constexpr std::chrono::seconds kReadTime{ 2 };

      private:
        struct State
        {
            std::string Text;
            Clock::time_point Until{};
            bool Failed = false;
            bool Saving = false;
            u32 Finished = 0;
            std::optional<Clock::time_point> FailureDrawn;
            Clock::duration FailureSeen{};
            std::function<void()> Ended;
        };
        std::shared_ptr<State> m_State = std::make_shared<State>();
    };
    // F5: saves `scene` to the resort's next quick-save slot. `notice` shows how it ends, always.
    void QuickSave(OloEngine::Scene& scene, CurrentResort& resort, Notice& notice);
    // The same to the resort's next autosave slot.
    void AutoSave(OloEngine::Scene& scene, CurrentResort& resort, Notice& notice);

    // When the next autosave is due (#2164): after the chosen minutes of play, counted only while
    // the player plays (the caller leaves out the pause menu, the main menu and benchmarks). A due
    // save waits while another save is written, and the count starts again when one is queued.
    class AutoSaveTimer
    {
      public:
        // 0 turns autosaves off.
        void SetMinutes(u32 minutes)
        {
            m_Minutes = minutes;
        }
        [[nodiscard]] bool Enabled() const
        {
            return m_Minutes > 0;
        }
        // Counts `seconds` of play; true while a save is due.
        [[nodiscard]] bool Played(f64 seconds)
        {
            m_Played += seconds;
            return Enabled() && m_Played >= 60.0 * m_Minutes;
        }
        void Restart()
        {
            m_Played = 0.0;
        }
        // Counts `seconds` on a game, paused or not; true when a save is due and the world
        // `changed` since its last save. An unchanged world is not saved: the count starts again.
        [[nodiscard]] bool Due(f64 seconds, bool changed)
        {
            if (!Played(seconds))
                return false;
            if (!changed)
                Restart();
            return changed;
        }

      private:
        u32 m_Minutes = 10;
        f64 m_Played = 0.0;
    };
    // What the player is told about a save of `subject` that ended with `result`.
    [[nodiscard]] std::string ResultText(OloEngine::SaveLoadResult result, std::string_view subject);
} // namespace Kestrel::ResortSaves
