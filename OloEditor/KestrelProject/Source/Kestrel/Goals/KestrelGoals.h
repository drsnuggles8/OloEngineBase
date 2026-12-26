#pragma once

// The goals a new game shows instead of a text about the first steps (#2285): build a
// lift; open it and a piste; build a ticket office; advance to the season; give the guests
// something to eat. They say what to reach, open one after another and count whatever the player did before. Nothing is
// locked: they only read the world.

#include "Kestrel/Goals/KestrelGoalsComponent.h"

#include "OloEngine/Core/Base.h"

#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Goals
{
    inline constexpr std::string_view kFoldCommand = "Kestrel.FoldGoals";
    inline constexpr std::string_view kSystem = "Kestrel.Goals";

    struct FoldCommand
    {
        u32 Folded = 0; // 1 folds the list up, 0 shows it
        u32 Reserved = 0;
    };
    static_assert(sizeof(FoldCommand) == 8);

    // What the goals ask of the resort as it stands.
    struct Reached
    {
        bool LiftStands = false;
        bool LiftOpen = false; // it was tested: no lift opens without
        bool PisteOpen = false;
        bool OfficeStands = false;
        bool SeasonBegan = false; // the first ski season, now or before
        bool FoodInReach = false; // guests come past an open hut or restaurant; only from HasFoodInReach
    };

    // All but FoodInReach, which asks for the ways on the mountain.
    [[nodiscard]] Reached Read(const OloEngine::Scene& scene);
    [[nodiscard]] bool HasFoodInReach(const OloEngine::Scene& scene);
    // The step after `step`, past every one that is reached already. A step that is over
    // stays over, but for one: with no lift left to test, the next thing is a lift again.
    [[nodiscard]] Step Next(Step step, const Reached& reached);
    // Null in a world without a building site, and before the first step has run.
    [[nodiscard]] const KestrelGoalsComponent* Find(const OloEngine::Scene& scene);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Goals
