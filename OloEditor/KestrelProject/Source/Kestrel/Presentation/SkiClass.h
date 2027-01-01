#pragma once

// A ski school's class on screen (issue #1859): where the pupils of a school stand
// and how they practise. Presentation only, like the rest of the crowd (G-17):
// nothing here is saved, digested or read by the simulation.
//
// Pupils practise in groups of kLanes beside the school, on the gentlest of three
// patches of ground: they stand in a line across the slope, snowplough down one after
// another, then side-step back up together. The place a pupil holds (Pupil::Place)
// fixes its group and lane for the whole lesson, so nobody jumps when a class
// around it changes. An instructor stands beside each class, skis across the slope (#1748).

#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/SkiSchool/KestrelSkiSchoolComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::SkiClass
{
    inline constexpr u32 kLanes = 8;             // pupils side by side in one group
    inline constexpr f32 kLaneMetres = 1.7f;     // between two pupils
    inline constexpr f32 kDescentMetres = 14.0f; // from the top line to the bottom line

    // One pupil's strip of snow: the top, the middle and the bottom of its descent, on
    // the ground, absolute metres.
    using Lane = std::array<glm::vec3, 3>;

    struct Meadow
    {
        OloEngine::TArray<Lane> Lanes;          // one per place
        OloEngine::TArray<glm::vec3> Teachers;  // one per group: where its instructor stands
        OloEngine::TArray<bool> Outside;        // one per group: whether there is room for it. Without it the group stays in the school
        glm::vec3 Downhill{ 0.0f, 0.0f, 1.0f }; // horizontal, unit
    };

    struct Pose
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;      // the model's +Z, about +Y
        bool Skiing = false; // snowploughing down
        f32 Steps = -1.0f;   // how many steps it has made, up the slope (Aside, to its left) or round on the spot; negative: it stands
        bool Aside = false;
    };

    // The world height of the ground at an absolute X/Z point, or empty where unknown.
    using Ground = std::function<std::optional<f32>(glm::vec2)>;

    // The meadow of a school with `places` places. `stop` is the node its pupils come
    // from: the classes keep clear of the way between the two, and of every road/piste in `keepOut`.
    [[nodiscard]] Meadow LayOut(const SkiSchool::School& school, u32 places, glm::vec2 stop, const Ground& ground,
                                std::span<const LiftBoarding::KeepOut> keepOut = {});

    // Where the pupil at `place` is after `seconds` of the class's practice. Continuous
    // in `seconds`. Empty for a place the meadow does not have, or has no room for outside.
    [[nodiscard]] std::optional<Pose> At(const Meadow& meadow, u32 place, f32 seconds);

    // From when on, at or after `seconds`, somebody who comes to the top of that lane can go along with the class: until
    // then it waits there.
    [[nodiscard]] f32 NextTurn(u32 place, f32 seconds);

    // Where the instructor of `group` stands, looking at the lanes. Empty for a group the meadow does not have.
    [[nodiscard]] std::optional<Pose> TeacherAt(const Meadow& meadow, u32 group);

    // A pupil in class now.
    struct Attendance
    {
        u64 Guest = 0;
        u64 School = 0;
        u32 Place = 0;
    };

    // An instructor with a class now, and the group it stands beside.
    struct Teaching
    {
        u64 School = 0;
        u32 Group = 0;
        auto operator<=>(const Teaching&) const = default;
    };

    // How a pupil comes to its class and goes from it (the picture only, never saved or digested).
    struct Visit
    {
        u64 Since = ~0ull; // of its lesson
        u64 Key = 0;       // the ground the class was laid on
        u32 Place = 0;
        f32 Begins = -1.0f;         // when it goes along with the class, in seconds of its practice; negative: still on its way
        f64 Sets = 0.0;             // when it set off, there or back
        std::vector<glm::vec3> Way; // on the ground at both ends
        f32 Length = 0.0f;
        f32 Yaw = 0.0f;
        std::optional<Pose> Leaves; // where it was when it set off back
    };

    struct World
    {
        std::unordered_map<u64, Meadow> Meadows; // by school
        mutable std::unordered_map<u64, Visit> Visits; // by guest
        OloEngine::TArray<Attendance> Pupils;    // by Guest
        OloEngine::TArray<Teaching> Instructors; // by School, then Group: one per class with pupils in it
        u64 GroundKey = ~0ull;
        u64 Content = ~0ull;
    };

    // Rebuilds the meadows when `groundKey` (the construction records and the terrain) or
    // the content changed, and reads who is in class. Reads only.
    void Refresh(const OloEngine::Scene& scene, World& world, const std::unordered_map<u64, glm::vec3>& nodes, u64 groundKey,
                 std::span<const LiftBoarding::KeepOut> keepOut = {});
} // namespace Kestrel::SkiClass
