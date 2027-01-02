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
        // Up again in side-steps: one is 0.55 m and takes 1.2 s (the SideStep clip), a quarter turn on the spot two short ones.
        constexpr f32 kClimbSteps = 25.0f;
        constexpr f32 kClimbSeconds = 1.2f * kClimbSteps;
        constexpr f32 kTurnSteps = 2.0f;
        constexpr f32 kTurnSeconds = 2.0f;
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

    Meadow LayOut(const SkiSchool::School& school, u32 places, glm::vec2 stop, const Ground& ground,
                  std::span<const LiftBoarding::KeepOut> keepOut, std::span<const glm::vec2> trees)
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
        const f32 baseDistance = 0.5f * glm::length(glm::vec2(school.Size.x, school.Size.z)) + kClearMetres + 0.5f * kGroupMetres;

        // Filter keepOut to those near the school for fast candidate scoring.
        std::vector<LiftBoarding::KeepOut> nearby;
        if (!keepOut.empty())
        {
            constexpr f32 kSearchReach = 190.0f;
            for (const auto& k : keepOut)
            {
                // By all of it: both ends of a long straight piece may be far away.
                if (LiftBoarding::KeepOut{ k.A, k.B, k.HalfWidth }.Contains(centre, kSearchReach))
                    nearby.push_back(k);
            }
        }

        const auto groupBlocked = [&](glm::vec2 middle, glm::vec2 down, glm::vec2 across) -> bool
        {
            if (std::ranges::any_of(trees, [&](glm::vec2 tree)
                                    { return std::abs(glm::dot(tree - middle, across)) < 0.5f * kGroupGround.x && std::abs(glm::dot(tree - middle, down)) < 0.5f * kGroupGround.y; }))
                return true;
            if (nearby.empty())
                return false;
            constexpr f32 kMargin = 1.2f;
            // Everywhere the group and its instructor are: along every second lane, the instructor's side included.
            const f32 halfW = 0.5f * kLaneMetres * static_cast<f32>(kLanes - 1);
            const f32 halfL = 0.5f * kDescentMetres;
            constexpr i32 kStrips = 5;
            for (i32 i = 0; i < kStrips; ++i)
            {
                const glm::vec2 strip = middle + across * glm::mix(-halfW - kTeacherAside, halfW, static_cast<f32>(i) / static_cast<f32>(kStrips - 1));
                if (std::ranges::any_of(nearby, [&](const LiftBoarding::KeepOut& k)
                                        { return k.Crosses(strip - down * halfL, strip + down * halfL, kMargin); }))
                    return true;
            }
            return false;
        };

        // Choose the most level clear place beside the school: start with the classic three
        // directions beside/behind the school, and when roads/pistes block them also try
        // 24 angles around the school (and stepped-out distances if needed).
        glm::vec2 side = Perpendicular(toStop);
        f32 distance = baseDistance;
        f32 bestScore = std::numeric_limits<f32>::max();
        bool foundClear = false;

        auto evaluate = [&](glm::vec2 candDir, f32 candDist, f32 anglePenalty)
        {
            const glm::vec2 middle = centre + candDir * candDist;
            const glm::vec2 slope = gradient(middle);
            const glm::vec2 down = glm::length(slope) > kFlatGradient ? -glm::normalize(slope) : candDir;
            const glm::vec2 across = Perpendicular(down);
            const bool blocked = groupBlocked(middle, down, across);
            if (blocked && foundClear)
                return;
            // Sample steepness at centre and 4 points around the meadow to prefer a genuinely level patch.
            f32 steepness = glm::length(slope);
            if (!nearby.empty())
            {
                for (const glm::vec2 off : { across * 4.0f, -across * 4.0f, down * 4.0f, -down * 4.0f })
                    steepness = std::max(steepness, glm::length(gradient(middle + off)));
            }
            const f32 score = steepness + anglePenalty + (candDist - baseDistance) * 0.005f;
            if ((!blocked && !foundClear) || (blocked == !foundClear && score < bestScore))
            {
                foundClear = !blocked;
                bestScore = score;
                side = candDir;
                distance = candDist;
            }
        };

        for (const glm::vec2 candidate : { Perpendicular(toStop), -Perpendicular(toStop), -toStop })
            evaluate(candidate, baseDistance, 0.0f);

        if (!nearby.empty() || !trees.empty())
        {
            constexpr i32 kAngles = 24;
            constexpr f32 kTwoPi = 6.283185307179586f;
            for (const f32 extra : { 0.0f, 8.0f, 16.0f, 28.0f, 40.0f, 55.0f, 75.0f, 200.0f })
            {
                if (foundClear && extra > 0.0f)
                    break;
                const f32 out = std::min(baseDistance + extra, kFarthestMetres);
                for (i32 a = 0; a < kAngles; ++a)
                {
                    const f32 ang = kTwoPi * static_cast<f32>(a) / static_cast<f32>(kAngles);
                    const glm::vec2 cand(std::sin(ang), std::cos(ang));
                    // Slight preference against standing directly in front of the way to the stop.
                    const f32 pen = std::max(glm::dot(cand, toStop), 0.0f) * 0.05f;
                    evaluate(cand, out, pen);
                }
            }
        }

        const glm::vec2 slope = gradient(centre + side * distance);
        const glm::vec2 down = glm::length(slope) > kFlatGradient ? -glm::normalize(slope) : side;
        const glm::vec2 across = Perpendicular(down);
        Meadow meadow;
        meadow.Downhill = { down.x, 0.0f, down.y };
        meadow.Lanes.Reserve(static_cast<i32>(places));
        const u32 groupCount = (places + kLanes - 1) / kLanes;
        std::vector<glm::vec2> groupMiddles(groupCount);
        meadow.Outside.Reserve(static_cast<i32>(groupCount));
        constexpr std::array<f32, kGroupsAcross> kColumn{ 0.0f, 1.0f, -1.0f };
        for (u32 group = 0; group < groupCount; ++group)
        {
            glm::vec2 middle = centre + side * (distance + kGroupMetres * static_cast<f32>(group / kGroupsAcross)) +
                               Perpendicular(side) * (kGroupMetres * kColumn[group % kGroupsAcross]);
            // Not where another group already is, nor on a road or piste: then the nearest free place round the school.
            const auto taken = [&](glm::vec2 at)
            {
                return std::any_of(groupMiddles.begin(), groupMiddles.begin() + static_cast<std::ptrdiff_t>(group), [&](glm::vec2 other)
                                   { return glm::distance(at, other) < kGroupMetres * 0.9f; });
            };
            const auto tooFar = [&](glm::vec2 at)
            { return glm::distance(at, centre) > kFarthestMetres + 0.1f; };
            bool found = !tooFar(middle) && !taken(middle) && !groupBlocked(middle, down, across);
            constexpr u32 kTries = 16;
            for (u32 t = 0; !found && foundClear && t < 5 * kTries; ++t)
            {
                const u32 turn = t % kTries;
                const f32 angle = std::atan2(side.x, side.y) + (turn % 2 ? 1.0f : -1.0f) * static_cast<f32>((turn + 1) / 2) * (6.283185307179586f / static_cast<f32>(kTries));
                const glm::vec2 at = centre + glm::vec2(std::sin(angle), std::cos(angle)) * (distance + kGroupMetres * static_cast<f32>(t / kTries));
                if (tooFar(at) || taken(at))
                    continue;
                found = !groupBlocked(at, down, across);
                if (found)
                    middle = at;
            }
            meadow.Outside.Add(found);
            // In nobody's way, for what is laid after it.
            if (!found)
                middle = glm::vec2(std::numeric_limits<f32>::max());
            groupMiddles[group] = middle;
        }
        for (u32 place = 0; place < places; ++place)
        {
            const u32 group = place / kLanes;
            const glm::vec2 middle = meadow.Outside[static_cast<i32>(group)] ? groupMiddles[group] : centre;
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

    namespace
    {
        std::optional<Meadow> FindOne(const Scene& scene, const SkiSchool::School& school, u32 places, const std::unordered_map<u64, glm::vec3>& nodes,
                                      std::span<const LiftBoarding::KeepOut> keepOut)
        {
            const auto* site = Construction::Find(scene);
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
            std::vector<glm::vec2> feet;
            TArray<Construction::StandingTree> trees;
            if (site && !Construction::ReadStandingTrees(scene, *site, centre, kFarthestMetres + kGroupMetres, trees))
                return std::nullopt;
            for (const auto& tree : trees)
                feet.emplace_back(tree.Foot.x, tree.Foot.z);
            if (!site)
                return LayOut(school, places, stop, [](glm::vec2)
                              { return std::optional<f32>{}; }, keepOut, feet);
            // Chosen on the ground as it was when the school was built: then it is the one its preview showed.
            std::optional<Meadow> meadow;
            (void)Construction::WithGroundHeights(
                scene, *site, Construction::TerrainRead::Preview,
                [&](const Construction::GroundHeightQuery& ground, const auto&, const auto&)
                { meadow = LayOut(school, places, stop, ground, keepOut, feet); },
                Construction::GroundChange{ .Without = school.Id, .Until = school.Id });
            if (!meadow)
                return LayOut(school, places, stop, [](glm::vec2)
                              { return std::optional<f32>{}; }, keepOut, feet);
            (void)Construction::WithDrawnHeights(scene, *site, [&](const Construction::GroundHeightQuery& ground)
                                                 {
                for (Lane& lane : meadow->Lanes)
                {
                    for (glm::vec3& at : lane)
                        at.y = ground({ at.x, at.z }).value_or(at.y);
                }
                for (glm::vec3& at : meadow->Teachers)
                    at.y = ground({ at.x, at.z }).value_or(at.y); });
            return meadow;
        }
    } // namespace

    std::optional<std::vector<Meadow>> Find(const Scene& scene, std::span<const SkiSchool::School> schools, u32 places, const std::unordered_map<u64, glm::vec3>& nodes,
                                            std::span<const LiftBoarding::KeepOut> keepOut)
    {
        std::vector<Meadow> out;
        TArray<LiftBoarding::KeepOut> around;
        around.Append(keepOut.data(), static_cast<i32>(keepOut.size()));
        for (const SkiSchool::School& school : schools)
        {
            auto meadow = FindOne(scene, school, places, nodes, { around.GetData(), static_cast<sizet>(around.Num()) });
            if (!meadow)
                return std::nullopt;
            for (u32 group = 0; group < static_cast<u32>(meadow->Outside.Num()); ++group)
            {
                if (const auto corners = GroundOf(*meadow, group, [](glm::vec2)
                                                  { return std::optional<f32>{}; }))
                {
                    const glm::vec3 middle = 0.5f * ((*corners)[0] + (*corners)[2]);
                    const glm::vec2 half = 0.5f * kGroupGround;
                    around.Add(LiftBoarding::Solid({ { middle.x, middle.z }, { meadow->Downhill.x, meadow->Downhill.z }, { -half.x, -half.y, half.x, half.y } }));
                }
            }
            out.push_back(std::move(*meadow));
        }
        return out;
    }

    bool HasRoom(const Meadow& meadow, u32 pupils)
    {
        const u32 groups = std::min((pupils + kLanes - 1) / kLanes, static_cast<u32>(meadow.Outside.Num()));
        return std::ranges::all_of(std::span(meadow.Outside.GetData(), groups), std::identity{});
    }

    std::optional<std::array<glm::vec3, 4>> GroundOf(const Meadow& meadow, u32 group, const Ground& ground)
    {
        const i32 first = static_cast<i32>(group * kLanes);
        if (group >= static_cast<u32>(meadow.Outside.Num()) || !meadow.Outside[static_cast<i32>(group)] || first >= meadow.Lanes.Num())
            return std::nullopt;
        const glm::vec2 down(meadow.Downhill.x, meadow.Downhill.z), across = Perpendicular(down);
        const glm::vec3& start = meadow.Lanes[first][1];
        const glm::vec2 middle = glm::vec2(start.x, start.z) + across * (0.5f * kLaneMetres * static_cast<f32>(kLanes - 1));
        std::array<glm::vec3, 4> corners;
        constexpr std::array<glm::vec2, 4> kTurn{ glm::vec2(-0.5f, -0.5f), glm::vec2(0.5f, -0.5f), glm::vec2(0.5f, 0.5f), glm::vec2(-0.5f, 0.5f) };
        for (sizet i = 0; i < corners.size(); ++i)
        {
            const glm::vec2 at = middle + kTurn[i].x * kGroupGround.x * across + kTurn[i].y * kGroupGround.y * down;
            corners[i] = { at.x, ground(at).value_or(start.y), at.y };
        }
        return corners;
    }

    std::optional<Pose> At(const Meadow& meadow, u32 place, f32 seconds)
    {
        if (place >= static_cast<u32>(meadow.Lanes.Num()) || !meadow.Outside[static_cast<i32>(place / kLanes)])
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
        pose.Position = Along(lane, t < climb ? LiftBoarding::Steadily(down) : 1.0f - up);
        pose.Yaw = std::atan2(meadow.Downhill.x, meadow.Downhill.z) + turned * 1.5707963f;
        pose.Skiing = down > 0.0f && down < 1.0f;
        if (up > 0.0f && up < 1.0f)
        {
            // Its left is up the slope.
            pose.Steps = up * kClimbSteps;
            pose.Aside = true;
        }
        else if (turned > 0.0f && turned < 1.0f)
            pose.Steps = turned * kTurnSteps;
        return pose;
    }

    f32 NextTurn(u32 place, f32 seconds)
    {
        const f32 t = std::fmod(std::max(seconds, 0.0f) + kGroupOffset * static_cast<f32>(place / kLanes), kRound);
        return t <= kStartEvery * static_cast<f32>(place % kLanes) ? seconds : seconds + kRound - t;
    }

    std::optional<Pose> TeacherAt(const Meadow& meadow, u32 group)
    {
        if (group >= static_cast<u32>(meadow.Teachers.Num()) || !meadow.Outside[static_cast<i32>(group)])
            return std::nullopt;
        // Towards the lanes: across the slope, so the skis hold.
        const glm::vec2 across = Perpendicular({ meadow.Downhill.x, meadow.Downhill.z });
        return Pose{ meadow.Teachers[static_cast<i32>(group)], std::atan2(across.x, across.y), false };
    }

    u32 PlacesOf(const SkiSchool::Terms& rules)
    {
        return std::min(rules.MaxInstructors * rules.Group, SkiSchool::kMaxPlaces);
    }

    void Refresh(const Scene& scene, World& world, const std::unordered_map<u64, glm::vec3>& nodes, u64 groundKey,
                 std::span<const LiftBoarding::KeepOut> keepOut)
    {
        world.Pupils.Reset();
        world.Instructors.Reset();
        const auto* office = SkiSchool::Find(scene);
        if (!office)
            return;
        const auto& desk = SkiSchool::DeskOf(scene, *office);
        if (!desk.Rules)
        {
            // Content without ski schools.
            world.Meadows.clear();
            world.Visits.clear();
            world.Found = false;
            return;
        }
        if (world.GroundKey != groundKey || world.Content != desk.Content || !world.Found)
        {
            world.GroundKey = groundKey;
            world.Content = desk.Content;
            world.Meadows.clear();
            // Room for every instructor it may ever have: hiring moves nobody.
            const u32 places = PlacesOf(*desk.Rules);
            const auto schools = SkiSchool::SchoolsOf(scene);
            auto meadows = Find(scene, schools, places, nodes, keepOut);
            world.Found = meadows.has_value();
            for (sizet i = 0; i < schools.size() && meadows; ++i)
                world.Meadows.emplace(schools[i].Id, std::move((*meadows)[i]));
        }
        if (desk.Today.Learning == 0)
        {
            world.Visits.clear();
            return;
        }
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
        // Who has gone is forgotten, now and then.
        if (world.Visits.size() > 2 * static_cast<sizet>(world.Pupils.Num()) + 16)
            std::erase_if(world.Visits, [&](const auto& visit)
                          { return std::ranges::find(world.Pupils, visit.first, &Attendance::Guest) == world.Pupils.end(); });
    }
} // namespace Kestrel::SkiClass
