// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Findings 4, 9, 12, 15 and 18 of the playtest of 2027-01-01: whoever waits, queues, rests or has a lesson stands in no
// building, no lift and on no road, coaches never drive through each other, and a class neither skis into a lift nor slides.

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelOpeningResort.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Arrival/KestrelValleyPlaces.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/KestrelModule.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Presentation/SkiClass.h"
#include "Kestrel/Presentation/ValleyVisuals.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Asset/Interchange/MeshImporterRegistry.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        // A copy of the owner's save of that playtest, if it is there and this build reads it.
        Ref<Scene> OwnersSave(const char* name)
        {
            const auto source = RepositoryRoot() / "build-cached/review/evidence-0101" / name;
            SaveGameHeader header;
            if (!std::filesystem::exists(source) || !SaveGameFile::ReadHeader(source, header) || header.GameModuleSaveVersion < kOldestSaveVersion || header.GameModuleSaveVersion > kSaveVersion)
                return nullptr;
            const auto copy = FreshTempDir("owner-save-copy-0101") / name;
            std::filesystem::copy_file(source, copy, std::filesystem::copy_options::overwrite_existing);
            std::vector<u8> bytes;
            if (!SaveGameFile::ReadPayload(copy, bytes))
                return nullptr;
            ResetWaterSystems();
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            if (!SaveGameSerializer::RestoreSceneState(*scene, bytes))
                return nullptr;
            Clock::Ensure(*scene).StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
        }

        void AdvanceTo(Scene& scene, u64 when)
        {
            if (Clock::Now(scene) >= when)
                return;
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }));
            for (u32 i = 0; i < 400'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), when);
        }

        // A box on the ground, turned.
        struct Box
        {
            std::string Name;
            LiftBoarding::Area Ground;
        };

        // What is built, from the construction records and the lifts' plans alone, not from what the crowd keeps off.
        std::vector<Box> Built(const Scene& scene)
        {
            std::vector<Box> boxes;
            const auto* site = Construction::Find(scene);
            for (const auto& record : site->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building)
                    continue;
                const glm::vec2 half = 0.5f * glm::vec2(record.Size.x, record.Size.z);
                boxes.push_back({ std::format("{} {}", record.Definition.ToView().substr(17), record.Id),
                                  { { record.Center.x, record.Center.z }, { std::sin(record.TargetHeight), std::cos(record.TargetHeight) }, { -half.x, -half.y, half.x, half.y } } });
            }
            for (const auto& [id, line] : GuestCrowd::LiftFrame(scene)->Lines)
            {
                const glm::vec2 ahead(std::sin(line.Yaw), std::cos(line.Yaw));
                const auto& foot = line.Stations[0].Origin;
                const auto& top = line.Stations[1].Origin;
                boxes.push_back({ std::format("valley station {}", id), { { foot.x, foot.z }, ahead, line.Bottom.Footprint } });
                boxes.push_back({ std::format("top station {}", id), { { top.x, top.z }, ahead, line.Top.Footprint } });
            }
            return boxes;
        }

        // What a model has standing between knee and head, seen from above: its walls, posts, machines and fences, and
        // what they enclose. From the model's own triangles.
        class Plan
        {
          public:
            static const Plan& Of(const std::string& file)
            {
                static std::map<std::string, Plan> s_Plans;
                const auto [plan, fresh] = s_Plans.try_emplace(file);
                if (fresh)
                    plan->second.Read(file);
                return plan->second;
            }
            [[nodiscard]] bool Has(glm::vec2 at) const
            {
                const i32 x = static_cast<i32>(std::floor(at.x / kCell)) + kHalf, z = static_cast<i32>(std::floor(at.y / kCell)) + kHalf;
                return x >= 0 && z >= 0 && x < 2 * kHalf && z < 2 * kHalf && Solid[static_cast<sizet>(z * 2 * kHalf + x)];
            }
            u32 Count = 0;

          private:
            static constexpr f32 kCell = 0.2f;
            static constexpr i32 kHalf = 100;
            std::vector<bool> Solid;

            void Read(const std::string& file)
            {
                Solid.assign(static_cast<sizet>(4 * kHalf * kHalf), false);
                const auto result = MeshImporterRegistry::Get().Import(ProjectDirectory() / "Assets/Models" / file);
                if (!result.Succeeded())
                {
                    ADD_FAILURE() << file << ": " << result.Error;
                    return;
                }
                const auto& vertices = result.Source->GetVertices();
                const auto& indices = result.Source->GetIndices();
                for (i32 i = 0; i + 2 < indices.Num(); i += 3)
                {
                    const glm::vec3 a = vertices[static_cast<i32>(indices[i])].Position, b = vertices[static_cast<i32>(indices[i + 1])].Position, c = vertices[static_cast<i32>(indices[i + 2])].Position;
                    if (std::max({ a.y, b.y, c.y }) < 0.6f || std::min({ a.y, b.y, c.y }) > 1.7f)
                        continue;
                    const i32 steps = std::max(1, static_cast<i32>(std::ceil(std::max({ glm::distance(a, b), glm::distance(b, c), glm::distance(c, a) }) / 0.1f)));
                    for (i32 u = 0; u <= steps; ++u)
                    {
                        for (i32 v = 0; u + v <= steps; ++v)
                        {
                            const glm::vec3 at = a + (b - a) * (static_cast<f32>(u) / static_cast<f32>(steps)) + (c - a) * (static_cast<f32>(v) / static_cast<f32>(steps));
                            const i32 x = static_cast<i32>(std::floor(at.x / kCell)) + kHalf, z = static_cast<i32>(std::floor(at.z / kCell)) + kHalf;
                            if (at.y >= 0.6f && at.y <= 1.7f && x >= 0 && z >= 0 && x < 2 * kHalf && z < 2 * kHalf)
                                Solid[static_cast<sizet>(z * 2 * kHalf + x)] = true;
                        }
                    }
                }
                // What cannot be got to from outside is inside.
                std::vector<bool> outside(Solid.size(), false);
                std::vector<i32> open{ 0 };
                outside[0] = true;
                while (!open.empty())
                {
                    const i32 here = open.back(), x = here % (2 * kHalf), z = here / (2 * kHalf);
                    open.pop_back();
                    for (const auto& [dx, dz] : { std::pair{ 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } })
                    {
                        const i32 nx = x + dx, nz = z + dz, next = nz * 2 * kHalf + nx;
                        if (nx < 0 || nz < 0 || nx >= 2 * kHalf || nz >= 2 * kHalf || outside[static_cast<sizet>(next)] || Solid[static_cast<sizet>(next)])
                            continue;
                        outside[static_cast<sizet>(next)] = true;
                        open.push_back(next);
                    }
                }
                outside.flip();
                Solid = std::move(outside);
                Count = static_cast<u32>(std::ranges::count(Solid, true));
            }
        };

        // A model where it stands.
        struct Thing
        {
            std::string Name;
            const Plan* Shape = nullptr;
            glm::vec2 At{ 0.0f };
            f32 Yaw = 0.0f;
            [[nodiscard]] bool Has(glm::vec2 world) const
            {
                const glm::vec2 way = world - At;
                return Shape->Has({ way.x * std::cos(Yaw) - way.y * std::sin(Yaw), way.x * std::sin(Yaw) + way.y * std::cos(Yaw) });
            }
        };

        // Every model that stands in the resort: what the player built, the lifts' stations and, in the valley, the village.
        std::vector<Thing> Standing(const Scene& scene)
        {
            static const std::map<std::string_view, std::string> kFiles{
                { "ticket_office", "Buildings/TicketOffice/TicketOffice.gltf" }, { "ski_school", "Buildings/SkiSchool/SkiSchool.gltf" }, { "restaurant", "Buildings/Restaurant/Restaurant.gltf" }, { "parking", "Buildings/Parking/Parking.gltf" }, { "hut", "Buildings/Hut/Hut.gltf" }, { "first_aid_hut", "Buildings/FirstAidHut/FirstAidHut.gltf" }, { "groomer_depot", "Buildings/GroomerDepot/GroomerDepot.gltf" }, { "reservoir", "Buildings/PumpHouse/PumpHouse.gltf" }
            };
            std::vector<Thing> things;
            for (const auto& record : Construction::Find(scene)->Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building)
                    continue;
                const std::string_view kind = record.Definition.ToView().substr(17);
                if (const auto file = kFiles.find(kind); file != kFiles.end())
                    things.push_back({ std::format("{} {}", kind, record.Id), &Plan::Of(file->second), { record.Center.x, record.Center.z }, record.TargetHeight });
            }
            for (const auto& [id, line] : GuestCrowd::LiftFrame(scene)->Lines)
            {
                const auto kind = line.Bottom.Type;
                const std::string type = kind == LiftBoarding::Kind::RopeTow ? "RopeTow" : kind == LiftBoarding::Kind::TBar ? "TBar"
                                                                                       : line.Machine.CarrierCapacity > 1   ? "DoubleChair"
                                                                                                                            : "SingleChair";
                for (i32 end = 0; end < 2; ++end)
                {
                    const std::string part = type == "RopeTow" ? (end == 0 ? "Drive" : "Return") : end == 0 ? "ValleyStation"
                                                                                                            : "TopStation";
                    things.push_back({ std::format("station {} of {}", end, id), &Plan::Of(std::format("Lifts/{0}/{0}{1}.gltf", type, part)), { line.Stations[end].Origin.x, line.Stations[end].Origin.z }, line.Yaw });
                }
            }
            ValleyVisuals::World valley;
            ValleyVisuals::Refresh(scene, valley);
            if (valley.Valley)
            {
                using namespace Arrival::Places;
                const auto metres = [](PisteNetwork::Point at)
                { return 0.01f * glm::vec2(static_cast<f32>(at.X), static_cast<f32>(at.Z)); };
                const auto inn = std::ranges::min_element(kHouses, {}, [&](const House& each)
                                                          { return glm::distance(metres(each.At), metres(kGate)); });
                constexpr std::array kModels{ "Buildings/Farmhouse/FarmhouseLog.gltf", "Buildings/Farmhouse/FarmhouseRendered.gltf", "Buildings/Farmhouse/FarmhouseBarn.gltf" };
                for (auto house = kHouses.begin(); house != kHouses.end(); ++house)
                {
                    const auto number = static_cast<sizet>(house - kHouses.begin());
                    things.push_back({ std::format("village house {}", number), &Plan::Of(house == inn ? "Buildings/Gasthof/Gasthof.gltf" : kModels[number % 3]), metres(house->At), 0.001f * static_cast<f32>(house->Yaw) });
                }
                things.push_back({ "church", &Plan::Of("Buildings/Church/Church.gltf"), metres(kChurch.At), 0.001f * static_cast<f32>(kChurch.Yaw) });
            }
            return things;
        }

        // Metres from the middle of the village's road, as it is given in Places.
        f32 FromRoad(glm::vec2 at)
        {
            f32 least = std::numeric_limits<f32>::max();
            const auto& road = Arrival::Places::kRoad;
            for (sizet i = 1; i < road.size(); ++i)
            {
                const glm::vec2 a = 0.01f * glm::vec2(static_cast<f32>(road[i - 1].X), static_cast<f32>(road[i - 1].Z)), b = 0.01f * glm::vec2(static_cast<f32>(road[i].X), static_cast<f32>(road[i].Z));
                least = std::min(least, glm::distance(at, glm::mix(a, b, std::clamp(glm::dot(at - a, b - a) / glm::dot(b - a, b - a), 0.0f, 1.0f))));
            }
            return least;
        }

        // `people` at every lift at once, each where its queue has a place for it.
        struct Lineup
        {
            u32 InThings = 0, OnRoad = 0, Touching = 0, Folded = 0, Loose = 0;
            f32 Nearest = 100.0f;
            std::map<std::string, u32> Where;
        };
        Lineup LineUp(const Scene& scene, u32 people)
        {
            Lineup out;
            const auto things = Standing(scene);
            ValleyVisuals::World valley;
            ValleyVisuals::Refresh(scene, valley);
            std::vector<std::pair<glm::vec2, u64>> all;
            for (const auto& [id, line] : GuestCrowd::LiftFrame(scene)->Lines)
            {
                if (line.Bottom.Queue.Count < 2)
                    continue;
                out.Folded += line.Bottom.Head > 0;
                out.Loose += line.Bottom.Ends && people > line.Bottom.Holds + 1 ? people - line.Bottom.Holds - 1 : 0;
                for (u32 i = 0; i < people; ++i)
                {
                    const auto place = line.Stations[0].PointAt(LiftBoarding::QueuePlace(line.Bottom, i, static_cast<f32>(i), { LiftBoarding::Unit(i, 21), LiftBoarding::Unit(i, 22) }), line.Yaw);
                    const glm::vec2 at(place.x, place.z);
                    for (const auto& [other, whose] : all)
                    {
                        const f32 away = glm::distance(at, other);
                        out.Nearest = std::min(out.Nearest, away);
                        if (away < 0.4f)
                        {
                            ++out.Touching;
                            ++out.Where[std::format("lift {} person {} at {:.1f}, {:.1f} touches lift {}", id, i, at.x, at.y, whose)];
                        }
                    }
                    all.emplace_back(at, id);
                    for (const Thing& thing : things)
                    {
                        if (!thing.Has(at))
                            continue;
                        ++out.InThings;
                        ++out.Where[std::format("lift {} (kind {}, {} seats) {} in {}", id, static_cast<u32>(line.Bottom.Type), line.Bottom.Seats, i < 12 ? std::to_string(i) : "others", thing.Name)];
                    }
                    if (valley.Valley && FromRoad(at) < 3.0f)
                    {
                        ++out.OnRoad;
                        ++out.Where[std::format("lift {} on the road", id)];
                    }
                }
            }
            return out;
        }

        void CheckLineUps(const Scene& scene, const std::string& what)
        {
            for (const u32 people : { 10u, 100u, 300u })
            {
                SCOPED_TRACE(std::format("{}, {} people", what, people));
                const auto found = LineUp(scene, people);
                std::cout << "[LineUp] " << what << " " << people << ": in things " << found.InThings << ", road " << found.OnRoad << ", touching " << found.Touching << ", nearest "
                          << found.Nearest << " m, folded " << found.Folded << ", in groups " << found.Loose << "\n";
                for (const auto& [who, count] : found.Where)
                    std::cout << "    " << who << ": " << count << "\n";
                EXPECT_EQ(found.InThings, 0u);
                EXPECT_EQ(found.OnRoad, 0u);
                EXPECT_EQ(found.Touching, 0u);
            }
        }

        bool Overlap(const ValleyVisuals::Coach& a, const ValleyVisuals::Coach& b)
        {
            constexpr glm::vec2 kHalf{ 1.15f, 4.0f };
            const auto apart = [&](const ValleyVisuals::Coach& one, const ValleyVisuals::Coach& other)
            {
                const auto axes = [](f32 yaw)
                { return std::array{ glm::vec2(std::cos(yaw), -std::sin(yaw)), glm::vec2(std::sin(yaw), std::cos(yaw)) }; };
                const auto mine = axes(one.At.Yaw), theirs = axes(other.At.Yaw);
                const glm::vec2 between(other.At.Position.x - one.At.Position.x, other.At.Position.z - one.At.Position.z);
                for (i32 axis = 0; axis < 2; ++axis)
                {
                    const f32 reach = kHalf[axis] + kHalf.x * std::abs(glm::dot(mine[axis], theirs[0])) + kHalf.y * std::abs(glm::dot(mine[axis], theirs[1]));
                    if (std::abs(glm::dot(between, mine[axis])) > reach)
                        return true;
                }
                return false;
            };
            return !a.Hidden && !b.Hidden && !apart(a, b) && !apart(b, a);
        }

        struct Findings
        {
            std::map<std::string, u32> Inside; // who in what
            std::map<std::string, u32> Coaches;
            std::map<std::string, u32> Before; // who stands before a coach that is late
            u32 Missing = 0;                   // in a lift's queue and not drawn
            u32 Looked = 0, Queued = 0, Learning = 0, LongestQueue = 0;
            f32 LongestHeld = 0.0f;
        };

        // Plays `rounds` stretches of `watched` seconds at the watch speed, `between` seconds apart.
        void Watch(Scene& scene, u32 rounds, u64 between, f32 watched, Findings& out)
        {
            const char* map = std::getenv("OLO_KESTREL_STANDING_MAP");
            for (u32 round = 0; round < rounds; ++round)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, Clock::Now(scene) + between));
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
                std::map<std::pair<u64, u32>, std::pair<f32, f32>> held; // where a coach was and for how long
                for (f32 at = 0.0f; at < watched; at += 0.25f)
                {
                    scene.OnUpdateRuntime(Timestep{ 0.25f });
                    GuestCrowd::Present(scene, 0.25f, false);
                    const auto coaches = GuestCrowd::CoachFrame(scene);
                    for (sizet i = 0; i < coaches.size(); ++i)
                    {
                        auto& [along, since] = held.try_emplace({ coaches[i].Run, coaches[i].Index }, coaches[i].Along, at).first->second;
                        if (std::abs(along - coaches[i].Along) > 0.05f || coaches[i].Hidden || coaches[i].Door > 0.0f)
                            along = coaches[i].Along, since = at;
                        if (at - since > out.LongestHeld)
                            out.LongestHeld = at - since;
                        if (coaches[i].Late && !coaches[i].Hidden && at == std::floor(at))
                        {
                            const glm::vec3 nose = coaches[i].At.Position + 5.5f * glm::vec3(std::sin(coaches[i].At.Yaw), 0.0f, std::cos(coaches[i].At.Yaw));
                            for (const auto& body : GuestCrowd::Members(scene))
                            {
                                for (const auto& member : body)
                                {
                                    const glm::vec3 stands = scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                                    if (glm::distance(glm::vec2(stands.x, stands.z), glm::vec2(nose.x, nose.z)) > 3.5f)
                                        continue;
                                    const auto* guest = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | member.StableID);
                                    ++out.Before[std::format("{} {} at {:.1f}, {:.1f}: run {} no {} came {} at {:.0f} m", guest ? static_cast<i32>(guest->Act) : -1, member.StableID, stands.x, stands.z, coaches[i].Run % kSecondsPerDay / 60, coaches[i].Index, coaches[i].Came, coaches[i].Along)];
                                }
                            }
                            ++out.Before[std::format("late: run {} no {} came {} at {:.0f} m, now {}", coaches[i].Run % kSecondsPerDay / 60, coaches[i].Index, coaches[i].Came, coaches[i].Along, Clock::Now(scene) % kSecondsPerDay / 60)];
                        }
                        for (sizet j = i + 1; j < coaches.size(); ++j)
                        {
                            if (Overlap(coaches[i], coaches[j]))
                                ++out.Coaches[std::format("run {} no {} in run {} no {}", coaches[i].Run % kSecondsPerDay / 60, coaches[i].Index, coaches[j].Run % kSecondsPerDay / 60, coaches[j].Index)];
                        }
                    }
                }
                const auto boxes = Built(scene);
                const auto things = Standing(scene);
                std::set<u64> drawn;
                std::ofstream file;
                if (map)
                {
                    file.open(std::format("{}-{}.csv", map, round));
                    for (const auto& box : boxes)
                        file << std::format("box,{},{},{},{},{},{},{},{},{}\n", box.Name, box.Ground.Origin.x, box.Ground.Origin.y, box.Ground.Forward.x, box.Ground.Forward.y, box.Ground.Bounds.x, box.Ground.Bounds.y, box.Ground.Bounds.z, box.Ground.Bounds.w);
                    for (const auto& coach : GuestCrowd::CoachFrame(scene))
                        file << std::format("coach,{},{},{},{},{}\n", coach.Run % kSecondsPerDay / 60, coach.Index, coach.At.Position.x, coach.At.Position.z, coach.Late ? 1 : 0);
                }
                for (const auto& [id, line] : GuestCrowd::LiftFrame(scene)->Lines)
                    out.LongestQueue = std::max(out.LongestQueue, line.Queue);
                for (const auto& body : GuestCrowd::Members(scene))
                {
                    for (const auto& member : body)
                    {
                        const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member.Transform[3]));
                        const auto* guest = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | member.StableID);
                        if (!guest || guest->Act == Guests::Activity::Skiing)
                            continue;
                        ++out.Looked;
                        drawn.insert(Lifts::kGuestRiderBit | member.StableID);
                        const bool rides = guest->Act == Guests::Activity::WithLift;
                        out.Queued += rides;
                        out.Learning += guest->Act == Guests::Activity::Learning;
                        if (file.is_open())
                            file << std::format("guest,{},{},{},{}\n", member.StableID, at.x, at.z, static_cast<u32>(guest->Act));
                        for (const auto& thing : things)
                        {
                            // Riders get on and off inside a lift's station; everybody else has no business there.
                            if ((rides && thing.Name.find("station") != std::string::npos) || !thing.Has({ at.x, at.z }))
                                continue;
                            ++out.Inside[std::format("act {} about {} in {}", static_cast<u32>(guest->Act), static_cast<u32>(guest->About), thing.Name)];
                        }
                    }
                }
                for (const auto& lift : Lifts::Find(scene)->Operated)
                {
                    for (i32 i = static_cast<i32>(lift.QueueHead); i < lift.Queue.Num(); ++i)
                        out.Missing += (lift.Queue[i].Id & Lifts::kGuestRiderBit) != 0 && !drawn.contains(lift.Queue[i].Id);
                }
            }
        }

        void Report(const char* what, const Findings& found)
        {
            std::cout << "[KeepClear] " << what << ": looked=" << found.Looked << " with lifts=" << found.Queued << " learning=" << found.Learning << " longest queue=" << found.LongestQueue
                      << " queued but not drawn=" << found.Missing << " coach held=" << found.LongestHeld << " s\n";
            for (const auto& [who, count] : found.Inside)
                std::cout << "  inside: " << who << ": " << count << "\n";
            for (const auto& [who, count] : found.Before)
                std::cout << "  before a late coach: " << who << ": " << count << "\n";
            for (const auto& [who, count] : found.Coaches)
                std::cout << "  coaches: " << who << ": " << count << "\n";
        }
    } // namespace

    namespace LB = LiftBoarding;

    static LB::Valley ValleyOf(LB::Kind kind, u32 seats)
    {
        Lifts::Machine machine;
        machine.Aerial = kind == LB::Kind::Chair;
        machine.RopeSpeedMm = 2'000;
        machine.IntervalMs = 8'000;
        machine.CarrierCapacity = seats;
        return LB::PlanValley(machine, 1.5f);
    }

    static glm::vec2 QueuerAt(const LB::Valley& plan, u32 index)
    {
        const auto at = LB::QueuePlace(plan, index, static_cast<f32>(index), { LB::Unit(index, 21), LB::Unit(index, 22) }).At;
        return { at.x, at.z };
    }

    // A house anywhere behind a lift, turned any way, with a road far behind it: six hundred people stand in neither.
    TEST(KestrelPeopleKeepClear, AQueueOfAnyLengthBendsRoundAHouseAndEndsBeforeARoad)
    {
        const LB::KeepOut road{ { -300.0f, -150.0f }, { 300.0f, -150.0f }, 5.0f, false, false, true };
        u32 straight = 0, inTheHouse = 0;
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 1u }, { LB::Kind::Chair, 2u } })
        {
            for (const glm::vec2 middle : { glm::vec2(1000.0f, 0.0f), glm::vec2(3.0f, -22.0f), glm::vec2(-6.0f, -30.0f), glm::vec2(10.0f, -60.0f), glm::vec2(4.0f, -115.0f) })
            {
                for (const f32 turned : { 0.0f, 0.6f, 1.3f })
                {
                    SCOPED_TRACE(std::format("lift {} with {}, house at {}, {} turned {}", static_cast<u32>(kind), seats, middle.x, middle.y, turned));
                    const LB::Area house{ middle, { std::sin(turned), std::cos(turned) }, { -7.5f, -5.5f, 7.5f, 5.5f } };
                    const std::array around{ LB::Solid(house), road };
                    auto plan = ValleyOf(kind, seats);
                    const auto plain = plan;
                    LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, around);
                    straight += plan.Head == 0;
                    u32 inHouse = 0, onRoad = 0;
                    for (u32 i = 0; i < 600; ++i)
                    {
                        const glm::vec2 at = QueuerAt(plan, i);
                        inHouse += house.Contains(at);
                        onRoad += road.Contains(at);
                        inTheHouse += house.Contains(QueuerAt(plain, i));
                    }
                    EXPECT_EQ(inHouse, 0u);
                    EXPECT_EQ(onRoad, 0u);
                }
            }
        }
        EXPECT_GE(straight, 12u) << "control: where nothing is in the way the queue goes straight back";
        EXPECT_GT(inTheHouse, 500u) << "control: the houses are in its way";
    }

    // Two pistes that end at the station, one of them behind it: the queue goes where nobody skis in, if there is such a place.
    TEST(KestrelPeopleKeepClear, AQueueKeepsOffTheFootOfAPiste)
    {
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 2u } })
        {
            SCOPED_TRACE(static_cast<u32>(kind));
            // Its last twelve metres at the station, and what comes before them.
            const LB::KeepOut foot{ { -16.0f, -24.0f }, { 2.0f, -14.0f }, 9.0f, true, true, false }, piste{ { -120.0f, -82.0f }, { -16.0f, -24.0f }, 9.0f, false, true, false };
            const auto crossing = [&](std::span<const LB::KeepOut> better)
            {
                auto plan = ValleyOf(kind, seats);
                LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, std::span(&piste, 1), better);
                u32 on = 0;
                for (u32 i = 0; i < 200; ++i)
                    on += foot.Contains(QueuerAt(plan, i));
                return on;
            };
            EXPECT_GT(crossing({}), kind == LB::Kind::Chair ? 0u : 12u) << "control: otherwise it lies across it";
            EXPECT_LE(crossing(std::span(&foot, 1)), 8u);
        }
    }

    // The way into the queue goes round a house beside it.
    // Round a corner the innermost of four files has next to no way to go: nobody stands there, or in whoever is round it.
    TEST(KestrelPeopleKeepClear, NobodyStandsInAnotherWhereAQueueTurns)
    {
        u32 turned = 0, tight = 0, houses = 0;
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 1u }, { LB::Kind::Chair, 2u } })
        {
            for (u32 pattern = 0; pattern < 60; ++pattern)
            {
                SCOPED_TRACE(std::format("kind {} with {} seats, pattern {}", static_cast<u32>(kind), seats, pattern));
                auto plan = ValleyOf(kind, seats);
                std::vector<LB::KeepOut> around;
                // A dozen houses at random behind it, turned at random.
                for (u32 i = 0; i < 12; ++i)
                {
                    const auto any = [&](u64 salt)
                    { return LB::Unit(pattern * 100 + i, salt); };
                    const glm::vec2 at(60.0f * any(1) - 30.0f, -12.0f - 50.0f * any(2));
                    const f32 yaw = 3.14f * any(3), size = 2.0f + 3.0f * any(4);
                    around.push_back(LB::Solid({ at, { std::sin(yaw), std::cos(yaw) }, { -size, -1.5f * size, size, 1.5f * size } }));
                }
                LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, around);
                LB::WaitNearby(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, around);
                if (plan.CornerCount == 0)
                    continue;
                ++turned;
                tight += plan.Cramped;
                f32 least = 100.0f;
                std::vector<glm::vec2> all;
                for (u32 i = 0; i < plan.Holds; ++i)
                {
                    const glm::vec2 at = QueuerAt(plan, i);
                    for (const glm::vec2 other : all)
                        least = std::min(least, glm::distance(at, other));
                    all.push_back(at);
                    houses += std::ranges::any_of(around, [&](const LB::KeepOut& one)
                                                  { return one.Contains(at); });
                }
                EXPECT_GT(least, 0.4f);
            }
        }
        EXPECT_GT(turned, 60u) << "control";
        EXPECT_GT(tight, 5u) << "control";
        EXPECT_EQ(houses, 0u);
    }

    TEST(KestrelPeopleKeepClear, NobodyWalksToTheQueueThroughAHouse)
    {
        auto plan = ValleyOf(LB::Kind::TBar, 2);
        const LB::Area house{ { 14.0f, -14.0f }, { 0.0f, 1.0f }, { -5.0f, -5.0f, 5.0f, 5.0f } };
        const glm::vec2 from(26.0f, -14.0f), to = QueuerAt(plan, 40);
        const auto through = [&](const LB::Way& way)
        {
            u32 inside = 0;
            for (f32 at = 0.0f; at < way.Length(); at += 0.25f)
            {
                const auto here = way.At(at).At;
                inside += house.Contains({ here.x, here.z });
            }
            return inside;
        };
        EXPECT_GT(through(LB::WayToQueue(plan, from, to)), 10u) << "control: it is in the way";
        LB::KeepHouses(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, std::span(&house, 1));
        EXPECT_EQ(through(LB::WayToQueue(plan, from, to)), 0u);
    }

    // A hut with its middle there; nothing where the ground does not take it.
    static void BuildHut(Scene& scene, glm::vec2 at, bool& built)
    {
        built = false;
        auto command = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, at.x, at.y);
        const auto quote = Construction::QuotePlacement(scene, command);
        if (!quote.Verdict.Accepted)
            return;
        command.QuotedCost = quote.Cost;
        command.Uses = quote.Required;
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kPlace, command));
        built = true;
    }

    // The way of somebody who walks there, every quarter of a metre.
    static std::vector<glm::vec2> Walked(const Scene& scene, ValleyVisuals::World& valley, glm::vec2 from, glm::vec2 to)
    {
        const auto packed = [](glm::vec2 at)
        { return Arrival::Pack({ static_cast<i32>(at.x * 100.0f), static_cast<i32>(at.y * 100.0f) }); };
        Guests::Guest walker;
        walker.Act = Guests::Activity::Walking;
        walker.About = Guests::Errand::Home;
        walker.Where = packed(from);
        walker.Destination = packed(to);
        ValleyVisuals::LayWay(scene, valley, walker);
        std::vector<glm::vec2> points;
        if (const auto way = valley.Ways.find({ walker.Where, walker.Destination }); way != valley.Ways.end())
        {
            for (f32 along = 0.0f; along < way->second.Length(); along += 0.25f)
            {
                const glm::vec3 at = way->second.At(along).Position;
                points.push_back({ at.x, at.z });
            }
        }
        return points;
    }

    // Metres from the walls of the nearest building the player built; less than 0 in it.
    static f32 FromWalls(const Scene& scene, glm::vec2 at)
    {
        f32 nearest = 100.0f;
        for (const auto& record : Construction::Find(scene)->Records)
        {
            if (record.Kind != Construction::Kind::Building || !record.Present)
                continue;
            const glm::vec2 offset(at.x - record.Center.x, at.y - record.Center.z);
            const f32 c = std::cos(record.TargetHeight), s = std::sin(record.TargetHeight);
            const glm::vec2 local = glm::abs(glm::vec2(offset.x * c - offset.y * s, offset.x * s + offset.y * c)) - 0.5f * glm::vec2(record.Size.x, record.Size.z);
            nearest = std::min(nearest, std::max(local.x, local.y));
        }
        return nearest;
    }

    static glm::vec2 Towards(f32 angle)
    {
        return { std::sin(angle), std::cos(angle) };
    }

    // Two huts with less than a metre between them: whoever comes from any side to any other goes round both. And whoever goes
    // to a door, which is nearer to the wall than people pass it, goes round the house to get there.
    TEST(KestrelPeopleKeepClear, NobodyWalksThroughHousesThatStandCloseTogether)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 1, 50'000'000);
        auto& scene = *resort.Valley;
        GuestCrowd::Present(scene, 0.01f, false);
        const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
        std::optional<glm::vec2> middle;
        glm::vec2 first(0.0f), size(0.0f);
        for (f32 out = 60.0f; out < 400.0f && !middle; out += 20.0f)
        {
            for (f32 angle = 0.0f; angle < 6.2f && !middle; angle += 0.5f)
            {
                const glm::vec2 at = base + out * Towards(angle);
                bool built = false;
                ASSERT_NO_FATAL_FAILURE(BuildHut(scene, at, built));
                if (!built)
                    continue;
                const auto& hut = Construction::Find(scene)->Records.Last();
                first = at;
                size = { hut.Size.x, hut.Size.z };
                const glm::vec2 apart(hut.Size.x + 0.7f, 0.0f);
                ASSERT_NO_FATAL_FAILURE(BuildHut(scene, at + apart, built));
                if (built)
                    middle = at + 0.5f * apart;
            }
        }
        ASSERT_TRUE(middle) << "no ground takes two huts side by side";
        GuestCrowd::Present(scene, 0.01f, false);
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(scene, valley);
        u32 passed = 0;
        for (f32 angle = 0.0f; angle < 6.2f; angle += 0.26f)
        {
            const glm::vec2 from = *middle + 25.0f * Towards(angle), to = *middle - 25.0f * Towards(angle);
            const auto way = Walked(scene, valley, from, to);
            ASSERT_FALSE(way.empty());
            f32 nearest = 100.0f;
            for (const glm::vec2 at : way)
            {
                if (glm::distance(at, from) > 3.0f && glm::distance(at, to) > 3.0f)
                    nearest = std::min(nearest, FromWalls(scene, at));
            }
            // So far people walk beside the middle of their way.
            passed += nearest < 4.0f;
            EXPECT_GT(nearest, 1.9f) << "from " << glm::degrees(angle) << " degrees";
        }
        EXPECT_GT(passed, 10u) << "control: the huts are in the way";

        // To the wall on every side but the one between the two.
        for (const glm::vec2 door : { glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, -1.0f), glm::vec2(-1.0f, 0.0f) })
        {
            const glm::vec2 before = first + door * (0.5f * size + 1.5f);
            for (f32 angle = 0.0f; angle < 6.2f; angle += 0.26f)
            {
                for (const bool leaves : { false, true })
                {
                    const glm::vec2 away = *middle + 25.0f * Towards(angle);
                    const auto way = leaves ? Walked(scene, valley, before, away) : Walked(scene, valley, away, before);
                    ASSERT_FALSE(way.empty());
                    f32 nearest = 100.0f;
                    for (const glm::vec2 at : way)
                        nearest = std::min(nearest, FromWalls(scene, at));
                    EXPECT_GT(nearest, 0.5f) << (leaves ? "to " : "from ") << glm::degrees(angle) << " degrees, door " << door.x << ", " << door.y;
                }
            }
        }
    }

    // The same beside the houses of the village: the way round two huts does not lead through a third house.
    TEST(KestrelPeopleKeepClear, TheWayRoundTwoHousesLeadsThroughNoOther)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 1, 50'000'000);
        auto& scene = *resort.Valley;
        GuestCrowd::Present(scene, 0.01f, false);
        std::vector<glm::vec2> pairs;
        for (const auto& house : Arrival::Places::kHouses)
        {
            const glm::vec2 centre = 0.01f * glm::vec2(static_cast<f32>(house.At.X), static_cast<f32>(house.At.Z));
            bool done = false;
            for (f32 out = 10.0f; out < 20.0f && !done; out += 2.0f)
            {
                for (f32 angle = 0.0f; angle < 6.2f && !done; angle += 0.4f)
                {
                    const glm::vec2 at = centre + out * Towards(angle);
                    bool built = false;
                    ASSERT_NO_FATAL_FAILURE(BuildHut(scene, at, built));
                    if (!built)
                        continue;
                    const glm::vec2 apart(Construction::Find(scene)->Records.Last().Size.x + 0.7f, 0.0f);
                    for (const f32 side : { 1.0f, -1.0f })
                    {
                        if (done)
                            continue;
                        ASSERT_NO_FATAL_FAILURE(BuildHut(scene, at + side * apart, done));
                        if (done)
                            pairs.push_back(at + 0.5f * side * apart);
                    }
                }
            }
        }
        ASSERT_GT(pairs.size(), 3u) << "control: huts stand beside the village's houses";
        GuestCrowd::Present(scene, 0.01f, false);
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(scene, valley);
        const auto things = Standing(scene);
        u32 ways = 0;
        f64 slowest = 0.0;
        for (const glm::vec2 middle : pairs)
        {
            for (f32 angle = 0.0f; angle < 6.2f; angle += 0.26f)
            {
                const glm::vec2 from = middle + 30.0f * Towards(angle), to = middle - 30.0f * Towards(angle);
                // Nobody sets off in a house.
                if (std::ranges::any_of(things, [&](const Thing& thing)
                                        { return glm::distance(thing.At, from) < 13.0f || glm::distance(thing.At, to) < 13.0f; }))
                    continue;
                const auto begins = std::chrono::steady_clock::now();
                const auto way = Walked(scene, valley, from, to);
                slowest = std::max(slowest, std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begins).count());
                ASSERT_FALSE(way.empty());
                ++ways;
                std::map<std::string, u32> through;
                for (const glm::vec2 at : way)
                {
                    for (const Thing& thing : things)
                    {
                        if (thing.Has(at))
                            ++through[thing.Name];
                    }
                }
                for (const auto& [name, count] : through)
                    ADD_FAILURE() << "through " << name << " for " << 0.25f * static_cast<f32>(count) << " m, from " << from.x << ", " << from.y << " to " << to.x << ", " << to.y;
            }
        }
        std::cout << "[VillageWays] " << ways << " ways past " << pairs.size() << " pairs of huts, the slowest laid in " << slowest << " ms\n";
        EXPECT_GT(ways, 20u) << "control";
    }

    // A restaurant built where people queue already: they stand beside it from the next picture on.
    TEST(KestrelPeopleKeepClear, AHouseBuiltOnAQueueMovesTheQueue)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 2, 50'000'000);
        resort.AdvanceToFirstOpenDay();
        resort.AdvanceTo(resort.Day * kSecondsPerDay + 10 * 3'600);
        auto& scene = *resort.Valley;
        Findings before;
        ASSERT_NO_FATAL_FAILURE(Watch(scene, 1, 60, 2.0f, before));
        ASSERT_GT(before.LongestQueue, 20u) << "control: people queue";
        const auto& lines = GuestCrowd::LiftFrame(scene)->Lines;
        const auto& line = std::ranges::max_element(lines, {}, [](const auto& one)
                                                    { return one.second.Queue; })
                               ->second;
        // The nearest place on the queue that the building mode takes.
        bool built = false;
        for (f32 back = 14.0f; back < 50.0f && !built; back += 2.0f)
        {
            const auto at = line.Stations[0].PointAt(LB::QueuePlace(line.Bottom, 0, 2.5f * back, glm::vec2(0.5f)), line.Yaw);
            auto command = Construction::BuildingAt(ContentRef::FromId("kestrel.building.restaurant"), 0, at.x, at.z);
            const auto quote = Construction::QuotePlacement(scene, command);
            if (!quote.Verdict.Accepted)
                continue;
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            resort.Apply(Construction::kPlace, command);
            built = true;
        }
        ASSERT_TRUE(built) << "no ground on the queue takes a restaurant";
        Findings after;
        ASSERT_NO_FATAL_FAILURE(Watch(scene, 4, 600, 20.0f, after));
        Report("a restaurant on the queue", after);
        EXPECT_GT(after.Queued, 100u) << "control";
        EXPECT_TRUE(after.Inside.empty());
        EXPECT_TRUE(after.Coaches.empty());
    }

    // Lifts on three sides of a school: the class is on the fourth. With them on every side it stays inside.
    TEST(KestrelPeopleKeepClear, NoClassInALiftOrAHouse)
    {
        SkiSchool::School school;
        school.Id = 42;
        school.Center = { 0.0f, 3.5f, 0.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        const SkiClass::Ground ground = [](glm::vec2 at) -> std::optional<f32>
        { return -0.08f * at.x; };
        TArray<LB::KeepOut> around;
        around.Add(LB::Solid({ { 0.0f, 0.0f }, { 0.0f, 1.0f }, { -7.5f, -5.5f, 7.5f, 5.5f } }));
        for (const glm::vec2 foot : { glm::vec2(28.0f, 0.0f), glm::vec2(0.0f, 30.0f), glm::vec2(0.0f, -30.0f) })
            LB::AddKeepOuts(ValleyOf(LB::Kind::TBar, 2), foot, { 1.0f, 0.0f }, false, around);
        const auto meadow = SkiClass::LayOut(school, 24, { 40.0f, 40.0f }, ground, { around.GetData(), static_cast<sizet>(around.Num()) });
        u32 outside = 0;
        for (u32 place = 0; place < 24; ++place)
        {
            for (f32 t = 0.0f; t < 70.0f; t += 0.5f)
            {
                const auto pose = SkiClass::At(meadow, place, t);
                if (!pose)
                    break;
                ++outside;
                for (const auto& one : around)
                    ASSERT_FALSE(one.Contains({ pose->Position.x, pose->Position.z }, 0.5f)) << "pupil " << place << " at " << t;
            }
        }
        EXPECT_GT(outside, 1'000u) << "control: there is room for most of them";
        around.Add({ { 0.0f, 0.0f }, { 0.0f, 0.0f }, 120.0f, false, false, true });
        const auto none = SkiClass::LayOut(school, 24, { 40.0f, 40.0f }, ground, { around.GetData(), static_cast<sizet>(around.Num()) });
        EXPECT_FALSE(SkiClass::At(none, 0, 0.0f));
        EXPECT_FALSE(SkiClass::TeacherAt(none, 0));
    }

    // From its place by the lift to its lane, through the lesson and back: nobody is moved who does not ski or step.
    TEST(KestrelPeopleKeepClear, APupilStepsOrSkisWhereverItGoes)
    {
        GuestCrowd::ProxyWorld world;
        world.Watching = true;
        world.TickSeconds = 10.0;
        SkiSchool::School school;
        school.Id = 7;
        school.Center = { 100.0f, 53.5f, 200.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        world.Nodes.emplace(1, glm::vec3(100.0f, 50.0f, 240.0f));
        world.Buildings.Add({ { 100.0f, 200.0f }, { 0.0f, 1.0f }, { -7.5f, -5.5f, 7.5f, 5.5f } });
        world.Classes.Meadows.emplace(school.Id, SkiClass::LayOut(school, 24, { 100.0f, 240.0f }, [](glm::vec2 at) -> std::optional<f32>
                                                                  { return 60.0f - 0.1f * at.x; }));
        Guests::Guest guest;
        guest.Id = Lifts::kGuestRiderBit | 5;
        guest.Act = Guests::Activity::Learning;
        guest.Where = 1;
        guest.Since = 10'000;
        guest.WakeAt = guest.Since + 3'600;
        for (const u32 lane : { 0u, 3u, 7u, 12u })
        {
            SCOPED_TRACE(lane);
            world.Classes.Visits.clear();
            world.Classes.Pupils.Reset();
            world.Classes.Pupils.Add({ guest.Id, school.Id, lane });
            constexpr f32 kStep = 0.1f;
            std::optional<GuestCrowd::Proxy> before, first;
            std::map<GuestCrowd::Clip, f32> metres;
            u32 inTheHouse = 0;
            for (f32 t = 0.0f; t < 3'599.0f; t += kStep)
            {
                GuestCrowd::Proxy drawn;
                ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, static_cast<f64>(guest.Since) + t, 500.0f + t, drawn));
                if (!first)
                    first = drawn;
                inTheHouse += world.Buildings[0].Contains({ drawn.Position.x, drawn.Position.z });
                if (before)
                {
                    const glm::vec3 moved = drawn.Position - before->Position;
                    const f32 way = glm::length(glm::vec2(moved.x, moved.z));
                    ASSERT_LT(way, 4.0f * kStep) << "it leaps at " << t;
                    if (way > 0.02f)
                    {
                        metres[drawn.Pose] += way;
                        const glm::vec2 left(std::cos(drawn.Yaw), -std::sin(drawn.Yaw));
                        if (drawn.Pose == GuestCrowd::Clip::SideStep)
                            ASSERT_GT(glm::dot(glm::vec2(moved.x, moved.z), left), 0.95f * way) << "a side-step goes to its left, at " << t;
                        // In the step at which it stops it still moved.
                        const auto moves = [](GuestCrowd::Clip clip)
                        { return clip == GuestCrowd::Clip::SideStep || clip == GuestCrowd::Clip::Shuffle || clip == GuestCrowd::Clip::Snowplough; };
                        ASSERT_TRUE(moves(drawn.Pose) || (moves(before->Pose) && way < 1.45f * kStep)) << "it slides at " << t << " in clip " << static_cast<u32>(drawn.Pose);
                    }
                }
                before = drawn;
            }
            EXPECT_EQ(inTheHouse, 0u);
            EXPECT_GT(metres[GuestCrowd::Clip::SideStep], 300.0f);
            EXPECT_GT(metres[GuestCrowd::Clip::Snowplough], 300.0f);
            EXPECT_GT(metres[GuestCrowd::Clip::Shuffle], 20.0f) << "there and back";
            EXPECT_LT(glm::distance(before->Position, first->Position), 1.5f) << "back where it came from";
        }
    }

    // Somebody holds a run up until the next ones have come: they wait behind each other, and all of them get away.
    TEST(KestrelPeopleKeepClear, CoachesOfDifferentRunsNeverDriveThroughEachOther)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        auto& scene = *resort.Valley;
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(scene, valley);
        ASSERT_FALSE(valley.Drive.Points.IsEmpty());
        const auto config = Clock::ConfigOf(*Clock::Find(scene));
        const auto run = Arrival::NextEntering(Clock::Now(scene), config);
        ASSERT_TRUE(run);
        KestrelGuestsComponent guests;
        for (u32 i = 0; i < 3; ++i)
            guests.Coaches.Add(Guests::CoachRun{ run->At + i * Arrival::Tuning::kEverySeconds, 60, 0, 3 });
        for (const f32 back : { 80.0f, -40.0f })
        {
            SCOPED_TRACE(back);
            valley.CoachesWere.Reset();
            valley.CoachAt = -1.0;
            const glm::vec3 person = valley.Drive.At(std::max(valley.StandsAt - back, 60.0f)).Position;
            const f64 goes = static_cast<f64>(run->At) + 1.2 * Arrival::Tuning::kEverySeconds;
            u32 overlaps = 0, late = 0, most = 0, timetabled = 0;
            for (f64 now = static_cast<f64>(run->Enters()); now < goes + 1'100.0; now += 0.5)
            {
                TArray<ValleyVisuals::Coach> coaches;
                ValleyVisuals::PlaceCoaches(valley, &guests, config, now, coaches);
                const TArray<ValleyVisuals::Coach> plain = coaches;
                ValleyVisuals::HoldCoachesForPeople(valley, now, now < goes ? std::span(&person, 1) : std::span<const glm::vec3>{}, coaches);
                u32 shown = 0;
                for (i32 i = 0; i < coaches.Num(); ++i)
                {
                    shown += !coaches[i].Hidden;
                    late += coaches[i].Late;
                    for (i32 j = i + 1; j < coaches.Num(); ++j)
                        overlaps += Overlap(coaches[i], coaches[j]);
                }
                for (i32 i = 0; i < plain.Num(); ++i)
                {
                    for (i32 j = i + 1; j < plain.Num(); ++j)
                        timetabled += Overlap(plain[i], plain[j]);
                }
                most = std::max(most, shown);
            }
            EXPECT_EQ(timetabled, 0u) << "control: on time they keep apart";
            EXPECT_GT(late, 0u) << "control: they were held";
            EXPECT_GE(most, 4u) << "control: two runs were there at once";
            EXPECT_EQ(overlaps, 0u);
        }
    }

    // Two runs that should both have left are still on their way out: the later one stays behind the earlier one.
    TEST(KestrelPeopleKeepClear, OverdueCoachesKeepTheirOrder)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*resort.Valley, valley);
        ASSERT_FALSE(valley.Drive.Points.IsEmpty());
        constexpr f64 kNow = 50'000.0;
        const auto held = [&](u64 run, f32 along)
        {
            ValleyVisuals::Coach coach;
            coach.Run = run;
            coach.Leaves = run + 600;
            coach.Along = along;
            coach.Came = coach.Late = true;
            return coach;
        };
        const auto last = static_cast<u64>(kNow) - 6'000;
        TArray<ValleyVisuals::Coach> coaches;
        // The earlier run is ahead, and overdue; the later one is on the timetable until the next picture.
        valley.CoachesWere.Add(held(last - 1'800, valley.StandsAt + 60.0f));
        valley.CoachesWere.Add(held(last, valley.StandsAt + 48.0f));
        valley.CoachAt = kNow;
        coaches.Add(held(last, valley.Drive.Length()));
        ValleyVisuals::HoldCoachesForPeople(valley, kNow + 0.1, {}, coaches);
        ASSERT_EQ(coaches.Num(), 2) << "control: both are there";
        u32 together = 0;
        for (f64 now = kNow + 0.2; now < kNow + 5.0; now += 0.1)
        {
            coaches.Reset();
            ValleyVisuals::HoldCoachesForPeople(valley, now, {}, coaches);
            ASSERT_EQ(coaches.Num(), 2);
            const auto of = [&](u64 run)
            { return std::ranges::find(coaches, run, &ValleyVisuals::Coach::Run)->Along; };
            EXPECT_GT(of(last - 1'800), of(last) + 10.0f);
            EXPECT_GT(of(last - 1'800), valley.StandsAt + 61.0f) << "it is not held up by the one behind it";
            ++together;
        }
        EXPECT_GT(together, 40u);
    }

    // Two stand next to each other at a ticket office, and something is built where one of them is.
    TEST(KestrelPeopleKeepClear, NobodyIsSentToATakenPlaceAtTheTicketOffice)
    {
        ValleyVisuals::World valley;
        auto& office = valley.Offices[7];
        for (const u64 guest : { 1u, 2u, 3u })
            valley.Turns[guest] = { .Place = 7, .Window = 1, .Beside = static_cast<i32>(guest) - 1, .Seen = true };
        ValleyVisuals::FitOffices(valley, {});
        EXPECT_EQ(valley.Turns.at(1).Beside, 0) << "control: nothing is in the way";
        const LB::KeepOut house{ { 2.4f, 5.5f }, { 2.4f, 5.5f }, 0.1f };
        ValleyVisuals::FitOffices(valley, std::span(&house, 1));
        ASSERT_TRUE(office.Taken[1][0]) << "control: the first place is gone";
        EXPECT_EQ(valley.Turns.at(2).Beside, 1);
        EXPECT_EQ(valley.Turns.at(3).Beside, 2);
        EXPECT_EQ(valley.Turns.at(1).Beside, 3) << "the next one that is free";
    }

    // A world that was just opened, or an office just built: the queues keep off its windows from the first picture on.
    TEST(KestrelPeopleKeepClear, TheGroundBeforeANewTicketOfficeCountsAtOnce)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 2, 50'000'000);
        auto& scene = *resort.Valley;
        const auto& tow = Construction::Find(scene)->Records;
        const auto lift = std::ranges::find_if(tow, [](const auto& record)
                                               { return record.Present && record.Kind == Construction::Kind::Lift; });
        ASSERT_NE(lift, tow.end());
        const glm::vec2 foot = lift->Shape.Points[0];
        bool built = false;
        for (f32 out = 30.0f; out < 120.0f && !built; out += 10.0f)
        {
            for (f32 angle = 0.0f; angle < 6.2f && !built; angle += 0.5f)
            {
                const glm::vec2 at = foot + out * glm::vec2(std::sin(angle), std::cos(angle));
                auto command = Construction::BuildingAt(ContentRef::FromId(Arrival::kTicketOffice), 0, at.x, at.y);
                const auto quote = Construction::QuotePlacement(scene, command);
                if (!quote.Verdict.Accepted)
                    continue;
                command.QuotedCost = quote.Cost;
                command.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kPlace, command));
                built = true;
            }
        }
        ASSERT_TRUE(built) << "control";
        GuestCrowd::Present(scene, 0.0f, false);
        const auto& offices = GuestCrowd::ValleyFrame(scene)->Offices;
        ASSERT_FALSE(offices.empty()) << "control";
        for (const auto& [place, office] : offices)
        {
            const glm::vec2 before = office.Middle + 7.0f * glm::vec2(std::sin(office.Heading), std::cos(office.Heading));
            EXPECT_TRUE(std::ranges::any_of(GuestCrowd::LiftFrame(scene)->Aprons, [&](const LB::KeepOut& one)
                                            { return one.Contains(before); }));
        }
    }

    // The only free ground is as far off as anybody walks: the other groups find theirs there too, on other sides.
    TEST(KestrelPeopleKeepClear, EveryGroupLooksRoundTheSchoolBeforeItLooksFartherOff)
    {
        SkiSchool::School school;
        school.Id = 42;
        school.Center = { 0.0f, 3.5f, 0.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        std::vector<glm::vec2> trees;
        for (f32 x = -99.0f; x <= 99.0f; x += 3.0f)
        {
            for (f32 z = -99.0f; z <= 99.0f; z += 3.0f)
            {
                if (const f32 away = std::hypot(x, z); away >= 14.0f && away <= 98.0f)
                    trees.emplace_back(x, z);
            }
        }
        const auto meadow = SkiClass::LayOut(school, 48, { 40.0f, 40.0f }, [](glm::vec2 at) -> std::optional<f32>
                                             { return -0.1f * at.x; }, {}, trees);
        ASSERT_GE(meadow.Outside.Num(), 3);
        EXPECT_TRUE(meadow.Outside[0]) << "control";
        for (i32 group = 1; group < meadow.Outside.Num(); ++group)
            EXPECT_TRUE(meadow.Outside[group]) << group;
    }

    // A whole day's timetable of two and three coaches, with somebody on the lane again and again: each of them stops,
    // and each of them has left the valley before long.
    TEST(KestrelPeopleKeepClear, EveryCoachOfADayComesAndLeaves)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        auto& scene = *resort.Valley;
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(scene, valley);
        ASSERT_FALSE(valley.Drive.Points.IsEmpty());
        const auto config = Clock::ConfigOf(*Clock::Find(scene));
        const auto first = Arrival::NextEntering(Clock::Now(scene), config);
        ASSERT_TRUE(first);
        const u64 day = first->At - first->At % kSecondsPerDay;
        KestrelGuestsComponent guests;
        std::map<u64, u64> gone;
        for (const auto& run : Arrival::RunsOf(day, config))
        {
            if (run.At < first->At)
                continue;
            guests.Coaches.Add(Guests::CoachRun{ run.At, 50, 50, 2u + static_cast<u32>(gone.size() % 2) });
            gone.emplace(run.At, run.Gone());
        }
        ASSERT_GT(gone.size(), 8u);
        struct Trip
        {
            bool Came = false;
            f64 Last = 0.0;
        };
        std::map<std::pair<u64, u32>, Trip> trips;
        u32 overlaps = 0, late = 0;
        f64 longest = 0.0;
        for (f64 now = static_cast<f64>(first->Enters()); now < static_cast<f64>(gone.rbegin()->second) + 3'600.0; now += 1.0)
        {
            TArray<ValleyVisuals::Coach> coaches;
            ValleyVisuals::PlaceCoaches(valley, &guests, config, now, coaches);
            // Somebody crosses for a minute every four minutes, each time elsewhere before or behind the stop.
            const u64 turn = static_cast<u64>(now) / 240;
            const glm::vec3 person = valley.Drive.At(std::max(valley.StandsAt - 90.0f + 23.0f * static_cast<f32>(turn % 7), 30.0f)).Position;
            ValleyVisuals::HoldCoachesForPeople(valley, now, static_cast<u64>(now) % 240 < 60 ? std::span(&person, 1) : std::span<const glm::vec3>{}, coaches);
            for (i32 i = 0; i < coaches.Num(); ++i)
            {
                auto& trip = trips[{ coaches[i].Run, coaches[i].Index }];
                trip.Came |= coaches[i].Came || coaches[i].Door > 0.5f;
                if (!coaches[i].Hidden)
                    trip.Last = now;
                late += coaches[i].Late;
                for (i32 j = i + 1; j < coaches.Num(); ++j)
                    overlaps += Overlap(coaches[i], coaches[j]);
            }
        }
        EXPECT_EQ(overlaps, 0u);
        EXPECT_GT(late, 1'000u) << "control: they were held";
        for (const auto& coach : guests.Coaches)
        {
            for (u32 i = 0; i < coach.Coaches; ++i)
            {
                const auto trip = trips.find({ coach.At, i });
                ASSERT_NE(trip, trips.end());
                EXPECT_TRUE(trip->second.Came) << "coach " << i << " of " << coach.At % kSecondsPerDay / 60;
                longest = std::max(longest, trip->second.Last - static_cast<f64>(gone.at(coach.At)));
            }
        }
        EXPECT_LT(longest, 600.0) << "the last one leaves the map";
        std::cout << "[KeepClear] the latest coach leaves " << longest << " s after its timetable\n";
    }

    // Time is skipped while a coach stands at the stop, is on its way in or on its way out: it is where the timetable has
    // it then, or gone, and does not stand where it was seen last for the next ones to drive through.
    TEST(KestrelPeopleKeepClear, NoCoachStaysBehindWhenTimeIsSkipped)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        auto& scene = *resort.Valley;
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(scene, valley);
        const auto config = Clock::ConfigOf(*Clock::Find(scene));
        const auto run = Arrival::NextEntering(Clock::Now(scene), config);
        ASSERT_TRUE(run);
        KestrelGuestsComponent guests;
        for (u32 i = 0; i < 8; ++i)
            guests.Coaches.Add(Guests::CoachRun{ run->At + i * Arrival::Tuning::kEverySeconds, 60, 0, 3 });
        const auto show = [&](f64 now)
        {
            TArray<ValleyVisuals::Coach> coaches;
            ValleyVisuals::PlaceCoaches(valley, &guests, config, now, coaches);
            ValleyVisuals::HoldCoachesForPeople(valley, now, {}, coaches);
            return coaches;
        };
        for (const f64 seen : { -60.0, 100.0, static_cast<f64>(run->Leaves - run->At) + 60.0 })
        {
            for (const f64 skipped : { 1'500.0, 6'000.0 })
            {
                SCOPED_TRACE(std::format("seen at {}, skipped {}", seen, skipped));
                valley.CoachesWere.Reset();
                valley.CoachAt = -1.0;
                u32 before = 0, old = 0;
                for (const auto& coach : show(static_cast<f64>(run->At) + seen))
                    before += !coach.Hidden;
                ASSERT_GT(before, 0u) << "control";
                for (f64 later = 0.0; later < 3.0; later += 0.5)
                {
                    for (const auto& coach : show(static_cast<f64>(run->At) + seen + skipped + later))
                        old += !coach.Hidden && coach.Run == run->At;
                }
                EXPECT_EQ(old, 0u);
            }
        }
    }

    // More people than the ground behind the station has room for: the others stand in groups, each in a place of its own,
    // and move from one to the next as the queue moves up.
    TEST(KestrelPeopleKeepClear, WhoeverFindsNoPlaceInTheQueueWaitsInAGroupNearby)
    {
        for (const auto& [kind, seats] : { std::pair{ LB::Kind::TBar, 2u }, { LB::Kind::RopeTow, 1u }, { LB::Kind::Chair, 2u } })
        {
            SCOPED_TRACE(static_cast<u32>(kind));
            auto plan = ValleyOf(kind, seats);
            // A street behind it and a house beside that.
            const LB::Area house{ { 20.0f, -20.0f }, { 0.0f, 1.0f }, { -7.0f, -7.0f, 7.0f, 7.0f } };
            const std::array around{ LB::KeepOut{ { -300.0f, -38.0f }, { 300.0f, -38.0f }, 5.0f, false, false, true }, LB::Solid(house), LB::KeepOut{ { -40.0f, 20.0f }, { -40.0f, -60.0f }, 8.0f, false, false, true } };
            LB::FitQueue(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, around);
            const auto queueAlone = plan;
            LB::WaitNearby(plan, { 0.0f, 0.0f }, { 0.0f, 1.0f }, around);
            ASSERT_FALSE(plan.Nearby.IsEmpty());
            ASSERT_LT(plan.Holds, 400u);
            const auto nearest = [](const LB::Valley& valley)
            {
                f32 least = 100.0f;
                std::vector<glm::vec2> all;
                for (u32 i = 0; i < 600; ++i)
                {
                    const glm::vec2 at = QueuerAt(valley, i);
                    for (const glm::vec2 other : all)
                        least = std::min(least, glm::distance(at, other));
                    all.push_back(at);
                }
                return least;
            };
            EXPECT_GT(nearest(plan), 0.4f);
            EXPECT_LT(nearest(queueAlone), 0.2f) << "control: without the groups they stand in each other";
            for (u32 i = 0; i < 600; ++i)
            {
                for (const auto& one : around)
                    ASSERT_FALSE(one.Contains(QueuerAt(plan, i))) << i;
            }
            // Nobody leaps.
            f32 farthest = 0.0f;
            glm::vec3 before = LB::QueuePlace(plan, 5, 550.0f, glm::vec2(0.5f)).At;
            for (f32 ahead = 550.0f; ahead > 0.0f; ahead -= 0.05f)
            {
                const glm::vec3 at = LB::QueuePlace(plan, 5, ahead, glm::vec2(0.5f)).At;
                farthest = std::max(farthest, glm::distance(at, before));
                before = at;
            }
            EXPECT_LT(farthest, 0.8f);
        }
    }

    namespace
    {
        constexpr const char* kSchool = "kestrel.building.ski_school";

        void Picture(Scene& scene)
        {
            scene.OnUpdateRuntime(Timestep{ 0.01f });
            GuestCrowd::Present(scene, 0.01f, false);
        }

        // What the tool says and marks for a school at `at`, if one may be built there.
        std::optional<BuildPreview::Practice> Announced(const Scene& scene, glm::vec2 at, f32 heading, Construction::PlacementCommand& command, f64& took)
        {
            command = Construction::BuildingAt(ContentRef::FromId(kSchool), 0, at.x, at.y, heading);
            const auto quote = Construction::QuotePlacement(scene, command);
            if (!quote.Verdict.Accepted)
                return std::nullopt;
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            const auto size = glm::vec3(Content::ForScene(scene)->Find(command.Definition)->GetVec3("Size").value());
            const auto begins = std::chrono::steady_clock::now();
            auto said = BuildPreview::PracticeAt(scene, command.Definition, { at.x, quote.CenterY - 0.5f * size.y, at.y }, heading);
            took = std::max(took, std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begins).count());
            return said;
        }

        // Builds up to `most` schools within `reach` metres of `middle`, and holds each against what was announced.
        void CheckAnnouncedMeadows(Scene& scene, glm::vec2 middle, f32 reach, u32 most, u32& with, u32& without)
        {
            u32 built = 0;
            f64 slowest = 0.0;
            for (u32 i = 0; i < 400 && built < most; ++i)
            {
                // Evenly over the disc, and every heading.
                const f32 angle = 2.39996f * static_cast<f32>(i), out = reach * std::sqrt((static_cast<f32>(i) + 0.5f) / 400.0f);
                const glm::vec2 at = middle + out * glm::vec2(std::sin(angle), std::cos(angle));
                Construction::PlacementCommand command;
                const auto said = Announced(scene, at, std::fmod(0.7f * static_cast<f32>(i), 6.2f), command, slowest);
                if (!said)
                    continue;
                SCOPED_TRACE(std::format("school {} at {:.0f} {:.0f}", i, at.x, at.y));
                ASSERT_TRUE(said->Known);
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kPlace, command));
                Picture(scene);
                ++built;
                const auto held = BuildPreview::PracticeOf(scene, SkiSchool::SchoolsOf(scene).back().Id);
                ASSERT_TRUE(held.Known);
                EXPECT_EQ(held.Describe(), said->Describe());
                ASSERT_EQ(held.Meadows.size(), said->Meadows.size());
                for (sizet group = 0; group < held.Meadows.size(); ++group)
                {
                    for (sizet corner = 0; corner < 4; ++corner)
                        EXPECT_LT(glm::distance(glm::vec2(held.Meadows[group][corner].x, held.Meadows[group][corner].z), glm::vec2(said->Meadows[group][corner].x, said->Meadows[group][corner].z)), 0.1f) << group << ' ' << corner;
                }
                (said->Found() ? with : without) += 1;
            }
            std::cout << "  " << built << " schools, the slowest answer " << slowest << " ms\n";
        }
    } // namespace

    // While a school is placed the tool says whether its class finds a meadow, and marks it: the one its lessons are
    // then held on, and the same again when the school is selected.
    TEST(KestrelPeopleKeepClear, TheMeadowShownWhilePlacingASchoolIsTheOneItsLessonsUse)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 1, 1'000'000'000);
        auto& scene = *resort.Valley;
        const auto cost = Content::ForScene(scene)->Find("kestrel.tech.ski_school")->GetInteger("ResearchCost").value();
        ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), cost }));
        Picture(scene);
        ASSERT_FALSE(GuestCrowd::LiftFrame(scene)->Lines.empty());
        const auto& tow = GuestCrowd::LiftFrame(scene)->Lines.begin()->second;
        const glm::vec2 foot{ tow.Stations[0].Origin.x, tow.Stations[0].Origin.z };
        u32 with = 0, without = 0;
        // One after the other until the valley is full of schools: the last ones find nothing.
        CheckAnnouncedMeadows(scene, foot, 130.0f, 40, with, without);
        EXPECT_GT(with, 2u) << "control";
        EXPECT_GT(without, 0u) << "control";

        // It is said openly, and only of a school whose classes have no room.
        const auto told = [&](u64 school)
        {
            return std::ranges::any_of(Problems::About(scene, school), [](const auto& one)
                                       { return one.Cause == Problems::Cause::NoMeadow; });
        };
        std::vector<u64> having;
        for (const auto& school : SkiSchool::SchoolsOf(scene))
        {
            const bool has = BuildPreview::PracticeOf(scene, school.Id).Found();
            EXPECT_EQ(told(school.Id), !has) << school.Id;
            if (has)
                having.push_back(school.Id);
        }
        // Huts on the meadow one has, wherever that goes, until there is none: then it says so as well. Not every meadow
        // takes a hut, so the last school is tried first and then the others.
        ASSERT_FALSE(having.empty());
        u32 huts = 0;
        u64 found = having.back();
        std::string refused;
        for (bool built = true; huts < 60 && BuildPreview::PracticeOf(scene, found).Found();)
        {
            if (!built)
            {
                std::cout << "  no hut on the meadow of school " << found << ": " << refused << '\n';
                having.pop_back();
                if (having.empty())
                    break;
                found = having.back();
            }
            built = false;
            const auto meadow = BuildPreview::PracticeOf(scene, found).Meadows[0];
            for (const glm::vec2 share : { glm::vec2(0.5f), glm::vec2(0.3f), glm::vec2(0.7f), glm::vec2(0.3f, 0.7f), glm::vec2(0.7f, 0.3f), glm::vec2(0.1f), glm::vec2(0.9f), glm::vec2(0.1f, 0.9f), glm::vec2(0.9f, 0.1f) })
            {
                const glm::vec3 at = glm::mix(glm::mix(meadow[0], meadow[1], share.x), glm::mix(meadow[3], meadow[2], share.x), share.y);
                auto hut = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, at.x, at.z);
                const auto quote = Construction::QuotePlacement(scene, hut);
                if (!quote.Verdict.Accepted)
                {
                    refused = quote.Verdict.Reason;
                    continue;
                }
                hut.QuotedCost = quote.Cost;
                hut.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Construction::kPlace, hut));
                Picture(scene);
                built = true;
                ++huts;
                break;
            }
        }
        std::cout << "  " << huts << " huts on the meadow of a school until it had none\n";
        EXPECT_GT(huts, 0u);
        EXPECT_FALSE(BuildPreview::PracticeOf(scene, found).Found());
        EXPECT_TRUE(told(found));
    }

    // The first thing built in a new valley has no ground from before it to go back to but the mountain's own.
    TEST(KestrelPeopleKeepClear, ASchoolBuiltFirstOfAllKeepsTheMeadowItShowed)
    {
        u32 with = 0, without = 0;
        for (const glm::vec2 aside : { glm::vec2(0.0f, 20.0f), glm::vec2(70.0f, 0.0f), glm::vec2(-70.0f, 0.0f), glm::vec2(0.0f, 90.0f) })
        {
            ResetWaterSystems();
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            scene->PrepareNewGameWorld({ .Seed = OfferedWinters(1).at(0), .Data = { { "opening_capital_minor", 1'000'000'000 } } });
            GameModuleHost::GetActive()->StartWorld(*scene);
            World::OpenResort(*scene);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto cost = Content::ForScene(*scene)->Find("kestrel.tech.ski_school")->GetInteger("ResearchCost").value();
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), cost }));
            Picture(*scene);
            CheckAnnouncedMeadows(*scene, FirstDescent::Metres(FirstDescent::kBase) + aside, 40.0f, 1, with, without);
            const auto schools = SkiSchool::SchoolsOf(*scene);
            ASSERT_EQ(schools.size(), 1u);
            EXPECT_EQ(schools[0].Id, 1u) << "control: nothing was built before";
        }
        EXPECT_GT(with, 2u) << "control";
    }

    // A click must not hold the picture up: in the game what was built is worked into the crowd over some pictures, and only
    // where it is. Counted in pieces of work, which are the same on every machine.
    TEST(KestrelPeopleKeepClear, WhatWasBuiltIsWorkedInPictureByPicture)
    {
        OpeningResort resort(OfferedWinters(1).at(0), 2, 50'000'000);
        resort.AdvanceToFirstOpenDay();
        resort.AdvanceTo(resort.Day * kSecondsPerDay + 9 * 3'600 + 1'800);
        Scene& scene = *resort.Valley;
        const auto picture = [&]
        {
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            GuestCrowd::Present(scene, -1.0f, false); // as the game does
        };
        const auto place = [&](const char* definition, glm::vec2 at)
        {
            auto command = Construction::BuildingAt(ContentRef::FromId(definition), 0, at.x, at.y);
            const auto quote = Construction::QuotePlacement(scene, command);
            if (!quote.Verdict.Accepted)
                return false;
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            ApplyNow(scene, Construction::kPlace, command);
            return true;
        };
        picture();
        const auto& lifts = *GuestCrowd::LiftFrame(scene);
        const auto& valley = *GuestCrowd::ValleyFrame(scene);
        ASSERT_GE(lifts.Drawn.Num(), 2) << "control";
        EXPECT_FALSE(lifts.Laying) << "what stands when a game begins is there at once";
        for (u32 i = 0; i < 3; ++i)
            picture();
        const u32 fits = lifts.Fits, waits = lifts.Waits, laid = valley.TimesLaid;
        EXPECT_EQ(laid, 1u);
        EXPECT_EQ(fits, static_cast<u32>(lifts.Drawn.Num())) << "nothing is laid again while nothing is built";

        // Far from every lift and from the road, on ground that is levelled for it.
        bool built = false;
        for (f32 x = -3'000.0f; x <= 3'000.0f && !built; x += 250.0f)
        {
            for (f32 z = -3'000.0f; z <= 3'000.0f && !built; z += 250.0f)
            {
                const glm::vec2 at(x, z);
                if (FromRoad(at) > 400.0f && std::ranges::all_of(lifts.Lines, [&](const auto& one)
                                                                 { return glm::distance(at, glm::vec2(one.second.Layout.Bottom)) > 500.0f; }))
                    built = place("kestrel.building.hut", at) && !Construction::Find(scene)->Records.Last().Terrain.IsEmpty();
            }
        }
        ASSERT_TRUE(built) << "control";
        for (u32 i = 0; i < 20; ++i)
            picture();
        EXPECT_EQ(lifts.Fits, fits) << "no queue is near it";
        EXPECT_EQ(lifts.Waits, waits);
        EXPECT_EQ(valley.TimesLaid, laid) << "nor the road";

        // On a queue: that one moves, in some pictures, and nobody stands in the house any longer then.
        built = false;
        for (const u64 id : lifts.Drawn)
        {
            const auto& line = lifts.Lines.at(id);
            for (f32 back = 14.0f; back < 60.0f && !built; back += 2.0f)
            {
                const auto at = line.Stations[0].PointAt(LB::QueuePlace(line.Bottom, 0, back, glm::vec2(0.5f)), line.Yaw);
                built = place("kestrel.building.hut", { at.x, at.z });
            }
            if (built)
                break;
        }
        ASSERT_TRUE(built) << "control";
        u32 pictures = 0;
        u32 before = lifts.Fits, groups = lifts.Waits;
        do
        {
            picture();
            EXPECT_LE(4 * (lifts.Fits - before) + lifts.Waits - groups, pictures == 0 ? 0u : 4u) << "picture " << pictures;
            before = lifts.Fits;
            groups = lifts.Waits;
        } while (lifts.Laying && ++pictures < 60);
        EXPECT_GT(pictures, 1u) << "control: there was something to do";
        EXPECT_LT(pictures, 30u) << "half a second";
        EXPECT_GT(lifts.Fits, fits) << "control";
        picture();
        // The same as all at once.
        const auto afresh = LiftVisuals::PlanQueues(
            [&]
            {
                LiftVisuals::World all;
                all.Drawn = lifts.Drawn;
                all.Lines = lifts.Lines;
                return all;
            }(),
            lifts.KeepOut, lifts.Aprons, lifts.Buildings);
        for (i32 i = 0; i < lifts.Drawn.Num(); ++i)
        {
            const auto& line = lifts.Lines.at(lifts.Drawn[i]);
            const auto& plan = afresh[static_cast<sizet>(i)];
            ASSERT_EQ(line.Bottom.Queue.Count, plan.Queue.Count);
            for (u32 point = 0; point < plan.Queue.Count; ++point)
                EXPECT_LT(glm::distance(line.Bottom.Queue.Points[point].At, plan.Queue.Points[point].At), 0.001f);
            ASSERT_EQ(line.Bottom.Nearby.Num(), plan.Nearby.Num());
            for (i32 one = 0; one < plan.Nearby.Num(); ++one)
                EXPECT_LT(glm::distance(line.Bottom.Nearby[one], plan.Nearby[one]), 0.001f);
            for (u32 ahead = 0; ahead < 60; ++ahead)
            {
                const auto at = line.Stations[0].PointAt(LB::QueuePlace(line.Bottom, ahead, static_cast<f32>(ahead), glm::vec2(0.5f)), line.Yaw);
                for (const LB::Area& house : lifts.Buildings)
                    EXPECT_FALSE(house.Contains({ at.x, at.z })) << "place " << ahead;
            }
        }
    }

    // In the owner's own resort, from its mornings on.
    TEST(KestrelPeopleKeepClear, InTheOwnersSaves)
    {
        u32 played = 0, houses = 0;
        for (const char* name : { "save_resort-1_1.olosave", "autosave_resort-1_0.olosave", "autosave_resort-1_1.olosave", "autosave_resort-1_2.olosave" })
        {
            auto scene = OwnersSave(name);
            if (!scene)
                continue;
            ++played;
            SCOPED_TRACE(name);
            const u64 now = Clock::Now(*scene), day = now - now % kSecondsPerDay;
            std::cout << name << " begins at " << now / kSecondsPerDay << " d " << now % kSecondsPerDay / 60 << " min\n";
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, now % kSecondsPerDay < 15 * 3'600 ? now : day + kSecondsPerDay + 8 * 3'600 + 1'200));
            Findings found;
            ASSERT_NO_FATAL_FAILURE(Watch(*scene, 10, 1'500, 30.0f, found));
            Report(name, found);
            EXPECT_TRUE(found.Inside.empty());
            EXPECT_TRUE(found.Coaches.empty());
            EXPECT_EQ(found.Missing, 0u) << "as many stand there as the lift says";
            CheckLineUps(*scene, name);
            // A hut or a restaurant on the queue of every lift in turn.
            for (const auto& [id, line] : std::map(GuestCrowd::LiftFrame(*scene)->Lines.begin(), GuestCrowd::LiftFrame(*scene)->Lines.end()))
            {
                if (line.Bottom.Queue.Count < 2)
                    continue;
                bool built = false;
                for (const char* definition : { "kestrel.building.restaurant", "kestrel.building.hut" })
                {
                    for (u32 row = 20; row < 220 && !built; row += 5)
                    {
                        const auto at = line.Stations[0].PointAt(LB::QueuePlace(line.Bottom, 0, static_cast<f32>(row), glm::vec2(0.5f)), line.Yaw);
                        auto command = Construction::BuildingAt(ContentRef::FromId(definition), 0, at.x, at.z);
                        const auto quote = Construction::QuotePlacement(*scene, command);
                        if (!quote.Verdict.Accepted)
                            continue;
                        command.QuotedCost = quote.Cost;
                        command.Uses = quote.Required;
                        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Construction::kPlace, command));
                        built = true;
                    }
                }
                std::cout << "  lift " << id << (built ? ": built on its queue\n" : ": no building is accepted on its queue\n");
                houses += built;
            }
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            for (const char* picture : { "first picture after building", "next", "next" })
            {
                const auto begins = std::chrono::steady_clock::now();
                scene->OnUpdateRuntime(Timestep{ 0.01f });
                GuestCrowd::Present(*scene, 0.01f, false);
                std::cout << "  " << picture << ": " << std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begins).count() << " ms\n";
            }
            CheckLineUps(*scene, std::string(name) + " with houses on the queues");
            u32 with = 0, without = 0;
            const auto schools = SkiSchool::SchoolsOf(*scene);
            if (!schools.empty())
                CheckAnnouncedMeadows(*scene, { schools[0].Center.x, schools[0].Center.z }, 300.0f, 4, with, without);
        }
        EXPECT_TRUE(played == 0 || houses > 0) << "control";
        if (played == 0)
            GTEST_SKIP() << "no playtest save that this build reads";
    }
} // namespace Kestrel::Tests
