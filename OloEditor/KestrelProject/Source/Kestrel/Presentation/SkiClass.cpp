#include "OloEnginePCH.h"

#include "Kestrel/Presentation/SkiClass.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"

#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Kestrel::SkiClass
{
    using namespace OloEngine;

    namespace
    {
        // A group and the ground it needs around it.
        constexpr f32 kGroupMetres = 19.0f;
        constexpr u32 kGroupsAcross = 3;
        // An instructor stands this far beside the outermost lane, still on the group's own ground, and
        // this far down it: pupils ski past on their way down.
        constexpr f32 kTeacherAside = 2.6f;
        constexpr f32 kTeacherDown = 0.4f;
        // Between the school's corner and the first group's edge.
        constexpr f32 kClearMetres = 3.0f;
        // Below this gradient the ground counts as flat and the class skis away from the school.
        constexpr f32 kFlatGradient = 0.02f;

        // One round of practice, seconds.
        constexpr f32 kStartEvery = 2.5f;
        constexpr f32 kDescentSeconds = 7.0f;
        constexpr f32 kAllDown = kStartEvery * static_cast<f32>(kLanes - 1) + kDescentSeconds + 1.5f;
        constexpr f32 kClimbSeconds = 14.0f;
        constexpr f32 kTurnSeconds = 1.0f;
        constexpr f32 kRound = kAllDown + kTurnSeconds + kClimbSeconds + kTurnSeconds + 2.0f;
        constexpr f32 kGroupOffset = 11.0f; // groups practise out of step

        glm::vec2 Perpendicular(glm::vec2 direction)
        {
            return { direction.y, -direction.x };
        }

        f32 Ease(f32 from, f32 seconds, f32 t)
        {
            const f32 f = std::clamp((t - from) / seconds, 0.0f, 1.0f);
            return f * f * (3.0f - 2.0f * f);
        }

        glm::vec3 Along(const Lane& lane, f32 f)
        {
            return f < 0.5f ? glm::mix(lane[0], lane[1], 2.0f * f) : glm::mix(lane[1], lane[2], 2.0f * f - 1.0f);
        }
    } // namespace

    Meadow LayOut(const SkiSchool::School& school, u32 places, glm::vec2 stop, const Ground& ground)
    {
        const glm::vec2 centre{ school.Center.x, school.Center.z };
        const f32 floor = school.Center.y - 0.5f * school.Size.y;
        const auto height = [&](glm::vec2 at)
        { return ground(at).value_or(floor); };
        const auto gradient = [&](glm::vec2 at)
        {
            constexpr f32 reach = 0.5f * kDescentMetres;
            return glm::vec2(height(at + glm::vec2(reach, 0.0f)) - height(at - glm::vec2(reach, 0.0f)),
                             height(at + glm::vec2(0.0f, reach)) - height(at - glm::vec2(0.0f, reach))) /
                   (2.0f * reach);
        };

        const glm::vec2 way = stop - centre;
        const glm::vec2 toStop = glm::dot(way, way) > 1e-4f ? glm::normalize(way) : glm::vec2(0.0f, -1.0f);
        const f32 distance = 0.5f * glm::length(glm::vec2(school.Size.x, school.Size.z)) + kClearMetres + 0.5f * kGroupMetres;

        // Either side of the way to the stop, or behind the school: the gentlest.
        glm::vec2 side = Perpendicular(toStop);
        f32 gentlest = std::numeric_limits<f32>::max();
        for (const glm::vec2 candidate : { Perpendicular(toStop), -Perpendicular(toStop), -toStop })
        {
            if (const f32 steepness = glm::length(gradient(centre + candidate * distance)); steepness < gentlest)
            {
                gentlest = steepness;
                side = candidate;
            }
        }

        const glm::vec2 slope = gradient(centre + side * distance);
        const glm::vec2 down = glm::length(slope) > kFlatGradient ? -glm::normalize(slope) : side;
        const glm::vec2 across = Perpendicular(down);
        Meadow meadow;
        meadow.Downhill = { down.x, 0.0f, down.y };
        meadow.Lanes.Reserve(static_cast<i32>(places));
        for (u32 place = 0; place < places; ++place)
        {
            const u32 group = place / kLanes;
            // The middle column first, then one either side, then the next row out.
            constexpr std::array<f32, kGroupsAcross> kColumn{ 0.0f, 1.0f, -1.0f };
            const glm::vec2 middle = centre + side * (distance + kGroupMetres * static_cast<f32>(group / kGroupsAcross)) +
                                     Perpendicular(side) * (kGroupMetres * kColumn[group % kGroupsAcross]);
            const glm::vec2 lane = middle + across * (kLaneMetres * (static_cast<f32>(place % kLanes) - 0.5f * static_cast<f32>(kLanes - 1)));
            Lane strip;
            for (u32 i = 0; i < 3; ++i)
            {
                const glm::vec2 at = lane + down * (kDescentMetres * (0.5f * static_cast<f32>(i) - 0.5f));
                strip[i] = { at.x, height(at), at.y };
            }
            meadow.Lanes.Add(strip);
            if (place % kLanes == 0)
            {
                const glm::vec2 at = lane - across * kTeacherAside + down * (kDescentMetres * (kTeacherDown - 0.5f));
                meadow.Teachers.Add({ at.x, height(at), at.y });
            }
        }
        return meadow;
    }

    std::optional<Pose> At(const Meadow& meadow, u32 place, f32 seconds)
    {
        if (place >= static_cast<u32>(meadow.Lanes.Num()))
            return std::nullopt;
        const Lane& lane = meadow.Lanes[static_cast<i32>(place)];
        const f32 t = std::fmod(std::max(seconds, 0.0f) + kGroupOffset * static_cast<f32>(place / kLanes), kRound);
        const f32 start = kStartEvery * static_cast<f32>(place % kLanes);
        constexpr f32 climb = kAllDown + kTurnSeconds;
        constexpr f32 back = climb + kClimbSeconds;
        const f32 down = std::clamp((t - start) / kDescentSeconds, 0.0f, 1.0f);
        const f32 up = std::clamp((t - climb) / kClimbSeconds, 0.0f, 1.0f);
        // Skis across the slope to climb, and down it again at the top.
        const f32 turned = Ease(kAllDown, kTurnSeconds, t) - Ease(back, kTurnSeconds, t);
        Pose pose;
        pose.Position = Along(lane, t < climb ? down : 1.0f - up);
        pose.Yaw = std::atan2(meadow.Downhill.x, meadow.Downhill.z) + turned * 1.5707963f;
        pose.Skiing = down > 0.0f && down < 1.0f;
        return pose;
    }

    std::optional<Pose> TeacherAt(const Meadow& meadow, u32 group)
    {
        if (group >= static_cast<u32>(meadow.Teachers.Num()))
            return std::nullopt;
        // Towards the lanes: across the slope, so the skis hold.
        const glm::vec2 across = Perpendicular({ meadow.Downhill.x, meadow.Downhill.z });
        return Pose{ meadow.Teachers[static_cast<i32>(group)], std::atan2(across.x, across.y), false };
    }

    void Refresh(const Scene& scene, World& world, const std::unordered_map<u64, glm::vec3>& nodes, u64 groundKey)
    {
        world.Pupils.Reset();
        world.Instructors.Reset();
        const auto* office = SkiSchool::Find(scene);
        if (!office)
            return;
        const auto& desk = SkiSchool::DeskOf(scene, *office);
        if (world.GroundKey != groundKey || world.Content != desk.Content)
        {
            world.GroundKey = groundKey;
            world.Content = desk.Content;
            world.Meadows.clear();
            const auto* site = Construction::Find(scene);
            const Ground ground = [&](glm::vec2 at) -> std::optional<f32>
            { return site ? Construction::ReadDrawnHeight(scene, *site, at) : std::nullopt; };
            for (const SkiSchool::School& school : desk.Schools)
            {
                // Its pupils walk from the nearest node; the lowest ID on a tie.
                const glm::vec2 centre{ school.Center.x, school.Center.z };
                glm::vec2 stop = centre;
                std::pair<f32, u64> nearest{ std::numeric_limits<f32>::max(), 0 };
                for (const auto& [id, at] : nodes)
                {
                    const std::pair<f32, u64> candidate{ glm::distance(centre, glm::vec2(at.x, at.z)), id };
                    if (candidate < nearest)
                    {
                        nearest = candidate;
                        stop = { at.x, at.z };
                    }
                }
                // Room for every instructor it may ever have: hiring moves nobody.
                const u32 places = std::min(desk.Rules->MaxInstructors * desk.Rules->Group, SkiSchool::kMaxPlaces);
                world.Meadows.emplace(school.Id, LayOut(school, places, stop, ground));
            }
        }
        if (desk.Today.Learning == 0)
            return;
        for (const SkiSchool::Pupil& pupil : office->Pupils)
        {
            if (pupil.State != SkiSchool::Lesson::Learning)
                continue;
            world.Pupils.Add({ pupil.Guest, pupil.School, pupil.Place });
            // One instructor for as many pupils as the content gives one, beside the first of them; classes
            // smaller than a group of lanes share theirs.
            const u32 size = std::max(desk.Rules->Group, 1u);
            const Teaching teaching{ pupil.School, pupil.Place / size * size / kLanes };
            if (std::ranges::find(world.Instructors, teaching) == world.Instructors.end())
                world.Instructors.Add(teaching);
        }
        std::sort(world.Instructors.GetData(), world.Instructors.GetData() + world.Instructors.Num());
    }

    std::optional<Pose> PoseOf(const World& world, u64 guest, f32 seconds)
    {
        const auto pupil = std::lower_bound(world.Pupils.begin(), world.Pupils.end(), guest, [](const Attendance& row, u64 key)
                                            { return row.Guest < key; });
        if (pupil == world.Pupils.end() || pupil->Guest != guest)
            return std::nullopt;
        const auto meadow = world.Meadows.find(pupil->School);
        return meadow != world.Meadows.end() ? At(meadow->second, pupil->Place, seconds) : std::nullopt;
    }
} // namespace Kestrel::SkiClass
