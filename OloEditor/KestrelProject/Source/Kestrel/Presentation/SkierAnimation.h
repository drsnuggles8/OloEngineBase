#pragma once

#include "OloEngine/Core/Base.h"

namespace OloEngine
{
    class AnimationParameterSet;
}

namespace Kestrel
{
    enum class SkierActivity : u8
    {
        Queue,
        RideChair,
        RideTBar,
        Descend,
        Fall,
        GetUp,
        Walk
    };

    // Read-only inputs from the guest's authoritative path and activity. The caller
    // separately positions the render proxy on that path. The graph has no root motion.
    struct SkierPresentationSample
    {
        SkierActivity Activity = SkierActivity::Queue;
        f32 Speed = 0.0f;              // m/s
        f32 Slope = 0.0f;              // radians
        f32 TurnRate = 0.0f;           // rad/s, positive heading towards local +X
        f32 Ability = 0.0f;            // [0, 1]
        f32 SkiGrip = 1.0f;            // [0, 1], supplied by the conditions view
        bool CarvingAvailable = false; // later-era equipment cue
    };

    // Values match the Motion parameter in Skier.oloanimgraph.
    enum class SkierMotion : i32
    {
        Queue = 0,
        Chair = 1,
        TBar = 2,
        Snowplough = 3,
        Parallel = 4,
        Carve = 5,
        Fall = 6,
        GetUp = 7,
        Walk = 8
    };

    struct SkierAnimationInput
    {
        SkierMotion Motion = SkierMotion::Queue;
        f32 Steering = 0.0f;
    };

    [[nodiscard]] SkierAnimationInput SelectSkierAnimation(const SkierPresentationSample& sample);
    void SetSkierAnimationParameters(OloEngine::AnimationParameterSet& parameters, const SkierAnimationInput& input);
} // namespace Kestrel
