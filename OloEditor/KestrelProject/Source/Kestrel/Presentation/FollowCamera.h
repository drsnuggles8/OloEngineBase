#pragma once

// Goes with somebody or something on the mountain (issue #2370): a guest, somebody at work, a
// chair or bar, a coach. The player chooses whom, from behind or through their eyes; the camera
// goes nowhere by itself, and ends where it is when they are gone or the player moves it.
//
// Presentation only. The view is drawn through the scene's presentation override and the game's
// own camera stays where it was until the end, when it is put at what was shown last. So a step,
// a save and a digest are the same with and without it.

#include "OloEngine/Core/Base.h"

#include "Kestrel/Presentation/FollowRig.h"

#include <glm/glm.hpp>

#include <optional>
#include <string>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::FollowCamera
{
    // As UI/FollowCard.cs has them.
    enum class Kind : u32
    {
        Nobody,
        Person,  // Id: the crowd's StableID (GuestCrowd::Members); Place: of a patroller, which crew it is in
        Carrier, // Id: the lift's construction record, Place: the grip
        Coach,   // Id: its run, Place: in the convoy
    };

    struct Target
    {
        Kind What = Kind::Nobody;
        u32 Place = 0;
        u64 Id = 0;

        bool operator==(const Target&) const = default;
    };

    // Who or what is drawn along a ray, before `farthest` metres. Absolute metres, `direction` of length 1.
    [[nodiscard]] std::optional<Target> Along(const OloEngine::Scene& scene, const glm::vec3& origin, const glm::vec3& direction, f32 farthest);

    // Two lines: who it is, and what they are doing. Empty once they are gone.
    [[nodiscard]] std::string Describe(const OloEngine::Scene& scene, const Target& target);

    // From now on with this one; whoever was followed before is left. Needs a strategy camera,
    // and somebody to see: false for one who is indoors or gone, and in picture mode.
    bool Start(OloEngine::Scene& scene, const Target& target, Follow::View view = Follow::View::Behind);
    // Gives the camera back to the player where it is.
    void Stop(OloEngine::Scene& scene);
    // The same at once, with the game's camera entity already there: for a mode that begins from it.
    void Cut(OloEngine::Scene& scene);
    // The same in every other scene: another game begins, or (null) the last one closes.
    void CutAllBut(const OloEngine::Scene* scene);
    void Show(OloEngine::Scene& scene, Follow::View view);

    // Whom it follows; nobody while it does not.
    [[nodiscard]] Target Followed(const OloEngine::Scene& scene);
    [[nodiscard]] Follow::View Shown(const OloEngine::Scene& scene);

    // Once per displayed frame, after everybody is in place.
    void PresentFrame(OloEngine::Scene& scene, f32 frameSeconds);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::FollowCamera
