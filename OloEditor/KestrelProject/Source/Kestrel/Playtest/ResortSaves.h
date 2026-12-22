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

// Which resort a save belongs to, and what the menus say about it (issue #2163).
//
// Every new game gets a resort ID ("sandbox-4", "lab-5"), and its F5 rotates over that
// resort's own three slots, quicksave_<id>_0 to _2 (SaveGameManager's QuickSaveOptions). So a
// throwaway sandbox never replaces another resort's saves. A save the player names (the pause
// menu's Save) goes to a slot of its own, save_<id>_<n>: the name is only text in the save's
// metadata, never a file name, and nothing but the player's yes replaces or deletes it.
//
// The ID is in the slot name, not in the save: the save format does not know it. A save from
// before the IDs (quicksave_0) still loads; the game continued from it gets a new ID, and the
// old file stays.
namespace Kestrel::ResortSaves
{
    enum class Kind : u8
    {
        Sandbox,
        Lab,
    };

    // The number after every resort that `slots` (slot names) still holds.
    [[nodiscard]] u32 NextNumber(std::span<const std::string> slots);
    // The slots in the save folder.
    [[nodiscard]] std::vector<std::string> SlotsOnDisk();

    // The resort ID in a slot's name; empty for a slot without one.
    [[nodiscard]] std::string IdOf(std::string_view slot);
    // Whether the player named the save in this slot.
    [[nodiscard]] bool IsNamed(std::string_view slot);

    // "Sandbox 4", "First Descent lab 5"; "Earlier saves" for a slot without an ID.
    [[nodiscard]] std::string ResortName(std::string_view slot);
    // The simulated date: "3 January 1950, 09:20"; empty for a scene without a clock.
    [[nodiscard]] std::string GameDate(const OloEngine::Scene& scene);
    // The simulated date and what is built: "3 January 1950, 09:20, 2 lifts".
    [[nodiscard]] std::string Progress(const OloEngine::Scene& scene);
    // A UTC timestamp in this computer's time zone: "22 Dec 2026, 11:02".
    [[nodiscard]] std::string LocalTime(i64 utcSeconds);
    // Where the save stands among the others; its file's time when the header does not say. The
    // menus show SaveFileInfo::ShownTimestampUTC, which a clock set back does not move.
    [[nodiscard]] i64 SavedAt(const OloEngine::SaveFileInfo& save);

    // The longest name a player can give a save.
    inline constexpr u32 kMaxNameCharacters = 60;
    // A typed name as it is kept: no spaces around it, no control characters, no broken UTF-8,
    // at most kMaxNameCharacters. Empty when nothing is left.
    [[nodiscard]] std::string CleanName(std::string_view typed);

    // One line of the Load page.
    struct Row
    {
        // A named save's name; else the kind and time, "Quick save, 22 Dec 2026, 11:02".
        std::string Label;
        // A named save's kind and time; else what is in the resort, "3 January 1950, 09:20,
        // 2 lifts", or empty when the save does not say.
        std::string Detail;
    };
    [[nodiscard]] Row Describe(const OloEngine::SaveFileInfo& save);
    // The saves with each resort's together: the resort saved last first, newest save first.
    void SortByResort(std::vector<OloEngine::SaveFileInfo>& saves);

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
        void StartNew(Kind kind);
        // Continues the resort of `slot`. A slot without an ID starts a new sandbox's.
        void Continue(const std::string& slot);
        // The resort's ID. Until the game first saves it is only the next free one.
        [[nodiscard]] const std::string& Id();
        // "Sandbox 4".
        [[nodiscard]] std::string Name();
        // The slots and the display name of a quick-save of `scene` now. Reserves the ID. Empty
        // when it could not be reserved: another game could have the same one, so nothing may be
        // written then (Refuse reports it).
        [[nodiscard]] std::optional<OloEngine::QuickSaveOptions> QuickSave(const OloEngine::Scene& scene);
        // The callback for the save that QuickSave or NewNamedSlot was just called for: it
        // settles what they reserved, then calls `then`. It may outlive this object.
        [[nodiscard]] OloEngine::SaveLoadCompletionCallback WhenEnded(OloEngine::SaveLoadCompletionCallback then);

        // What the Save page offers: "Sandbox 4, 3 January 1950, 09:20".
        [[nodiscard]] std::string DefaultName(const OloEngine::Scene& scene);
        // The save this resort already has under `name`, a name CleanName returned.
        [[nodiscard]] std::optional<OloEngine::SaveFileInfo> FindNamed(const std::string& name);
        // A slot reserved for one new save, and the ID: no file has its name. Empty when none could be
        // reserved and proven free, and nothing may be written then (Refuse reports it).
        [[nodiscard]] std::string NewNamedSlot();

      private:
        [[nodiscard]] bool ReserveId();

        std::string m_Id;
        Kind m_Kind = Kind::Sandbox;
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
        // saved, as the result names it ("Sandbox 4", a save's name).
        [[nodiscard]] OloEngine::SaveLoadCompletionCallback Begin(std::string subject);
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
    // What the player is told about a save of `subject` that ended with `result`.
    [[nodiscard]] std::string ResultText(OloEngine::SaveLoadResult result, std::string_view subject);
} // namespace Kestrel::ResortSaves
