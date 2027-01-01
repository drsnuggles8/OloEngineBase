// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Guests on screen (issue #1863): the mapping from a guest record to a crowd
// member. Skiers follow their run and turn across it with the clip of their
// ability, an injured skier falls and stays down, queueing and riding guests are
// at their lift with the queue, chair or T-bar clip, guests indoors or gone home
// are not drawn. On the kestrel.cp1.guests fixture at its 1k rung at 12:30, every guest
// on the snow is one member, the members keep their identity and last frame's
// transform, and presenting changes nothing the digest covers. The proxies-on
// and moving-camera digest cases are in KestrelReplayTest (KestrelInvariance).

#include "KestrelOpeningResort.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/GuestMotion.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace GC = GuestCrowd;
    namespace G = Guests;

    namespace
    {
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        // A straight run 100 m down and 100 m along (or `along`), 30 m wide.
        GC::ProxyWorld OneRun(u64 run, u64 from, u64 to, f32 along = 100.0f)
        {
            GC::ProxyWorld world;
            GC::Path path;
            for (const glm::vec3 point : { glm::vec3(0.0f, 100.0f, 0.0f), glm::vec3(0.0f, 50.0f, 0.5f * along), glm::vec3(0.0f, 0.0f, along) })
            {
                path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), point));
                path.Points.Add(point);
                path.HalfWidth.Add(15.0f);
            }
            path.Length = path.Along.Last();
            world.Runs.emplace(run, std::move(path));
            world.Nodes.emplace(from, glm::vec3(0.0f, 100.0f, 0.0f));
            world.Nodes.emplace(to, glm::vec3(0.0f, 0.0f, along));
            return world;
        }

        G::Guest Skier(u64 serial, u16 skill, u64 run, u64 to)
        {
            G::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | serial;
            guest.Act = G::Activity::Skiing;
            guest.Where = run;
            guest.Destination = to;
            guest.Since = 1'000;
            guest.WakeAt = 1'100;
            guest.Skill = skill;
            guest.Lateral = 40;
            return guest;
        }

        // The XZ distance from a point to the straight run of OneRun.
        f32 OffLine(const glm::vec3& point)
        {
            return std::abs(point.x);
        }

        // Bit-for-bit: a copied value, not a computed one (no float ==).
        template<typename T>
        bool Same(const T& a, const T& b)
        {
            return std::memcmp(&a, &b, sizeof(T)) == 0;
        }

        nlohmann::json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return nlohmann::json::parse(input);
        }
    } // namespace

    TEST(GuestCrowd, ASkierFollowsItsRunAndTurnsAcrossItWithTheClipOfItsAbilityAndTheGround)
    {
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        const GC::ProxyWorld nursery = OneRun(7, 1, 2, 900.0f);
        struct Row
        {
            u16 Skill;
            GC::Clip Gentle;
            GC::Clip Steep;
        };
        for (const Row row : { Row{ 150, GC::Clip::TurnsBeginner, GC::Clip::TurnsBeginnerSteep }, Row{ 400, GC::Clip::TurnsIntermediate, GC::Clip::TurnsIntermediateSteep },
                               Row{ 700, GC::Clip::TurnsGood, GC::Clip::TurnsGoodSteep }, Row{ 950, GC::Clip::TurnsExpert, GC::Clip::TurnsExpertSteep } })
        {
            SCOPED_TRACE(row.Skill);
            const G::Guest guest = Skier(11, row.Skill, 7, 2);
            GC::Proxy gentle;
            ASSERT_TRUE(GC::MapGuest(guest, nursery, 1'050.0, 0.0f, gentle));
            EXPECT_EQ(gentle.Pose, row.Gentle);
            f32 lastAlong = -1.0f;
            std::array<f32, 2> outermost{}; // a quarter into the clip, and three quarters
            std::array<u32, 2> counted{};
            u32 turning = 0;
            for (u32 step = 0; step <= 1'000; ++step)
            {
                const f64 second = 1'000.0 + 0.1 * step;
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, second, 0.0f, proxy));
                EXPECT_LE(OffLine(proxy.Position), 0.9f * 15.0f + 1e-3f) << "inside the run's width";
                EXPECT_GE(proxy.Position.z, lastAlong) << "always down the run";
                lastAlong = proxy.Position.z;
                EXPECT_NEAR(proxy.Position.y, 100.0f - proxy.Position.z, 1e-3f) << "on the snow";
                EXPECT_TRUE(std::isfinite(proxy.Yaw));
                turning += proxy.Pose == row.Steep;
                if (proxy.Pose != row.Steep)
                    EXPECT_TRUE(proxy.Pose == GC::Clip::Straight || proxy.Pose == GC::Clip::JoinSteep) << "before its first turn and after its last";
                ASSERT_GE(proxy.Hold, 0.0f);
                ASSERT_LT(proxy.Hold, 1.0f);
                // The skis lie on the slope: the way it travels has no part in the normal.
                EXPECT_NEAR(glm::dot(proxy.Ground, glm::normalize(glm::vec3(0.0f, -1.0f, 1.0f))), 0.0f, 1e-4f);
                // The clip's own words: a quarter into it the skier is furthest towards +X.
                for (u32 side = 0; side < 2; ++side)
                {
                    if (proxy.Pose == row.Steep && std::abs(proxy.Hold - (side ? 0.75f : 0.25f)) < 0.05f)
                    {
                        outermost[side] += proxy.Position.x;
                        ++counted[side];
                    }
                }
            }
            EXPECT_NEAR(lastAlong, 100.0f, 1e-3f) << "at the run's end when it wakes";
            EXPECT_GT(turning, 700u) << "most of the way it turns";
            ASSERT_GT(counted[0], 0u);
            ASSERT_GT(counted[1], 0u);
            const f32 swing = 0.5f * (outermost[0] / static_cast<f32>(counted[0]) - outermost[1] / static_cast<f32>(counted[1]));
            const f32 width = GuestMotion::Active().Sets[0].TurnsOf(row.Skill, 1.0f).Width;
            EXPECT_GT(swing, 0.75f * width) << "it leans into the turn it is in";
            EXPECT_LT(swing, 1.1f * width);
        }
    }

    // What the game knows of the bodies, their clips and the lines of their turns comes from
    // the project's files, which the clip generator writes.
    TEST(GuestCrowd, TheMovementSetsAreTheProjectsOwn)
    {
        const auto& motion = GuestMotion::Active();
        ASSERT_EQ(motion.Sets.size(), 1u);
        ASSERT_EQ(motion.Bodies.size(), 10u) << "six skiers, the lift attendant, the patroller, the ski instructor and the groomer crew";
        EXPECT_EQ(motion.Bodies[motion.LiftAttendant].Name, "Attendant");
        EXPECT_EQ(motion.Bodies[motion.Patroller].Name, "Patroller");
        EXPECT_EQ(motion.Bodies[motion.SkiInstructor].Name, "Instructor");
        // Staff are told from guests by their clothes, so no guest ever wears them.
        EXPECT_EQ(motion.Sets[0].Bodies, 6u);
        std::set<u32> worn;
        for (u64 hash = 0; hash < 1'000; ++hash)
            worn.insert(motion.BodyOf(hash * 0x9E37'79B9'7F4A'7C15ull, 1950).value());
        EXPECT_EQ(worn.size(), 6u);
        for (const u32 staff : { motion.LiftAttendant, motion.Patroller, motion.SkiInstructor })
            EXPECT_FALSE(worn.contains(staff)) << motion.Bodies[staff].Name;
        EXPECT_TRUE(std::ranges::equal(motion.GuestBodies(), worn));
        std::set<GC::Clip> found;
        for (const f32 grade : { 0.1f, 0.5f })
        {
            for (const u32 skill : { 0u, 400u, 700u, 1'000u })
            {
                const auto& turns = motion.Sets[0].TurnsOf(skill, grade);
                EXPECT_EQ(turns.Steep, grade > 0.3f);
                EXPECT_EQ(motion.Sets[0].Clips[static_cast<u32>(turns.Pose)].ends_with("Steep"), turns.Steep);
                found.insert(turns.Pose);
            }
        }
        EXPECT_EQ(found.size(), 8u) << "every ability has its own on either ground";
        EXPECT_EQ(motion.Sets[0].TurnsOf(249, 0.1f).Ability, 0u);
        EXPECT_EQ(motion.Sets[0].TurnsOf(250, 0.1f).Ability, 1u);
        EXPECT_EQ(motion.Sets[0].TurnsOf(600, 0.1f, 1.6f).Pose, GC::Clip::TurnsExpertSteep) << "where nothing wider fits";
        EXPECT_EQ(motion.Sets[0].TurnsOf(100, 0.1f, 1.6f).Pose, GC::Clip::TurnsBeginner) << "who has no narrow turns";
    }

    // The owner's decision on #1748: a second set, with a sideways stance, needs files and
    // no new build. Written here as another game folder would have them.
    TEST(GuestCrowd, ASecondSetOfMovementsNeedsFilesAndNoNewBuild)
    {
        const auto assets = FreshTempDir("movement-sets");
        const auto write = [&](const char* path, const nlohmann::json& document)
        {
            std::filesystem::create_directories((assets / path).parent_path());
            std::ofstream(assets / path) << document.dump();
        };
        std::ifstream input(ProjectDirectory() / "Assets/Models/Skier/Movement.json");
        const auto skis = nlohmann::json::parse(input);
        auto board = skis;
        board["name"] = "Snowboard";
        board["fromYear"] = 1986;
        board["share"] = 0.5;
        board["bodies"] = nlohmann::json::array({ { { "name", "Rider" }, { "model", "Models/Board/RiderLOD0.gltf" } } });
        board["clips"] = { { "Queue", "StandOneFootOut" } };
        board.erase("liftAttendant");
        board.erase("staff");
        const auto skiers = static_cast<u32>(skis.at("bodies").size() + skis.at("staff").size()); // the board's one body comes after theirs
        for (auto& row : board["turns"])
            row["width"] = 6.0;
        write("Models/Skier/Movement.json", skis);
        write("Models/Board/Movement.json", board);
        write("Models/GuestMovement.json", { { "sets", { "Models/Skier/Movement.json", "Models/Board/Movement.json" } } });

        std::string reason;
        const auto library = GuestMotion::Load(assets, reason);
        ASSERT_TRUE(library) << reason;
        ASSERT_EQ(library->Bodies.size(), skiers + 1u);
        EXPECT_EQ(library->Bodies[skiers].Model, "Models/Board/RiderLOD0.gltf");
        const auto guests = library->GuestBodies();
        EXPECT_EQ(guests.size(), skis.at("bodies").size() + 1u);
        EXPECT_FALSE(std::ranges::contains(guests, library->LiftAttendant)) << "staff stand between the two sets' guests";
        EXPECT_EQ(guests.back(), skiers);
        EXPECT_EQ(library->Sets[1].Clips[static_cast<u32>(GC::Clip::Queue)], "StandOneFootOut");
        EXPECT_EQ(library->Sets[1].Clips[static_cast<u32>(GC::Clip::Wait)], "Wait");

        GC::ProxyWorld world = OneRun(7, 1, 2, 900.0f);
        world.Motion = &*library;
        std::array<f32, 2> widest{};
        std::array<u32, 2> people{};
        for (u64 serial = 1; serial <= 300; ++serial)
        {
            G::Guest guest = Skier(serial, 700, 7, 2);
            guest.Lateral = 0;
            guest.WakeAt = guest.Since + 150;
            GC::Proxy before, after;
            world.Year = 1985;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'050.0, 0.0f, before));
            EXPECT_LT(before.Body, skiers) << "nobody rides a board yet";
            world.Year = 1986;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'050.0, 0.0f, after));
            const bool rides = after.Body == skiers;
            ++people[rides];
            if (!rides)
                EXPECT_EQ(after.Body, before.Body) << "who still skis looks the same";
            for (f64 now = 1'040.0; now < 1'060.0; now += 0.25)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, after));
                widest[rides] = std::max(widest[rides], OffLine(after.Position));
            }
        }
        EXPECT_NEAR(people[1], 100.0f, 30.0f) << "half as many as there are skiers";
        EXPECT_LT(widest[0], 4.5f);
        EXPECT_GT(widest[1], 5.0f) << "they ride the lines their own clips were made for";

        // In 85 s on those lines a board would do 16.6 m/s over the snow. Nobody is that fast:
        // its turns get flatter, and it is still wider than anybody on skis.
        std::array<f32, 2> fastest{};
        widest = {};
        for (u64 serial = 1; serial <= 60; ++serial)
        {
            G::Guest guest = Skier(serial, 700, 7, 2);
            guest.Lateral = 0;
            guest.WakeAt = guest.Since + 85;
            GC::Proxy last, proxy;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'040.0, 0.0f, last));
            const bool rides = last.Body == skiers;
            constexpr f64 frame = 1.0 / 30.0;
            for (f64 now = 1'040.0 + frame; now < 1'060.0; now += frame)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                fastest[rides] = std::max(fastest[rides], glm::distance(proxy.Position, last.Position) / static_cast<f32>(frame));
                widest[rides] = std::max(widest[rides], OffLine(proxy.Position));
                last = proxy;
            }
        }
        EXPECT_NEAR(fastest[1], 14.5f, 0.5f);
        EXPECT_LT(fastest[0], 14.5f);
        EXPECT_GT(widest[1], widest[0]);

        // What cannot be used is refused with its reason, never half read.
        const auto refused = [&](const char* key, const nlohmann::json& value)
        {
            auto broken = board;
            broken[key] = value;
            write("Models/Board/Movement.json", broken);
            reason.clear();
            EXPECT_FALSE(GuestMotion::Load(assets, reason)) << key;
            EXPECT_NE(reason.find("Models/Board/Movement.json"), std::string::npos) << reason;
        };
        refused("bodies", nlohmann::json::array());
        refused("share", -1.0);
        refused("turns", nlohmann::json::array());
        refused("clips", { { "Queu", "StandOneFootOut" } });
        refused("clips", { { "FallSpin", "FallForward" }, { "FallForward", "Fall" } });
        refused("fromSkill", { 0, 500, 250, 820 });
        std::filesystem::remove(assets / "Models/Board/Movement.json");
        EXPECT_FALSE(GuestMotion::Load(assets, reason));
    }

    namespace
    {
        bool IsFall(GC::Clip clip)
        {
            using enum GC::Clip;
            return std::ranges::contains(std::array{ Fall, FallBack, FallForward, FallSlide, FallSpin, FallTumble, FallLoseSki }, clip);
        }

        bool IsDown(GC::Clip clip)
        {
            return IsFall(clip) || clip == GC::Clip::Lie;
        }

        // The project's movements, but every fall with its own clip.
        GuestMotion::Library EveryFall()
        {
            GuestMotion::Library library = GuestMotion::Active();
            for (u32 clip = 0; clip < GC::kClipCount; ++clip)
            {
                if (IsFall(static_cast<GC::Clip>(clip)))
                    library.Sets[0].Clips[clip] = GuestMotion::ClipNames()[clip];
            }
            return library;
        }

        // What the skier looks like where two clips meet, by the names of the poses they
        // share (Assets/Models/Skier/README.md; test_skier.py compares the poses). Nothing
        // where the clip is between two of them.
        // Two runs down one hillside, 40 % steep, that meet at node 2; people stop at node 3.
        GC::ProxyWorld Hillside()
        {
            GC::ProxyWorld world;
            const auto height = [](f32 x, f32 z)
            { return 200.0f - 0.4f * z + 0.05f * x; };
            u64 id = 7;
            for (const auto& [from, to] : { std::pair{ glm::vec2(0.0f, 0.0f), glm::vec2(20.0f, 150.0f) }, std::pair{ glm::vec2(20.0f, 150.0f), glm::vec2(0.0f, 300.0f) } })
            {
                GC::Path path;
                for (u32 i = 0; i <= 30; ++i)
                {
                    const glm::vec2 at = glm::mix(from, to, static_cast<f32>(i) / 30.0f);
                    const glm::vec3 point(at.x, height(at.x, at.y), at.y);
                    path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), point));
                    path.Points.Add(point);
                    path.HalfWidth.Add(12.0f);
                    const glm::vec2 way = glm::normalize(to - from);
                    path.CrossGrade.Add(0.05f * way.y + 0.4f * way.x); // along the skier's +X, (way.y, -way.x)
                }
                path.Length = path.Along.Last();
                path.From = id - 6;
                path.To = id - 5;
                path.Direction = GC::DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
                world.Runs.emplace(id++, std::move(path));
            }
            for (const auto& [node, at] : { std::pair{ u64{ 1 }, glm::vec2(0.0f, 0.0f) }, std::pair{ u64{ 2 }, glm::vec2(20.0f, 150.0f) }, std::pair{ u64{ 3 }, glm::vec2(0.0f, 300.0f) } })
            {
                world.Nodes.emplace(node, glm::vec3(at.x, height(at.x, at.y), at.y));
                LiftVisuals::GroundGrid grid;
                grid.First = { -8.0f, -8.0f };
                grid.Across = grid.Down = 9;
                for (i32 i = 0; i < 81; ++i)
                    grid.Heights.Add(height(at.x - 8.0f + 2.0f * static_cast<f32>(i % 9), at.y - 8.0f + 2.0f * static_cast<f32>(i / 9)));
                world.Snow.emplace(node, std::move(grid));
            }
            GC::FindWays(world);
            world.Watching = true;
            world.TickSeconds = 60.0;
            return world;
        }

        std::string Meets(const GC::Proxy& proxy, f32 close = 0.04f)
        {
            using enum GC::Clip;
            const auto isAt = [&](f32 at)
            { return std::abs(proxy.Hold - at) < close; };
            const auto pose = static_cast<u32>(proxy.Pose);
            const auto turning = [](u32 row)
            { return "turning " + std::to_string(row); };
            if (pose >= static_cast<u32>(TurnsBeginner) && pose <= static_cast<u32>(TurnsExpertSteep))
                return isAt(GuestMotion::kTurnJoint) ? turning(pose - static_cast<u32>(TurnsBeginner)) : "";
            switch (proxy.Pose)
            {
                case Queue:
                    return "standing";
                case AtEase:
                    return std::abs(std::remainder(proxy.Hold, 1.0f / static_cast<f32>(LiftBoarding::kWays))) < 0.01f ? "standing" : "";
                case SetOff:
                    return isAt(0.0f) ? "standing" : isAt(1.0f) ? "straight"
                                                                : "";
                case Straight:
                    return isAt(0.0f) || isAt(1.0f) ? "straight" : "";
                case JoinGentle:
                case JoinSteep:
                    for (u32 eighth = 0; eighth <= 8; ++eighth)
                    {
                        if (isAt(static_cast<f32>(eighth) / 8.0f))
                            return eighth == 0 ? "ploughing" : eighth % 2 ? turning(eighth / 2 + (proxy.Pose == JoinSteep ? 4 : 0))
                                                                          : "straight";
                    }
                    return "";
                case Fall:
                case FallForward:
                case FallSlide:
                case FallSpin:
                case FallTumble:
                case FallLoseSki:
                    return isAt(0.0f) ? "straight" : isAt(1.0f) ? "down"
                                                                : "";
                case FallBack:
                    return isAt(0.0f) ? "ploughing" : isAt(1.0f) ? "down"
                                                                 : "";
                case GetUp:
                    return isAt(0.0f) || isAt(0.24f) ? "down" : isAt(1.0f) ? "standing"
                                                                           : "";
                case RestOnBack:
                    return isAt(0.0f) || isAt(1.0f) ? "down" : "";
                case StepBackIn:
                    return isAt(0.0f) ? "down" : isAt(1.0f) ? "standing"
                                                            : "";
                case Lie:
                    return std::abs(std::remainder(proxy.Hold, 0.25f)) < 0.01f ? "down" : "";
                default:
                    return "";
            }
        }
    } // namespace

    // The crowd blends no two clips, so every change of clip on a run is in a pose both
    // have: setting off, the first turn, the last, stopping, and above all a fall, which
    // used to begin wherever in a turn the skier happened to be.
    TEST(GuestCrowd, NoPoseJumpsOnARunFromSettingOffToStoppingOrFalling)
    {
        constexpr f64 frame = 1.0 / 60.0;
        const GuestMotion::Library every = EveryFall();
        std::set<GC::Clip> seen;
        for (const f32 along : { 60.0f, 300.0f, 1'200.0f })
        {
            for (const f32 length : { 1.0f, 5.0f })
            {
                GC::ProxyWorld world = OneRun(7, 1, 2, along * length);
                world.Motion = &every;
                world.Runs.at(7).From = 1;
                world.Runs.at(7).To = 2;
                world.TickSeconds = 60.0;
                for (u64 serial = 1; serial <= 24; ++serial)
                {
                    G::Guest guest = Skier(serial, static_cast<u16>(40 * serial), 7, 2);
                    guest.Since = 1'019; // known from 1 020
                    guest.WakeAt = guest.Since + static_cast<u64>(world.Runs.at(7).Length / (2.0f + 0.35f * static_cast<f32>(serial))) + 10;
                    for (const u8 injured : { u8{ 0 }, u8{ 1 } })
                    {
                        guest.Day.Injured = injured;
                        SCOPED_TRACE(std::format("{} m, guest {}{}", along * length, serial, injured ? ", falls" : ""));
                        GC::Proxy last;
                        ASSERT_TRUE(GC::MapGuest(guest, world, 1'020.0, 0.0f, last));
                        for (f64 now = 1'020.0 + frame; now <= static_cast<f64>(guest.WakeAt); now += frame)
                        {
                            GC::Proxy proxy;
                            ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                            seen.insert(proxy.Pose);
                            ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.35f) << now;
                            if (proxy.Pose != last.Pose)
                            {
                                ASSERT_FALSE(Meets(proxy).empty()) << now << " s: clip " << static_cast<u32>(proxy.Pose) << " begins at " << proxy.Hold;
                                ASSERT_EQ(Meets(proxy), Meets(last)) << now << " s: clip " << static_cast<u32>(last.Pose) << " at " << last.Hold << " to clip "
                                                                     << static_cast<u32>(proxy.Pose) << " at " << proxy.Hold;
                            }
                            else if (proxy.Pose != GC::Clip::Queue)
                                // A quarter of Lie ends as it begins.
                                ASSERT_LT(std::abs(std::remainder(proxy.Hold - last.Hold, proxy.Pose == GC::Clip::Lie ? 0.25f : 1.0f)), 0.05f) << now << " s: clip " << static_cast<u32>(proxy.Pose);
                            last = proxy;
                        }
                    }
                }
            }
        }
        for (const auto clip : { GC::Clip::SetOff, GC::Clip::Straight, GC::Clip::JoinGentle, GC::Clip::JoinSteep, GC::Clip::Fall, GC::Clip::FallBack, GC::Clip::FallForward,
                                 GC::Clip::FallSpin, GC::Clip::FallTumble, GC::Clip::FallLoseSki,
                                 GC::Clip::TurnsExpert, GC::Clip::TurnsExpertSteep })
            EXPECT_TRUE(seen.contains(clip)) << "control: clip " << static_cast<u32>(clip) << " was played";
    }

    // The turns are as long as the speed needs that the game sends people down at: a bend pulls
    // with less than a skier's weight. They were made for a third of it once, and whipped round.
    TEST(GuestCrowd, NoBendPullsHarderThanASkierCanLean)
    {
        for (const f32 along : { 900.0f, 350.0f }) // 11 and 29 % steep
        {
            const GC::ProxyWorld world = OneRun(7, 1, 2, along);
            const f32 length = world.Runs.at(7).Length;
            for (const u32 skill : { 0u, 240u, 260u, 500u, 540u, 800u, 840u, 1'000u })
            {
                SCOPED_TRACE(std::format("{} m, skill {}", along, skill));
                G::Guest guest = Skier(5, static_cast<u16>(skill), 7, 2);
                // As Guests works it out for a run of 6 m/s.
                guest.WakeAt = guest.Since + static_cast<u64>(length / 6.0f * (1.3f - 0.0006f * static_cast<f32>(skill)));
                constexpr f64 frame = 1.0 / 20.0;
                std::array<glm::vec3, 3> at{};
                f32 most = 0.0f;
                u32 count = 0;
                for (f64 now = 1'000.0 + 0.3 * static_cast<f64>(guest.WakeAt - guest.Since); now < 1'000.0 + 0.7 * static_cast<f64>(guest.WakeAt - guest.Since); now += frame)
                {
                    GC::Proxy proxy;
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                    at = { at[1], at[2], proxy.Position };
                    if (++count > 2)
                        most = std::max(most, glm::length(at[2] - 2.0f * at[1] + at[0]) / static_cast<f32>(frame * frame) / 9.81f);
                }
                EXPECT_LT(most, 1.3f) << "of a skier's weight; a racer on a short run, up to speed late, has the most";
                EXPECT_GT(most, 0.15f) << "control: it turns";
            }
        }
    }

    // The same on a run too short for a turn, whichever of its ends the skier stands at, and
    // whoever falls slides the way the skis point, seen from above, on the steepest ground too.
    TEST(GuestCrowd, AFallBeginsInTheRightPoseOnAShortRunAndSlidesTheWayTheSkisPoint)
    {
        u32 shortFalls = 0;
        for (const bool through : { false, true })
        {
            GC::ProxyWorld world = OneRun(7, 1, 2, 30.0f);
            for (auto& point : world.Runs.at(7).Points)
                point.y *= 0.03f;
            auto& run = world.Runs.at(7);
            for (i32 i = 1; i < run.Points.Num(); ++i)
                run.Along[i] = run.Along[i - 1] + glm::distance(run.Points[i - 1], run.Points[i]);
            run.Length = run.Along.Last();
            run.From = 1;
            run.To = 2;
            world.TickSeconds = 60.0;
            world.Watching = true;
            const GC::Passage passage{ through ? LookAhead::Came::Run : LookAhead::Came::Lift, nullptr };
            for (u64 serial = 1; serial <= 40; ++serial)
            {
                G::Guest guest = Skier(serial, 600, 7, 2);
                guest.WakeAt = guest.Since + 4 + serial % 5;
                guest.Day.Injured = 1;
                GC::Proxy last;
                ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, last, passage));
                for (f64 now = 1'000.0; now <= static_cast<f64>(guest.WakeAt); now += 1.0 / 120.0)
                {
                    GC::Proxy proxy;
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage));
                    if (proxy.Pose != last.Pose)
                    {
                        EXPECT_EQ(Meets(proxy, 0.05f), Meets(last, 0.05f)) << "guest " << serial << ", clip " << static_cast<u32>(last.Pose) << " at " << last.Hold << " to "
                                                                           << static_cast<u32>(proxy.Pose) << " at " << proxy.Hold;
                        shortFalls += last.Pose == GC::Clip::Straight && IsFall(proxy.Pose);
                    }
                    last = proxy;
                }
            }
        }
        EXPECT_GT(shortFalls, 5u) << "control: some fell without a turn before";

        const GC::ProxyWorld steep = OneRun(7, 1, 2);
        u32 slides = 0;
        for (u64 serial = 10; serial < 30; ++serial)
        {
            G::Guest guest = Skier(serial, 600, 7, 2);
            guest.WakeAt = guest.Since + 20;
            guest.Day.Injured = 1;
            guest.Lateral = 0;
            GC::Proxy last;
            ASSERT_TRUE(GC::MapGuest(guest, steep, 1'000.0, 0.0f, last));
            for (f64 now = 1'000.0; now < 1'020.0; now += 0.05)
            {
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, steep, now, 0.0f, proxy));
                const glm::vec3 way = proxy.Position - last.Position;
                if (IsFall(last.Pose) && glm::length(way) > 0.05f)
                {
                    EXPECT_NEAR(std::atan2(way.x, way.z), proxy.Yaw, 0.02f) << "guest " << serial;
                    ++slides;
                }
                last = proxy;
            }
        }
        EXPECT_GT(slides, 100u);
    }

    // Who comes to a queue does not begin in the middle of something, and a lift that stops
    // meanwhile holds what they do like everything else about it.
    TEST(GuestCrowd, AStoppedLiftStartsNobodyInTheMiddleOfSomething)
    {
        Lifts::Machine machine;
        machine.Aerial = true;
        machine.CarrierCapacity = 1;
        machine.RopeSpeedMm = 2'200;
        machine.IntervalMs = 60'000;
        GC::ProxyWorld world;
        world.TickSeconds = 60.0;
        GC::Line lift;
        lift.Top = { 0.0f, 20.0f, 100.0f };
        lift.Queue = LiftBoarding::PlanValley(machine, 1.2f);
        world.Lifts.emplace(9, lift);
        auto& line = world.Cableways.Lines[50];
        line.Lift = 9;
        line.Machine = machine;
        line.Bottom = lift.Queue;
        line.Foreseen = true;
        world.Cableways.Records.emplace(9, 50);
        constexpr f64 came = 32'400.0;
        constexpr f64 stops = came + 1.0;
        u32 would = 0;
        for (u64 serial = 1; serial <= 200; ++serial)
        {
            const u64 id = Lifts::kGuestRiderBit | serial;
            world.Riders.Reset();
            world.Riders.Add({ id, 9, 12, 0, 0.0f, false, 12 }); // in an outer file: nobody to talk to
            G::Guest guest;
            guest.Id = id;
            guest.Act = G::Activity::WithLift;
            guest.Where = 9;
            guest.Since = static_cast<u64>(came);
            for (f64 now = stops; now < stops + 6.0; now += 0.5)
            {
                line.RiderTime = stops;
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                EXPECT_TRUE(proxy.Pose == GC::Clip::Queue || proxy.Pose == GC::Clip::AtEase || proxy.Hold < 0.17f || (proxy.Hold >= 0.5f && proxy.Hold < 0.67f)) << "guest " << serial << " at " << now;
            }
            guest.Since -= 600;
            GC::Proxy proxy;
            ASSERT_TRUE(GC::MapGuest(guest, world, stops, 0.0f, proxy));
            would += proxy.Pose != GC::Clip::Queue && proxy.Pose != GC::Clip::AtEase && std::fmod(proxy.Hold, 0.5f) > 0.2f;
        }
        EXPECT_GT(would, 5u) << "control: who has stood there for long is in the middle of something";
    }

    // A fall used to take half the speed away within one picture, and whoever lay there was a
    // figure of wax.
    TEST(GuestCrowd, AFallKeepsTheSpeedItBeganWithAndWhoLiesThereMoves)
    {
        const GuestMotion::Library every = EveryFall();
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.Motion = &every;
        constexpr f64 frame = 1.0 / 50.0;
        u32 lying = 0;
        for (u64 serial = 1; serial <= 40; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(serial % 5 * 220 + 60), 7, 2);
            guest.WakeAt = guest.Since + 25;
            guest.Day.Injured = 1;
            GC::Proxy last;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, last));
            f32 before = 0.0f, least = 1.0f, most = 0.0f;
            for (f64 now = 1'000.0 + frame; now < 1'025.0; now += frame)
            {
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                const f32 speed = glm::distance(proxy.Position, last.Position) / static_cast<f32>(frame);
                if (before > 2.0f)
                    ASSERT_GT(speed, 0.8f * before) << now << " s, clip " << static_cast<u32>(proxy.Pose);
                before = speed;
                if (proxy.Pose == GC::Clip::Lie)
                {
                    ++lying;
                    least = std::min(least, proxy.Hold);
                    most = std::max(most, proxy.Hold);
                    ASSERT_LT(speed, 0.01f);
                    ASSERT_EQ(static_cast<u32>(4.0f * least), static_cast<u32>(4.0f * most)) << "one way of lying";
                }
                last = proxy;
            }
            EXPECT_GT(most, least + 0.1f) << "it lifts its head";
        }
        EXPECT_GT(lying, 5'000u);
    }

    // Whoever fell lay still for up to two minutes and was gone. On a run that takes long enough
    // they get up, and are at its end when it is over: without a jump on the way, whatever the fall.
    TEST(GuestCrowd, WhoFallsGetsUpAndSkisOnToTheEndOfTheRun)
    {
        const GuestMotion::Library every = EveryFall();
        GC::ProxyWorld world = Hillside();
        world.Motion = &every;
        constexpr f64 frame = 1.0 / 60.0;
        std::set<GC::Clip> up;
        for (u64 serial = 1; serial <= 60; ++serial)
        {
            for (const u32 takes : { 48u, 75u, 160u })
            {
                SCOPED_TRACE(std::format("guest {}, {} s", serial, takes));
                G::Guest guest = Skier(serial, static_cast<u16>(serial % 7 * 150 + 40), 8, 3);
                guest.WakeAt = guest.Since + takes;
                guest.Day.Injured = 1;
                const GC::Passage passage{ LookAhead::Came::Other, nullptr };
                GC::Proxy last;
                ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, last, passage));
                f64 down = 0.0;
                bool fell = false;
                for (f64 now = 1'000.0 + frame; now < 1'000.0 + takes; now += frame)
                {
                    GC::Proxy proxy;
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage));
                    ASSERT_LT(glm::distance(proxy.Position, last.Position), 16.0f * static_cast<f32>(frame)) << now;
                    ASSERT_LT(std::abs(std::remainder(proxy.Yaw - last.Yaw, 6.2831853f)), 4.0f * static_cast<f32>(frame)) << now;
                    if (proxy.Pose != last.Pose)
                        ASSERT_EQ(Meets(proxy), Meets(last)) << now << " s: clip " << static_cast<u32>(last.Pose) << " at " << last.Hold << " to clip " << static_cast<u32>(proxy.Pose) << " at " << proxy.Hold;
                    const bool rising = proxy.Pose == GC::Clip::GetUp || proxy.Pose == GC::Clip::RestOnBack || proxy.Pose == GC::Clip::StepBackIn;
                    fell |= IsDown(proxy.Pose);
                    if (IsDown(proxy.Pose) || rising)
                        down += frame;
                    if (rising)
                        up.insert(proxy.Pose);
                    last = proxy;
                }
                EXPECT_TRUE(fell);
                EXPECT_GT(down, 10.0);
                EXPECT_LT(down, 23.0) << "not for minutes";
                EXPECT_LT(glm::distance(last.Position, world.Nodes.at(3)), 8.0f) << "at the end of the run";
                EXPECT_EQ(Meets(last), "standing");
            }
        }
        EXPECT_TRUE(up.contains(GC::Clip::GetUp));
        EXPECT_TRUE(up.contains(GC::Clip::RestOnBack));
    }

    // With a ski patrol (#1857) nobody hurt gets up: they lie where they fell for as long as it
    // takes, and are drawn down the run. The simulation's fall is at their WakeAt.
    TEST(GuestCrowd, AHurtSkierWaitsForThePatrolAndIsTakenDown)
    {
        const GuestMotion::Library every = EveryFall();
        GC::ProxyWorld world = Hillside();
        world.Motion = &every;
        const f32 length = world.Runs.at(8).Length;
        for (u64 serial = 1; serial <= 40; ++serial)
        {
            SCOPED_TRACE(serial);
            GC::Casualty hurt;
            hurt.Share = 0.3f + 0.01f * static_cast<f32>(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(serial * 25), 8, 3);
            guest.WakeAt = guest.Since + static_cast<u64>(hurt.Share * 60.0f);
            guest.Day.Injured = 1;
            const GC::Passage passage{ LookAhead::Came::Other, nullptr };
            const auto at = [&](f64 now)
            {
                GC::Proxy proxy;
                EXPECT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage, &hurt));
                return proxy;
            };
            const f64 falls = static_cast<f64>(guest.WakeAt);
            EXPECT_FALSE(IsDown(at(falls - 9.0).Pose)) << "still skiing";
            const GC::Proxy down = at(falls + 14.0);
            EXPECT_TRUE(IsDown(down.Pose)) << "clip " << static_cast<u32>(down.Pose);
            EXPECT_NEAR(down.Along, hurt.Share * length, 30.0f);
            for (const f64 waits : { 60.0, 600.0, 7'200.0 })
            {
                const GC::Proxy later = at(falls + waits);
                EXPECT_EQ(later.Pose, GC::Clip::Lie) << "after " << waits << " s";
                EXPECT_LT(glm::distance(later.Position, down.Position), 1e-3f);
                // Nor does it depend on how it came to the run, which the rescuers do not know.
                for (const auto came : { LookAhead::Came::Unknown, LookAhead::Came::Run, LookAhead::Came::Lift })
                {
                    GC::Proxy other;
                    ASSERT_TRUE(GC::MapGuest(guest, world, falls + waits, 0.0f, other, GC::Passage{ came, nullptr }, &hurt));
                    EXPECT_LT(glm::distance(later.Position, other.Position), 0.05f) << "came by " << static_cast<u32>(came);
                }
            }
            GC::Proxy last = down;
            for (u32 i = 1; i <= 1'000; ++i)
            {
                hurt.Taken = 0.001f * static_cast<f32>(i);
                const GC::Proxy sled = at(falls + 700.0 + 0.1 * i);
                ASSERT_LT(glm::distance(sled.Position, last.Position), 0.5f) << hurt.Taken;
                ASSERT_GE(sled.Along, last.Along);
                last = sled;
            }
            EXPECT_NEAR(last.Along, length, 0.01f);
        }
    }

    TEST(GuestCrowd, AnInjuredSkierFallsPartWayDownAndStaysDown)
    {
        // All the falls there are, whichever of them the project's file plays for others.
        const GuestMotion::Library every = EveryFall();
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.Motion = &every;
        // Too short a run to get up again on it.
        G::Guest guest = Skier(12, 500, 7, 2);
        guest.WakeAt = guest.Since + 40;
        guest.Day.Injured = 1;
        GC::Proxy start, down, end;
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, start));
        EXPECT_FALSE(IsFall(start.Pose)) << "it sets off skiing";
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'036.0, 0.0f, down));
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'040.0, 0.0f, end));
        EXPECT_TRUE(IsDown(down.Pose));
        EXPECT_EQ(end.Pose, down.Pose);
        EXPECT_GE(end.Hold, 0.0f) << "a held pose, not a looping fall";
        EXPECT_TRUE(Same(down.Position, end.Position)) << "it lies where it fell";
        EXPECT_GT(end.Position.z, 25.0f);
        EXPECT_LT(end.Position.z, 75.0f) << "part-way down";

        guest.Day.Injured = 0;
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'036.0, 0.0f, down));
        EXPECT_FALSE(IsDown(down.Pose)) << "control: uninjured, it skis on";

        // It goes down, it is not down at once; a beginner sits down backwards, and the
        // others do not all fall alike.
        guest.Day.Injured = 1;
        std::set<GC::Clip> seen;
        for (u64 serial = 12; serial < 60; ++serial)
        {
            guest = Skier(serial, serial % 6 ? 500 : 100, 7, 2);
            // From 36 on fast enough to leave a ski behind, and not to go over the front.
            const bool faster = serial >= 36;
            guest.WakeAt = guest.Since + (faster ? 30 : 100);
            guest.Day.Injured = 1;
            SCOPED_TRACE(serial);
            f32 before = -1.0f;
            f32 widest = 0.0f;
            for (u32 step = 0; step <= 2'000; ++step)
            {
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0 + 0.05 * step, 0.0f, proxy));
                if (!IsFall(proxy.Pose))
                    continue;
                seen.insert(proxy.Pose);
                EXPECT_EQ(proxy.Pose == GC::Clip::FallBack, guest.Skill == 100);
                EXPECT_TRUE(faster || proxy.Pose != GC::Clip::FallLoseSki) << "the ski would slide back up the hill";
                if (before < 0.0f)
                {
                    EXPECT_LT(proxy.Hold, 0.1f) << "from the beginning";
                }
                else
                {
                    widest = std::max(widest, proxy.Hold - before);
                }
                before = proxy.Hold;
            }
            EXPECT_GT(before, 0.99f) << "and it stays down";
            EXPECT_LT(widest, 0.07f);
        }
        EXPECT_EQ(seen, (std::set{ GC::Clip::Fall, GC::Clip::FallBack, GC::Clip::FallSlide, GC::Clip::FallSpin, GC::Clip::FallLoseSki })) << "too slow to go over the front";

        // On a run of a few seconds it falls early enough to be down before the end, when the
        // patrol has it back on its feet.
        for (const u16 skill : { u16{ 100 }, u16{ 500 } })
        {
            for (u64 serial = 1; serial <= 24; ++serial)
            {
                guest = Skier(serial, skill, 7, 2);
                guest.WakeAt = guest.Since + 5;
                guest.Day.Injured = 1;
                GC::Proxy last;
                ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.WakeAt), 0.0f, last));
                EXPECT_TRUE(IsDown(last.Pose)) << "guest " << serial << ", skill " << skill;
                EXPECT_TRUE(last.Pose == GC::Clip::Lie || last.Hold > 0.99f) << "guest " << serial << ", skill " << skill << ", clip " << static_cast<u32>(last.Pose);
            }
        }

        // Setting off when its run becomes known leaves it half of that, before its first turn
        // even: it falls as soon as it has set off, from the pose that ends in.
        for (const f32 along : { 9.0f, 100.0f })
        {
            GC::ProxyWorld late = OneRun(7, 1, 2, along);
            late.Runs.at(7).From = 1;
            late.Runs.at(7).To = 2;
            late.TickSeconds = 60.0;
            for (const u16 skill : { u16{ 100 }, u16{ 500 } })
            {
                for (u64 serial = 1; serial <= 24; ++serial)
                {
                    SCOPED_TRACE(std::format("{} m, guest {}, skill {}", along, serial, skill));
                    guest = Skier(serial, skill, 7, 2);
                    guest.Since = 1'018; // known from 1 020
                    guest.WakeAt = guest.Since + 5;
                    guest.Day.Injured = 1;
                    GC::Proxy last;
                    ASSERT_TRUE(GC::MapGuest(guest, late, 1'018.0, 0.0f, last));
                    for (f64 now = 1'018.0; now <= static_cast<f64>(guest.WakeAt); now += 1.0 / 240.0)
                    {
                        GC::Proxy proxy;
                        ASSERT_TRUE(GC::MapGuest(guest, late, now, 0.0f, proxy));
                        if (IsFall(proxy.Pose) && !IsFall(last.Pose))
                        {
                            EXPECT_EQ(Meets(proxy), Meets(last)) << "clip " << static_cast<u32>(last.Pose) << " at " << last.Hold;
                        }
                        last = proxy;
                    }
                    EXPECT_TRUE(IsDown(last.Pose));
                    EXPECT_TRUE(last.Pose == GC::Clip::Lie || last.Hold > 0.98f) << "clip " << static_cast<u32>(last.Pose);
                }
            }
        }

        // A set whose common fall is the one that leaves a ski behind: not for who is too slow.
        {
            GuestMotion::Library loses = every;
            loses.Sets[0].Clips[static_cast<u32>(GC::Clip::Fall)] = GuestMotion::ClipNames()[static_cast<u32>(GC::Clip::FallLoseSki)];
            world.Motion = &loses;
            for (u64 serial = 1; serial <= 24; ++serial)
            {
                guest = Skier(serial, 500, 7, 2);
                guest.Day.Injured = 1;
                bool fell = false;
                for (f64 now = static_cast<f64>(guest.Since); now < static_cast<f64>(guest.WakeAt); now += 0.1)
                {
                    GC::Proxy last;
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, last));
                    if (!IsFall(last.Pose))
                        continue;
                    fell = true;
                    ASSERT_TRUE(last.Pose == GC::Clip::FallSlide || last.Pose == GC::Clip::FallSpin) << "guest " << serial << ", clip " << static_cast<u32>(last.Pose);
                }
                EXPECT_TRUE(fell);
            }
        }

        // Where a set plays the common fall's clip for a rare one, it is the common fall in all:
        // a clip of 0.9 s drawn out to 3.6 s would be a fall in slow motion.
        GuestMotion::Library few = every;
        for (const auto rare : { GC::Clip::FallSlide, GC::Clip::FallSpin, GC::Clip::FallLoseSki })
            few.Sets[0].Clips[static_cast<u32>(rare)] = GuestMotion::ClipNames()[static_cast<u32>(GC::Clip::Fall)];
        few.Sets[0].Clips[static_cast<u32>(GC::Clip::FallTumble)] = GuestMotion::ClipNames()[static_cast<u32>(GC::Clip::FallForward)];
        // From the other speed's falls, too.
        GuestMotion::Library crossed = every;
        for (const auto slow : { GC::Clip::Fall, GC::Clip::FallSlide, GC::Clip::FallSpin, GC::Clip::FallLoseSki })
            crossed.Sets[0].Clips[static_cast<u32>(slow)] = GuestMotion::ClipNames()[static_cast<u32>(GC::Clip::FallForward)];
        struct StandIn
        {
            const GuestMotion::Library* Motion;
            u64 RunSeconds;
            GC::Clip Pose;
            f64 Seconds;
            f64 Slide;
        };
        for (const StandIn& played : { StandIn{ &few, 100, GC::Clip::Fall, 0.9, 1.2 }, StandIn{ &few, 16, GC::Clip::FallForward, 1.7, 1.6 },
                                       StandIn{ &crossed, 100, GC::Clip::FallForward, 1.7, 1.6 } })
        {
            world.Motion = played.Motion;
            for (u64 serial = 12; serial < 36; ++serial)
            {
                SCOPED_TRACE(std::format("a run of {} s, guest {}", played.RunSeconds, serial));
                guest = Skier(serial, 500, 7, 2);
                guest.WakeAt = guest.Since + played.RunSeconds;
                guest.Day.Injured = 1;
                f64 began = 0.0, lies = 0.0, stops = 0.0;
                glm::vec3 at{ 0.0f };
                for (f64 now = 1'000.0; now < static_cast<f64>(guest.WakeAt); now += 0.02)
                {
                    GC::Proxy proxy;
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                    if (!IsFall(proxy.Pose))
                        continue;
                    ASSERT_EQ(proxy.Pose, played.Pose);
                    began = began == 0.0 ? now : began;
                    lies = lies == 0.0 && proxy.Hold > 0.99f ? now : lies;
                    stops = glm::distance(proxy.Position, at) > 1e-4f ? now : stops;
                    at = proxy.Position;
                }
                EXPECT_NEAR(lies - began, played.Seconds, 0.06);
                EXPECT_NEAR(stops - began, played.Slide, 0.12);
            }
        }
    }

    TEST(GuestCrowd, QueueingAndRidingGuestsAreAtTheirLift)
    {
        GC::ProxyWorld world;
        GC::Line chair;
        chair.Bottom = { 0.0f, 0.0f, 0.0f };
        chair.Top = { 0.0f, 100.0f, 500.0f };
        chair.RideSeconds = 500;
        chair.Aerial = true;
        // The ground falls 0.2 m per metre behind the bottom station.
        for (u32 i = 0; i < 32; ++i)
            chair.QueueGround.Add(-0.2f * GC::kQueueGroundStep * static_cast<f32>(i));
        Lifts::Machine machine;
        machine.Aerial = true;
        machine.CarrierCapacity = 1;
        chair.Queue = LiftBoarding::PlanValley(machine, 1.5f);
        GC::Line tbar = chair;
        tbar.Aerial = false;
        machine.Aerial = false;
        machine.CarrierCapacity = 2;
        tbar.Queue = LiftBoarding::PlanValley(machine, 1.5f);
        GC::Line tow = tbar;
        machine.CarrierCapacity = 1;
        tow.Queue = LiftBoarding::PlanValley(machine, 0.9f);
        world.Lifts.emplace(32, tow);
        world.Lifts.emplace(30, chair);
        world.Lifts.emplace(31, tbar);
        const u64 queueing = Lifts::kGuestRiderBit | 1;
        const u64 seated = Lifts::kGuestRiderBit | 2;
        const u64 towed = Lifts::kGuestRiderBit | 3;
        world.Riders.Add({ queueing, 30, 4, 0, 0.0f, false, 104 });
        world.Riders.Add({ seated, 30, 0, 2'250, 0.0f, true });
        world.Riders.Add({ towed, 31, 0, 2'250, 0.45f, true });

        G::Guest guest;
        guest.Act = G::Activity::WithLift;
        guest.Where = 30;
        GC::Proxy proxy;

        guest.Id = queueing;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::Queue);
        const auto fifth = LiftBoarding::Waiting(chair.Queue, {}, 4, 104, queueing, 2'000.0).Place.At;
        EXPECT_NEAR(proxy.Position.x, fifth.x, 1e-3f) << "the fifth in line stands in the fifth place";
        EXPECT_NEAR(proxy.Position.z, fifth.z, 1e-3f);
        EXPECT_LT(proxy.Position.z, chair.Queue.Queue.Points[0].At.z - 3.0f) << "behind the four ahead of it";
        EXPECT_NEAR(proxy.Position.y, 0.2f * fifth.z, 1e-3f) << "standing on the ground behind the station, not at its height";
        EXPECT_NEAR(proxy.Yaw, 0.0f, 0.4f) << "facing up the line, more or less";

        // A queue longer than the sampled ground carries on along its slope.
        world.Riders[0].Index = 600; // past the 124 m sampled
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_LT(proxy.Position.z, -200.0f);
        EXPECT_NEAR(proxy.Position.y, 0.2f * proxy.Position.z, 2e-2f) << "on the continued slope, not level with the last sample";
        world.Riders[0].Index = 4;

        guest.Id = seated;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::Chair);
        EXPECT_NEAR(proxy.Position.z, 250.0f, 1e-2f) << "half way: 250 of 500 seconds to the top";
        EXPECT_NEAR(proxy.Position.y, 55.0f, 1e-2f) << "seated above the line";

        guest.Id = towed;
        guest.Where = 31;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::TBarRight) << "the stem is on the right of who is on that side";
        EXPECT_NEAR(proxy.Position.y, 50.0f, 1e-2f) << "towed along the ground";
        EXPECT_NEAR(-proxy.Ground.z / proxy.Ground.y, 0.2f, 1e-3f) << "with the skis on the slope, not level";
        EXPECT_NEAR(proxy.Ground.x, 0.0f, 1e-5f);
        EXPECT_NEAR(proxy.Position.x, 0.45f, 1e-3f) << "on its side of a shared carrier";

        world.Riders[2].Across = -0.45f;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::TBar);
        world.Riders[2].Lift = 32;
        world.Riders[2].Across = 0.0f;
        guest.Where = 32;
        ASSERT_TRUE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy));
        EXPECT_EQ(proxy.Pose, GC::Clip::RopeTow);

        guest.Where = 99;
        EXPECT_FALSE(GC::MapGuest(guest, world, 2'000.0, 0.0f, proxy)) << "a lift with no line is not drawn";
    }

    TEST(GuestCrowd, GuestsIndoorsOrGoneHomeAreNotDrawnAndDecidingGuestsStandAtTheirNode)
    {
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        G::Guest guest = Skier(13, 500, 7, 2);
        GC::Proxy proxy;
        guest.Act = G::Activity::Resting;
        guest.Where = 1;
        EXPECT_FALSE(GC::MapGuest(guest, world, 1'000.0, 0.0f, proxy));
        guest.Act = G::Activity::Departed;
        EXPECT_FALSE(GC::MapGuest(guest, world, 1'000.0, 0.0f, proxy));
        guest.Act = G::Activity::Deciding;
        std::set<GC::Clip> pastimes;
        for (u32 second = 0; second < 600; ++second)
        {
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, static_cast<f32>(second), proxy));
            pastimes.insert(proxy.Pose);
        }
        pastimes.erase(GC::Clip::Queue); // for a moment between two of them
        EXPECT_EQ(pastimes, (std::set{ GC::Clip::Wait, GC::Clip::WaitCold, GC::Clip::AtEase })) << "standing, with something to do now and then, and nobody to talk to";
        const f32 distance = glm::distance(proxy.Position, glm::vec3(0.0f, 100.0f, 0.0f));
        EXPECT_GE(distance, 2.0f - 1e-3f);
        EXPECT_LE(distance, 6.0f + 1e-3f);
    }

    // #2175: a guest is handed back, or ends a run, inside a tick, and what it does
    // next is known only at the tick's end. It waits in its own place until then and
    // sets off from there, instead of appearing part-way down its next run.
    TEST(GuestCrowd, AGuestSetsOffFromItsPlaceWhenItsRunIsKnownAndStillArrivesOnTime)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.TickSeconds = 60.0;
        world.Runs.at(7).From = 1;
        world.Runs.at(7).To = 2;
        for (u64 serial = 1; serial <= 40; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(25 * serial), 7, 2);
            guest.Since = 1'000 + serial; // known from 1 020 or 1 080: a tick's last second is the next one's first
            guest.WakeAt = guest.Since + 150;
            const f64 known = guest.Since < 1'020 ? 1'020.0 : 1'080.0;
            G::Guest waiting = guest;
            waiting.Act = G::Activity::Deciding;
            GC::Proxy place, proxy, last;
            waiting.Where = 1;
            ASSERT_TRUE(GC::MapGuest(waiting, world, known, 0.0f, place));
            ASSERT_TRUE(GC::MapGuest(guest, world, known, 0.0f, last));
            EXPECT_TRUE(Same(last.Position, place.Position)) << "where it stood while it chose";
            EXPECT_TRUE(Same(last.Yaw, place.Yaw));
            f32 fastest = 0.0f;
            for (f64 now = known; now <= static_cast<f64>(guest.WakeAt); now += 1.0 / 60.0)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                const f32 step = glm::distance(proxy.Position, last.Position);
                fastest = std::max(fastest, step * 60.0f);
                ASSERT_LT(step, 0.3f) << now;
                last = proxy;
            }
            EXPECT_GT(fastest, 1.0f) << "control: it skis";
            waiting.Where = 2;
            ASSERT_TRUE(GC::MapGuest(waiting, world, static_cast<f64>(guest.WakeAt), 0.0f, place));
            EXPECT_LT(glm::distance(last.Position, place.Position), 0.05f) << "in its own place at the bottom, in its own second";
        }
    }

    // A run can end soon after it becomes known, or have begun long before that for its
    // length: it still starts at the top, and nobody races down it to be in time.
    TEST(GuestCrowd, AShortRunStartsAtItsTopWhenItBecomesKnown)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.TickSeconds = 60.0;
        world.Runs.at(7).From = 1;
        world.Runs.at(7).To = 2;
        for (const u64 since : { 1'020ull, 1'021ull, 1'055ull, 1'060ull, 1'079ull })
        {
            for (const u64 seconds : { 20ull, 60ull, 100ull })
            {
                const f64 known = 1'080.0;
                if (static_cast<f64>(since + seconds) < known)
                    continue; // over before anybody could know of it
                SCOPED_TRACE(std::to_string(since) + " for " + std::to_string(seconds) + " s");
                G::Guest guest = Skier(3, 500, 7, 2);
                guest.Since = since;
                guest.WakeAt = since + seconds;
                G::Guest waiting = guest;
                waiting.Act = G::Activity::Deciding;
                waiting.Where = 1;
                GC::Proxy place, proxy, last;
                ASSERT_TRUE(GC::MapGuest(waiting, world, known, 0.0f, place));
                ASSERT_TRUE(GC::MapGuest(guest, world, known, 0.0f, last));
                EXPECT_TRUE(Same(last.Position, place.Position)) << "where it stood while it chose";
                // Until the end of the tick it wakes in: from then on its next act is known. Who
                // wakes at a tick's end acts in the next.
                const f64 until = (std::floor(static_cast<f64>(guest.WakeAt) / 60.0) + 1.0) * 60.0;
                const auto fastest = [&](const GC::ProxyWorld& in, f64 from, f64 to)
                {
                    f32 most = 0.0f;
                    EXPECT_TRUE(GC::MapGuest(guest, in, from, 0.0f, last));
                    for (f64 now = from; now <= to; now += 1.0 / 60.0)
                    {
                        EXPECT_TRUE(GC::MapGuest(guest, in, now, 0.0f, proxy));
                        most = std::max(most, 60.0f * glm::distance(proxy.Position, last.Position));
                        last = proxy;
                    }
                    return most;
                };
                // The same run known from its first second.
                auto open = world;
                open.TickSeconds = 0.0;
                const f32 own = fastest(open, static_cast<f64>(since), static_cast<f64>(guest.WakeAt));
                // At most twice that; getting up to speed takes a larger share of a shorter time.
                EXPECT_LT(fastest(world, known, until), 2.0f / 0.85f * own);
                waiting.Where = 2;
                ASSERT_TRUE(GC::MapGuest(waiting, world, until, 0.0f, place));
                EXPECT_LT(glm::distance(last.Position, place.Position), 0.05f) << "at the bottom before its next act is known";
            }
        }
    }

    // The way out of a lift ends metres along the run that begins there, or against it: a short
    // run still never goes backwards, and it begins exactly there.
    TEST(GuestCrowd, NobodySkisBackwardsOnTheWayOutOfALift)
    {
        Lifts::Machine machine;
        machine.CarrierCapacity = 2;
        machine.RopeSpeedMm = 2'200;
        machine.Aerial = true;
        for (const f32 length : { 16.0f, 20.0f, 40.0f, 200.0f })
        {
            for (const f32 side : { 1.0f, -1.0f })
            {
                GC::ProxyWorld world;
                world.Watching = true;
                world.TickSeconds = 60.0;
                GC::Path path;
                path.Points.Add({ 0.0f, 10.0f, 0.0f });
                path.Points.Add({ side * length, 10.0f, 0.0f });
                path.HalfWidth.Add(6.0f);
                path.HalfWidth.Add(6.0f);
                path.Along.Add(0.0f);
                path.Along.Add(length);
                path.Length = length;
                path.From = 1;
                path.To = 2;
                world.Runs.emplace(7, std::move(path));
                world.Nodes.emplace(1, glm::vec3(0.0f, 10.0f, 0.0f));
                world.Nodes.emplace(2, glm::vec3(side * length, 10.0f, 0.0f));
                auto& line = world.Cableways.Lines[50];
                line.Lift = 9;
                line.Machine = machine;
                line.Top = LiftBoarding::PlanSummit(machine, 2.1f);
                line.Stations[1].Origin = world.Nodes.at(1);
                world.Cableways.Records.emplace(9, 50);
                world.Lifts[9].From = 2;
                world.Lifts[9].To = 1;
                const auto exit = line.Stations[1].PointAt(LiftBoarding::ClearPlace(line.Top, 2, 0), line.Yaw);
                ASSERT_GT(exit.x, 6.0f) << "control: metres along the run";
                for (u64 serial = 1; serial <= 20; ++serial)
                {
                    SCOPED_TRACE(std::to_string(side * length) + " m, guest " + std::to_string(serial));
                    G::Guest guest = Skier(serial, static_cast<u16>(50 * serial), 7, 2);
                    guest.Recent = { 9, 0 };
                    guest.WakeAt = guest.Since + static_cast<u64>(length / 4.0f);
                    world.Cableways.Seats[guest.Id] = { 9, 0, static_cast<f64>(guest.Since) };
                    GC::Passage passage;
                    passage.From = LookAhead::Came::Lift;
                    GC::Proxy proxy, last;
                    const auto from = static_cast<f64>(guest.Since), to = static_cast<f64>(guest.WakeAt);
                    ASSERT_TRUE(GC::MapGuest(guest, world, from, 0.0f, last, passage));
                    EXPECT_LT(glm::distance(last.Position, exit), 1e-3f) << "where the way out ends";
                    for (f64 now = from; now <= to; now += 1.0 / 60.0)
                    {
                        ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage));
                        ASSERT_GE(side * proxy.Position.x, side * last.Position.x - 1e-3f) << now - from << " s";
                        ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.3f) << now - from << " s";
                        last = proxy;
                    }
                    EXPECT_LE(glm::distance(last.Position, world.Nodes.at(2)), 6.1f);
                }
            }
        }
    }

    // As fast as anybody skis there is no room for turns: good skiers and racers ride
    // straight, and gets going and stops as evenly as ever.
    TEST(GuestCrowd, AtFullPaceGoodSkiersRideStraightAndNobodySnapsUpright)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2, 57.0f); // 115 m
        world.Runs.at(7).From = 1;
        world.Runs.at(7).To = 2;
        world.Watching = true;
        world.TickSeconds = 60.0;
        for (const u16 skill : { u16{ 600 }, u16{ 950 } })
        {
            for (u64 serial = 1; serial <= 12; ++serial)
            {
                SCOPED_TRACE(std::format("guest {}, skill {}", serial, skill));
                G::Guest guest = Skier(serial, skill, 7, 2);
                guest.WakeAt = guest.Since + 8;
                GC::Passage passage;
                passage.From = LookAhead::Came::Other;
                GC::Proxy last, proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, last, passage));
                for (f64 now = 1'000.0; now <= 1'008.0; now += 1.0 / 60.0)
                {
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage));
                    ASSERT_TRUE(proxy.Pose == GC::Clip::SetOff || proxy.Pose == GC::Clip::Straight) << "clip " << static_cast<u32>(proxy.Pose) << " at " << now;
                    if (proxy.Pose == last.Pose && proxy.Pose == GC::Clip::SetOff)
                        ASSERT_LT(std::abs(proxy.Hold - last.Hold), 0.06f) << now;
                    last = proxy;
                }
            }
        }
    }

    // Round a bend the skis turn without a jerk, and whoever falls there slides where they point.
    // To the breather, beside the run where it is wide, and on from there: one way without a leap, at every speed.
    TEST(GuestCrowd, ABreatherIsOneStopOnOneWayDown)
    {
        for (const bool watching : { true, false })
        {
            for (u64 serial = 1; serial <= 12; ++serial)
            {
                SCOPED_TRACE(std::format("{} {}", watching, serial));
                auto world = OneRun(7, 1, 2, 300.0f);
                world.Watching = watching;
                world.TickSeconds = 60.0;
                auto& path = world.Runs.at(7);
                path.From = 1;
                path.To = 2;
                path.HalfWidth[0] = 2.0f; // wide enough from some 110 m on
                path.HalfWidth[1] = path.HalfWidth[2] = 7.0f;
                auto guest = Skier(serial, 500, 7, 2);
                std::optional<glm::vec3> before, stood;
                std::optional<GC::Proxy> last;
                f32 farthest = 0.0f, turned = 0.0f;
                u32 joints = 0;
                std::string where;
                bool standing = false;
                // A run of ten minutes with two for breath. What somebody does next is known from the end of its tick.
                const u64 first = 6'000 + 6 * Guests::BreatherPermille(guest) / 10;
                const std::array<std::pair<G::Halt, u64>, 4> acts{ { { G::Halt::OffLift, 6'000 }, { G::Halt::Breather, first }, { G::Halt::AfterBreather, first + 120 }, { G::Halt::None, 6'720 } } };
                const auto known = [&](u64 at)
                { return watching ? at : (at + 59) / 60 * 60; };
                for (sizet i = 0; i < 3; ++i)
                {
                    guest.Day.Standing = acts[i].first;
                    guest.Since = acts[i].second;
                    guest.WakeAt = acts[i + 1].second;
                    bool begins = i == 2;
                    for (f64 now = static_cast<f64>(known(guest.Since)); now < static_cast<f64>(known(guest.WakeAt)); now += 0.1)
                    {
                        GC::Proxy drawn;
                        ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, drawn));
                        if (before)
                            farthest = std::max(farthest, glm::distance(*before, drawn.Position));
                        before = drawn.Position;
                        // Where one piece ends and the next begins it stands as the clip of stopping ends, and sets off from there.
                        if (last)
                        {
                            const f32 turns = std::abs(std::remainder(drawn.Yaw - last->Yaw, 6.2831853f));
                            if (turns > turned)
                                where = std::format("piece {} at {} s, {} m: {} to {}", i, now - static_cast<f64>(guest.Since), drawn.Along, last->Yaw, drawn.Yaw);
                            turned = std::max(turned, turns);
                        }
                        const bool stands = i == 1 || drawn.Pose == GC::Clip::Queue;
                        if (const bool stood = std::exchange(standing, stands); last && i > 0 && stood != stands)
                        {
                            const auto& skis = stands ? *last : drawn;
                            EXPECT_EQ(skis.Pose, GC::Clip::SetOff) << i;
                            EXPECT_LT(skis.Hold, 0.15f) << i;
                            EXPECT_GT(skis.Upright, 0.9f) << i;
                            ++joints;
                        }
                        last = drawn;
                        if (i == 1)
                            stood = drawn.Position;
                        if (std::exchange(begins, false))
                        {
                            EXPECT_LT(glm::distance(*stood, drawn.Position), 0.05f) << "it sets off from there";
                        }
                    }
                }
                ASSERT_TRUE(stood);
                EXPECT_LT(farthest, 2.2f) << "in a tenth of a second";
                EXPECT_LT(turned, 0.3f) << "in a tenth of a second, " << where;
                EXPECT_EQ(joints, 2u) << "control: it stopped and set off";
                EXPECT_GT(std::abs(stood->x), 3.0f) << "at the edge";
                EXPECT_GT(stood->z, 100.0f) << "where the run is wide";
            }
        }
    }

    TEST(GuestCrowd, RoundABendTheSkisTurnEvenlyAndAFallSlidesWhereTheyPoint)
    {
        GC::ProxyWorld world;
        GC::Path path;
        // 60 m straight, a right angle within 60 m of arc, 60 m straight, a point every 5 m.
        glm::vec3 at(0.0f, 60.0f, 0.0f);
        for (u32 i = 0; i <= 36; ++i)
        {
            path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), at));
            path.Points.Add(at);
            path.HalfWidth.Add(15.0f);
            const f32 turned = std::clamp((static_cast<f32>(i) - 11.5f) / 12.0f, 0.0f, 1.0f) * 1.5707963f;
            at += glm::vec3(5.0f * std::sin(turned), -1.0f, 5.0f * std::cos(turned));
        }
        path.Length = path.Along.Last();
        path.Direction = GC::DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
        world.Runs.emplace(7, std::move(path));
        u32 slides = 0;
        for (const u8 injured : { u8{ 0 }, u8{ 1 } })
        {
            for (u64 serial = 1; serial <= 24; ++serial)
            {
                SCOPED_TRACE(std::format("guest {}{}", serial, injured ? ", falls" : ""));
                G::Guest guest = Skier(serial, static_cast<u16>(300 + 28 * serial), 7, 2);
                guest.WakeAt = guest.Since + 40;
                guest.Day.Injured = injured;
                guest.Lateral = 0;
                GC::Proxy last, proxy;
                constexpr f64 frame = 1.0 / 60.0;
                ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, last));
                for (f64 now = 1'000.0 + frame; now < 1'040.0; now += frame)
                {
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                    ASSERT_LT(std::abs(std::remainder(proxy.Yaw - last.Yaw, 6.2831853f)), 0.12f) << now;
                    const glm::vec3 way = proxy.Position - last.Position;
                    ASSERT_LT(glm::length(way), 0.35f) << now;
                    if (IsFall(proxy.Pose) && IsFall(last.Pose) && glm::length(way) > 0.02f)
                    {
                        EXPECT_NEAR(std::remainder(std::atan2(way.x, way.z) - proxy.Yaw, 6.2831853f), 0.0f, 0.05f) << now;
                        ++slides;
                    }
                    last = proxy;
                }
            }
        }
        EXPECT_GT(slides, 100u) << "control";
    }

    namespace
    {
        // The furthest a ski's end or a boot is from that hillside.
        f32 OffTheSnow(const GC::Proxy& proxy)
        {
            const auto member = GC::ToMember(proxy, 1, glm::vec3(0.0f), GC::BodyClips{}, nullptr);
            f32 worst = 0.0f;
            for (const f32 end : { -0.9f, 0.0f, 0.97f })
            {
                const glm::vec3 at(member.Transform * glm::vec4(0.0f, 0.0f, end, 1.0f));
                worst = std::max(worst, std::abs(at.y - (200.0f - 0.4f * at.z + 0.05f * at.x)));
            }
            return worst;
        }
    } // namespace

    // Whoever stands about on a slope, skis on past a junction or stops at the end of a run has
    // both skis on the snow, whole, and does not lean out from the hill.
    TEST(GuestCrowd, OnAHillsideEverybodysSkisLieOnTheSnow)
    {
        const GC::ProxyWorld world = Hillside();
        f32 standing = 0.0f, skiing = 0.0f, leans = 0.0f;
        for (u64 serial = 1; serial <= 60; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(15 * serial), 7, 2);
            guest.Act = G::Activity::Deciding;
            guest.Where = 2;
            GC::Proxy proxy;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, proxy));
            standing = std::max(standing, OffTheSnow(proxy));
            leans = std::max(leans, std::acos(std::min(GC::BodyUp(proxy).y, 1.0f)));

            // Down the first run and on into the second without a stop.
            guest = Skier(serial, static_cast<u16>(15 * serial), 7, 2);
            guest.WakeAt = guest.Since + 25;
            LookAhead::Act next;
            next.At = guest.WakeAt;
            next.From = LookAhead::Came::Run;
            next.After = guest;
            next.After.Where = 8;
            next.After.Destination = 3;
            next.After.Since = guest.WakeAt;
            next.After.WakeAt = guest.WakeAt + 25;
            for (f64 now = 1'001.0; now < 1'050.0; now += 0.05)
            {
                const bool second = now >= 1'025.0;
                ASSERT_TRUE(GC::MapGuest(second ? next.After : guest, world, now, 0.0f, proxy, second ? GC::Passage{ LookAhead::Came::Run, nullptr } : GC::Passage{ LookAhead::Came::Other, &next }));
                skiing = std::max(skiing, OffTheSnow(proxy));
            }
        }
        EXPECT_LT(standing, 0.02f);
        EXPECT_LT(skiing, 0.05f);
        EXPECT_LT(leans, 0.2f) << "nobody who waits stands square on a hillside";
    }

    // A run ends with a swing to one side, not with a turn on the spot, and in the place and the
    // way its skier then stands.
    TEST(GuestCrowd, NobodySpinsRoundAtTheEndOfARun)
    {
        const GC::ProxyWorld world = Hillside();
        f32 fastest = 0.0f;
        for (u64 serial = 1; serial <= 60; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(15 * serial), 8, 3);
            guest.WakeAt = guest.Since + 25;
            const GC::Passage passage{ LookAhead::Came::Other, nullptr };
            GC::Proxy last, proxy;
            constexpr f64 frame = 1.0 / 60.0;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'015.0, 0.0f, last, passage));
            for (f64 now = 1'015.0 + frame; now < 1'025.0; now += frame)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, passage));
                const glm::vec3 way = proxy.Position - last.Position;
                fastest = std::max(fastest, std::abs(std::remainder(proxy.Yaw - last.Yaw, 6.2831853f)) / static_cast<f32>(frame));
                if (glm::length(way) > 0.5f * static_cast<f32>(frame))
                    ASSERT_LT(std::abs(std::remainder(std::atan2(way.x, way.z) - proxy.Yaw, 6.2831853f)), 1.75f) << "never backwards, " << 1'025.0 - now << " s before the end";
                last = proxy;
            }
            guest.Act = G::Activity::Deciding;
            guest.Where = 3;
            guest.Since = 1'025;
            guest.WakeAt = 1'100;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'025.0, 0.0f, proxy));
            EXPECT_LT(glm::distance(proxy.Position, last.Position), 0.1f);
            EXPECT_LT(std::abs(std::remainder(proxy.Yaw - last.Yaw, 6.2831853f)), 0.05f) << "it stands as it stopped";
        }
        EXPECT_LT(fastest, 3.0f) << "radians a second: a stop with a swing, 80 degrees in half a second";
    }

    // By a station people stand up to 13 m from its node, on a slope that is more along the run. Where
    // such a place began to count in their line, 29 m from the run's end, they jumped by 40 cm.
    TEST(GuestCrowd, NobodyJumpsWhereAPlaceFarFromTheNodeBeginsToCount)
    {
        for (const bool shortRun : { false, true })
        {
            GC::ProxyWorld world = Hillside();
            if (shortRun)
            {
                auto& path = world.Runs.at(8);
                path.Points.SetNum(12); // 59 m of it: one place begins to count before the other ends
                path.Along.SetNum(12);
                path.HalfWidth.SetNum(12);
                path.CrossGrade.SetNum(12);
                path.Length = path.Along.Last();
                path.Direction = GC::DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
                world.Nodes.at(3) = path.Points.Last();
            }
            LiftBoarding::Area elsewhere; // any at all: then people stand in the wider ring
            elsewhere.Origin = { 1.0e6f, 1.0e6f };
            for (const u64 node : { u64{ 2 }, u64{ 3 } })
            {
                GC::Surroundings station;
                station.Areas.Add(elsewhere);
                world.Places.emplace(node, std::move(station));
            }
            world.Watching = false; // nobody is brought nearer first
            world.TickSeconds = 0.0;
            constexpr f64 frame = 1.0 / 60.0;
            for (u64 serial = 1; serial <= 80; ++serial)
            {
                SCOPED_TRACE(std::format("guest {}, {} m", serial, world.Runs.at(8).Length));
                G::Guest guest = Skier(serial, static_cast<u16>(12 * serial), 8, 3);
                guest.WakeAt = guest.Since + static_cast<u64>(world.Runs.at(8).Length / 6.0f);
                GC::Proxy last;
                ASSERT_TRUE(GC::MapGuest(guest, world, 1'000.0, 0.0f, last));
                f32 before = 0.0f;
                for (f64 now = 1'000.0 + frame; now < static_cast<f64>(guest.WakeAt); now += frame)
                {
                    GC::Proxy proxy;
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                    const f32 step = glm::distance(proxy.Position, last.Position);
                    ASSERT_LT(step, before + 0.06f) << now << " s";
                    before = step;
                    last = proxy;
                }
            }
        }
    }

    // Skis three centimetres under the snow are gone, and the ground is not the flat strip a run is
    // known as: only the tips of people's skis stuck out of it.
    TEST(GuestCrowd, OnUnevenGroundNoSkiGoesUnderTheSnow)
    {
        const auto height = [](glm::vec2 at)
        { return 300.0f - 0.25f * at.y + 0.30f * std::sin(at.x * 0.9f) * std::cos(at.y * 0.7f) + 0.06f * std::sin(at.y * 2.3f); };
        const GC::GroundHeight ground = [&](glm::vec2 at) -> std::optional<f32>
        { return height(at); };
        f32 before = 0.0f;
        for (u32 i = 0; i < 400; ++i)
        {
            GC::Proxy proxy;
            const glm::vec2 at(0.37f * static_cast<f32>(i), 0.53f * static_cast<f32>(i));
            proxy.Position = { at.x, 300.0f - 0.25f * at.y, at.y }; // the strip
            proxy.Ground = glm::normalize(glm::vec3(0.0f, 1.0f, 0.25f));
            proxy.Yaw = 0.7f * static_cast<f32>(i);
            proxy.Upright = i % 2 ? 1.0f : 0.0f;
            proxy.Snow = 1.0f;
            const auto lowest = [&]
            {
                const auto member = GC::ToMember(proxy, 1, glm::vec3(0.0f), GC::BodyClips{}, nullptr);
                f32 low = 1.0f, high = -1.0f;
                for (const f32 end : { -0.88f, 0.0f, 0.95f })
                {
                    const glm::vec3 point(member.Transform * glm::vec4(0.0f, 0.0f, end, 1.0f));
                    low = std::min(low, point.y - height({ point.x, point.z }));
                    high = std::max(high, point.y - height({ point.x, point.z }));
                }
                return std::pair{ low, high };
            };
            before = std::min(before, lowest().first);
            GC::FollowGround(ground, 1.0f, proxy);
            const auto [low, high] = lowest();
            EXPECT_GT(low, -0.035f) << i;
            EXPECT_LT(high, 0.40f) << i;
            GC::Proxy seated = proxy;
            seated.Snow = 0.0f;
            seated.Position.y += 1.0f;
            const f32 stays = seated.Position.y;
            GC::FollowGround(ground, 1.0f, seated);
            EXPECT_FLOAT_EQ(seated.Position.y, stays) << "in a chair or on a deck";
        }
        EXPECT_LT(before, -0.2f) << "control: on the strip they were under it";
    }

    // Whoever crossed the edge of a station's levelled ground at 3 m/s tipped by 6 degrees from one picture
    // to the next, and more at an angle to it, to the side; and who only stood beside a bank hung in the air.
    TEST(GuestCrowd, NobodyTipsOverAnEdgeInOnePicture)
    {
        // Up a slope of 40 %, level for 4 m, and a bank a metre high at 45 degrees.
        const GC::GroundHeight ground = [](glm::vec2 at) -> std::optional<f32>
        { return 100.0f + (at.y < 0.0f ? 0.4f * at.y : 0.0f) + std::clamp(at.y - 4.0f, 0.0f, 1.0f); };
        f32 fastest = 0.0f, lowest = 1.0f, highest = 0.0f;
        for (const f32 way : { 0.0f, 0.5f, 1.0f })                // the way over the edge
            for (const f32 turned : { 0.0f, 0.6f, 1.57f, 3.14f }) // and where they face
            {
                std::optional<GC::Proxy> last;
                for (i32 i = -80; i <= 120; ++i)
                {
                    GC::Proxy proxy;
                    const f32 metres = 0.1f * static_cast<f32>(i); // 3 m/s, 30 pictures a second
                    proxy.Position = { metres * std::sin(way), 0.0f, metres * std::cos(way) };
                    proxy.Position.y = *ground({ proxy.Position.x, proxy.Position.z });
                    proxy.Yaw = way + turned;
                    proxy.Snow = 1.0f;
                    GC::FollowGround(ground, 1.0f, proxy);
                    if (last)
                    {
                        fastest = std::max(fastest, glm::distance(proxy.Ground, last->Ground));
                        EXPECT_LT(std::abs(proxy.Position.y - last->Position.y), 0.12f) << way << " " << turned << " " << i;
                    }
                    last = proxy;
                    const glm::vec2 ahead(std::sin(proxy.Yaw), std::cos(proxy.Yaw));
                    const f32 rise = -(proxy.Ground.x * ahead.x + proxy.Ground.z * ahead.y) / proxy.Ground.y;
                    EXPECT_LT(proxy.Position.y - *ground({ proxy.Position.x, proxy.Position.z }), 0.30f) << way << " " << turned << " " << i;
                    f32 nearest = 1.0f;
                    for (const f32 end : { -0.9f, -0.6f, -0.3f, 0.0f, 0.3f, 0.6f, 0.9f })
                    {
                        const f32 over = proxy.Position.y + rise * end - *ground(glm::vec2(proxy.Position.x, proxy.Position.z) + end * ahead);
                        lowest = std::min(lowest, over);
                        nearest = std::min(nearest, over);
                    }
                    highest = std::max(highest, nearest);
                }
            }
        EXPECT_LT(fastest, 0.08f) << "140 degrees a second";
        EXPECT_GT(lowest, -0.25f) << "the boots and the ends share what a stiff ski cannot follow";
        EXPECT_LT(highest, 0.01f) << "nor do they fly: something of them touches";
    }

    namespace
    {
        // Level runs one after the other: metres and direction of each, from node 1 on, numbered from 7.
        GC::ProxyWorld InARow(std::initializer_list<std::pair<f32, f32>> runs)
        {
            GC::ProxyWorld world;
            world.Watching = true;
            world.TickSeconds = 60.0;
            glm::vec3 at(0.0f, 50.0f, 0.0f);
            u64 id = 7, node = 1;
            world.Nodes.emplace(node, at);
            for (const auto& [length, yaw] : runs)
            {
                GC::Path path;
                const i32 steps = std::max(static_cast<i32>(length / 5.0f), 1);
                for (i32 i = 0; i <= steps; ++i)
                {
                    const f32 along = length * static_cast<f32>(i) / static_cast<f32>(steps);
                    path.Points.Add(at + along * glm::vec3(std::sin(yaw), 0.0f, std::cos(yaw)));
                    path.Along.Add(along);
                    path.HalfWidth.Add(12.0f);
                    path.CrossGrade.Add(0.0f);
                }
                path.Length = length;
                path.From = node;
                path.To = ++node;
                at = path.Points.Last();
                world.Nodes.emplace(node, at);
                path.Direction = GC::DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
                world.Runs.emplace(id++, std::move(path));
            }
            GC::FindWays(world);
            return world;
        }
    } // namespace

    // Where one run goes on in another round a corner everybody snapped round at one spot, 24 degrees
    // in a tenth of a second.
    TEST(GuestCrowd, NobodySnapsRoundWhereTwoRunsMeetInABend)
    {
        const GC::ProxyWorld world = InARow({ { 90.0f, 0.0f }, { 90.0f, 0.42f } });
        constexpr f64 frame = 1.0 / 60.0;
        for (u64 serial = 1; serial <= 30; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(30 * serial), 7, 2);
            guest.WakeAt = guest.Since + 13;
            LookAhead::Act next;
            next.At = guest.WakeAt;
            next.From = LookAhead::Came::Run;
            next.By.Run = 7;
            next.After = guest;
            next.After.Where = 8;
            next.After.Destination = 3;
            next.After.Since = guest.WakeAt;
            next.After.WakeAt = guest.WakeAt + 13;
            GC::Proxy last;
            bool any = false;
            f32 turned = 0.0f;
            for (f64 now = 1'010.0; now < 1'016.0; now += frame)
            {
                const bool second = now >= static_cast<f64>(next.At);
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(second ? next.After : guest, world, now, 0.0f, proxy,
                                         second ? GC::Passage{ LookAhead::Came::Run, nullptr, next.By } : GC::Passage{ LookAhead::Came::Other, &next }));
                if (any)
                {
                    const f32 turn = std::remainder(proxy.Yaw - last.Yaw, 6.2831853f);
                    turned += turn;
                    ASSERT_LT(std::abs(turn) / static_cast<f32>(frame), 2.6f) << now << " s";
                    ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.25f) << now << " s";
                }
                any = true;
                last = proxy;
            }
        }
    }

    // The trail tool lays runs of a few metres before a station, and the clock gives each a second. People
    // were hurled over them at 14 m/s and stopped dead: now they stop where the real run ends.
    TEST(GuestCrowd, OverARunOfASecondBeforeAQueuePeopleStand)
    {
        const GC::ProxyWorld world = InARow({ { 90.0f, 0.0f }, { 7.0f, 0.3f }, { 1.0f, 0.3f } });
        for (u64 serial = 1; serial <= 30; ++serial)
        {
            SCOPED_TRACE(serial);
            G::Guest guest = Skier(serial, static_cast<u16>(30 * serial), 7, 2);
            guest.WakeAt = guest.Since + 14;
            const auto brief = [&](u64 run, u64 since)
            {
                LookAhead::Act act;
                act.At = since;
                act.From = LookAhead::Came::Run;
                act.By = { run - 1, 0, 7 };
                act.After = guest;
                act.After.Where = run;
                act.After.Destination = run - 5;
                act.After.Since = since;
                act.After.WakeAt = since + 1;
                return act;
            };
            const LookAhead::Act first = brief(8, guest.WakeAt), second = brief(9, guest.WakeAt + 1);
            constexpr f64 frame = 1.0 / 60.0;
            GC::Proxy last;
            f32 before = 0.0f;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'005.0, 0.0f, last, { LookAhead::Came::Other, &first }));
            for (f64 now = 1'005.0 + frame; now < 1'016.0; now += frame)
            {
                GC::Proxy proxy;
                if (now < static_cast<f64>(first.At))
                    ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, { LookAhead::Came::Other, &first }));
                else if (now < static_cast<f64>(second.At))
                    ASSERT_TRUE(GC::MapGuest(first.After, world, now, 0.0f, proxy, { LookAhead::Came::Run, &second, first.By }));
                else
                    ASSERT_TRUE(GC::MapGuest(second.After, world, now, 0.0f, proxy, { LookAhead::Came::Run, nullptr, second.By }));
                const f32 pace = glm::distance(proxy.Position, last.Position) / static_cast<f32>(frame);
                ASSERT_LT(pace, 12.0f) << now << " s";
                if (before > 0.0f)
                    ASSERT_GT(pace, before - 0.5f) << now << " s: it brakes, and does not stop dead";
                if (now > static_cast<f64>(first.At) + frame)
                    ASSERT_LT(pace, 0.01f) << now << " s";
                before = pace;
                last = proxy;
            }
        }
    }

    // The trail tool makes a run of its own between two points a metre apart. Who skis through
    // passes both ends by the same metre or more, also along the run: it goes on all the same.
    TEST(GuestCrowd, AStretchShorterThanThePlacesAtItsEndsIsSkiedForwards)
    {
        for (const f32 length : { 1.0f, 3.0f, 10.0f })
        {
            GC::ProxyWorld world;
            world.Watching = true;
            world.TickSeconds = 60.0;
            for (const u64 run : { 7ull, 8ull })
            {
                GC::Path path;
                const f32 start = run == 7 ? 0.0f : length;
                path.Points.Add({ 0.0f, 10.0f, start });
                path.Points.Add({ 0.0f, 10.0f, start + (run == 7 ? length : 50.0f) });
                path.HalfWidth.Add(6.0f);
                path.HalfWidth.Add(6.0f);
                path.Along.Add(0.0f);
                path.Along.Add(path.Points[1].z - start);
                path.Length = path.Along.Last();
                path.From = run == 7 ? 1 : 2;
                path.To = run == 7 ? 2 : 3;
                world.Runs.emplace(run, std::move(path));
            }
            world.Nodes.emplace(1, glm::vec3(0.0f, 10.0f, 0.0f));
            world.Nodes.emplace(2, glm::vec3(0.0f, 10.0f, length));
            world.Nodes.emplace(3, glm::vec3(0.0f, 10.0f, length + 50.0f));
            f32 furthest = 0.0f;
            for (u64 serial = 1; serial <= 60; ++serial)
            {
                SCOPED_TRACE(std::to_string(length) + " m, guest " + std::to_string(serial));
                G::Guest guest = Skier(serial, 500, 7, 2);
                guest.WakeAt = guest.Since + 1;
                LookAhead::Act next;
                next.At = guest.WakeAt;
                next.After = Skier(serial, 500, 8, 3);
                next.After.Since = guest.WakeAt;
                next.After.WakeAt = guest.WakeAt + 10;
                GC::Passage passage{ LookAhead::Came::Run, &next };
                GC::Proxy proxy, last;
                ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since), 0.0f, last, passage));
                furthest = std::max(furthest, std::abs(last.Position.z));
                for (u32 i = 0; i <= 60; ++i)
                {
                    ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since) + i / 60.0, 0.0f, proxy, passage));
                    ASSERT_GE(proxy.Position.z, last.Position.z - 1e-3f) << i;
                    last = proxy;
                }
                GC::Proxy on;
                ASSERT_TRUE(GC::MapGuest(next.After, world, static_cast<f64>(next.At), 0.0f, on, { LookAhead::Came::Run, nullptr }));
                EXPECT_LT(glm::distance(on.Position, last.Position), 1e-2f) << "and the next run begins there";
            }
            EXPECT_GT(furthest, 1.0f) << "control: the place is a metre along the run";
        }
    }

    // In an outer lane a corner of the run is metres away: it is skied round, not jumped.
    TEST(GuestCrowd, NobodyJumpsAtACornerOfARun)
    {
        GC::ProxyWorld world;
        GC::Path path;
        for (const glm::vec3 point : { glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, 10.0f, 50.0f), glm::vec3(50.0f, 10.0f, 50.0f) })
        {
            path.Along.Add(path.Points.IsEmpty() ? 0.0f : path.Along.Last() + glm::distance(path.Points.Last(), point));
            path.Points.Add(point);
            path.HalfWidth.Add(15.0f);
        }
        path.Length = path.Along.Last();
        path.Direction = GC::DirectionsOf({ path.Points.GetData(), static_cast<sizet>(path.Points.Num()) });
        world.Runs.emplace(7, std::move(path));
        for (const i8 lateral : { i8{ -127 }, i8{ 127 } })
        {
            G::Guest guest = Skier(5, 900, 7, 2);
            guest.Lateral = lateral;
            GC::Proxy proxy, last;
            ASSERT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since), 0.0f, last));
            f32 most = 0.0f;
            for (f64 now = static_cast<f64>(guest.Since); now <= static_cast<f64>(guest.WakeAt); now += 1.0 / 60.0)
            {
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                most = std::max(most, glm::distance(proxy.Position, last.Position));
                last = proxy;
            }
            EXPECT_GT(most, 0.01f) << "control: it skis";
            EXPECT_LT(most, 0.1f) << "100 m in 100 s";
        }
    }

    // At the watch speed what a guest does next becomes known a tick or two before it does it,
    // in the middle of a long run. If that is another run it does not stop, and that must not
    // move it on the run it is on.
    TEST(GuestCrowd, AGuestWhoSkisOnIsWhereItWasWhenThatBecomesKnown)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2, 1'500.0f);
        world.TickSeconds = 60.0;
        world.Watching = true;
        world.Runs.at(7).From = 1;
        world.Runs.at(7).To = 2;
        auto onward = OneRun(8, 2, 3, 600.0f).Runs.at(8);
        for (auto& point : onward.Points)
            point += glm::vec3(0.0f, -100.0f, 1'500.0f);
        onward.From = 2;
        onward.To = 3;
        world.Runs.emplace(8, onward);
        world.Nodes.emplace(3, glm::vec3(0.0f, -100.0f, 2'100.0f));
        G::Guest guest = Skier(21, 700, 7, 2);
        guest.WakeAt = 1'300;
        LookAhead::Act next;
        next.At = guest.WakeAt;
        next.From = LookAhead::Came::Run;
        next.After = guest;
        next.After.Where = 8;
        next.After.Destination = 3;
        next.After.Since = guest.WakeAt;
        next.After.WakeAt = guest.WakeAt + 100;
        const GC::Passage unknown{ LookAhead::Came::Lift, nullptr };
        const GC::Passage known{ LookAhead::Came::Lift, &next };
        GC::Proxy last, proxy;
        for (const f64 left : { 120.0, 60.0, 31.0 })
        {
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'300.0 - left, 0.0f, last, unknown));
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'300.0 - left, 0.0f, proxy, known));
            EXPECT_LT(glm::distance(last.Position, proxy.Position), 1e-3f) << left << " s before the end";
        }
        // And it is at the junction in its second, without a step on the way.
        for (f64 now = 1'200.0; now <= 1'300.0; now += 1.0 / 60.0)
        {
            ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy, known));
            if (now > 1'200.0)
                ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.3f) << now;
            last = proxy;
        }
        ASSERT_TRUE(GC::MapGuest(next.After, world, 1'300.0, 0.0f, proxy, { LookAhead::Came::Run, nullptr }));
        EXPECT_LT(glm::distance(proxy.Position, last.Position), 0.3f);
        // It crosses the junction at a skier's pace: 1,503 m in 300 s, on both sides of it.
        for (const f64 before : { 1.0 / 60.0, 0.5 })
        {
            GC::Proxy here, there;
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'300.0 - before, 0.0f, here, known));
            ASSERT_TRUE(GC::MapGuest(guest, world, 1'300.0, 0.0f, there, known));
            EXPECT_GT(glm::distance(here.Position, there.Position), 3.0f * static_cast<f32>(before));
            const GC::Passage came{ LookAhead::Came::Run, nullptr };
            ASSERT_TRUE(GC::MapGuest(next.After, world, 1'300.0, 0.0f, here, came));
            ASSERT_TRUE(GC::MapGuest(next.After, world, 1'300.0 + before, 0.0f, there, came));
            EXPECT_GT(glm::distance(here.Position, there.Position), 3.0f * static_cast<f32>(before));
        }
        // Control: a guest who stops there is somewhere else shortly before.
        GC::Proxy stops;
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'296.0, 0.0f, proxy, known));
        ASSERT_TRUE(GC::MapGuest(guest, world, 1'296.0, 0.0f, stops, unknown));
        EXPECT_GT(glm::distance(proxy.Position, stops.Position), 1.0f);
    }

    // At the watch speed a guest is done with looking round when it sets off, and begins
    // nothing in the middle when it comes.
    TEST(GuestCrowd, WhoDecidesSetsOffFromStandingAtTheWatchSpeed)
    {
        GC::ProxyWorld world = OneRun(7, 1, 2);
        world.TickSeconds = 60.0;
        world.Watching = true;
        u32 busy = 0;
        for (u64 serial = 1; serial <= 60; ++serial)
        {
            G::Guest guest = Skier(serial, 500, 7, 2);
            guest.Act = G::Activity::Deciding;
            guest.Where = 1;
            guest.WakeAt = guest.Since + 25;
            for (const f64 now : { 1'000.0, 1'025.0 - 1e-3 })
            {
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, now, static_cast<f32>(serial), proxy));
                EXPECT_TRUE(proxy.Pose == GC::Clip::Queue || std::abs(std::remainder(proxy.Hold, proxy.Pose == GC::Clip::AtEase ? 1.0f / static_cast<f32>(LiftBoarding::kWays) : 0.5f)) < 0.01f) << "guest " << serial << " at " << now;
            }
            for (f64 now = 1'000.0; now < 1'025.0; now += 1.0)
            {
                GC::Proxy proxy;
                ASSERT_TRUE(GC::MapGuest(guest, world, now, 0.0f, proxy));
                busy += proxy.Pose != GC::Clip::Queue && proxy.Pose != GC::Clip::AtEase;
            }
        }
        EXPECT_GT(busy, 100u) << "control: they do something in between";
    }

    // Two who shared a carrier are handed back in the same second and may both set off at
    // once: each from its own side of the way out, at any speed.
    TEST(GuestCrowd, TwoWhoRodeTogetherSetOffBesideEachOther)
    {
        Lifts::Machine machine;
        machine.CarrierCapacity = 2;
        machine.RopeSpeedMm = 3'000;
        for (const bool aerial : { false, true })
        {
            machine.Aerial = aerial;
            for (const bool watching : { false, true })
            {
                SCOPED_TRACE(std::string(aerial ? "double chair" : "T-bar") + (watching ? ", watched" : ""));
                GC::ProxyWorld world = OneRun(7, 1, 2);
                world.TickSeconds = 60.0;
                world.Watching = watching;
                world.Runs.at(7).From = 1;
                world.Runs.at(7).To = 2;
                auto& line = world.Cableways.Lines[50];
                line.Lift = 9;
                line.Machine = machine;
                line.Top = LiftBoarding::PlanSummit(machine, 1.5f);
                line.Stations[1].Origin = world.Nodes.at(1);
                world.Cableways.Records.emplace(9, 50);
                world.Lifts[9].From = 2;
                world.Lifts[9].To = 1;
                auto& place = world.Places[1];
                place.Record = 50;
                place.End = 1;
                place.ByLift = true;
                const auto start = [&](u64 serial)
                {
                    G::Guest guest = Skier(serial, 500, 7, 2);
                    guest.Recent = { 9, 0 };
                    GC::Passage passage;
                    passage.From = LookAhead::Came::Lift;
                    GC::Proxy proxy;
                    EXPECT_TRUE(GC::MapGuest(guest, world, static_cast<f64>(guest.Since), 0.0f, proxy, passage));
                    return proxy.Position;
                };
                // The right seat's rider has the lower number: it is the seat that counts.
                world.Cableways.Seats[Lifts::kGuestRiderBit | 4] = { 9, 1, 1'000.0 };
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 0, 1'000.0 };
                const glm::vec3 right = start(4);
                const glm::vec3 left = start(6);
                EXPECT_NEAR(glm::distance(right, left), 0.92f, 0.03f);
                const auto own = line.Stations[1].PointAt(LiftBoarding::ClearPlace(line.Top, 2, 1), line.Yaw);
                EXPECT_LT(glm::distance(right, own), 0.05f) << "where the lift's way out left it";

                // A save loaded at this moment: nobody saw them ride, and still they are two.
                KestrelGuestsComponent guests;
                for (const u64 serial : { 4u, 6u })
                {
                    guests.Present.Add(Skier(serial, 500, 7, 2));
                    guests.Present.Last().Recent = { 9, 0 };
                }
                // With them somebody who joins that lift's queue again in the same second.
                guests.Present.EmplaceAt(1, Skier(5, 500, 9, 0));
                guests.Present[1].Act = G::Activity::WithLift;
                guests.Present[1].Recent = { 9, 0 };
                world.Cableways.Seats.clear();
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_NEAR(glm::distance(start(4), start(6)), 0.92f, 0.03f);
                EXPECT_FALSE(world.Cableways.Seats.contains(Lifts::kGuestRiderBit | 5)) << "it came off no lift just now";
                // A seat from an earlier ride on the same lift says nothing about this one.
                world.Cableways.Seats.clear();
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 1, 800.0 };
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_NEAR(glm::distance(start(4), start(6)), 0.92f, 0.03f);
                EXPECT_NEAR(world.Cableways.Seats.at(Lifts::kGuestRiderBit | 6).Delivery, 1'000.0, 1e-6) << "it got one of this ride";
                // One seat is known: the other gets the one that is left.
                world.Cableways.Seats.clear();
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 0, 1'000.0 };
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_LT(glm::distance(start(4), right), 1e-3f);
                // A lift that hands back more than one carrier's people at once: nobody in another's place.
                auto many = guests;
                for (const u64 serial : { 8ull, 10ull, 12ull })
                {
                    many.Present.Add(Skier(serial, 500, 7, 2));
                    many.Present.Last().Recent = { 9, 0 };
                }
                world.Cableways.Seats.clear();
                GC::RecallSeats(many, 1'000, world);
                for (const u64 a : { 4ull, 6ull, 8ull, 10ull, 12ull })
                    for (const u64 b : { 4ull, 6ull, 8ull, 10ull, 12ull })
                        if (a < b)
                            EXPECT_GT(glm::distance(start(a), start(b)), 0.3f) << a << " and " << b;
                // Seats somebody did see stay.
                world.Cableways.Seats[Lifts::kGuestRiderBit | 4] = { 9, 1, 1'000.0 };
                world.Cableways.Seats[Lifts::kGuestRiderBit | 6] = { 9, 0, 1'000.0 };
                GC::RecallSeats(guests, 1'000, world);
                EXPECT_LT(glm::distance(start(4), right), 1e-3f);
            }
        }
    }

    // Who is not where the picture would have it, because an order changed that, goes there
    // no faster than `reach`; and with none, in a pause, it does not move at all.
    TEST(GuestCrowd, ReachIsHowFarAnybodyMovesAndNoneIsNowhere)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        auto& guests = Guests::Ensure(*scene);
        guests.Present.Add(Skier(1, 500, 7, 2));
        const GC::ProxyWorld world = OneRun(7, 1, 2);
        std::array<GC::BodyClips, GC::kMaxBodies> clips{};
        for (auto& body : clips)
            body.Duration.fill(1.0f);
        const auto build = [&](const GC::Frame& previous, f64 now, f32 reach)
        {
            GC::Frame frame;
            EXPECT_EQ(GC::BuildMembers(*scene, world, now, 0.3f, clips, previous, frame, reach), 1u);
            return frame;
        };
        const auto only = [](GC::Frame& frame) -> InstanceData&
        {
            for (auto& members : frame.Members)
            {
                if (members.Num() > 0)
                    return members[0];
            }
            ADD_FAILURE() << "nobody is drawn";
            frame.Members[0].Add({});
            return frame.Members[0][0];
        };
        auto there = build({}, 1'050.0, -1.0f);
        const glm::vec3 place = glm::vec3(only(there).Transform[3]);
        auto astray = there;
        only(astray).Transform[3].x += 5.0f;
        only(astray).Custom = 0.125f;
        const auto was = only(astray);

        auto held = build(astray, 1'050.0, 0.0f);
        EXPECT_TRUE(Same(only(held).Transform, was.Transform));
        EXPECT_TRUE(Same(only(held).PrevTransform, was.Transform)) << "and leaves no motion behind";
        EXPECT_FLOAT_EQ(only(held).Custom, 0.125f) << "nor does its pose change";
        auto walking = build(astray, 1'050.0, 0.29f);
        EXPECT_NEAR(glm::distance(glm::vec3(only(walking).Transform[3]), glm::vec3(was.Transform[3])), 0.29f, 1e-4f);
        auto cut = build(astray, 1'050.0, -1.0f);
        EXPECT_LT(glm::distance(glm::vec3(only(cut).Transform[3]), place), 1e-4f);
    }

    // The clips the mapping plays are in every body, held ones long enough to hold.
    TEST(GuestCrowd, EveryBodyHasEveryClip)
    {
        const auto& motion = GuestMotion::Active();
        ASSERT_FALSE(motion.Bodies.empty());
        for (const auto& body : motion.Bodies)
        {
            SCOPED_TRACE(body.Model);
            std::ifstream input(ProjectDirectory() / "Assets" / body.Model);
            const auto document = nlohmann::json::parse(input);
            for (const std::string& name : motion.Sets[body.Set].Clips)
            {
                const auto& animations = document.at("animations");
                EXPECT_TRUE(std::any_of(animations.begin(), animations.end(), [&](const auto& clip)
                                        { return clip.at("name").template get<std::string>() == name; }))
                    << name;
            }
        }
    }

    TEST(GuestCrowd, AMemberCarriesItsClipPhaseIdentityAndLastTransform)
    {
        GC::BodyClips clips;
        clips.Index.fill(-1);
        clips.Duration.fill(1.0f);
        clips.Index[static_cast<u32>(GC::Clip::Chair)] = 11;
        clips.Duration[static_cast<u32>(GC::Clip::Chair)] = 2.0f;
        GC::Proxy proxy;
        proxy.Position = { 110.0f, 5.0f, 20.0f };
        proxy.Yaw = 1.5707963f;
        proxy.Pose = GC::Clip::Chair;
        proxy.Seconds = 5.0f;
        const glm::mat4 last = glm::mat4(2.0f);
        const auto member = GC::ToMember(proxy, 42, { 100.0f, 0.0f, 0.0f }, clips, &last);
        EXPECT_EQ(member.StableID, 42u);
        EXPECT_EQ(member.GetCrowdClipIndex(), 11);
        EXPECT_NEAR(member.Custom, 0.5f, 1e-5f) << "5 s into a 2 s loop";
        EXPECT_TRUE(Same(member.PrevTransform, last));
        EXPECT_NEAR(member.Transform[3].x, 10.0f, 1e-4f) << "rebased";
        const glm::vec3 forward = glm::vec3(member.Transform * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));
        EXPECT_NEAR(forward.x, 1.0f, 1e-4f) << "the model's +Z turned by the yaw";

        // On a slope of one in one the skis point down it and the body stands on them.
        proxy.Ground = glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f));
        const auto tilted = GC::ToMember(proxy, 42, glm::vec3(0.0f), clips, nullptr);
        const glm::vec3 downhill = glm::vec3(tilted.Transform[2]);
        EXPECT_NEAR(glm::dot(downhill, glm::normalize(glm::vec3(1.0f, -1.0f, 0.0f))), 1.0f, 1e-5f);
        EXPECT_NEAR(glm::dot(glm::vec3(tilted.Transform[1]), proxy.Ground), 1.0f, 1e-5f);
        // Turned across that slope they still go the way the skier goes, seen from above.
        proxy.Yaw = 0.7f;
        const glm::vec3 across = glm::vec3(GC::ToMember(proxy, 42, glm::vec3(0.0f), clips, nullptr).Transform[2]);
        EXPECT_NEAR(std::atan2(across.x, across.z), 0.7f, 1e-5f);
        EXPECT_NEAR(glm::dot(across, proxy.Ground), 0.0f, 1e-5f);
        const glm::mat4 expected = glm::transpose(glm::inverse(tilted.Transform));
        for (glm::length_t column = 0; column < 4; ++column)
            for (glm::length_t row = 0; row < 4; ++row)
                EXPECT_NEAR(tilted.Normal[column][row], expected[column][row], 1e-3f);

        proxy.Ground = { 0.0f, 1.0f, 0.0f };
        proxy.Hold = 0.95f;
        const auto held = GC::ToMember(proxy, 42, glm::vec3(0.0f), clips, nullptr);
        EXPECT_FLOAT_EQ(held.Custom, 0.95f);
        EXPECT_TRUE(Same(held.PrevTransform, held.Transform)) << "a new member has no motion";
    }

    // A film (docs/guides/play-and-film.md) has no Application, no window and no
    // real time: the module's frame hook then presents by the step it is given.
    TEST(GuestCrowd, AHostThatStepsTimeItselfIsPresentedWithNoWindow)
    {
        const auto fixture = LoadDocument("cp1-guests.json");
        const auto configuration = LoadDocument("cp1-guests-ladder.json").at("configurations").at(0);
        auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
        scene->OnUpdateRuntime(Timestep{ kFixedStep });
        const auto digest = StateDigest::Compute(*scene);
        const auto* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);

        ASSERT_FALSE(GameModuleHost::IsHostTimeFixed());
        module->PresentFrame(*scene, kFixedStep);
        EXPECT_FALSE(scene->FindEntityByName("Kestrel Guest Crowd")) << "a headless host presents nothing";
        {
            const GameModuleHost::ScopedFixedHostTime fixed;
            EXPECT_TRUE(GameModuleHost::IsHostTimeFixed());
            module->PresentFrame(*scene, kFixedStep);
        }
        EXPECT_FALSE(GameModuleHost::IsHostTimeFixed());
        EXPECT_TRUE(scene->FindEntityByName("Kestrel Guest Crowd"));
        EXPECT_TRUE(scene->FindEntityByName("Lift carriers"));
        EXPECT_EQ(StateDigest::Compute(*scene), digest) << "presenting changes no simulation state";
    }

    // The owner's picture of 31 December 2026: a guest on the way from the top station to a hut on the slope below stood
    // in the snow to the knees. It walked the straight line between the two, wherever the ground went.
    static void ExpectWalksOverToAHut(f32 heading)
    {
        OpeningResort resort(OfferedWinters(1).front(), 1, 4'000'000);
        Scene& scene = *resort.Valley;
        const auto tow = LiftTool::FindBuilt(scene, resort.Tows[0]);
        ASSERT_TRUE(tow);
        const auto top = PisteNetwork::Find(scene)->GetNodes().at(tow->Top).Position;
        const glm::vec2 station(static_cast<f32>(top.X) / 100.0f, static_cast<f32>(top.Z) / 100.0f);
        // Where the ground leaves the straight line furthest, of the places round the station that take a hut.
        const auto bulge = [&](glm::vec2 at)
        {
            const f32 from = Construction::GroundHeight(scene, station).value(), to = Construction::GroundHeight(scene, at).value();
            f32 most = 0.0f;
            for (const f32 share : { 0.25f, 0.5f, 0.75f })
                most = std::max(most, std::abs(Construction::GroundHeight(scene, glm::mix(station, at, share)).value() - glm::mix(from, to, share)));
            return most;
        };
        std::optional<Construction::PlacementCommand> hut;
        f32 most = 0.0f;
        for (u32 i = 0; i < 24; ++i)
        {
            for (const f32 metres : { 45.0f, 70.0f })
            {
                const f32 angle = 0.2618f * static_cast<f32>(i);
                const glm::vec2 at = station + metres * glm::vec2(std::sin(angle), std::cos(angle));
                auto command = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, at.x, at.y, heading);
                const auto quote = Construction::QuotePlacement(scene, command);
                if (!quote.Verdict.Accepted || bulge(at) <= most)
                    continue;
                most = bulge(at);
                command.QuotedCost = quote.Cost;
                command.Uses = quote.Required;
                hut = command;
            }
        }
        ASSERT_TRUE(hut);
        ASSERT_GT(most, 2.0f) << "control: further from the snow than the crowd corrects anywhere else";
        ASSERT_NO_THROW(resort.Apply(Construction::kPlace, *hut));

        G::Guest guest = Skier(1, 500, 0, 0);
        guest.Act = G::Activity::Resting;
        guest.Home = guest.Where = tow->Top;
        guest.Day.Facility = Construction::Find(scene)->Records.Last().Id;
        // Its break begins at the clock's second: at the watch speed at once, else with the tick after the decision.
        guest.Since = Clock::Now(scene) - (Clock::LooksAhead(*Clock::Find(scene)) ? 0u : 60u);
        guest.WakeAt = guest.Since + G::Tuning::kBreak;
        auto& guests = G::Ensure(scene);
        guests.Present.Reset();
        guests.Present.Add(guest);
        auto& pacing = Clock::Find(scene)->Pacing;
        pacing.Speed = 0;
        const Construction::Record house = Construction::Find(scene)->Records.Last();
        // How far a place is from the house's walls, as they stand turned; below 0 inside them.
        const auto fromWall = [&](const glm::vec3& at)
        {
            const f32 c = std::cos(heading), s = std::sin(heading);
            const glm::vec2 way(at.x - house.Center.x, at.z - house.Center.z);
            const glm::vec2 out = glm::abs(glm::vec2(way.x * c - way.y * s, way.x * s + way.y * c)) - 0.5f * glm::vec2(house.Size.x, house.Size.z);
            return std::max(out.x, out.y);
        };
        f32 nearest = std::numeric_limits<f32>::max();
        u32 seen = 0;
        for (u64 second = 0; second < 60; ++second)
        {
            pacing.OwedMicroseconds = second * 1'000'000;
            GC::Present(scene, 0.0f, false);
            for (const auto& body : GC::Members(scene))
            {
                for (const auto& member : body)
                {
                    if (member.StableID != 1)
                        continue;
                    const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    const f32 snow = Construction::GroundHeight(scene, { at.x, at.z }).value();
                    // The skis lie across the edge of the hut's level ground: a little over the snow there, or a hand deep in its edge.
                    EXPECT_LT(at.y, snow + 0.4f) << second << " s";
                    EXPECT_GT(at.y, snow - 0.2f) << second << " s: metres over the snow, " << glm::distance(glm::vec2(at.x, at.z), station) << " m from the station";
                    EXPECT_GT(fromWall(at), -0.1f) << second << " s: inside the wall";
                    nearest = std::min(nearest, fromWall(at));
                    ++seen;
                }
            }
        }
        EXPECT_GT(seen, 20u) << "it is seen on its way";
        EXPECT_LT(nearest, 2.0f) << "and goes as far as the wall";
    }

    TEST(GuestCrowd, WhoWalksOverToAHutStandsOnTheSnowAllTheWay)
    {
        for (const f32 degrees : { 0.0f, 45.0f, 105.0f })
        {
            SCOPED_TRACE(degrees);
            ExpectWalksOverToAHut(glm::radians(degrees));
        }
    }

    // The 1k rung of the guest fixture at 12:30, when guests ski, queue, ride and rest.
    TEST(GuestCrowd, EveryGuestOnTheSnowIsOneMemberAndPresentingChangesNoState)
    {
        const auto fixture = LoadDocument("cp1-guests.json");
        auto configuration = LoadDocument("cp1-guests-ladder.json").at("configurations").at(0);
        configuration["data"]["restaurant"] = 1u;
        auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
        while (Clock::Now(*scene) < 12 * 3'600 + 1'800)
            scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        const auto* guests = G::Find(*scene);
        ASSERT_NE(guests, nullptr);
        const auto census = G::CensusOf(*guests);
        ASSERT_GT(census.Skiing, 0u);
        ASSERT_GT(census.WithLifts, 0u);
        ASSERT_GT(census.Resting, 0u) << "the restaurant is open";

        const auto digest = StateDigest::Compute(*scene);
        const u64 revision = guests->Revision;
        GC::Present(*scene, kFixedStep, false);
        const auto first = GC::Members(*scene);
        std::vector<std::pair<u64, glm::mat4>> before;
        for (const auto& members : first)
            for (const auto& member : members)
                before.emplace_back(member.StableID, member.Transform);
        GC::Present(*scene, kFixedStep, false);
        EXPECT_EQ(StateDigest::Compute(*scene), digest) << "presenting changes no simulation state";
        EXPECT_EQ(guests->Revision, revision);

        // KESTREL guest crowd owners cast shadows into every CSM cascade: #2086's
        // interim 0-1 limit ended with the GPU crowd shadow path (#2085).
        u32 crowdOwners = 0;
        for (const auto entity : scene->GetAllEntitiesWith<CrowdAnimationComponent>())
        {
            const auto& crowdAnim = scene->GetAllEntitiesWith<CrowdAnimationComponent>().get<CrowdAnimationComponent>(entity);
            EXPECT_EQ(crowdAnim.m_ShadowCascadeMask, 0xFu);
            ++crowdOwners;
        }
        EXPECT_EQ(crowdOwners, GC::BodyCount());

        // Every guest outdoors is drawn, once, with its serial as its identity.
        const auto members = GC::Members(*scene);
        std::set<u64> ids;
        sizet drawn = 0;
        for (const auto& body : members)
        {
            drawn += body.size();
            for (sizet i = 0; i < body.size(); ++i)
            {
                EXPECT_LT(body[i].StableID, InstancedMeshComponent::AssetStableIDNamespace);
                EXPECT_NE(body[i].StableID, 0u);
                if (i > 0)
                    EXPECT_LT(body[i - 1].StableID, body[i].StableID) << "sorted, so last frame's member is found by a walk";
                EXPECT_TRUE(ids.insert(body[i].StableID).second);
                EXPECT_GE(body[i].GetCrowdClipIndex(), -1);
                EXPECT_GE(body[i].Custom, 0.0f);
                EXPECT_LT(body[i].Custom, 1.0f);
            }
        }
        // Whoever rests is seen walking over to the hut and back (#2209).
        EXPECT_GE(drawn, census.Present - census.Resting);
        EXPECT_LE(drawn, census.Present);
        for (const auto& guest : guests->Present)
        {
            if (guest.Act != Guests::Activity::Departed && guest.Act != Guests::Activity::Resting)
                EXPECT_TRUE(ids.contains(guest.Id & ~Lifts::kGuestRiderBit)) << guest.Id;
        }
        for (const auto& [id, transform] : before)
        {
            for (const auto& body : members)
            {
                const auto it = std::lower_bound(body.begin(), body.end(), id, [](const InstanceData& m, u64 v)
                                                 { return m.StableID < v; });
                if (it != body.end() && it->StableID == id)
                    EXPECT_TRUE(Same(it->PrevTransform, transform)) << "last frame's transform, for motion vectors";
            }
        }

        // No two guests stand in one place: riders who share a carrier sit side by
        // side, and a queue's rows are one guest each.
        {
            std::set<std::tuple<i64, i64, i64>> places;
            u32 counted = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                {
                    const glm::vec3 at(member.Transform[3]);
                    const auto key = std::make_tuple(std::llround(at.x * 100.0f), std::llround(at.y * 100.0f), std::llround(at.z * 100.0f));
                    EXPECT_TRUE(places.insert(key).second) << "two members at " << at.x << ", " << at.y << ", " << at.z;
                    ++counted;
                }
            EXPECT_GT(counted, 0u);
        }

        // Pausing keeps the part of a tick the clock owes, so the crowd does not
        // step back; between steps the crowd moves at the player's speed.
        {
            auto& pacing = Clock::Find(*scene)->Pacing;
            const auto saved = pacing;
            pacing.OwedMicroseconds = 30'000'000;
            pacing.Speed = 0;
            EXPECT_DOUBLE_EQ(GC::PresentationSeconds(*scene), static_cast<f64>(Clock::Now(*scene)) + 30.0) << "paused";

            // Start the glide at the owed instant: an earlier frame carried the
            // crowd a whole tick, and a new base ahead of the old one keeps what
            // was shown. A base that moved back is shown as it is.
            pacing.OwedMicroseconds = 59'000'000;
            GC::Present(*scene, 0.0f, false);
            pacing.OwedMicroseconds = 30'000'000;
            pacing.Speed = 1;
            GC::Present(*scene, 0.0f, false);
            std::vector<glm::vec3> before;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    before.emplace_back(member.Transform[3]);
            GC::Present(*scene, 0.25f, false); // no simulation step in between
            u32 moved = 0;
            sizet i = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < before.size() && glm::distance(before[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++moved;
            EXPECT_GT(moved, 0u) << "skiers glide between steps";

            // Pausing on a frame with no step keeps them where they glided to.
            std::vector<glm::vec3> glided;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    glided.emplace_back(member.Transform[3]);
            pacing.Speed = 0;
            GC::Present(*scene, 0.25f, false);
            i = 0;
            u32 jumped = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < glided.size() && glm::distance(glided[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++jumped;
            EXPECT_EQ(jumped, 0u) << "a pause freezes the crowd; it does not step back";

            // A step that credits less than the frames already carried (the
            // player slowed down between them) keeps the instant shown: the
            // crowd does not step back to the new base.
            pacing.Speed = 1;
            pacing.OwedMicroseconds = 0;
            GC::Present(*scene, 0.0f, false); // a fresh base at the tick
            const u64 rate = Clock::RateOf(*Clock::Find(*scene), 1);
            ASSERT_GT(rate, 0u);
            GC::Present(*scene, static_cast<f32>(30.0 / static_cast<f64>(rate)), false); // carries 30 simulated seconds
            std::vector<glm::vec3> carried;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    carried.emplace_back(member.Transform[3]);
            pacing.OwedMicroseconds = 1'000'000; // the step credits one simulated second
            GC::Present(*scene, 0.0f, false);
            i = 0;
            u32 back = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < carried.size() && glm::distance(carried[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++back;
            EXPECT_EQ(back, 0u) << "a slower step keeps what the crowd has shown";

            // Control: a base that moves back (a load, a reset) is shown as it is.
            pacing.OwedMicroseconds = 0;
            GC::Present(*scene, 0.0f, false);
            i = 0;
            u32 reset = 0;
            for (const auto& body : GC::Members(*scene))
                for (const auto& member : body)
                    if (i < carried.size() && glm::distance(carried[i++], glm::vec3(member.Transform[3])) > 1e-3f)
                        ++reset;
            EXPECT_GT(reset, 0u) << "a base moved back is not held at the old instant";
            pacing = saved;
            GC::Present(*scene, 0.0f, false); // settle on the restored clock before the rebase check
        }

        // A host that drives the clock (a trace, a film with a pace_level) runs a world whose own
        // speed is 0: its people move their legs, and between steps nobody runs ahead of the clock.
        {
            auto& clock = *Clock::Find(*scene);
            const auto pacing = clock.Pacing;
            const auto rate = clock.Rate;
            const auto shown = [&scene]
            {
                std::vector<std::pair<f32, glm::vec3>> all;
                for (const auto& body : GC::Members(*scene))
                    for (const auto& member : body)
                        all.emplace_back(member.Custom, member.Transform[3]);
                return all;
            };
            const auto differ = [](const auto& a, const auto& b)
            {
                std::pair<u32, u32> count{ 0, a.size() == b.size() ? 0u : 1u };
                for (sizet i = 0; i < std::min(a.size(), b.size()); ++i)
                {
                    count.first += std::abs(a[i].first - b[i].first) > 1e-4f ? 1u : 0u;
                    count.second += glm::distance(a[i].second, b[i].second) > 1e-3f ? 1u : 0u;
                }
                return count;
            };
            clock.Pacing.Speed = 0;
            GC::Present(*scene, 0.0f, false);
            const auto held = shown();
            GC::Present(*scene, 0.1f, false);
            EXPECT_EQ(differ(held, shown()).first, 0u) << "the control: a paused world";
            clock.Rate.DrivePace = kDriveLevelPace;
            clock.Rate.DriveLevel = 1;
            GC::Present(*scene, 0.1f, false);
            const auto driven = differ(held, shown());
            EXPECT_GT(driven.first, 0u) << "the clips play";
            EXPECT_EQ(driven.second, 0u) << "no step, no way";
            clock.Pacing = pacing;
            clock.Rate = rate;
            GC::Present(*scene, 0.0f, false);
        }

        // A world-origin rebase moves last frame's members with the world: the
        // next frame's motion is the guests' own, not the 2 km shift.
        // No real time passes (the fixture's clock runs at 3,600x, so one frame
        // could carry a skier a whole tick): only the rebase can move anyone.
        scene->RebaseOrigin({ 2'000.0f, 0.0f, -1'500.0f });
        GC::Present(*scene, 0.0f, false);
        for (const auto& body : GC::Members(*scene))
            for (const auto& member : body)
                EXPECT_LT(glm::distance(glm::vec3(member.Transform[3]), glm::vec3(member.PrevTransform[3])), 5.0f)
                    << "guest " << member.StableID << " moved by the rebase";

        // Each skier is on its run: within its corridor's half width of the centre line.
        GC::ProxyWorld world;
        GC::Refresh(*scene, world);
        const f64 now = GC::PresentationSeconds(*scene);
        u32 checked = 0;
        for (const auto& guest : guests->Present)
        {
            GC::Proxy proxy;
            if (guest.Act != G::Activity::Skiing || !GC::MapGuest(guest, world, now, 0.0f, proxy))
                continue;
            const auto& path = world.Runs.at(guest.Where);
            // The first and last stretch join it to where people stand by the stations.
            const auto apart = [&](const glm::vec3& end)
            { return glm::distance(glm::vec2(proxy.Position.x, proxy.Position.z), glm::vec2(end.x, end.z)); };
            if (apart(path.Points[0]) < 40.0f || apart(path.Points.Last()) < 40.0f)
                continue;
            f32 nearest = 1e9f;
            for (i32 i = 1; i < path.Points.Num(); ++i)
            {
                const glm::vec2 a(path.Points[i - 1].x, path.Points[i - 1].z), b(path.Points[i].x, path.Points[i].z);
                const glm::vec2 p(proxy.Position.x, proxy.Position.z);
                const f32 f = std::clamp(glm::dot(p - a, b - a) / std::max(glm::dot(b - a, b - a), 1e-6f), 0.0f, 1.0f);
                nearest = std::min(nearest, glm::distance(p, a + f * (b - a)));
            }
            EXPECT_LE(nearest, 15.0f + 0.5f) << "guest " << guest.Id << " on run " << guest.Where;
            ++checked;
        }
        EXPECT_GT(checked, 0u);
    }
} // namespace Kestrel::Tests
