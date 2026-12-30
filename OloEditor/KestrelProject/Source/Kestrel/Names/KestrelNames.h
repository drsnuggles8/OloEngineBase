#pragma once

// What lifts, pistes and buildings are called (#2286). The game names everything it builds;
// a player who wants another name sends Kestrel.Rename, as the panel of the selected thing
// does. Whoever shows a name asks here, so that the new one stands everywhere.

#include "Kestrel/Names/KestrelNamesComponent.h"

#include "OloEngine/Core/Base.h"

#include <array>
#include <string>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Construction
{
    struct Record;
} // namespace Kestrel::Construction

namespace Kestrel::PisteNetwork
{
    struct NamedPiste;
} // namespace Kestrel::PisteNetwork

namespace Kestrel::Names
{
    inline constexpr std::string_view kRenameCommand = "Kestrel.Rename";
    inline constexpr std::string_view kUndoCommand = "Kestrel.UndoRename";
    inline constexpr std::string_view kRedoCommand = "Kestrel.RedoRename";

    // What signs and lists have room for. The panel's field takes no more.
    inline constexpr u32 kMaxLetters = 32;
    // As long as a piste's in the network: room for that many letters of any language.
    inline constexpr sizet kNameStorage = 128;

    struct RenameCommand
    {
        u64 Record = 0;
        std::array<char, kNameStorage> Name{}; // UTF-8, ends with a zero
    };
    static_assert(sizeof(RenameCommand) == 136);

    struct HistoryCommand
    {
        u64 Record = 0; // the one NextUndo or NextRedo named
    };

    // The name the player gave a record; empty for one with the game's own.
    [[nodiscard]] std::string_view GivenTo(const OloEngine::Scene& scene, u64 record);
    // What a record is called everywhere it is shown.
    [[nodiscard]] std::string Of(const OloEngine::Scene& scene, const Construction::Record& record);
    // The same by ID; empty for one that does not exist.
    [[nodiscard]] std::string Of(const OloEngine::Scene& scene, u64 record);
    // The same for a piste of the network, with or without a record.
    [[nodiscard]] std::string Of(const OloEngine::Scene& scene, const PisteNetwork::NamedPiste& piste);

    // The record whose renaming is the next step back, or 0 when the construction site holds
    // the newer one. With `selected`, the next step back of that thing alone.
    [[nodiscard]] u64 NextUndo(const OloEngine::Scene& scene, u64 selected = 0);
    // The record whose renaming comes back next, or 0.
    [[nodiscard]] u64 NextRedo(const OloEngine::Scene& scene);

    // 0 without a renaming.
    [[nodiscard]] u64 Revision(const OloEngine::Scene& scene);
    // Its own name replaces the given one: a piste that was named again while it was edited.
    void Forget(OloEngine::Scene& scene, u64 record);

    // The construction site calls this after it built `record`, took it back or built it again,
    // so that undo and redo know which of the two histories holds the newer step.
    void Follow(OloEngine::Scene& scene, u64 record);
    // Something new was built or changed: what was taken back does not return.
    void DropRedo(OloEngine::Scene& scene);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Names
