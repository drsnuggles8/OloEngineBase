// OLO_TEST_LAYER: Functional

// The lift tool (#1741): a line from a bottom station to a top station, towers
// placed by the engineering so the rope keeps its clearance over the ground, every
// impossible line refused with its reason, crossings allowed only when the 3D
// clearance check passes (AUD-23), the construction lifecycle and refunds (#1850),
// and the stations as nodes of the piste network (#1845). Everything goes through
// the game's commands on a scene driven by Scene::OnUpdateRuntime.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "OloEngine/Terrain/TerrainProfile.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "OloEngine/Asset/Interchange/MeshImporterRegistry.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/DeferredForwardOverlayRoute.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshImportSettings.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/UI/UILayoutSystem.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <filesystem>
#include <map>
#include <optional>
#include <format>
#include <fstream>
#include <initializer_list>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;

    namespace
    {
        namespace LL = LiftLine;
        namespace N = PisteNetwork;

        constexpr f32 kHeightScale = 128.0f;
        constexpr i32 kResolution = 257; // one sample a metre over the 256 m parcel

        // The test mountain, a function of the map position. West of x = 120 a
        // ramp climbing 20 % up the z axis carries a ridge 9 m high across it,
        // its crest at z = 110 and its feet at z = 85 and z = 135 (flanks of
        // 36 % on the ramp: 56 % and -16 %). East of x = 160 the ramp has a pit
        // 40 m deep and 8 m wide across it from z = 118 to z = 126. Along a line
        // at a whole-metre x, the ground is linear between whole metres, and its
        // kinks lie on the 2.5 m profile samples of a line starting at z = 10.
        f32 MountainHeight(f32 x, f32 z)
        {
            const f32 ramp = 50.0f + 0.2f * z;
            if (x < 120.0f)
                return ramp + 9.0f * std::max(0.0f, 1.0f - std::abs(z - 110.0f) / 25.0f);
            if (x >= 160.0f && z >= 118.0f && z <= 126.0f)
                return ramp - 40.0f;
            return ramp;
        }

        std::filesystem::path WriteMountain(f32 (*profile)(f32, f32) = MountainHeight)
        {
            const auto path = FreshTempDir("LiftToolMountain") / "height.pgm";
            std::vector<char> bytes;
            bytes.reserve(static_cast<sizet>(kResolution) * kResolution * 2);
            for (i32 z = 0; z < kResolution; ++z)
            {
                for (i32 x = 0; x < kResolution; ++x)
                {
                    const f32 height = profile(static_cast<f32>(x), static_cast<f32>(z));
                    const auto value = static_cast<u16>(std::lround(height / kHeightScale * 65535.0f));
                    bytes.push_back(static_cast<char>(value >> 8));
                    bytes.push_back(static_cast<char>(value & 0xFF));
                }
            }
            std::ofstream file(path, std::ios::binary);
            file << "P5\n"
                 << kResolution << ' ' << kResolution << "\n65535\n";
            file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            return path;
        }

        i64 ContentInteger(std::string_view id, std::string_view field)
        {
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(id) : nullptr;
            return definition ? definition->GetInteger(field).value_or(-1) : -1;
        }

        LL::Geometry GeometryFor(std::string_view type)
        {
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(type) : nullptr;
            EXPECT_NE(definition, nullptr) << type;
            const auto geometry = definition ? LL::GeometryOf(*definition) : std::nullopt;
            EXPECT_TRUE(geometry.has_value()) << type;
            return geometry.value_or(LL::Geometry{});
        }

        // A construction site in 1960 (every 1950s lift type researched) on the test
        // mountain or the flat parcel, with `capital` whole units to spend.
        KestrelConstructionComponent& StartSite(Scene& scene, bool mountain, u32 capital = 5'000'000, f32 flatSize = 256.0f, f32 (*profile)(f32, f32) = MountainHeight)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = flatSize;
            surface.m_WorldSizeZ = flatSize;
            if (mountain)
            {
                surface.m_HeightmapPath = WriteMountain(profile).string();
                surface.m_HeightScale = kHeightScale;
            }
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = capital;
            Clock::Ensure(scene).StartYear = 1960;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.Speed1Rate = 60;
            clock.Speed5Rate = 240;
            clock.State.Now = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
                Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            return site;
        }

        // Start the presentation clock with the first dispatch. Automatic
        // hiring at 08:30 would run the cable for half an hour before the
        // fixture supplies its operators at 09:00.
        void AdvanceUnstaffedTo(Scene& scene, u64 when)
        {
            // Before #1750 there is no hiring command and no automatic staff.
            constexpr std::string_view limit = "Kestrel.SetOperatorLimit";
            const auto* module = GameModuleHost::GetActive();
            ASSERT_NE(module, nullptr);
            if (module->FindCommand(limit))
                Apply(scene, limit, u32{ 0 });
            AdvanceTo(scene, when, 0);
            const auto* lifts = Lifts::Find(scene);
            ASSERT_NE(lifts, nullptr);
            for (const auto& lift : lifts->Operated)
                EXPECT_EQ(lift.CarrierPhaseMs, 0u);
        }

        // A lift line as the tool sends it: the type's corridor, priced and sourced
        // by the module's own quote.
        C::PlacementCommand Line(const Scene& scene, std::string_view type, std::initializer_list<glm::vec2> points, f32 raise = 0.0f)
        {
            auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(type), 0, std::span(points.begin(), points.size()), kLiftCorridor, raise);
            const auto quote = C::QuotePlacement(scene, command);
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            return command;
        }

        // Builds the line with the tool's command. A failed build is a test failure
        // and returns an empty Built (Record 0), never reading a record that is not there.
        LiftTool::Built Build(Scene& scene, const C::PlacementCommand& command)
        {
            const auto quote = C::QuotePlacement(scene, command);
            EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            const auto* site = C::Find(scene);
            // Building after undo drops the redo rows. The new ID still
            // advances even if the total number of records stays the same.
            const u64 expected = site ? site->NextId : 0;
            const auto receipt = Submit(scene, LiftTool::kBuildCommand, command);
            EXPECT_TRUE(receipt.Accepted) << receipt.Reason;
            if (!receipt.Accepted)
                return {};
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            EXPECT_EQ(outcome.Status, GameCommandStatus::Applied) << outcome.Reason;
            site = C::Find(scene);
            if (outcome.Status != GameCommandStatus::Applied || !site || site->Records.IsEmpty() || site->Records.Last().Id != expected)
                return {};
            const auto built = LiftTool::FindBuilt(scene, site->Records.Last().Id);
            EXPECT_TRUE(built.has_value());
            return built.value_or(LiftTool::Built{});
        }

        // The preview and the command refuse the line with the same reason and
        // the world does not change.
        void ExpectRefusal(Scene& scene, const C::PlacementCommand& command, LL::Refusal kind, std::string_view reason)
        {
            const auto quote = C::QuotePlacement(scene, command);
            EXPECT_FALSE(quote.Verdict.Accepted);
            EXPECT_EQ(quote.LiftRefusal, kind) << LL::RefusalName(quote.LiftRefusal) << ": " << quote.Verdict.Reason;
            EXPECT_NE(quote.Verdict.Reason.find(reason), std::string::npos) << quote.Verdict.Reason;
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, LiftTool::kBuildCommand, command);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        // The least the loaded rope clears the ground by beyond what it must there
        // (negative: too low), from the ground's own height query every 0.25 m, the
        // supports left out.
        f64 LeastSpare(const Scene& scene, const LL::Layout& line, const LL::Geometry& type, f64& at)
        {
            f64 least = 1.0e9;
            for (f64 distance = 0.25; distance < line.Horizontal; distance += 0.25)
            {
                const bool atSupport = std::ranges::any_of(line.Supports, [&](const LL::Support& support)
                                                           { return std::abs(support.Distance - distance) < 0.01; });
                if (atSupport)
                    continue;
                const auto ground = C::GroundHeight(scene, glm::vec2(line.PointAt(distance)));
                EXPECT_TRUE(ground.has_value());
                const f64 clearance = LL::RopeHeightAt(line, type, distance, true) - ground.value_or(0.0f) - LL::NeededClearance(type, distance, line.Horizontal);
                if (clearance < least)
                {
                    least = clearance;
                    at = distance;
                }
            }
            return least;
        }

        u32 LiftCause(const Scene& scene, u64 lift)
        {
            const auto* lifts = Lifts::Find(scene);
            const auto* operated = lifts ? Lifts::FindLift(*lifts, lift) : nullptr;
            return operated ? static_cast<u32>(Lifts::StatusOf(scene, *operated).Cause) : ~0u;
        }
    } // namespace

    using KestrelLiftTool = KestrelSceneTest;

    // What a click means: a house beside a diagonal line stands inside the line's extents, and was not the
    // thing it opened. Only the stations, the towers and the rope are the lift.
    TEST(KestrelLiftPicking, ALineOfSightMeetsTheLiftsPartsAndNotItsExtents)
    {
        LL::Layout line;
        line.Bottom = { 0.0, 0.0 };
        line.Top = { 120.0, 160.0 };
        line.Horizontal = 200.0;
        line.Supports.Add({ 0.0, 100.0, 3.0 });
        line.Supports.Add({ 100.0, 120.0, 8.0 });
        line.Supports.Add({ 200.0, 140.0, 3.0 });
        const glm::dvec3 eye{ 60.0, 260.0, -220.0 };
        const auto towards = [&](glm::dvec3 target, LL::Part part, f64 farthest = 1.0e6)
        { return LL::HitBy(line, part, eye, glm::normalize(target - eye), farthest); };

        const auto valley = towards({ 0.0, 102.0, 0.0 }, LL::Part::Solid);
        ASSERT_TRUE(valley.has_value());
        EXPECT_NEAR(*valley, glm::distance(eye, glm::dvec3(0.0, 102.0, 0.0)), 8.0);
        EXPECT_TRUE(towards({ 120.0, 142.0, 160.0 }, LL::Part::Solid).has_value());
        const glm::dvec3 tower{ 60.0, 125.0, 80.0 };
        ASSERT_TRUE(towards(tower, LL::Part::Solid).has_value());
        EXPECT_NEAR(*towards(tower, LL::Part::Solid), glm::distance(eye, tower), 3.0);

        // The rope is met between the supports, and does not hide anything.
        const glm::dvec3 rope{ 30.0, 115.5, 40.0 };
        EXPECT_FALSE(towards(rope, LL::Part::Solid).has_value());
        EXPECT_TRUE(towards(rope, LL::Part::Rope).has_value());

        // A house at the foot of the line: inside the extents (0..120, 0..160), 40 m from the rope.
        const glm::dvec3 house{ 70.0, 106.0, 30.0 };
        EXPECT_FALSE(towards(house, LL::Part::Solid).has_value());
        EXPECT_FALSE(towards(house, LL::Part::Rope).has_value());

        // From straight above a tower its top is met, not its foot in the ground.
        const auto above = LL::HitBy(line, LL::Part::Solid, { 60.0, 328.0, 80.0 }, { 0.0, -1.0, 0.0 }, 1.0e6);
        ASSERT_TRUE(above.has_value());
        EXPECT_NEAR(*above, 200.0, 0.5);
        // A click on a tower's foot, where the ground is as near: from the usual view, from far, from almost
        // straight above, level, and from below, looking up the hill.
        const glm::dvec3 foot{ 60.0, 120.0, 80.0 };
        for (const glm::dvec3 from : { eye, glm::dvec3(60.0, 1120.0, -920.0), glm::dvec3(62.0, 420.0, 80.0), glm::dvec3(60.0, 121.0, -20.0), glm::dvec3(60.0, 105.0, -20.0) })
        {
            const auto met = LL::HitBy(line, LL::Part::Solid, from, glm::normalize(foot - from), glm::distance(from, foot) - 0.01);
            EXPECT_TRUE(met.has_value()) << "from a height of " << from.y;
        }

        // Beside a rope that passes the eye: looking up along it, the ray leaves it slowly (1 m to 1.5 m) and
        // meets it farther on; looking away from it, the rope beside the eye is not what the click means.
        LL::Layout one;
        one.Top = { 60.0, 80.0 };
        one.Horizontal = 100.0;
        one.Supports.Add({ 0.0, 100.0, 3.0 });
        one.Supports.Add({ 100.0, 120.0, 8.0 });
        const glm::dvec3 beside{ 30.8, 115.5, 39.4 };
        const auto ahead = LL::HitBy(one, LL::Part::Rope, beside, glm::normalize(glm::dvec3(61.2, 128.0, 79.1) - beside), 1.0e6);
        ASSERT_TRUE(ahead.has_value());
        EXPECT_NEAR(*ahead, 51.7, 1.0);
        EXPECT_FALSE(LL::HitBy(one, LL::Part::Rope, beside, glm::normalize(glm::dvec3(0.96, 0.0, -0.22)), 1.0e6).has_value());

        // Behind something nearer, and behind the camera, it is not met.
        EXPECT_FALSE(towards(tower, LL::Part::Solid, 100.0).has_value());
        EXPECT_FALSE(towards(eye + (eye - tower), LL::Part::Solid).has_value());
    }

    // A chair that leans into the tower it passes would go through its wheels. In a storm from either side none
    // does, on the way up and back, and all of them still swing in the open.
    TEST_F(KestrelLiftTool, NoChairSwingsIntoTheTowerItPasses)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        for (const std::string_view type : { "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            const auto built = Build(scene, Line(scene, type, { { 40, 20 }, { 40, 120 }, { 40, 220 } }));
            ASSERT_NE(built.Record, 0u);
            const u64 start = Clock::Now(scene);
            Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
            for (const f32 side : { 1.0f, -1.0f })
            {
                auto& wind = scene.GetWindSettings();
                wind.Enabled = true;
                wind.Direction = { side, 0.0f, 0.0f };
                wind.Speed = 40.0f;
                wind.GustStrength = 0.0f;
                LiftVisuals::World world;
                u32 beside = 0, there = 0;
                f32 open = 0.0f, outwards = 0.0f;
                for (f64 t = 20.0; t < 45.0; t += 0.5)
                {
                    LiftVisuals::Present(scene, world, static_cast<f64>(start) + t, false);
                    const auto& line = world.Lines.at(built.Record);
                    ASSERT_EQ(line.Status.State, Lifts::LiftState::TestRun);
                    for (const auto& grip : line.Grips)
                    {
                        // How far under the grip the seat has moved towards the towers, in radians.
                        const glm::vec3 hangs = -glm::vec3(grip[1]);
                        const f32 inwards = std::asin(hangs.x) * (grip[3].x > 40.0f ? -1.0f : 1.0f);
                        const f32 off = std::abs(grip[3].z - 120.0f);
                        if (off < 3.0f)
                        {
                            EXPECT_LT(inwards, 0.018f) << "at z " << grip[3].z << ", " << t << " s";
                            outwards = std::min(outwards, inwards);
                            ++beside;
                            there += grip[3].x > 40.0f ? 1 : 0;
                        }
                        else if (off > 15.0f)
                            open = std::max(open, std::abs(inwards));
                    }
                }
                EXPECT_GT(there, 0u) << "a chair passed the tower on the way up";
                EXPECT_GT(beside, there) << "and one on the way back";
                EXPECT_LT(outwards, -0.05f) << "away from the tower it swings as it likes";
                EXPECT_GT(open, 0.05f) << "and in the open too";
            }
            Apply(scene, C::kUndo, C::ObjectCommand{ built.Record });
        }
    }

    TEST_F(KestrelLiftTool, EveryTypeUsesTheBuiltSupportsAndDropsUndoParts)
    {
        StartSite(*m_Scene, false);
        LiftVisuals::World world;
        const auto present = [&]
        { LiftVisuals::Present(*m_Scene, world, 0.0, false); };
        for (const std::string_view type : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            const auto built = Build(*m_Scene, Line(*m_Scene, type, { { 6, 10 }, { 6, 110 }, { 6, 236 } }));
            ASSERT_NE(built.Record, 0u);
            const auto digest = StateDigest::Compute(*m_Scene);
            present();
            ASSERT_EQ(world.Lines.size(), 1u);
            const auto& visual = world.Lines.at(built.Record);
            EXPECT_EQ(visual.Lift, built.Segment);
            EXPECT_EQ(visual.Status.Cause, Lifts::StopCause::UnderConstruction);
            EXPECT_EQ(visual.Tow, type == "kestrel.lift.rope_tow");
            EXPECT_LE(visual.Gauge * 0.5, GeometryFor(type).CorridorHalfWidth);
            EXPECT_GT(visual.Grips.Num(), 0);
            for (const auto& support : C::Find(*m_Scene)->Records.Last().Supports)
            {
                const glm::dvec3 expected(6.0 + visual.Gauge * 0.5, support.Ground + support.Height, 10.0 + support.Distance);
                EXPECT_TRUE(std::ranges::any_of(visual.Rope.Points(), [&](const auto& point)
                                                { return glm::distance(expected, point.Position) < 1e-4; }));
            }
            const auto moving = visual.Moving;
            auto owners = visual.Owners;
            owners.Append(world.SharedOwners);
            present();
            EXPECT_EQ(world.Lines.at(built.Record).Moving, moving);
            EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{ built.Record });
            present();
            EXPECT_TRUE(world.Lines.empty());
            EXPECT_TRUE(world.SharedOwners.IsEmpty());
            for (const u64 id : owners)
                EXPECT_FALSE(m_Scene->TryGetEntityWithUUID(UUID(id)));
        }
    }

    TEST_F(KestrelLiftTool, SurfaceRidersStayOnSnowAsTheLastQueueDrains)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto tow = Build(scene, Line(scene, "kestrel.lift.rope_tow", { { 20, 20 }, { 20, 220 } }));
        const auto bar = Build(scene, Line(scene, "kestrel.lift.t_bar", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(tow.Record, 0u);
        ASSERT_NE(bar.Record, 0u);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        for (auto object : { tow.Record, bar.Record })
            Apply(scene, C::kTest, C::ObjectCommand{ object });
        AdvanceTo(scene, site.TestDurationSeconds);
        for (auto object : { tow.Record, bar.Record })
            Apply(scene, C::kOpen, C::ObjectCommand{ object });
        constexpr u64 close = (16 * 60 + 30) * 60;
        AdvanceTo(scene, close - 60, 0);
        for (const auto lift : { tow.Segment, bar.Segment })
            for (u64 i = 0; i < 20; ++i)
                ASSERT_TRUE(Lifts::Join(scene, lift, 100 * lift + i, Lifts::Skill::Expert));
        AdvanceTo(scene, close);
        GuestCrowd::ProxyWorld people;
        LiftVisuals::World& frame = people.Cableways;
        LiftVisuals::Present(scene, frame, close, false);
        ASSERT_EQ(frame.Lines.size(), 2u);
        for (const auto object : { tow.Record, bar.Record })
        {
            const auto& line = frame.Lines.at(object);
            EXPECT_EQ(line.Status.State, Lifts::LiftState::Closing);
            EXPECT_GT(line.Queue, 0u);
            EXPECT_GT(line.Occupied, 0u);
            ASSERT_TRUE(frame.Riders.contains(100 * line.Lift));
            const auto& rider = frame.Riders.at(100 * line.Lift);
            ASSERT_GE(rider.Grip, 0);
            EXPECT_FALSE(rider.Seated);
            EXPECT_NEAR(rider.Transform[3].y, 0.0, 1e-4);
            EXPECT_LT(glm::distance(glm::vec2(rider.Transform[3].x, rider.Transform[3].z),
                                    glm::vec2(line.Grips[rider.Grip][3].x, line.Grips[rider.Grip][3].z)),
                      0.5f);
        }
        // Two successive dispatches have both cleared the tow but remain
        // in its FIFO until the tick. Neither may ride the return or stack.
        LiftVisuals::Present(scene, frame, close + 59, false);
        const auto& first = frame.Riders.at(100 * tow.Segment);
        const auto& next = frame.Riders.at(100 * tow.Segment + 1);
        EXPECT_LT(first.Grip, 0);
        EXPECT_LT(next.Grip, 0);
        // The lift's own way out ends in one place: from there each has gone to its own.
        GuestCrowd::Refresh(scene, people);
        const auto stands = [&](u64 rider)
        {
            Guests::Guest guest;
            guest.Id = rider;
            guest.Act = Guests::Activity::WithLift;
            guest.Where = tow.Segment;
            GuestCrowd::Proxy proxy;
            EXPECT_TRUE(GuestCrowd::MapGuest(guest, people, static_cast<f64>(close + 59), 0.0f, proxy));
            return proxy.Position;
        };
        EXPECT_GT(glm::distance(stands(100 * tow.Segment), stands(100 * tow.Segment + 1)), 1.0f);
        AdvanceTo(scene, close + 300);
        LiftVisuals::Present(scene, frame, close + 300, false);
        EXPECT_TRUE(frame.Riders.empty());
        for (const auto object : { tow.Record, bar.Record })
            EXPECT_EQ(frame.Lines.at(object).Status.State, Lifts::LiftState::Stopped);
    }

    TEST_F(KestrelLiftTool, TBarSamplesSnowAtEachSkiersFeet)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, true, 5'000'000, 256, [](f32 x, f32 z)
                               { return 20.0f + 0.2f * x + 0.1f * z; });
        const auto bar = Build(scene, Line(scene, "kestrel.lift.t_bar", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(bar.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ bar.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ bar.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        for (u64 id : { 11u, 12u })
            ASSERT_TRUE(Lifts::Join(scene, bar.Segment, id, Lifts::Skill::Expert));
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, start + 30, false);
        ASSERT_EQ(frame.Riders.size(), 2u);
        ASSERT_GE(frame.Riders.at(11).Grip, 0);
        ASSERT_EQ(frame.Riders.at(11).Grip, frame.Riders.at(12).Grip);
        for (const auto& [id, pose] : frame.Riders)
        {
            const auto root = pose.Transform[3];
            const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { root.x, root.z });
            ASSERT_TRUE(snow);
            EXPECT_NEAR(root.y, *snow, 1e-4);
        }
        EXPECT_NEAR(frame.Riders.at(12).Transform[3].y - frame.Riders.at(11).Transform[3].y, 0.56 * 0.2, 0.002);
    }

    // #2150: the drum and the T keep their shape however far the rope is above the snow.
    TEST_F(KestrelLiftTool, OnlyTheCableOfATBarStretches)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, true, 5'000'000, 256, [](f32 x, f32 z)
                               { return 20.0f + 0.2f * x + 0.1f * z; });
        const auto bar = Build(scene, Line(scene, "kestrel.lift.t_bar", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(bar.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ bar.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ bar.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        // Ten on five bars, and the bars after them go up empty.
        for (u64 id = 1; id <= 10; ++id)
            ASSERT_TRUE(Lifts::Join(scene, bar.Segment, id, Lifts::Skill::Expert));
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, start + 59, false);
        const auto& line = frame.Lines.at(bar.Record);
        std::set<i32> taken;
        for (const auto& [id, pose] : frame.Riders)
        {
            if (pose.Grip >= 0 && pose.FromTop < line.Top.Release)
                taken.insert(pose.Grip);
        }
        ASSERT_EQ(taken.size(), 5u);
        const auto instances = [&](u64 owner) -> const auto&
        { return scene.TryGetEntityWithUUID(UUID(owner))->GetComponent<InstancedMeshComponent>().Instances; };
        ASSERT_NE(line.Drawn[0], 0u);
        ASSERT_NE(line.Drawn[1], 0u);
        const auto& drums = instances(line.Moving);
        const auto& cables = instances(line.Drawn[0]);
        const auto& bars = instances(line.Drawn[1]);
        ASSERT_EQ(cables.Num(), drums.Num());
        ASSERT_EQ(bars.Num(), drums.Num());
        const auto at = [](const InstanceData& part, f32 y)
        { return glm::vec3(part.Transform * glm::vec4(0, y, 0, 1)); };
        i32 paidOut = 0;
        i32 woundIn = 0;
        for (i32 i = 0; i < line.Grips.Num(); ++i)
        {
            const i32 slot = line.FirstCarrier + i;
            for (const auto* rigid : { &drums[slot], &bars[slot] })
            {
                for (i32 axis = 0; axis < 3; ++axis)
                    EXPECT_NEAR(glm::length(glm::vec3(rigid->Transform[axis])), 1.0f, 1e-4f);
            }
            EXPECT_LT(glm::distance(at(cables[slot], -LiftVisuals::kDrumEnd), at(drums[slot], -LiftVisuals::kDrumEnd)), 1e-3f);
            EXPECT_LT(glm::distance(at(cables[slot], -LiftVisuals::kShankTop), at(bars[slot], -LiftVisuals::kShankTop)), 1e-3f);
            const auto end = at(bars[slot], -LiftVisuals::kBarDrop);
            if (!taken.contains(i))
            {
                // Coming back, or going up with nobody behind it: wound in, and further than
                // that only where the rope hangs too low over the slope for it.
                const f32 raised = end.y - at(drums[slot], -LiftVisuals::kBarDrop).y;
                const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { end.x, end.z });
                ASSERT_TRUE(snow);
                EXPECT_GT(raised, -1e-3f);
                EXPECT_GT(end.y - *snow, 0.81f);
                if (raised > 1e-3f)
                    EXPECT_NEAR(end.y - *snow, 0.83f, 0.02f);
                ++woundIn;
                continue;
            }
            const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { end.x, end.z });
            ASSERT_TRUE(snow);
            EXPECT_NEAR(end.y - *snow, 0.83f, 0.02f);
            ++paidOut;
        }
        EXPECT_GT(paidOut, 0);
        EXPECT_GT(woundIn, 0);
    }

    // #2150: on a steep side slope the snow under one rope is higher than under the middle of the line, which
    // is where the clearance is checked. The bar came out below it on whichever side that was.
    TEST_F(KestrelLiftTool, ATBarStaysOutOfTheSnowOnASideSlope)
    {
        auto& scene = *m_Scene;
        // The lines run where the side slope crosses their own level. It is 90 % along the lines and 30 % around their
        // stations, which take at most 50 % (#2157).
        auto& site = StartSite(scene, true, 5'000'000, 256, [](f32 x, f32 z)
                               {
            const f32 middle = std::clamp((std::min(z - 20.0f, 84.0f - z) - 8.0f) / 8.0f, 0.0f, 1.0f);
            const f32 across = std::clamp(std::abs(x - 128.0f) - 50.0f, -20.0f, 20.0f);
            return 40.0f + (0.3f + 0.6f * middle) * across + 0.1f * z; });
        // The rope going up is on +X: over the higher snow on the east side, over the lower on the west.
        for (const f32 x : { 178.0f, 78.0f })
        {
            const auto bar = Build(scene, Line(scene, "kestrel.lift.t_bar", { { x, 20 }, { x, 84 } }));
            ASSERT_NE(bar.Record, 0u);
            Apply(scene, C::kTest, C::ObjectCommand{ bar.Record });
        }
        AdvanceTo(scene, site.TestDurationSeconds);
        for (const auto& record : C::Find(scene)->Records)
            Apply(scene, C::kOpen, C::ObjectCommand{ record.Id });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        // Enough to keep a pair on every bar going up.
        u64 rider = 1;
        for (const auto& lift : Lifts::Find(scene)->Operated)
        {
            for (i32 i = 0; i < 30; ++i)
                ASSERT_TRUE(Lifts::Join(scene, lift.Id, rider++, Lifts::Skill::Expert));
        }
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, start + 59, false);
        ASSERT_EQ(frame.Lines.size(), 2u);
        i32 raised = 0;
        i32 raisedOnReturn = 0;
        for (const auto& [record, line] : frame.Lines)
        {
            const auto instances = [&](u64 owner) -> const auto&
            { return scene.TryGetEntityWithUUID(UUID(owner))->GetComponent<InstancedMeshComponent>().Instances; };
            for (i32 i = 0; i < line.Grips.Num(); ++i)
            {
                const i32 slot = line.FirstCarrier + i;
                const auto& part = instances(line.Drawn[1])[slot].Transform;
                const glm::vec3 end(part * glm::vec4(0, -LiftVisuals::kBarDrop, 0, 1));
                const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { end.x, end.z });
                ASSERT_TRUE(snow);
                // Between the first metres, where it is drawn down, and the top, where it is let go.
                const bool uphill = line.DrawnDown[i] > 0.999f;
                SCOPED_TRACE(std::format("lift {}, {} at x {:.2f}, z {:.2f}", record, uphill ? "up" : "back", end.x, end.z));
                if (line.Arcs[i] > line.Rope.Outgoing() || uphill)
                    EXPECT_GT(end.y - *snow, 0.80f);
                if (uphill)
                    EXPECT_NEAR(end.y - *snow, 0.83f, 0.03f);
                for (i32 axis = 0; axis < 3; ++axis)
                    EXPECT_NEAR(glm::length(glm::vec3(part[axis])), 1.0f, 1e-4f);
                // The cable has no length left, but never turns inside out.
                const auto& cable = instances(line.Drawn[0])[slot].Transform;
                EXPECT_GT(cable[1].y, 0.0f);
                if (line.Grips[i][3].y - end.y < LiftVisuals::kBarDrop - 0.05f)
                    ++(uphill ? raised : raisedOnReturn);
            }
        }
        EXPECT_GT(raised, 0);
        EXPECT_GT(raisedOnReturn, 0);
    }

    // The game cuts the model at two heights and stretches what lies between. A cable that reached
    // past a cut stood out of the drum by a metre and a half.
    // A film showed everybody sitting behind the backrest, a hand's breadth in the hanger. The
    // body's measures are those of the skier's Chair and TBar clips, metres ahead of its feet's
    // middle and above the snow (Loden, the roomiest of the three).
    TEST(KestrelLiftModels, RidersSitOnTheSlatsAndInFrontOfTheBackrest)
    {
        constexpr f32 seatDrop = 2.40f; // LiftVisuals: a chair's rider is this far below the grip
        struct Body
        {
            f32 Low, High; // above the snow
            f32 Back;      // its hindmost point
        };
        constexpr Body hips{ 0.43f, 0.60f, -0.42f };
        constexpr Body chest{ 0.65f, 1.02f, -0.425f };
        constexpr Body head{ 1.07f, 1.25f, -0.358f }; // it is hindmost at the cap's rim, the hanger further up
        constexpr f32 knees = 0.09f;                  // the thighs' end
        for (const auto& [file, seats] : { std::pair{ "SingleChair/SingleChairCarrier.gltf", 1u }, std::pair{ "DoubleChair/DoubleChairCarrier.gltf", 2u } })
        {
            SCOPED_TRACE(file);
            const auto result = MeshImporterRegistry::Get().Import(ProjectDirectory() / "Assets/Models/Lifts" / file);
            ASSERT_TRUE(result.Succeeded()) << result.Error;
            Lifts::Machine machine;
            machine.Aerial = true;
            machine.CarrierCapacity = seats;
            machine.RopeSpeedMm = 2'000;
            const f32 forward = LiftBoarding::PlanValley(machine, 1.2f).CarrierForward;
            // The game turns the chair round: what is behind the rider has a positive z in the file.
            // And it hangs with its seat to the front, as it does with somebody in it.
            const f32 c = std::cos(LiftVisuals::kHangsLoaded), s = std::sin(LiftVisuals::kHangsLoaded);
            const auto hung = [&](const glm::vec3& at)
            { return glm::vec3(-at.x, at.y * c - at.z * s, -at.z * c - at.y * s); };
            // By triangles: a plank has its corners only at its two ends.
            const auto& vertices = result.Source->GetVertices();
            const auto& indices = result.Source->GetIndices();
            const auto frontOf = [&](const Body& body, f32 half)
            {
                const f32 middle = seats > 1 ? 0.28f : 0.0f;
                f32 front = -10.0f;
                for (i32 i = 0; i + 2 < indices.Num(); i += 3)
                {
                    glm::vec3 low(10.0f), high(-10.0f);
                    for (i32 corner = 0; corner < 3; ++corner)
                    {
                        const auto& at = vertices[static_cast<i32>(indices[i + corner])].Position;
                        const glm::vec3 turned = hung(at) + glm::vec3(0.0f, seatDrop, 0.0f);
                        low = glm::min(low, turned);
                        high = glm::max(high, turned);
                    }
                    if (high.y > body.Low && low.y < body.High && high.x > middle - half && low.x < middle + half && high.z < -0.08f)
                        front = std::max(front, high.z);
                }
                return front;
            };
            ASSERT_GT(frontOf(chest, 0.15f), -1.0f) << "control: there is a backrest";
            EXPECT_GT(forward + chest.Back, frontOf(chest, 0.15f)) << "the chest is in front of the planks";
            if (seats == 1)
            {
                ASSERT_GT(frontOf(head, 0.12f), -1.0f) << "control: the hanger goes up behind the head";
                EXPECT_GT(forward + head.Back, frontOf(head, 0.12f)) << "and the head in front of the hanger";
            }
            else
                EXPECT_LT(frontOf(head, 0.12f), -1.0f) << "the hanger goes up between the two";
            EXPECT_LT(forward + chest.Back, frontOf(chest, 0.15f) + 0.06f) << "but near enough to lean back";
            f32 seatFront = -10.0f, seatBack = 10.0f;
            for (const auto& vertex : vertices)
            {
                if (vertex.Position.y < -1.95f)
                {
                    seatFront = std::max(seatFront, hung(vertex.Position).z);
                    seatBack = std::min(seatBack, hung(vertex.Position).z);
                }
            }
            ASSERT_LT(seatBack, seatFront - 0.3f);
            EXPECT_GT(forward + hips.Back, seatBack) << "the hips are on the seat";
            EXPECT_LT(forward - 0.08f, seatFront) << "all of them";
            EXPECT_GT(forward + knees, seatFront) << "and the legs hang over its front";
        }
    }

    // Far away they are drawn from simpler levels (#2354). A model whose chain stops early costs its
    // full triangles at every distance, and nothing in the picture says so.
    TEST(KestrelLiftModels, EveryLiftAndTheCoachHaveSimplerLevels)
    {
        const auto models = ProjectDirectory() / "Assets/Models";
        for (const char* file : { "Lifts/SingleChair/SingleChairCarrier", "Lifts/SingleChair/SingleChairTower", "Lifts/SingleChair/SingleChairValleyStation",
                                  "Lifts/SingleChair/SingleChairTopStation", "Lifts/DoubleChair/DoubleChairCarrier", "Lifts/DoubleChair/DoubleChairTower",
                                  "Lifts/DoubleChair/DoubleChairValleyStation", "Lifts/DoubleChair/DoubleChairTopStation", "Lifts/TBar/TBarCarrier",
                                  "Lifts/TBar/TBarTower", "Lifts/TBar/TBarValleyStation", "Lifts/TBar/TBarTopStation", "Lifts/RopeTow/RopeTowHandle",
                                  "Lifts/RopeTow/RopeTowPost", "Lifts/RopeTow/RopeTowDrive", "Lifts/RopeTow/RopeTowReturn", "Vehicles/PostCoach/PostCoachBody",
                                  "Vehicles/PostCoach/PostCoachLoad", "Props/RescueSled/RescueSled" })
        {
            SCOPED_TRACE(file);
            const auto path = models / (std::string(file) + ".gltf");
            const auto result = MeshImporterRegistry::Get().Import(path);
            ASSERT_TRUE(result.Succeeded()) << result.Error;
            MeshOptimization::AutoLODSettings settings;
            MeshImportSettings saved;
            if (MeshImport::LoadForModel(path.string(), saved))
                saved.ApplyTo(settings);
            const auto began = std::chrono::steady_clock::now();
            const auto chain = MeshOptimization::BuildAutoLODChain(*result.Source, settings);
            const f64 took = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
            const f32 extent = MeshOptimization::MeasureModelExtent(*result.Source);
            std::cout << std::format("[LiftLevels] {} {:.1f} ms:", file, took);
            // The distance from which a level is off by less than a pixel, at 1080 lines and 45 degrees.
            for (const auto& level : chain)
                std::cout << std::format(" {}@{:.0f}m", level.TriangleCount, level.Error * extent * 1304.0f);
            std::cout << '\n';
            ASSERT_GE(chain.Num(), 3);
            EXPECT_LT(chain.Last().TriangleCount * 3, chain[0].TriangleCount);
        }
    }

    // Every height of a tower is a mesh of its own. It takes the order of its triangles and the triangles of its
    // shadow from the model, and these must still be the tower's after it was stretched.
    TEST(KestrelLiftModels, AFittedTowerKeepsTheOrderOfItsModel)
    {
        const auto result = MeshImporterRegistry::Get().Import(ProjectDirectory() / "Assets/Models/Lifts/DoubleChair/DoubleChairTower.gltf");
        ASSERT_TRUE(result.Succeeded()) << result.Error;
        Ref<MeshSource> imported = result.Source;
        MeshSource& model = *imported.Raw();
        ASSERT_TRUE(MeshOptimization::OptimizeMesh(model));
        model.SetPreOptimized(true);
        ASSERT_TRUE(model.HasShadowIndices());
        const auto fitted = LiftVisuals::BuildFittedTowerMesh(model, 10.91f, 14.0f);
        EXPECT_TRUE(fitted->IsPreOptimized());
        EXPECT_TRUE(std::ranges::equal(fitted->GetIndices(), model.GetIndices()));
        EXPECT_GT(fitted->GetBoundingBox().GetSize().y, model.GetBoundingBox().GetSize().y + 3.0f) << "the tower was not fitted";

        using Corner = std::array<f32, 3>;
        const auto triangles = [&](const TArray<u32>& indices)
        {
            std::vector<std::array<Corner, 3>> all;
            for (i32 i = 0; i + 2 < indices.Num(); i += 3)
            {
                std::array<Corner, 3> triangle;
                for (i32 k = 0; k < 3; ++k)
                {
                    const glm::vec3 at = fitted->GetVertices()[indices[i + k]].Position;
                    triangle[static_cast<sizet>(k)] = { at.x, at.y, at.z };
                }
                std::ranges::sort(triangle);
                all.push_back(triangle);
            }
            std::ranges::sort(all);
            return all;
        };
        ASSERT_EQ(fitted->GetShadowIndices().Num(), fitted->GetIndices().Num());
        EXPECT_TRUE(triangles(fitted->GetShadowIndices()) == triangles(fitted->GetIndices())) << "the shadow is another tower's";
    }

    TEST(KestrelLiftModels, TheTBarModelComesApartAtTheCable)
    {
        const auto result = MeshImporterRegistry::Get().Import(ProjectDirectory() / "Assets/Models/Lifts/TBar/TBarCarrier.gltf");
        ASSERT_TRUE(result.Succeeded()) << result.Error;
        const auto& vertices = result.Source->GetVertices();
        const auto& indices = result.Source->GetIndices();
        constexpr f32 slack = 1e-4f;
        std::array<u32, 3> triangles{};
        for (i32 i = 0; i + 2 < indices.Num(); i += 3)
        {
            const auto [low, high] = std::minmax({ vertices[indices[i]].Position.y, vertices[indices[i + 1]].Position.y, vertices[indices[i + 2]].Position.y });
            if (low >= -LiftVisuals::kDrumEnd - slack)
                ++triangles[0];
            else if (high <= -LiftVisuals::kDrumEnd + slack && low >= -LiftVisuals::kShankTop - slack)
                ++triangles[1];
            else if (high <= -LiftVisuals::kShankTop + slack)
                ++triangles[2];
            else
                ADD_FAILURE() << "a triangle from " << low << " to " << high << " m crosses a cut";
        }
        EXPECT_GT(triangles[0], 100u);
        EXPECT_EQ(triangles[1], 12u) << "six sides of cable";
        EXPECT_GT(triangles[2], 100u);
    }

    TEST_F(KestrelLiftTool, SlopedSupportsAndMotionHistoryFollowTheRebasedOriginOnce)
    {
        auto& scene = *m_Scene;
        StartSite(scene, true);
        const auto built = Build(scene, Line(scene, "kestrel.lift.single_chair", { { 40, 10 }, { 40, 246 } }, 2.0f));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        LiftVisuals::World world;
        LiftVisuals::Present(scene, world, 0.0, false);
        const auto& visual = world.Lines.at(built.Record);
        for (const auto& support : visual.Layout.Supports)
        {
            const glm::dvec3 p(41.2, support.Ground + support.Height, 10 + support.Distance);
            EXPECT_TRUE(std::ranges::any_of(visual.Rope.Points(), [&](const auto& point)
                                            { return glm::distance(p, point.Position) < 1e-4; }));
        }
        auto entity = scene.TryGetEntityWithUUID(UUID(visual.Moving));
        ASSERT_TRUE(entity);
        const auto& instances = entity->GetComponent<InstancedMeshComponent>().Instances;
        ASSERT_FALSE(instances.IsEmpty());
        const auto before = instances[0];
        LiftVisuals::Present(scene, world, 0.5, false);
        EXPECT_EQ(before.StableID, instances[0].StableID);
        EXPECT_TRUE(entity->GetComponent<InstancedMeshComponent>().UseGPUSceneHistory);
        const auto current = instances[0];
        const glm::vec3 shift(-200, 12, 400);
        scene.RebaseOrigin(shift);
        EXPECT_LT(glm::distance(instances[0].Transform[3], current.Transform[3] + glm::vec4(shift, 0)), 1e-5f);
    }

    TEST_F(KestrelLiftTool, DoubleChairBoardsAtTheLowerStationOnAnExactPass)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, start, false);
        const auto bottom = frame.Lines.at(built.Record).Grips[0][3];

        // 125 * 8182 ms = 17 ticks and exactly 2.75 seconds. The selected
        // grip can round to the last fraction of the lower turn instead of zero.
        constexpr u64 tick = start + 17 * 60;
        AdvanceTo(scene, tick, 0);
        constexpr u64 rider = Lifts::kGuestRiderBit | 11;
        ASSERT_TRUE(Lifts::Join(scene, built.Segment, rider, Lifts::Skill::Expert));
        LiftVisuals::Present(scene, frame, tick + 2.74, false);
        EXPECT_FALSE(frame.Riders.contains(rider));
        LiftVisuals::Present(scene, frame, tick + 2.75, false);
        ASSERT_TRUE(frame.Riders.contains(rider));
        const auto grip = frame.Riders.at(rider).Grip;
        ASSERT_GE(grip, 0);
        const auto& line = frame.Lines.at(built.Record);
        EXPECT_EQ(line.Occupied, 1u);
        EXPECT_LT(glm::distance(line.Grips[grip][3], bottom), 1e-4f);
        // The chair takes the guest before the next tick.
        EXPECT_EQ(line.Queue, 0u);
        LiftVisuals::Present(scene, frame, tick + 2.76, false);
        EXPECT_EQ(frame.Riders.at(rider).Grip, grip);
    }

    TEST_F(KestrelLiftTool, DoubleChairKeepsTheProjectedSeatWhenLoadingMissesASlot)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        Apply(scene, Lifts::kSetLoadingDisruptionCommand, Lifts::LoadingDisruptionCommand{ 1, 0 });
        constexpr u64 rider = Lifts::kGuestRiderBit | 11;
        ASSERT_TRUE(Lifts::Join(scene, built.Segment, rider, Lifts::Skill::Beginner));

        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, start, false);
        LiftVisuals::Present(scene, frame, start + 59.99, false);
        ASSERT_TRUE(frame.Riders.contains(rider));
        const auto projected = frame.Riders.at(rider);
        ASSERT_GE(projected.Grip, 0);
        AdvanceTo(scene, start + 60);
        LiftVisuals::Present(scene, frame, start + 60, false);
        const auto* lifts = Lifts::Find(scene);
        ASSERT_NE(lifts, nullptr);
        const auto* lift = Lifts::FindLift(*lifts, built.Segment);
        ASSERT_NE(lift, nullptr);
        ASSERT_EQ(lift->SeatsMissedToday, 1u);
        ASSERT_TRUE(frame.Riders.contains(rider));
        const auto& committed = frame.Riders.at(rider);
        EXPECT_EQ(projected.Grip, committed.Grip);
        // Only 10 ms of travel at 2.2 m/s, with no switch across the chair.
        EXPECT_NEAR(glm::distance(projected.Transform[3], committed.Transform[3]), 0.022, 0.001);
    }

    TEST_F(KestrelLiftTool, DoubleChairStartsTestingBetweenTicksWithoutSkippingGrips)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false).TestDurationSeconds = 120; // still testing after the first tick
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(built.Record, 0u);
        LiftVisuals::World frame;
        const auto sample = [&](f64 time) -> const LiftVisuals::Line&
        {
            LiftVisuals::Present(scene, frame, time, false);
            return frame.Lines.at(built.Record);
        };
        auto& wind = scene.GetWindSettings();
        wind.Enabled = true;
        wind.Direction = { 1, 0, 0 };
        wind.Speed = 5.0f;
        wind.GustStrength = 0.0f;
        ASSERT_EQ(sample(10.0).Status.State, Lifts::LiftState::Stopped);
        const auto upright = sample(10.0).Grips[0][0];
        const auto stopped = sample(10.0).Travel;
        const auto owner = sample(10.0).Owners[0];
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        auto rope = scene.TryGetEntityWithUUID(UUID(owner));
        ASSERT_TRUE(rope);
        scene.DestroyEntity(*rope);
        ASSERT_EQ(sample(10.1).Status.State, Lifts::LiftState::TestRun);
        EXPECT_LT(glm::distance(sample(10.1).Grips[0][0], upright), 1e-5f);
        EXPECT_NE(sample(10.1).Owners[0], owner);
        EXPECT_NEAR(sample(10.1).Travel - stopped, 0.22, 1e-6);
        const auto& moving = sample(11.1).Grips[0];
        EXPECT_NEAR(std::atan2(moving[0].y, moving[1].y), 0.02 + 0.04 * std::sin(3.0) * std::exp(-0.7), 1e-5);
        const auto before = sample(59.9).Travel;
        AdvanceTo(scene, 60);
        ASSERT_EQ(sample(60.0).Status.State, Lifts::LiftState::TestRun);
        EXPECT_NEAR(sample(60.0).Travel - before, 0.22, 1e-6);
        EXPECT_NEAR(sample(60.0).Travel - stopped, 50.0 * 2.2, 1e-6);
    }

    // Chairs, trees and snow answer one gust (#2094). Every chair of the line
    // leans as the scene's wind says at its own place, however far the game's
    // clock has run: on that clock a fast game would shake them.
    TEST_F(KestrelLiftTool, ChairsSwingInTheScenesWindAtEveryGameSpeed)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(built.Record, 0u);
        auto& settings = scene.GetWindSettings();
        settings.Enabled = true;
        settings.Direction = { 0.6f, 0.0f, 0.8f };
        settings.Speed = 6.0f;
        settings.GustStrength = 1.5f;
        settings.GustFrequency = 0.13f;
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, 10.0, false);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        LiftVisuals::Present(scene, frame, 10.1, false);

        const auto wind = scene.GetWindField();
        // The swing of the start has died down by then.
        for (const f64 displayed : { 41.0, 47.3 })
        {
            LiftVisuals::Present(scene, frame, displayed, false);
            const auto& line = frame.Lines.at(built.Record);
            ASSERT_EQ(line.Status.State, Lifts::LiftState::TestRun);
            f32 least = 1.0f;
            f32 most = -1.0f;
            for (const auto& grip : line.Grips)
            {
                const glm::vec3 across = glm::normalize(glm::vec3(grip[0].x, 0.0f, grip[0].z));
                const f32 expected = glm::dot(wind.VelocityAt(glm::vec3(grip[3])), across) * 0.004f;
                const f32 roll = std::atan2(grip[0].y, grip[1].y);
                EXPECT_NEAR(roll, expected, 5e-4f) << "at " << displayed << " s, z " << grip[3].z;
                least = std::min(least, std::abs(roll));
                most = std::max(most, std::abs(roll));
            }
            EXPECT_LT(least, 0.01f) << "no chair stands in a lull";
            EXPECT_GT(most, 0.02f) << "no chair leans in the gust";
        }
    }

    // The cable stays on a station's guide wheels too (#2147). On a slope the
    // straight line from the wheel to the first tower passes well above them, so
    // a sway measured from the wheel would pull the cable off its guides.
    TEST_F(KestrelLiftTool, TheSwayingCableStaysOnTheGuideWheelsOfAStationOnASlope)
    {
        auto& scene = *m_Scene;
        constexpr f32 start = 40.0f;
        StartSite(scene, true, 5'000'000, 256.0f, [](f32, f32 z)
                  { return 5.0f + 0.45f * std::min(z, 180.0f); });
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 128.0f, start }, { 128.0f, start + 60.0f } }));
        ASSERT_NE(built.Record, 0u);
        auto& settings = scene.GetWindSettings();
        settings.Enabled = true;
        settings.Direction = { 1.0f, 0.0f, 0.0f };
        settings.Speed = 15.0f;
        settings.GustStrength = 0.0f;
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, 10.0, false);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        LiftVisuals::Present(scene, frame, 10.1, false);
        const auto& line = frame.Lines.at(built.Record);
        const f64 wheel = line.Layout.Supports[0].Ground + line.Layout.Supports[0].Height;
        const auto anchor = line.Rope.Points()[0].Position;
        u32 level = 0;
        // Every chair passes the level piece of the valley station once a lap.
        for (f64 displayed = 41.0; displayed < 66.0; displayed += 0.25)
        {
            LiftVisuals::Present(scene, frame, displayed, false);
            ASSERT_GT(line.Sway[1], 0.05f) << "no wind on the first span";
            for (i32 i = 0; i < line.Grips.Num(); ++i)
            {
                const glm::dvec3 rest(line.Rope.Grip(line.Arcs[i])[3]);
                if (rest.z < start || rest.z > start + 2.7)
                    continue;
                ++level;
                EXPECT_NEAR(rest.y, wheel, 1e-3) << "the rope is not level here, so this shows nothing";
                EXPECT_NEAR(line.Grips[i][3].x, rest.x, 1e-3) << "a chair is off the guide wheels, " << rest.z - start << " m from the axle";
            }
        }
        EXPECT_GT(level, 10u);
        const auto cable = scene.TryGetEntityWithUUID(UUID(line.Owners[1]));
        ASSERT_TRUE(cable);
        const auto& drawn = cable->GetComponent<InstancedMeshComponent>().Instances[0].Transform;
        const glm::dvec3 guide(128.0 + 0.5 * line.Gauge, wheel, start + 2.7);
        const glm::vec3 at(drawn * glm::vec4(glm::vec3(guide - anchor), 1.0f));
        EXPECT_NEAR(at.x, guide.x, 1e-3) << "the first span left the guide wheels";
    }

    // The cable itself moves in that gust (#2094): each span leans aside by its
    // sag, its chairs with it, and stays on the wheels of the towers.
    TEST_F(KestrelLiftTool, TheCableSwaysBetweenTheTowersAndCarriesItsChairs)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 220 } }));
        ASSERT_NE(built.Record, 0u);
        auto& settings = scene.GetWindSettings();
        settings.Enabled = true;
        settings.Direction = { 1.0f, 0.0f, 0.0f };
        settings.Speed = 8.0f;
        settings.GustStrength = 0.0f;
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, 10.0, false);
        const auto& line = frame.Lines.at(built.Record);
        for (const f32 sway : line.Sway)
            EXPECT_NEAR(sway, 0.0f, 1e-6f) << "a line that has not run hangs straight";
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        LiftVisuals::Present(scene, frame, 10.1, false);

        // The spans hang from the towers and the stations' guide wheels.
        const auto& supports = line.Hung.Supports;
        ASSERT_EQ(line.Cables, supports.Num());
        const auto anchor = line.Rope.Points()[0].Position;
        // Every chord is drawn once, with the span it hangs in, on both runs.
        const auto pieces = LiftVisuals::CablePieces(line);
        ASSERT_EQ(pieces.Num(), line.Cables);
        i32 chords = 0;
        for (i32 piece = 0; piece < pieces.Num(); ++piece)
        {
            u32 up = 0;
            u32 down = 0;
            for (const auto& chord : pieces[piece])
            {
                ++chords;
                ++(chord.Transform[3].x > 40.0f ? up : down);
                const f32 half = 0.5f * std::abs(chord.Transform[2].z);
                if (piece == 0)
                {
                    EXPECT_TRUE(chord.Transform[3].z < 20.0 + supports[0].Distance || chord.Transform[3].z > 20.0 + supports.Last().Distance) << chord.Transform[3].z;
                    continue;
                }
                EXPECT_GE(chord.Transform[3].z - half, 20.0 + supports[piece - 1].Distance - 1e-3) << "piece " << piece;
                EXPECT_LE(chord.Transform[3].z + half, 20.0 + supports[piece].Distance + 1e-3) << "piece " << piece;
            }
            EXPECT_GT(up, 0u) << "piece " << piece;
            EXPECT_GT(down, 0u) << "piece " << piece;
        }
        EXPECT_EQ(chords, line.Rope.Points().Num() - 1);
        // The line runs along +Z, so the crosswind and the sway are along X.
        f32 furthest = 0.0f;
        const auto check = [&](f64 displayed)
        {
            LiftVisuals::Present(scene, frame, displayed, false);
            const auto wind = scene.GetWindField();
            for (i32 span = 1; span < supports.Num(); ++span)
            {
                const auto& a = supports[span - 1];
                const auto& b = supports[span];
                const f64 low = 20.0 + a.Distance;
                const f64 high = 20.0 + b.Distance;
                const glm::vec3 middle(40.0f, a.Ground + a.Height, 0.5 * (low + high));
                const f32 expected = std::tan(std::clamp(wind.VelocityAt(middle).x * 0.012f, -line.SwingLimit, line.SwingLimit));
                EXPECT_NEAR(line.Sway[span], expected, 1e-4f) << "span " << span;
                const auto aside = [&](const glm::dvec3& at)
                {
                    const f64 chord = glm::mix(a.Ground + a.Height, b.Ground + b.Height, (at.z - low) / (high - low));
                    return static_cast<f64>(line.Sway[span]) * (chord - at.y);
                };
                const auto cable = scene.TryGetEntityWithUUID(UUID(line.Owners[span]));
                ASSERT_TRUE(cable);
                const auto& drawn = cable->GetComponent<InstancedMeshComponent>().Instances;
                ASSERT_EQ(drawn.Num(), 1);
                for (const auto& point : line.Rope.Points())
                {
                    if (point.Position.z < low - 1e-6 || point.Position.z > high + 1e-6)
                        continue;
                    const glm::vec3 rest(point.Position + glm::dvec3(aside(point.Position), 0.0, 0.0));
                    const glm::vec3 at(drawn[0].Transform * glm::vec4(glm::vec3(point.Position - anchor), 1.0f));
                    EXPECT_LT(glm::distance(at, rest), 1e-3f) << "the cable at z " << point.Position.z;
                    if (std::abs(point.Position.z - low) < 1e-6 || std::abs(point.Position.z - high) < 1e-6)
                        EXPECT_NEAR(at.x, point.Position.x, 1e-3) << "the cable left the wheels at z " << point.Position.z;
                }
                for (i32 i = 0; i < line.Grips.Num(); ++i)
                {
                    const glm::dvec3 rest(line.Rope.Grip(line.Arcs[i])[3]);
                    if (rest.z <= low || rest.z >= high)
                        continue;
                    const glm::dvec3 grip(line.Grips[i][3]);
                    EXPECT_NEAR(grip.x - rest.x, aside(rest), 1e-3) << "a chair left the cable at z " << rest.z;
                    EXPECT_NEAR(grip.y, rest.y, 1e-3);
                    EXPECT_NEAR(grip.z, rest.z, 1e-3);
                    furthest = std::max(furthest, static_cast<f32>(std::abs(grip.x - rest.x)));
                }
            }
        };
        ASSERT_NO_FATAL_FAILURE(check(41.0));
        EXPECT_GT(furthest, 0.03f) << "no part of the cable moved";
        // Each span answers the gust that stands over it.
        settings.GustStrength = 1.5f;
        settings.Direction = { 0.6f, 0.0f, 0.8f };
        ASSERT_NO_FATAL_FAILURE(check(47.3));
    }

    TEST_F(KestrelLiftTool, ProjectedUnloadKeepsBothSeatsAndTheDispatchDeadlineAtTheTick)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 51 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        for (u64 id = 1; id <= 10; ++id)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, id, Lifts::Skill::Expert));

        LiftVisuals::World frame;
        const auto sample = [&](f64 elapsed)
        { LiftVisuals::Present(scene, frame, start + elapsed, false); };
        sample(0);
        // The fifth pass is at 40.910 s. Dispatch records 40 s, giving
        // a deadline of 61. Its chair comes round the top wheel just after 55.
        sample(56);
        const auto gliding = frame.Riders.at(9);
        ASSERT_LT(gliding.Grip, 0);
        sample(60);
        const auto left = frame.Riders.at(9).Transform;
        const auto right = frame.Riders.at(10).Transform;
        EXPECT_GT(left[3].x - gliding.Transform[3].x, 1.0f) << "out to the side, off the chairs' way";
        const auto& summit = frame.Lines.at(built.Record);
        const glm::vec3 clear = summit.Stations[1].PointAt({ summit.Top.Clear, 0.0f, 0.0f }, summit.Yaw);
        EXPECT_LT(glm::distance(glm::vec3(left[3]), clear), 0.5f) << "stopped clear of the station a second before the machine hands it back";
        EXPECT_NEAR(glm::distance(left[3], right[3]), 0.92f, 1e-3f);
        AdvanceTo(scene, start + 60);
        sample(60);
        ASSERT_EQ(frame.Riders.size(), 2u);
        EXPECT_LT(glm::distance(left[3], frame.Riders.at(9).Transform[3]), 1e-4f);
        EXPECT_LT(glm::distance(right[3], frame.Riders.at(10).Transform[3]), 1e-4f);
        sample(61);
        EXPECT_NEAR(frame.Riders.at(9).Transform[3].y, 0.0f, 1e-4f);
    }

    TEST_F(KestrelLiftTool, ProjectedUnloadKeepsTheChairWhenAnOlderRideDelaysSeveralPasses)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 51 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        // Model a rider already on the line under an older, slower
        // definition. Dispatch must keep that arrival ahead of the queue.
        const auto* lift = Lifts::FindLift(*Lifts::Find(scene), built.Segment);
        ASSERT_NE(lift, nullptr);
        const_cast<Lifts::Lift&>(*lift).Line.Add({ 99, start + 70, Lifts::Skill::Expert });
        for (u64 id = 1; id <= 12; ++id)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, id, Lifts::Skill::Expert));
        auto& wind = scene.GetWindSettings();
        wind.Enabled = true;
        wind.Direction = { 1, 0, 0 };
        wind.Speed = 25.0f;
        wind.GustStrength = 0.0f;
        LiftVisuals::World frame;
        const auto sample = [&](f64 elapsed)
        { LiftVisuals::Present(scene, frame, start + elapsed, false); };
        sample(0);
        sample(60);
        const auto waiting = frame.Riders.at(9);
        const auto left = frame.Riders.at(11);
        const auto right = frame.Riders.at(12);
        ASSERT_LT(waiting.Grip, 0);
        ASSERT_GE(left.Grip, 0);
        AdvanceTo(scene, start + 60);
        sample(60);
        EXPECT_EQ(frame.Riders.at(11).Grip, left.Grip);
        EXPECT_LT(glm::distance(frame.Riders.at(11).Transform[3], left.Transform[3]), 1e-4f);
        EXPECT_LT(glm::distance(frame.Riders.at(12).Transform[3], right.Transform[3]), 1e-4f);
        EXPECT_LT(glm::distance(frame.Riders.at(9).Transform[3], waiting.Transform[3]), 1e-4f);
        EXPECT_GT(frame.Riders.at(7).Since - waiting.Since, 8.0) << "one chair apart";

        // A newly opened view has no projected seat records. It must not
        // collapse the thirteen equal arrival times onto a single grip.
        LiftVisuals::World cold;
        LiftVisuals::Present(scene, cold, start + 60, false);
        ASSERT_EQ(cold.Riders.size(), 13u);
        EXPECT_EQ(cold.Lines.at(built.Record).Occupied, 2u);
        EXPECT_LT(cold.Riders.at(9).Grip, 0);
        EXPECT_GT(cold.Riders.at(7).Since - cold.Riders.at(9).Since, 8.0);
        EXPECT_NEAR(glm::distance(cold.Riders.at(11).Transform[3], cold.Riders.at(12).Transform[3]), 0.56f, 1e-4f);
        // By +64 the first grip has already come around to unload another pair.
        // The wind that moves it must move nobody who is off it.
        sample(64);
        const auto first = frame.Riders.at(1).Transform;
        const auto last = frame.Riders.at(11).Transform;
        ASSERT_LT(frame.Riders.at(11).Grip, 0) << "the sixth pass at +49.092, due at +70 with the inherited rider";
        EXPECT_NEAR(first[0].y, 0.0f, 1e-5f);
        EXPECT_NEAR(first[3].y, 0.0f, 1e-4f) << "long since on the snow";
        wind.Direction = { -1, 0, 0 };
        sample(64);
        EXPECT_LT(glm::distance(first[3], frame.Riders.at(1).Transform[3]), 1e-4f);
        EXPECT_LT(glm::distance(last[3], frame.Riders.at(11).Transform[3]), 1e-4f);
        AdvanceTo(scene, start + 120);
        sample(120);
        EXPECT_TRUE(frame.Riders.empty());
        EXPECT_TRUE(frame.Lines.at(built.Record).Delayed.empty());
    }

    TEST_F(KestrelLiftTool, AnInheritedPassengerStaysAheadOfRecordedChairsOnALongHold)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 51 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        const auto* lift = Lifts::FindLift(*Lifts::Find(scene), built.Segment);
        ASSERT_NE(lift, nullptr);
        const_cast<Lifts::Lift&>(*lift).Line.Add({ 99, start + 91, Lifts::Skill::Expert });
        for (u64 id = 1; id <= 12; ++id)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, id, Lifts::Skill::Expert));
        LiftVisuals::World frame;
        LiftVisuals::Present(scene, frame, start + 60, false);
        const auto prior = frame.Riders.at(99);
        ASSERT_LT(prior.Grip, 0);
        AdvanceTo(scene, start + 60);
        LiftVisuals::Present(scene, frame, start + 60, false);
        EXPECT_LT(glm::distance(frame.Riders.at(99).Transform[3], prior.Transform[3]), 1e-4f);
        EXPECT_GT(frame.Riders.at(99).Since - frame.Riders.at(1).Since, 1.0);
        EXPECT_EQ(frame.Lines.at(built.Record).Occupied, 2u);
        for (const auto& [id, pose] : frame.Riders)
            if (pose.Grip >= 0)
                EXPECT_TRUE(id == 11 || id == 12);
    }

    TEST_F(KestrelLiftTool, RidersGetOffUprightAndStandOnTheSnowClearOfTheStation)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 51 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        for (u64 id : { 11u, 12u })
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, id, Lifts::Skill::Expert));
        auto& wind = scene.GetWindSettings();
        wind.Enabled = true;
        wind.Direction = { 1, 0, 0 };
        wind.Speed = 25.0f;
        wind.GustStrength = 0.0f;
        LiftVisuals::World frame;
        const auto sample = [&](f64 elapsed)
        { LiftVisuals::Present(scene, frame, start + elapsed, false); };
        sample(0);
        const auto& line = frame.Lines.at(built.Record);
        const f64 contact = 8.182 + line.Rope.Outgoing() / (2.2 * line.ArcScale);
        sample(contact - 0.001);
        ASSERT_TRUE(frame.Riders.at(11).Seated);
        ASSERT_GT(frame.Riders.at(11).Transform[0].y, 0.05f) << "the wind has the chair at an angle";
        // Off the chair that goes round the wheel, and not swinging with it any more.
        f32 height = LiftBoarding::PlanSummit(line.Machine, 0.5f * line.Gauge).Path.Points[0].At.y + 1e-3f;
        for (const f64 since : { 0.001, 1.0, 2.0, 3.0, 4.0, 6.0 })
        {
            sample(contact + since);
            for (const u64 id : { 11u, 12u })
            {
                const auto& rider = frame.Riders.at(id);
                ASSERT_LT(rider.Grip, 0);
                EXPECT_NEAR(rider.Transform[0].y, 0.0f, 1e-5f);
                EXPECT_LE(rider.Transform[3].y, height) << "from the deck down to the snow, never up again";
            }
            height = std::max(frame.Riders.at(11).Transform[3].y, frame.Riders.at(12).Transform[3].y) + 1e-3f;
        }
        const auto end = frame.Riders.at(11).Transform;
        const glm::vec3 clear = line.Stations[1].PointAt({ line.Top.Clear, 0.0f, 0.0f }, line.Yaw);
        EXPECT_NEAR(end[3].y, 0.0f, 1e-4f);
        EXPECT_LT(glm::distance(glm::vec3(end[3]), clear), 0.5f);
        EXPECT_NEAR(glm::distance(end[3], frame.Riders.at(12).Transform[3]), 0.92f, 1e-3f);

        // Of two rides that end inside a tick the later one says where a guest sat, in whichever
        // order the lifts are drawn (#2191).
        ASSERT_TRUE(frame.Seats.contains(11));
        const auto own = frame.Seats.at(11);
        for (const f64 later : { 5.0, -5.0 })
        {
            frame.Seats[11] = { own.Lift + 1, 1u - own.Index, own.Delivery + later };
            sample(contact + 6.0);
            EXPECT_EQ(frame.Seats.at(11).Lift, later > 0.0 ? own.Lift + 1 : own.Lift);
        }
    }

    TEST_F(KestrelLiftTool, RidersOnASlopeBoardOverTheDeckAndMeetTheSnowAfterAStop)
    {
        auto& scene = *m_Scene;
        // The line is too short for a tower, so its rope clears the edge of the top station's level ground on a gentle
        // slope only.
        auto& site = StartSite(scene, true, 5'000'000, 256, [](f32, f32 z)
                               { return 20.0f + 0.08f * z; });
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 51 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        for (u64 id : { 11u, 12u })
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, id, Lifts::Skill::Expert));
        LiftVisuals::World frame;
        const auto sample = [&](f64 elapsed)
        { LiftVisuals::Present(scene, frame, start + elapsed, false); };
        sample(0);
        const auto& line = frame.Lines.at(built.Record);
        for (const f64 elapsed : { 8.3, 8.9, 9.5 })
        {
            sample(elapsed);
            for (const u64 id : { 11u, 12u })
            {
                ASSERT_TRUE(frame.Riders.at(id).Seated);
                EXPECT_GE(frame.Riders.at(id).Transform[3].y, line.Stations[0].Origin.y + line.Bottom.Mark.y) << "the seat comes in over the deck";
            }
        }
        const f64 contact = 8.182 + line.Rope.Outgoing() / (2.2 * line.ArcScale);
        sample(contact + 2.0);
        const auto held = frame.Riders.at(11).Transform[3];
        Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, C::Safety });
        sample(contact + 5.0);
        EXPECT_LT(glm::distance(held, frame.Riders.at(11).Transform[3]), 1e-4f);
        Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, 0 });
        sample(contact + 5.001);
        EXPECT_LT(glm::distance(held, frame.Riders.at(11).Transform[3]), 0.005f);
        sample(contact + 11.0);
        for (const u64 id : { 11u, 12u })
        {
            const auto root = frame.Riders.at(id).Transform[3];
            EXPECT_GT(root.x, 40.0f + line.Bottom.HalfGauge + 1.5f);
            const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { root.x, root.z });
            ASSERT_TRUE(snow);
            EXPECT_NEAR(root.y, *snow, 0.03f);
        }
    }

    TEST_F(KestrelLiftTool, EveryChairReachesTheTopBeforeTheMachineHandsItsRidersBack)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false, 5'000'000, 4100);
        const auto late = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 40 }, { 40, 600 }, { 40, 620 } }, 13));
        const auto early = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 80, 20 }, { 80, 51 } }));
        const auto longLine = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 120, 20 }, { 120, 40 }, { 120, 4000 }, { 120, 4020 } }, 13));
        ASSERT_NE(late.Record, 0u);
        ASSERT_NE(early.Record, 0u);
        ASSERT_NE(longLine.Record, 0u);
        for (const auto object : { late.Record, early.Record, longLine.Record })
            Apply(scene, C::kTest, C::ObjectCommand{ object });
        AdvanceTo(scene, site.TestDurationSeconds);
        for (const auto object : { late.Record, early.Record, longLine.Record })
            Apply(scene, C::kOpen, C::ObjectCommand{ object });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        ASSERT_TRUE(Lifts::Join(scene, early.Segment, 11, Lifts::Skill::Expert));
        for (u64 id = 12; id <= 20; ++id)
            ASSERT_TRUE(Lifts::Join(scene, late.Segment, id, Lifts::Skill::Expert));
        ASSERT_TRUE(Lifts::Join(scene, longLine.Segment, 21, Lifts::Skill::Expert));
        LiftVisuals::World frame;
        const auto sample = [&](f64 elapsed)
        { LiftVisuals::Present(scene, frame, start + elapsed, false); };
        sample(10);
        const auto contact = [&](u64 object)
        {
            const auto& line = frame.Lines.at(object);
            return 8.182 + line.Rope.Outgoing() / (2.2 * line.ArcScale);
        };
        const f64 first = contact(early.Record);
        sample(first - 0.01);
        ASSERT_TRUE(frame.Riders.at(11).Seated);
        sample(first + 0.01);
        EXPECT_LT(frame.Riders.at(11).Grip, 0) << "off at once: nobody waits on a chair for the machine";

        // Towers close to both stations make the rope longer than the line. The first
        // chair passes at 8.182 and is recorded at 8, the fifth at 40.910 and 40: it has
        // the least time to spare.
        AdvanceTo(scene, start + 240);
        const auto before = StateDigest::Compute(scene);
        sample(281); // 8 + ceil(600 / 2.2), still on the last span
        const f64 last = contact(late.Record);
        const auto chair = frame.Riders.at(12).Grip;
        ASSERT_GE(chair, 0);
        sample(last - 0.01);
        ASSERT_EQ(frame.Riders.at(12).Grip, chair);
        sample(last + 0.01);
        EXPECT_LT(frame.Riders.at(12).Grip, 0);
        EXPECT_EQ(before, StateDigest::Compute(scene));
        AdvanceTo(scene, start + 300);
        const f64 fifth = last + 4 * 8.182;
        ASSERT_LT(fifth, 319) << "handed back at 40 + 273 + 6";
        sample(fifth - 0.01);
        ASSERT_TRUE(frame.Riders.at(20).Seated);
        sample(319);
        EXPECT_LT(frame.Riders.at(20).Grip, 0);
        AdvanceTo(scene, start + 360);
        sample(360);
        ASSERT_EQ(frame.Riders.size(), 1u);

        // On this layout nominal speed along the catenary would deliver
        // the first rider before contact.
        AdvanceTo(scene, start + 1800);
        sample(1800);
        const auto& longest = frame.Lines.at(longLine.Record);
        const auto* lift = Lifts::FindLift(*Lifts::Find(scene), longLine.Segment);
        ASSERT_NE(lift, nullptr);
        ASSERT_EQ(lift->OnLine(), 1u);
        ASSERT_EQ(lift->Line.Last().Since, start + 1833);
        ASSERT_GT(8.182 + longest.Rope.Outgoing() / 2.2, 1833.0);
        const f64 arrival = contact(longLine.Record);
        sample(arrival - 0.01);
        const auto grip = frame.Riders.at(21).Grip;
        ASSERT_GE(grip, 0);
        EXPECT_NEAR(longest.Grips[grip][3].z, 4020.0, 0.03);
        sample(1833);
        EXPECT_LT(frame.Riders.at(21).Grip, 0);
        AdvanceTo(scene, start + 1860);
        sample(1860);
        EXPECT_TRUE(frame.Riders.empty());
    }

    TEST_F(KestrelLiftTool, DoubleChairRidersShareTheDriveThroughPauseHoldRestoreAndRestart)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 230 } }));
        ASSERT_NE(built.Record, 0u);
        GuestCrowd::ProxyWorld world;
        auto& view = world.Cableways;
        const auto sample = [&](f64 extra) -> const LiftVisuals::Line&
        {
            const auto before = StateDigest::Compute(scene);
            LiftVisuals::Present(scene, view, static_cast<f64>(Clock::Now(scene)) + extra, false);
            EXPECT_EQ(StateDigest::Compute(scene), before);
            return view.Lines.at(built.Record);
        };
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        ASSERT_EQ(sample(0).Status.State, Lifts::LiftState::TestRun);
        const auto start = sample(0).Grips[0];
        EXPECT_NEAR(glm::distance(start[3], sample(0.5).Grips[0][3]), 1.1, 1e-4);
        EXPECT_TRUE(view.Riders.empty());
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        AdvanceUnstaffedTo(scene, 9 * 3600);
        EXPECT_EQ(sample(0).Status.Cause, Lifts::StopCause::NoOperators);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        ASSERT_EQ(sample(0).Status.State, Lifts::LiftState::Running);

        constexpr u64 rider = Lifts::kGuestRiderBit | 11;
        for (u64 id = rider; id < rider + 3; ++id)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, id, Lifts::Skill::Expert));
        EXPECT_EQ(sample(0).Queue, 3u);
        EXPECT_EQ(sample(9.9).Queue, 1u);
        ASSERT_EQ(view.Riders.size(), 2u);
        const auto first = view.Riders.at(rider);
        const auto second = view.Riders.at(rider + 1);
        ASSERT_GE(first.Grip, 0);
        EXPECT_EQ(first.Grip, second.Grip);
        EXPECT_NEAR(glm::distance(first.Transform[3], second.Transform[3]), 0.56, 1e-4);
        EXPECT_EQ(Lifts::FindLift(*Lifts::Find(scene), built.Segment)->QueueLength(), 3u);
        Guests::Guest guest;
        guest.Id = rider;
        guest.Where = built.Segment;
        guest.Act = Guests::Activity::WithLift;
        GuestCrowd::Proxy proxy;
        ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, 0, 0, proxy));
        EXPECT_EQ(proxy.Pose, GuestCrowd::Clip::Chair) << "1.7 s after its chair passed the wheel it sits";
        EXPECT_LT(glm::distance(proxy.Position, glm::vec3(first.Transform[3])), 1e-5f);
        const auto grip = sample(9.9).Grips[first.Grip];
        EXPECT_LT(glm::distance(grip * glm::vec4(-0.28f, -2.40f, 0.12f, 1), first.Transform[3]), 1e-4f);
        EXPECT_LE(std::abs(proxy.Roll), sample(9.9).SwingLimit);
        auto& wind = scene.GetWindSettings();
        wind.Enabled = true;
        wind.Direction = { 1, 0, 0 };
        wind.Speed = 5.0f;
        wind.GustStrength = 0.0f;
        const auto rolled = sample(9.9).Grips[first.Grip];
        EXPECT_NEAR(std::atan2(rolled[0].y, rolled[1].y) - std::atan2(grip[0].y, grip[1].y), 0.02, 1e-5);
        const auto runningSeat = view.Riders.at(rider).Transform[3];
        const auto beforeHold = sample(9.9).Travel;
        Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, C::Safety });
        EXPECT_NEAR(sample(10.9).Travel, beforeHold, 1e-6);
        const auto stoppedSeat = view.Riders.at(rider).Transform[3];
        EXPECT_LT(glm::distance(stoppedSeat, runningSeat), 1e-5f);
        EXPECT_LT(glm::distance(view.Lines.at(built.Record).Grips[first.Grip][0], rolled[0]), 1e-5f);
        wind.Enabled = false;
        EXPECT_EQ(sample(18).Queue, 1u);
        ASSERT_EQ(view.Riders.size(), 2u);
        EXPECT_LT(glm::distance(view.Riders.at(rider).Transform[3], stoppedSeat), 1e-4f);
        Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, 0 });
        EXPECT_LT(glm::distance(sample(19).Grips[first.Grip][0], rolled[0]), 1e-5f);
        EXPECT_NEAR(glm::distance(view.Riders.at(rider).Transform[3], stoppedSeat), 2.2, 0.001);
        EXPECT_NEAR(sample(19).Travel - beforeHold, 2.2, 1e-6);
        EXPECT_NEAR(sample(19).Travel - beforeHold, 2.2, 1e-6) << "another view of the same instant";
        EXPECT_EQ(view.Riders.at(rider).Grip, first.Grip);
        EXPECT_EQ(sample(20).Queue, 1u);
        AdvanceTo(scene, 9 * 3600 + 60);
        ASSERT_EQ(sample(0).Occupied, 3u);
        const auto atTick = view.Riders.at(rider);
        EXPECT_EQ(atTick.Grip, first.Grip);
        const auto checkSave = [&]
        {
            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(scene)));
            LiftVisuals::World copy;
            LiftVisuals::Present(*restored, copy, static_cast<f64>(Clock::Now(*restored)), false);
            EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(scene));
            ASSERT_EQ(copy.Lines.size(), 1u);
            EXPECT_EQ(copy.Lines.at(built.Record).Status.State, view.Lines.at(built.Record).Status.State);
            ASSERT_EQ(copy.Riders.size(), view.Riders.size());
            for (const auto& [id, pose] : copy.Riders)
                EXPECT_LT(glm::distance(pose.Transform[3], view.Riders.at(id).Transform[3]), 1e-3f);
        };
        ASSERT_NO_FATAL_FAILURE(checkSave());
        Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, C::Weather });
        const auto held = sample(0).Grips[0];
        EXPECT_EQ(sample(1).Status.Cause, Lifts::StopCause::TemporaryClosure);
        AdvanceTo(scene, 9 * 3600 + 120);
        EXPECT_LT(glm::distance(held[3], sample(0).Grips[0][3]), 1e-5f);
        EXPECT_TRUE(view.Riders.empty());
        ASSERT_NO_FATAL_FAILURE(checkSave());
        Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, 0 });
        EXPECT_EQ(sample(0).Status.State, Lifts::LiftState::Running);
        const auto restart = sample(0).Travel;
        EXPECT_NEAR(sample(1).Travel - restart, 2.2, 1e-6);
        EXPECT_GT(glm::distance(held[3], view.Lines.at(built.Record).Grips[0][3]), 0.1f);
        Apply(scene, C::kDemolish, C::ObjectCommand{ built.Record });
        LiftVisuals::Present(scene, view, static_cast<f64>(Clock::Now(scene)), false);
        EXPECT_TRUE(view.Lines.empty());
    }

    // The films showed riders of a rope tow whose handle hung 20 to 40 cm above the hand (#2175).
    TEST_F(KestrelLiftTool, TheHandleOfARopeTowIsInTheHandAllTheWayUp)
    {
        auto& scene = *m_Scene;
        // 5 to 15 %, so the rope's height over the snow changes on the way.
        auto& site = StartSite(scene, true, 5'000'000, 256.0f, [](f32, f32 z)
                               { return 20.0f + 0.10f * z + 0.8f * std::sin(z * 0.06f); });
        const auto built = Build(scene, Line(scene, "kestrel.lift.rope_tow", { { 40, 20 }, { 40, 120 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        for (u64 guest = 11; guest < 14; ++guest)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, guest, Lifts::Skill::Expert));
        LiftVisuals::World world;
        std::map<i32, f32> before;
        u32 held = 0, hanging = 0;
        f32 longest = 0.0f, above = 0.0f;
        for (u32 i = 0; i < 58 * 30; ++i)
        {
            LiftVisuals::Present(scene, world, static_cast<f64>(start) + i / 30.0, false);
            const auto& line = world.Lines.at(built.Record);
            const auto parts = [&](u64 owner) -> const auto&
            { return scene.TryGetEntityWithUUID(UUID(owner))->GetComponent<InstancedMeshComponent>().Instances; };
            const auto at = [&](const auto& part, f32 down)
            { return scene.RebasedToAbsolute(glm::vec3(part.Transform * glm::vec4(0, -down, 0, 1))); };
            for (i32 grip = 0; grip < line.Grips.Num(); ++grip)
            {
                const i32 slot = line.FirstCarrier + grip;
                const auto handle = at(parts(line.Drawn[1])[slot], LiftVisuals::kHandleDrop);
                const auto rider = std::ranges::find_if(world.Riders, [&](const auto& entry)
                                                        { return entry.second.Grip == grip; });
                const f32 drop = line.Grips[grip][3].y - handle.y;
                if (drop > LiftVisuals::kHandleDrop - LiftVisuals::kStrapEnd + LiftVisuals::kStrapTop + 0.01f)
                    EXPECT_LT(glm::distance(at(parts(line.Drawn[0])[slot], LiftVisuals::kStrapEnd), at(parts(line.Drawn[1])[slot], LiftVisuals::kStrapEnd)), 2e-3f) << "the strap ends at the handle";
                if (rider == world.Riders.end())
                {
                    EXPECT_NEAR(drop, LiftVisuals::kHandleDrop, 1e-3f) << "nobody has it: it hangs";
                    ++hanging;
                }
                else if (const auto& pose = rider->second; pose.Since > line.Bottom.TakenAfter() && pose.FromTop < line.Top.Release)
                {
                    // Where the clip has the hand: 0.80 m up the body, which leans with the slope.
                    const f32 rise = -glm::dot(pose.Snow, glm::vec3(std::sin(line.Yaw), 0.0f, std::cos(line.Yaw))) / pose.Snow.y;
                    const f32 hand = pose.Transform[3].y + pose.Ahead.y + 0.80f * std::cos(LiftBoarding::LeanOf(rise, pose.Upright));
                    // Where the station's level ground ends the snow comes near the low rope: held right at it.
                    if (drop > 1e-3f)
                        ASSERT_NEAR(handle.y, hand, 0.01f) << i / 30.0 << " s, " << pose.FromTop << " m from the top";
                    else
                        above = std::max(above, hand - handle.y);
                    longest = std::max(longest, drop);
                    ++held;
                }
                if (const auto last = before.find(grip); last != before.end())
                    ASSERT_LT(std::abs(drop - last->second), 0.06f) << i / 30.0 << " s: it moves, it does not jump";
                before[grip] = drop;
            }
        }
        EXPECT_GT(held, 300u) << "control: somebody rode";
        EXPECT_GT(hanging, 300u);
        EXPECT_GT(longest, LiftVisuals::kHandleDrop + 0.2f) << "control: the rope was above the hand";
        EXPECT_LT(above, 0.13f) << "known limit, on 15 %: over the edge of the level ground (#2157) the rope itself is lower than the hand";
    }

    // A chair hangs by its weight: the seat to the front, further when it is empty, and it
    // takes and loses its rider's weight without a jerk.
    TEST_F(KestrelLiftTool, ChairsHangWithTheSeatToTheFrontAndLessWithSomebodyInThem)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.single_chair", { { 40, 20 }, { 40, 120 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        constexpr u64 start = 9 * 3600;
        AdvanceUnstaffedTo(scene, start);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        ASSERT_TRUE(Lifts::Join(scene, built.Segment, 11, Lifts::Skill::Expert));
        LiftVisuals::World world;
        std::map<i32, f32> before;
        f32 least = 1.0f, most = 0.0f;
        for (u32 i = 0; i < 58 * 30; ++i)
        {
            LiftVisuals::Present(scene, world, static_cast<f64>(start) + i / 30.0, false);
            const auto& line = world.Lines.at(built.Record);
            const auto& chairs = scene.TryGetEntityWithUUID(UUID(line.Moving))->GetComponent<InstancedMeshComponent>().Instances;
            const auto rider = world.Riders.find(11);
            for (i32 grip = 0; grip < line.Grips.Num(); ++grip)
            {
                // In the grip's own frame, where +z is the way it travels.
                const glm::vec3 seat = glm::vec3(glm::inverse(line.Grips[grip]) * glm::vec4(scene.RebasedToAbsolute(glm::vec3(chairs[line.FirstCarrier + grip].Transform * glm::vec4(0, -1.9f, 0, 1))), 1));
                const f32 hangs = std::atan2(seat.z, -seat.y);
                least = std::min(least, hangs);
                most = std::max(most, hangs);
                const bool taken = rider != world.Riders.end() && rider->second.Grip == grip && rider->second.Since > line.Bottom.TakenAfter() + 0.1 && rider->second.FromTop < line.Top.Release;
                if (taken)
                    ASSERT_NEAR(hangs, LiftVisuals::kHangsLoaded, 1e-3f) << i / 30.0 << " s";
                else if (rider == world.Riders.end() || rider->second.Grip != grip)
                    ASSERT_GT(hangs, LiftVisuals::kHangsLoaded + 1e-3f) << "an empty chair, " << i / 30.0 << " s";
                if (const auto last = before.find(grip); last != before.end())
                    ASSERT_LT(std::abs(hangs - last->second), 0.02f) << i / 30.0 << " s";
                before[grip] = hangs;
            }
        }
        EXPECT_NEAR(least, LiftVisuals::kHangsLoaded, 1e-3f) << "control: somebody rode";
        EXPECT_NEAR(most, LiftVisuals::kHangsEmpty, 1e-3f);
    }

    // ── People at the stations (#2175) ──────────────────────────────────────

    namespace
    {
        constexpr u64 kNineOClock = 9 * 3600;
        constexpr std::array<std::string_view, 4> kEveryLift{ "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair", "kestrel.lift.rope_tow" };

        // A lift that takes riders at nine, with `count` guests waiting at it: every
        // skill in turn, an expert first, so some miss their seats and wait for the next
        // carrier. (Behind a beginner everybody would get the second seat of the same one.)
        LiftTool::Built OpenWithQueue(Scene& scene, std::string_view type, u32 count, f32 length = 100.0f, bool slope = false, bool hired = false, f32 behind = 100.0f)
        {
            // `behind`: metres of land behind its station. A queue does not leave it.
            auto& site = StartSite(scene, slope, 5'000'000, 156.0f + behind, [](f32 x, f32 z)
                                   { return 20.0f + 0.05f * x + 0.15f * z; });
            const auto built = Build(scene, Line(scene, type, { { 128, behind }, { 128, behind + length } }));
            EXPECT_NE(built.Record, 0u);
            Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
            AdvanceTo(scene, site.TestDurationSeconds);
            Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
            if (hired)
                AdvanceTo(scene, kNineOClock, 0);
            else
            {
                AdvanceUnstaffedTo(scene, kNineOClock);
                Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
            }
            Apply(scene, Lifts::kSetLoadingDisruptionCommand, Lifts::LoadingDisruptionCommand{ 1, 0 });
            for (u32 i = 0; i < count; ++i)
                EXPECT_TRUE(Lifts::Join(scene, built.Segment, Lifts::kGuestRiderBit | (i + 1), static_cast<Lifts::Skill>((i + 2) % 3)));
            return built;
        }

        // The guests of that queue as the crowd draws them at `seconds` past nine.
        struct Watched
        {
            Scene& World;
            u64 Lift = 0;
            u32 Count = 0;
            GuestCrowd::ProxyWorld View{};
            bool Near = true; // to the camera; farther away people stand on the station's own readings of the snow

            std::map<u64, GuestCrowd::Proxy> At(f64 seconds)
            {
                const f64 now = static_cast<f64>(kNineOClock) + seconds;
                LiftVisuals::Present(World, View.Cableways, now, false);
                GuestCrowd::Refresh(World, View);
                std::map<u64, GuestCrowd::Proxy> drawn;
                const auto* lift = Lifts::FindLift(*Lifts::Find(World), Lift);
                for (u64 i = 1; i <= Count; ++i)
                {
                    Guests::Guest guest;
                    guest.Id = Lifts::kGuestRiderBit | i;
                    guest.Act = Guests::Activity::WithLift;
                    guest.Where = Lift;
                    guest.Since = kNineOClock - 600;
                    const auto same = [&](const Lifts::Rider& rider)
                    { return rider.Id == guest.Id; };
                    const bool here = std::any_of(lift->Queue.GetData() + lift->QueueHead, lift->Queue.GetData() + lift->Queue.Num(), same) ||
                                      std::any_of(lift->Line.GetData() + lift->LineHead, lift->Line.GetData() + lift->Line.Num(), same);
                    GuestCrowd::Proxy proxy;
                    if (here && GuestCrowd::MapGuest(guest, View, now, 0.0f, proxy))
                        drawn.emplace(i, proxy);
                }
                // As BuildMembers does near the camera: on the ground as it is drawn.
                if (const auto* site = Near ? Construction::Find(World) : nullptr)
                {
                    (void)Construction::WithDrawnHeights(World, *site, [&](const Construction::GroundHeightQuery& ground)
                                                         {
                                                             for (auto& [id, proxy] : drawn)
                                                                 GuestCrowd::FollowGround(ground, 1.0f, proxy); });
                }
                return drawn;
            }
        };

        // The pose a clip's phase stands for where clips meet: 0 standing, from 1 on
        // the carrier, by what the hand holds; 5 sliding straight on; nothing in between.
        [[nodiscard]] i32 HeldBy(const GuestCrowd::Proxy& proxy)
        {
            using enum GuestCrowd::Clip;
            switch (proxy.Pose)
            {
                case GetOff: // four quarters, by what lets go
                    return std::array{ 2, 3, 4, 1 }[std::min(static_cast<sizet>(4.0f * proxy.Hold), sizet{ 3 })];
                case Chair:
                case BoardChair:
                    return 1;
                case TBar:
                case BoardBar:
                    return 2;
                case TBarRight:
                case BoardBarRight:
                    return 3;
                case RopeTow:
                case BoardRope:
                    return 4;
                default:
                    return 0;
            }
        }

        std::optional<i32> Joint(const GuestCrowd::Proxy& proxy)
        {
            using enum GuestCrowd::Clip;
            constexpr f32 close = 0.09f;
            const f32 phase = proxy.Hold;
            const auto isAt = [&](f32 at)
            { return std::abs(phase - at) < close; };
            switch (proxy.Pose)
            {
                case Queue:
                    return 0;
                case SideStep:
                    return isAt(0.0f) || isAt(1.0f) ? std::optional(0) : std::nullopt;
                case Shuffle:
                    return isAt(0.0f) || isAt(0.5f) || isAt(1.0f) ? std::optional(0) : std::nullopt;
                case Wait:
                case WaitCold:
                case WaitTalk:
                    return isAt(0.0f) || isAt(0.5f) || isAt(1.0f) ? std::optional(0) : std::nullopt;
                case BoardBar:
                case BoardChair:
                case BoardBarRight:
                case BoardRope:
                    return isAt(0.0f) ? std::optional(0) : isAt(1.0f) ? std::optional(HeldBy(proxy))
                                                                      : std::nullopt;
                case AtEase:
                    return std::abs(std::remainder(phase, 1.0f / static_cast<f32>(LiftBoarding::kWays))) < 0.01f ? std::optional(0) : std::nullopt;
                case SetOff:
                    return isAt(0.0f) ? std::optional(0) : isAt(1.0f) ? std::optional(5)
                                                                      : std::nullopt;
                case GlideOut:
                    return isAt(0.0f) || isAt(1.0f) ? std::optional(5) : std::nullopt;
                case GetOff:
                {
                    // In the middle of its quarter it slides.
                    const f32 into = 4.0f * phase - std::floor(4.0f * phase);
                    return into < 0.07f ? std::optional(HeldBy(proxy)) : std::abs(into - 0.5f) < 0.07f ? std::optional(5)
                                                                                                       : std::nullopt;
                }
                case Straight:
                    return 5;
                case Chair:
                case TBar:
                case TBarRight:
                case RopeTow:
                    // Getting on ends, and getting off begins, in the first pose of these: at
                    // any other moment of the swing the legs would jump.
                    // Two frames of 1/30 s, no more: these are not in a hurry.
                    // Held by the ride: a clip that runs by itself (-1) meets nothing.
                    if (phase < 0.0f)
                        return std::nullopt;
                    return std::abs(std::remainder(phase, 1.0f)) < 0.034f ? std::optional(HeldBy(proxy)) : std::nullopt;
                default:
                    return std::nullopt;
            }
        }
    } // namespace

    // Acceptance: who boards is who the simulation's queue has at its front, on the
    // carrier the simulation gives them; and the way to it is worked out from that.
    TEST_F(KestrelLiftTool, TheForecastIsWhatTheMachineThenDoes)
    {
        auto& scene = *m_Scene;
        const auto built = OpenWithQueue(scene, "kestrel.lift.t_bar", 24);
        Watched watch{ scene, built.Segment, 24 };
        (void)watch.At(0.0);
        const auto& line = watch.View.Cableways.Lines.at(built.Record);
        const auto* lifts = Lifts::Find(scene);
        const auto expected = LiftBoarding::Forecast(*Lifts::FindLift(*lifts, built.Segment), line.Machine, line.Bottom, true, kNineOClock,
                                                     static_cast<f64>(kNineOClock), 1.0e4);
        ASSERT_EQ(expected.Num(), 24);
        const u32 ride = Lifts::RideSeconds(line.Machine, Lifts::FindLift(*lifts, built.Segment)->LengthMetres);
        u32 missed = 0;
        for (const auto& departure : expected)
            missed += departure.Pass > departure.First;
        EXPECT_GT(missed, 0u) << "beginners miss seats here";
        std::map<u64, i32> projected; // the grip each is drawn on two seconds after boarding
        for (const auto& departure : expected)
        {
            const f64 at = departure.Pass + 2.0 - static_cast<f64>(kNineOClock);
            if (at >= 60.0)
                break;
            (void)watch.At(at);
            const auto pose = watch.View.Cableways.Riders.find(departure.Rider);
            ASSERT_NE(pose, watch.View.Cableways.Riders.end()) << (departure.Rider & 0xFF);
            projected.emplace(departure.Rider, pose->second.Grip);
        }
        ASSERT_GT(projected.size(), 6u);
        AdvanceTo(scene, kNineOClock + 60, 0);
        const auto* lift = Lifts::FindLift(*Lifts::Find(scene), built.Segment);
        ASSERT_GE(lift->BoardedToday, projected.size());
        // The first pairs are at the top and handed back already.
        const auto gone = static_cast<i32>(lift->BoardedToday - lift->OnLine());
        (void)watch.At(60.0);
        for (u32 i = 0; i < lift->OnLine(); ++i)
        {
            const auto& rider = lift->Line[static_cast<i32>(lift->LineHead + i)];
            EXPECT_EQ(rider.Id, expected[gone + static_cast<i32>(i)].Rider) << "the order of the queue";
            EXPECT_EQ(rider.Since, static_cast<u64>(expected[gone + static_cast<i32>(i)].Pass) + ride) << "the carrier it was given";
            if (const auto grip = projected.find(rider.Id); grip != projected.end() && watch.View.Cableways.Riders.at(rider.Id).Grip >= 0)
                EXPECT_EQ(watch.View.Cableways.Riders.at(rider.Id).Grip, grip->second);
        }
        // What is left of the forecast is the forecast made anew, for the one who
        // already missed a seat too.
        const auto& next = watch.View.Cableways.Lines.at(built.Record).Leaving;
        ASSERT_FALSE(next.IsEmpty());
        for (i32 i = 0; i < next.Num(); ++i)
        {
            const auto& before = expected[static_cast<i32>(lift->BoardedToday) + i];
            EXPECT_EQ(next[i].Rider, before.Rider);
            EXPECT_NEAR(next[i].Pass, before.Pass, 1e-6);
            EXPECT_NEAR(next[i].First, before.First, 1e-6);
            EXPECT_NEAR(next[i].Leave, before.Leave, 1e-3);
            EXPECT_EQ(next[i].Seat, before.Seat);
        }
    }

    // Acceptance: no jump over 0.3 m between two frames, no pose that changes at
    // once, nobody inside another, from the queue to clear of the top station and
    // across the clock's ticks. The frames are 1/30 s of the lift's own time.
    TEST_F(KestrelLiftTool, NobodyJumpsFromTheQueueToTheTopOfAnyLift)
    {
        for (const bool slope : { false, true })
        {
            for (const std::string_view type : kEveryLift)
            {
                SCOPED_TRACE(std::format("{} {}", type, slope ? "on a slope" : "on the level"));
                m_Scene = Scene::Create();
                m_Scene->SetRenderingEnabled(false);
                m_Scene->PinGameContent();
                constexpr u32 count = 40;
                const auto built = OpenWithQueue(*m_Scene, type, count, 60.0f, slope);
                Watched watch{ *m_Scene, built.Segment, count };
                (void)watch.At(0.0); // the first picture finds what the queue keeps off, the next one lays it there
                std::map<u64, GuestCrowd::Proxy> before;
                std::set<u64> boarded, left;
                std::set<GuestCrowd::Clip> played;
                f32 steepest = 0.0f;
                f32 buried = 0.0f;
                std::array<u32, 2> onSnow{}, rough{}; // boots and ends of the skis, and between them
                f32 boots = 0.0f, banked = 0.0f, cornerEnd = 0.0f, cornerMiddle = 0.0f;
                std::map<u64, u32> deepFor; // pictures in one go
                u32 lifted = 0;
                f32 highest = 0.0f, tipping = 0.0f;
                std::string tipped;
                u32 people = 0, floating = 0;
                f32 widest = 0.0f;
                f32 closest = 1.0e9f;
                constexpr f64 frame = 1.0 / 30.0;
                for (u32 i = 0; i < 5 * 60 * 30; ++i)
                {
                    const f64 seconds = i * frame;
                    if (i > 0 && i % (60 * 30) == 0)
                        AdvanceTo(*m_Scene, kNineOClock + i / 30, 0);
                    auto now = watch.At(seconds);
                    const auto& line = watch.View.Cableways.Lines.at(built.Record);
                    for (const auto& [id, proxy] : now)
                    {
                        ASSERT_TRUE(std::isfinite(proxy.Position.x) && std::isfinite(proxy.Position.y) && std::isfinite(proxy.Yaw));
                        played.insert(proxy.Pose);
                        const auto rider = watch.View.Cableways.Riders.find(Lifts::kGuestRiderBit | id);
                        if (rider != watch.View.Cableways.Riders.end())
                        {
                            const auto& pose = rider->second;
                            (pose.Grip >= 0 ? boarded : left).insert(id);
                            // Everybody holds what draws them up, with the hand on that side.
                            const i32 held = HeldBy(proxy);
                            const i32 its = line.Machine.Aerial ? 1 : line.Bottom.Type == LiftBoarding::Kind::RopeTow ? 4
                                                                  : pose.Seat == 1                                    ? 3
                                                                                                                      : 2;
                            ASSERT_TRUE(held == 0 || (proxy.Hold >= 0.0f && proxy.Hold < 1.0f)) << "guest " << id << " at " << seconds << " s";
                            ASSERT_TRUE(held == its || (held == 0 && pose.FromTop >= line.Top.Release + (LiftBoarding::kGetOffSeconds - 0.05f) * line.Bottom.RopeSpeed * static_cast<f32>(line.ArcScale))) << "guest " << id << " at " << seconds << " s, seat " << pose.Seat << ", clip " << static_cast<u32>(proxy.Pose);
                            if (!line.Machine.Aerial && pose.Grip >= 0 && pose.Since > line.Bottom.TakenAfter() && pose.FromTop < line.Top.Release && proxy.Ground.y < 0.99999f)
                            {
                                // However steep it is, what it holds stays under the rope. The grip is the
                                // rider's before the bar comes to where they wait, and after they let it go.
                                const f32 hold = its == 4 ? 0.80f : 0.95f;
                                const glm::vec3 off = proxy.Position + GuestCrowd::BodyUp(proxy) * hold - glm::vec3(pose.Transform[3]);
                                ASSERT_LT(glm::length(glm::vec2(off.x, off.z)), 0.01f) << "guest " << id << " at " << seconds << " s";
                            }
                        }
                        const f32 tilt = std::acos(std::min(proxy.Ground.y, 1.0f));
                        steepest = std::max(steepest, tilt);
                        // Both ends of a ski on the terrain itself, wherever nobody is on a deck or in a chair.
                        if (const auto* site = Construction::Find(*m_Scene); site && !line.Machine.Aerial)
                        {
                            const auto member = GuestCrowd::ToMember(proxy, id, glm::vec3(0.0f), GuestCrowd::BodyClips{}, nullptr);
                            f32 lowest = std::numeric_limits<f32>::max(); // of the skis, over the ground
                            const auto over = [&](f32 end) -> std::optional<f32>
                            {
                                const glm::vec3 at(member.Transform * glm::vec4(0.0f, 0.0f, end, 1.0f));
                                const auto ground = Construction::ReadDrawnHeight(*m_Scene, *site, { at.x, at.z });
                                return ground ? std::optional(at.y - *ground) : std::nullopt;
                            };
                            const f32 stands = over(0.0f).value_or(0.0f);
                            f32 endIn = 0.0f, middleIn = 0.0f; // metres of this person's skis under the snow
                            boots = std::max(boots, stands);
                            lifted += stands > 0.125f;
                            for (const f32 end : { -0.9f, -0.6f, -0.3f, 0.0f, 0.3f, 0.6f, 0.97f })
                            {
                                if (const auto height = over(end))
                                {
                                    // One end over it is no fault: on the edge of levelled ground a stiff ski's is in the air.
                                    lowest = std::min(lowest, *height);
                                    // Counted on their own: between them it lies on an edge, or the edge comes up through it.
                                    const sizet between = std::abs(std::abs(end) - 0.45f) < 0.2f ? 1 : 0;
                                    rough[between] += *height < -0.03f;
                                    ++onSnow[between];
                                    // Where the skis would span a gap, the boots high over it, an end goes into the bank.
                                    const bool spans = std::abs(end) > 0.8f && stands >= 0.10f;
                                    f32& into = spans ? endIn : between == 1 ? middleIn
                                                                             : buried;
                                    into = std::max(into, -*height);
                                }
                            }
                            // The inner corner of a station's platform, where two banks a metre high at 45 degrees
                            // meet: no stiff ski follows it. Whoever glides past may be deeper there for a quarter
                            // of a second (the movement review's rule); nobody stands or shuffles like that.
                            const auto was = before.find(id);
                            const bool moves = was != before.end() && glm::distance(proxy.Position, was->second.Position) >= 1.0f * static_cast<f32>(frame);
                            const bool deep = endIn > 0.25f || middleIn > 0.12f;
                            u32& pictures = deepFor[id];
                            pictures = deep ? pictures + 1 : 0;
                            const bool passes = deep && moves && pictures <= 7;
                            (passes ? cornerEnd : banked) = std::max(passes ? cornerEnd : banked, endIn);
                            (passes ? cornerMiddle : buried) = std::max(passes ? cornerMiddle : buried, middleIn);
                            if (lowest < std::numeric_limits<f32>::max())
                            {
                                ++people;
                                floating += lowest > 0.03f;
                                highest = std::max(highest, lowest);
                            }
                        }
                        const auto last = before.find(id);
                        if (last == before.end())
                            continue;
                        if (const f32 tips = glm::distance(proxy.Ground, last->second.Ground) / static_cast<f32>(frame); tips > tipping)
                        {
                            tipping = tips;
                            tipped = std::format("guest {} at {} s", id, seconds);
                        }
                        const f32 step = glm::distance(proxy.Position, last->second.Position);
                        widest = std::max(widest, step);
                        ASSERT_LT(step, 0.3f) << "guest " << id << " at " << seconds << " s";
                        ASSERT_LT(std::abs(std::remainder(proxy.Yaw - last->second.Yaw, 6.2831853f)), 0.35f) << "guest " << id << " at " << seconds << " s";
                        if (proxy.Pose != last->second.Pose)
                        {
                            const auto from = Joint(last->second);
                            const auto to = Joint(proxy);
                            ASSERT_TRUE(from && to && *from == *to)
                                << "guest " << id << " at " << seconds << " s: clip " << static_cast<u32>(last->second.Pose) << " at " << last->second.Hold
                                << " to " << static_cast<u32>(proxy.Pose) << " at " << proxy.Hold;
                        }
                        else if (proxy.Hold >= 0.0f)
                            ASSERT_LT(std::abs(std::remainder(proxy.Hold - last->second.Hold, 1.0f)), 0.12f) << "guest " << id << " at " << seconds << " s";
                    }
                    if (i % 15 == 0)
                    {
                        // Around the valley station, where they are closest, and on the way out at the top.
                        const auto leaving = [&](u64 id)
                        {
                            const auto rider = watch.View.Cableways.Riders.find(Lifts::kGuestRiderBit | id);
                            return rider != watch.View.Cableways.Riders.end() && rider->second.FromTop >= line.Top.Release && rider->second.Delivery >= line.RiderTime;
                        };
                        for (auto a = now.begin(); a != now.end(); ++a)
                            for (auto b = std::next(a); b != now.end(); ++b)
                                if (glm::distance(a->second.Position, line.Stations[0].Origin) < 25.0f || (leaving(a->first) && leaving(b->first)))
                                    closest = std::min(closest, glm::distance(a->second.Position, b->second.Position));
                    }
                    before = std::move(now);
                }
                EXPECT_GE(boarded.size(), 20u);
                EXPECT_GE(left.size(), 20u);
                // On the level only a chair's snow ramps climb, up to the deck and down from it (#2332).
                EXPECT_EQ(steepest > 0.05f, slope || type.contains("chair")) << "whoever is on the snow has the skis on it: " << steepest;
                EXPECT_TRUE(slope || steepest < 0.42f) << "steeper than the steepest ramp, 1.06 m in 2.45: " << steepest;
                // A ski is stiff: it bridges the edge of a station's levelled ground.
                // The ground is drawn in triangles (#2241), and with posts a metre apart the platform's edge
                // folds sharply. Placed on the bent cells instead, 0.16 m of a ski's middle was under them.
                EXPECT_LT(buried, 0.125f) << "metres some of a ski is under the snow";
                EXPECT_LT(banked, 0.25f) << "metres an end of a ski is in a bank that the skis would span";
                EXPECT_LT(cornerEnd, 0.37f) << "metres an end is in the bank of somebody who glides past a platform's corner";
                EXPECT_LT(cornerMiddle, 0.165f) << "metres the middle is, there";
                EXPECT_LT(20 * rough[0], onSnow[0] + 1) << "boots and ends more than 3 cm under it, of " << onSnow[0];
                EXPECT_LT(20 * rough[1], onSnow[1] + 1) << "places between them more than 3 cm under it, of " << onSnow[1];
                // The most a whole person may turn before one sees it (the movement review's limit).
                EXPECT_LT(tipping, 3.1415927f) << "radians a second the snow tilts under " << tipped;
                // But something of every ski touches.
                EXPECT_LT(highest, 0.12f) << "metres somebody is over the snow, skis and all";
                EXPECT_LT(boots, 0.30f) << "metres somebody's boots are over the snow";
                EXPECT_LT(20 * lifted, people + 1) << "times somebody's boots are more than 12 cm over it, of " << people;
                EXPECT_LT(20 * floating, people + 1) << "times somebody is more than 3 cm over it, of " << people;
                EXPECT_TRUE(type.contains("chair") || onSnow[0] > 1'000u);
                // Everybody holds what draws them up, with the hand on that side.
                using enum GuestCrowd::Clip;
                const bool two = type == "kestrel.lift.t_bar";
                EXPECT_EQ(played.contains(TBar), two);
                EXPECT_EQ(played.contains(TBarRight), two) << "the second of two has the stem on the right";
                EXPECT_EQ(played.contains(BoardBarRight), two);
                EXPECT_EQ(played.contains(RopeTow), type == "kestrel.lift.rope_tow");
                EXPECT_EQ(played.contains(BoardRope), type == "kestrel.lift.rope_tow");
                EXPECT_GT(widest, 0.05f) << "control: the riders do move";
                EXPECT_GT(closest, 0.25f) << "nobody stands in another";
            }
        }
    }

    // Acceptance: the same at every speed, through a pause, a stop and a loaded save.
    // A picture is worked out from the instant alone, so however it is reached it is
    // the same one.
    TEST_F(KestrelLiftTool, PeopleAtTheStationsAreTheSameHoweverAnInstantIsReached)
    {
        for (const std::string_view type : kEveryLift)
        {
            SCOPED_TRACE(type);
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            auto& scene = *m_Scene;
            constexpr u32 count = 30;
            const auto built = OpenWithQueue(scene, type, count, 60.0f);
            const auto expectSame = [](const auto& a, const auto& b, f32 tolerance)
            {
                ASSERT_EQ(a.size(), b.size());
                for (const auto& [id, proxy] : a)
                {
                    const auto& other = b.at(id);
                    EXPECT_LT(glm::distance(proxy.Position, other.Position), tolerance) << "guest " << id;
                    EXPECT_EQ(proxy.Pose, other.Pose) << "guest " << id;
                    if (proxy.Pose == other.Pose && proxy.Hold >= 0.0f)
                        EXPECT_LT(std::abs(std::remainder(proxy.Hold - other.Hold, 1.0f)), 0.01f) << "guest " << id;
                }
            };
            Watched fine{ scene, built.Segment, count };
            Watched coarse{ scene, built.Segment, count };
            for (u32 i = 0; i < 40 * 30; ++i)
                (void)fine.At(i / 30.0);
            (void)coarse.At(0.0);
            const auto there = fine.At(40.0);
            expectSame(there, coarse.At(40.0), 0.01f); // one step of 40 s: the fastest speeds
            expectSame(there, fine.At(40.0), 1e-4f);   // a pause: the same instant again

            // A stop holds them where they are, and they carry on from there.
            Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, C::Safety });
            expectSame(there, fine.At(45.0), 0.01f);
            Apply(scene, C::kSetClosures, C::ClosuresCommand{ built.Record, 0 });
            expectSame(there, fine.At(45.001), 0.05f);

            // A save restored at a tick, with people on every part of the way.
            AdvanceTo(scene, kNineOClock + 60, 0);
            Watched again{ scene, built.Segment, count };
            const auto saved = again.At(60.0);
            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(scene)));
            Watched loaded{ *restored, built.Segment, count };
            expectSame(saved, loaded.At(60.0), 0.01f);
            expectSame(again.At(63.0), loaded.At(63.0), 0.01f);
        }
    }

    // Acceptance, through the game's own clock and presentation: the same time at speed 1, 3 and
    // 5 ends in one picture, inside a tick and across ticks; a pause holds it, and it goes on
    // from there. At the game's own speed 5 a frame is a tick: many get on and off
    // between two pictures.
    TEST_F(KestrelLiftTool, SpeedOneSpeedFiveAndAPauseShowTheSamePeopleThroughTheClock)
    {
        constexpr f32 frame = 1.0f / 60.0f;
        constexpr u32 count = 300; // the queue lasts beyond the last picture on every lift
        using People = std::map<u64, glm::mat4>;
        const auto people = [](const Scene& scene)
        {
            People out;
            for (const auto& body : GuestCrowd::Members(scene))
            {
                for (const auto& member : body)
                {
                    if (member.StableID < GuestCrowd::kAttendantIds)
                        out.emplace(member.StableID, member.Transform);
                }
            }
            return out;
        };
        const auto widest = [](const People& a, const People& b)
        {
            f32 most = 0.0f;
            for (const auto& [id, place] : a)
            {
                if (const auto other = b.find(id); other != b.end())
                    most = std::max(most, glm::distance(place[3], other->second[3]));
            }
            return most;
        };
        for (const std::string_view type : kEveryLift)
        {
            SCOPED_TRACE(type);
            struct Picture
            {
                f64 Instant = 0.0;
                People Shown;
            };
            const auto play = [&](u32 speed, std::span<const f64> instants, std::vector<Picture>& pictures)
            {
                SCOPED_TRACE(speed);
                m_Scene = Scene::Create();
                m_Scene->SetRenderingEnabled(false);
                m_Scene->PinGameContent();
                auto& scene = *m_Scene;
                const auto built = OpenWithQueue(scene, type, count, 60.0f);
                // The fixture's clock is a slower one.
                Clock::Ensure(scene).Speed5Rate = KestrelClockComponent{}.Speed5Rate;
                // The riders of that queue as guests, so the crowd has them.
                auto& guests = Guests::Ensure(scene);
                for (u32 i = 0; i < count; ++i)
                {
                    Guests::Guest guest;
                    guest.Id = Lifts::kGuestRiderBit | (i + 1);
                    guest.Home = built.Bottom;
                    guest.Act = Guests::Activity::WithLift;
                    guest.Where = built.Segment;
                    guest.Since = kNineOClock - 600;
                    guest.StaminaSeconds = 3'600;
                    guest.Skill = static_cast<u16>(100 + 300 * (i % 3));
                    guest.Mood = 1'000;
                    guests.MoodSum += guest.Mood;
                    guests.Present.Add(guest);
                }
                guests.NextSerial = count + 1;
                guests.ArrivedToday += count;
                guests.Active[static_cast<u32>(Guests::Activity::WithLift)] += count;
                ++guests.Revision;

                const auto step = [&]()
                {
                    scene.OnUpdateRuntime(Timestep{ frame });
                    GuestCrowd::Present(scene, frame, false);
                };
                GuestCrowd::Present(scene, 0.0f, false);
                const auto start = people(scene);
                ASSERT_EQ(start.size(), count);
                Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                const auto rate = static_cast<f64>(Clock::RateOf(*Clock::Find(scene), speed));
                u32 frames = 0;
                for (const f64 until : instants)
                {
                    for (const auto last = static_cast<u32>(std::lround(until * 60.0 / rate)); frames < last; ++frames)
                        step();
                    pictures.push_back({ GuestCrowd::PresentationSeconds(scene), people(scene) });
                    EXPECT_NEAR(pictures.back().Instant, static_cast<f64>(kNineOClock) + until, 0.05);
                    EXPECT_GT(widest(start, pictures.back().Shown), 5.0f) << "control: people have gone somewhere";

                    Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
                    GuestCrowd::Present(scene, frame, false);
                    const auto paused = people(scene);
                    const f64 instant = GuestCrowd::PresentationSeconds(scene);
                    EXPECT_NEAR(instant, pictures.back().Instant, 1e-6);
                    for (u32 i = 0; i < 120; ++i)
                    {
                        step();
                        const auto held = people(scene);
                        ASSERT_EQ(held.size(), paused.size());
                        ASSERT_LT(widest(paused, held), 1e-4f) << "somebody moves in a pause, frame " << i;
                    }
                    EXPECT_NEAR(GuestCrowd::PresentationSeconds(scene), instant, 1e-6);
                    Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                }
                step();
                EXPECT_GT(widest(pictures.back().Shown, people(scene)), 0.05f) << "and on it goes";
            };
            constexpr std::array instants{ 40.0, 100.0, 360.0, 720.0 };
            std::vector<Picture> slow, fast;
            ASSERT_NO_FATAL_FAILURE(play(1, instants, slow));
            ASSERT_NO_FATAL_FAILURE(play(3, std::span(instants).first(2), fast));
            ASSERT_NO_FATAL_FAILURE(play(5, std::span(instants).last(2), fast));
            ASSERT_EQ(slow.size(), fast.size());
            for (sizet i = 0; i < slow.size(); ++i)
            {
                ASSERT_EQ(slow[i].Shown.size(), fast[i].Shown.size());
                for (const auto& [id, place] : slow[i].Shown)
                {
                    const auto other = fast[i].Shown.find(id);
                    ASSERT_NE(other, fast[i].Shown.end()) << "guest " << id;
                    EXPECT_LT(glm::distance(place[3], other->second[3]), 0.1f) << "guest " << id << ", picture " << i;
                    EXPECT_GT(glm::dot(place[2], other->second[2]), 0.95f) << "guest " << id << " looks elsewhere, picture " << i;
                }
            }
        }
    }

    // How the row moves up and who looks round is worked out for those the camera is near. The
    // end of a long queue is further away than that when its head is beside the camera.
    TEST_F(KestrelLiftTool, OnlyTheNearPartOfALongQueueIsWorkedOutInDetail)
    {
        auto& scene = *m_Scene;
        constexpr u32 count = 1'500; // 600 m of them
        constexpr f32 foot = 900.0f; // metres from the edge of the land
        const auto built = OpenWithQueue(scene, "kestrel.lift.t_bar", count, 100.0f, false, false, foot);
        scene.OnViewportResize(1280, 720);
        auto camera = scene.CreateEntityWithUUID(UUID(0x2175), "Station camera");
        auto& lens = camera.AddComponent<CameraComponent>();
        lens.Primary = true;
        lens.Camera.SetPerspective(glm::radians(45.0f), 0.1f, 20'000.0f);
        const glm::vec3 eye(138.0f, 2.0f, foot);
        camera.GetComponent<TransformComponent>().Translation = eye;
        Watched watch{ scene, built.Segment, count };
        auto before = watch.At(0.0);
        ASSERT_TRUE(watch.View.Cableways.Lines.at(built.Record).Near);
        u32 lively = 0, distant = 0, waiting = 0;
        for (u32 second = 1; second < 60; ++second)
        {
            auto now = watch.At(second);
            for (const auto& [id, proxy] : now)
            {
                const f32 away = glm::distance(proxy.Position, eye);
                if (away < LiftVisuals::kNearMetres)
                {
                    using enum GuestCrowd::Clip;
                    lively += proxy.Pose == Shuffle;
                    waiting += proxy.Pose == Wait || proxy.Pose == WaitCold || proxy.Pose == WaitTalk;
                    continue;
                }
                if (away < LiftVisuals::kNearMetres + LiftVisuals::kNearSlack + 5.0f)
                    continue;
                ++distant;
                ASSERT_EQ(proxy.Pose, GuestCrowd::Clip::Queue) << "guest " << id << ", " << away << " m away";
                ASSERT_LT(glm::distance(proxy.Position, before.at(id).Position), 6.0f) << "it still moves up as the queue empties";
            }
            before = std::move(now);
        }
        EXPECT_GT(lively, 100u) << "control: the others do shuffle";
        EXPECT_GT(waiting, 20u) << "control: and look round";
        EXPECT_GT(distant, 1'000u);
        const auto last = watch.At(59.0).at(count).Position;
        EXPECT_GT(glm::distance(last, Watched{ scene, built.Segment, count }.At(0.0).at(count).Position), 1.0f) << "and its end has moved up";

        // Beside the end of the queue, more than that from both stations: now it is the end that lives.
        camera.GetComponent<TransformComponent>().Translation = last + glm::vec3(10.0f, 2.0f, 0.0f);
        Watched behind{ scene, built.Segment, count };
        u32 moving = 0;
        std::map<u64, GuestCrowd::Proxy> earlier;
        for (u32 i = 0; i < 60 * 10; ++i)
        {
            auto now = behind.At(i * 0.1);
            for (const auto& [id, proxy] : now)
            {
                if (const auto was = earlier.find(id); id > count - 100 && was != earlier.end() && proxy.Pose == GuestCrowd::Clip::Shuffle)
                {
                    // A little at a time, in step with its legs.
                    const f32 step = glm::distance(proxy.Position, was->second.Position);
                    moving += step > 0.005f && step < 0.3f;
                }
            }
            earlier = std::move(now);
        }
        const auto& stations = behind.View.Cableways.Lines.at(built.Record).Stations;
        ASSERT_GT(glm::distance(stations[0].Origin, last), LiftVisuals::kNearMetres + LiftVisuals::kNearSlack) << "control";
        EXPECT_GT(moving, 20u);
    }

    // Acceptance: the digest does not see the camera. Far away nobody's way to the
    // carrier is worked out; near, it is; the simulation is the same.
    TEST_F(KestrelLiftTool, TheCameraDecidesOnlyHowPeopleMoveNotWhatHappens)
    {
        const auto run = [&](f32 distance, bool& seen)
        {
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            auto& scene = *m_Scene;
            constexpr u32 count = 120; // more than five minutes of T-bars take, so somebody is still to leave at their end
            const auto built = OpenWithQueue(scene, "kestrel.lift.t_bar", count);
            scene.OnViewportResize(1280, 720);
            auto camera = scene.CreateEntityWithUUID(UUID(0x2175), "Station camera");
            auto& lens = camera.AddComponent<CameraComponent>();
            lens.Primary = true;
            lens.Camera.SetPerspective(glm::radians(45.0f), 0.1f, 20'000.0f);
            camera.GetComponent<TransformComponent>().Translation = { 128.0f + distance, 2.0f, 100.0f };
            Watched watch{ scene, built.Segment, count };
            for (u32 tick = 0; tick < 5; ++tick)
            {
                for (u32 i = 0; i < 60; ++i)
                    (void)watch.At(tick * 60.0 + i);
                AdvanceTo(scene, kNineOClock + (tick + 1) * 60, 0);
            }
            EXPECT_GT(Lifts::FindLift(*Lifts::Find(scene), built.Segment)->QueueLength(), 20u);
            seen = watch.View.Cableways.Lines.at(built.Record).Near;
            EXPECT_EQ(watch.View.Cableways.Lines.at(built.Record).Leaving.IsEmpty(), !seen);
            return StateDigest::Compute(scene);
        };
        bool closeBy = false, farAway = true;
        const auto here = run(10.0f, closeBy);
        const auto there = run(5'000.0f, farAway);
        EXPECT_TRUE(closeBy);
        EXPECT_FALSE(farAway);
        EXPECT_EQ(here, there);
    }

    TEST_F(KestrelLiftTool, AnAttendantStandsAtTheMarkOnlyWhileOneIsOnDuty)
    {
        auto& scene = *m_Scene;
        const auto built = OpenWithQueue(scene, "kestrel.lift.t_bar", 12, 100.0f, false, /*hired=*/true);
        Watched watch{ scene, built.Segment, 12 };
        (void)watch.At(0.0);
        const auto& cableways = watch.View.Cableways;
        ASSERT_EQ(cableways.Attendants.Num(), 1) << "the lift has hired its operator";
        const auto& line = cableways.Lines.at(built.Record);
        const glm::vec3 mark = line.Stations[0].Origin + glm::vec3(line.Bottom.Mark.x, 0.0f, line.Bottom.Mark.z);
        EXPECT_LT(glm::distance(cableways.Attendants[0].Position, mark), 1.6f);
        EXPECT_GT(glm::distance(cableways.Attendants[0].Position, mark), 0.6f) << "beside the riders, not among them";
        // It hands out the bar when somebody takes it, and only then.
        u32 helping = 0;
        using enum LiftBoarding::Duty::Work;
        auto last = cableways.Attendants[0].Doing;
        for (u32 i = 1; i < 55 * 30; ++i)
        {
            (void)watch.At(i / 30.0);
            const auto now = cableways.Attendants[0].Doing;
            const auto off = [](const LiftBoarding::Duty& duty, f32 share)
            { return std::abs(std::remainder(share, duty.What == Waits ? 0.25f : 1.0f)); };
            ASSERT_LT(now.What == last.What ? off(now, now.Share - last.Share) : std::max(off(now, now.Share), off(last, last.Share)), 0.03f) << "at " << i / 30.0 << " s";
            last = now;
            helping += now.What == HandsBar;
        }
        EXPECT_GT(helping, 6u * 2u * 30u) << "six carriers with somebody on them, about three seconds each";
        EXPECT_LT(helping, 8u * 3u * 30u + 30u);

        // Control: nobody works a lift whose operator has gone.
        Apply(scene, "Kestrel.SetOperatorLimit", u32{ 0 });
        (void)watch.At(56.0);
        EXPECT_TRUE(cableways.Attendants.IsEmpty());
    }

    namespace
    {
        // The clips of a body as its file has them: where a joint is at a phase, without a renderer.
        class Clips
        {
          public:
            explicit Clips(const std::filesystem::path& model)
            {
                std::ifstream input(model);
                m_File = nlohmann::json::parse(input);
                for (const auto& buffer : m_File.at("buffers"))
                {
                    std::ifstream bytes(model.parent_path() / buffer.at("uri").get<std::string>(), std::ios::binary);
                    m_Buffers.emplace_back(std::istreambuf_iterator<char>(bytes), std::istreambuf_iterator<char>());
                }
                const auto& nodes = m_File.at("nodes");
                m_Parent.assign(nodes.size(), -1);
                for (sizet i = 0; i < nodes.size(); ++i)
                {
                    m_Joint[nodes[i].at("name").get<std::string>()] = static_cast<i32>(i);
                    for (const auto& child : nodes[i].value("children", nlohmann::json::array()))
                        m_Parent[child.get<sizet>()] = static_cast<i32>(i);
                }
                for (const auto& clip : m_File.at("animations"))
                    m_Clip[clip.at("name").get<std::string>()] = &clip;
            }

            // Every joint in the clip's own space.
            [[nodiscard]] std::vector<glm::mat4> At(std::string_view clip, f32 phase) const
            {
                const auto& nodes = m_File.at("nodes");
                std::vector<glm::vec3> places(nodes.size(), glm::vec3(0.0f));
                std::vector<glm::quat> turns(nodes.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                for (sizet i = 0; i < nodes.size(); ++i)
                {
                    if (const auto rest = nodes[i].find("translation"); rest != nodes[i].end())
                        places[i] = { (*rest)[0].get<f32>(), (*rest)[1].get<f32>(), (*rest)[2].get<f32>() };
                }
                const auto& animation = *m_Clip.at(std::string(clip));
                for (const auto& channel : animation.at("channels"))
                {
                    const auto& sampler = animation.at("samplers")[channel.at("sampler").get<sizet>()];
                    const auto keys = Floats(sampler.at("input").get<sizet>());
                    const auto values = Floats(sampler.at("output").get<sizet>());
                    const f32 time = phase * keys.back();
                    sizet k = 0;
                    while (k + 2 < keys.size() && keys[k + 1] <= time)
                        ++k;
                    const f32 w = std::clamp((time - keys[k]) / (keys[k + 1] - keys[k]), 0.0f, 1.0f);
                    const auto node = channel.at("target").at("node").get<sizet>();
                    if (channel.at("target").at("path") == "translation")
                    {
                        const f32 *a = &values[3 * k], *b = a + 3;
                        places[node] = glm::mix(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2]), w);
                    }
                    else
                    {
                        const f32 *a = &values[4 * k], *b = a + 4;
                        turns[node] = glm::slerp(glm::quat(a[3], a[0], a[1], a[2]), glm::quat(b[3], b[0], b[1], b[2]), w);
                    }
                }
                std::vector<glm::mat4> out(nodes.size());
                for (sizet i = 0; i < nodes.size(); ++i) // parents come first
                {
                    const glm::mat4 own = glm::translate(glm::mat4(1.0f), places[i]) * glm::mat4_cast(turns[i]);
                    out[i] = m_Parent[i] < 0 ? own : out[static_cast<sizet>(m_Parent[i])] * own;
                }
                return out;
            }

            [[nodiscard]] sizet Joint(const char* name) const
            {
                return static_cast<sizet>(m_Joint.at(name));
            }
            [[nodiscard]] f32 Seconds(std::string_view clip) const
            {
                return Floats(m_Clip.at(std::string(clip))->at("samplers")[0].at("input").get<sizet>()).back();
            }

          private:
            [[nodiscard]] std::span<const f32> Floats(sizet accessor) const
            {
                const auto& of = m_File.at("accessors")[accessor];
                const auto& view = m_File.at("bufferViews")[of.at("bufferView").get<sizet>()];
                const sizet width = of.at("type") == "SCALAR" ? 1 : of.at("type") == "VEC3" ? 3
                                                                                            : 4;
                const auto& bytes = m_Buffers[view.at("buffer").get<sizet>()];
                return { reinterpret_cast<const f32*>(bytes.data() + view.value("byteOffset", 0u) + of.value("byteOffset", 0u)), of.at("count").get<sizet>() * width };
            }

            nlohmann::json m_File;
            std::vector<std::vector<char>> m_Buffers;
            std::vector<i32> m_Parent;
            std::map<std::string, i32> m_Joint;
            std::map<std::string, const nlohmann::json*> m_Clip;
        };

        // The middle of the closed fist from the wrist, in the hand's own frame (GRIP in skier_pose.py).
        constexpr glm::vec3 kFist{ 0.010f, -0.063f, 0.045f };

        struct Limb
        {
            glm::vec3 From, To;
            f32 Radius;
        };

        // Sleeve, forearm and glove of one side in the world.
        std::array<Limb, 3> ArmOf(const Clips& clips, const GuestCrowd::Proxy& proxy, bool left)
        {
            const auto name = GuestMotion::ClipNames()[static_cast<sizet>(proxy.Pose)];
            const f32 cycles = proxy.Seconds / clips.Seconds(name);
            const auto pose = clips.At(name, proxy.Hold >= 0.0f ? proxy.Hold : cycles - std::floor(cycles));
            const auto at = [&](const char* joint, const glm::vec3& off = glm::vec3(0.0f))
            { return GuestCrowd::BodyPoint(proxy, glm::vec3(pose[clips.Joint(joint)] * glm::vec4(off, 1.0f))); };
            const glm::vec3 shoulder = at(left ? "LeftArm" : "RightArm"), elbow = at(left ? "LeftForeArm" : "RightForeArm"), wrist = at(left ? "LeftHand" : "RightHand");
            const glm::vec3 fist = at(left ? "LeftHand" : "RightHand", { left ? kFist.x : -kFist.x, kFist.y, kFist.z });
            return { { { shoulder, elbow, 0.060f }, { elbow, wrist, 0.050f }, { wrist, fist, 0.045f } } };
        }

        // Air between two limbs; below 0 they are in each other.
        f32 Between(const Limb& a, const Limb& b)
        {
            f32 least = 1.0e9f;
            for (u32 i = 0; i <= 16; ++i)
            {
                const glm::vec3 p = glm::mix(a.From, a.To, static_cast<f32>(i) / 16.0f), along = b.To - b.From;
                const f32 t = std::clamp(glm::dot(p - b.From, along) / glm::dot(along, along), 0.0f, 1.0f);
                least = std::min(least, glm::distance(p, b.From + t * along));
            }
            return least - a.Radius - b.Radius;
        }
    } // namespace

    // Acceptance (#2175): the attendant takes the end of the bar out of the air, goes with it and lets go of it
    // behind the riders. In every frame of that the hand is on the wood, on the level and on a slope both ways.
    TEST_F(KestrelLiftTool, TheAttendantsHandIsOnTheEndOfTheBarItHandsOut)
    {
        const Clips clips(ProjectDirectory() / "Assets/Models/People/AttendantLOD0.gltf");
        const sizet fists = clips.Joint("LeftHand");
        for (const bool slope : { false, true })
        {
            SCOPED_TRACE(slope ? "on a slope" : "on the level");
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            auto& scene = *m_Scene;
            const auto built = OpenWithQueue(scene, "kestrel.lift.t_bar", 12, 100.0f, slope, /*hired=*/true);
            Watched watch{ scene, built.Segment, 12 };
            u32 held = 0, handed = 0;
            f32 worst = 0.0f, furthest = 0.0f, bent = 0.0f;
            bool holding = false;
            std::map<i32, glm::vec3> before;
            for (u32 i = 0; i < 40 * 60; ++i)
            {
                (void)watch.At(i / 60.0);
                const auto& cableways = watch.View.Cableways;
                ASSERT_EQ(cableways.Attendants.Num(), 1);
                const auto& attendant = cableways.Attendants[0];
                const auto& line = cableways.Lines.at(built.Record);
                const auto& bars = scene.TryGetEntityWithUUID(UUID(line.Drawn[1]))->GetComponent<InstancedMeshComponent>().Instances;
                std::map<i32, glm::vec3> now;
                for (i32 grip = 0; grip < line.Grips.Num(); ++grip)
                {
                    const auto& bar = bars[line.FirstCarrier + grip].Transform;
                    const glm::vec3 end = scene.RebasedToAbsolute(glm::vec3(bar * glm::vec4(-LiftBoarding::kBarEndAcross, -LiftVisuals::kBarDrop - 0.016f, 0.0f, 1.0f)));
                    now[grip] = end;
                    // What the hand does to the bar never makes it jump: it comes down at 3 m/s and less.
                    if (const auto was = before.find(grip); was != before.end())
                        ASSERT_LT(glm::distance(end, was->second), 0.10f) << i / 60.0 << " s, carrier " << grip;
                    bent = std::max(bent, glm::length(glm::vec2(bar[1].x, bar[1].z)));
                }
                before = std::move(now);
                const bool holds = attendant.Doing.What == LiftBoarding::Duty::Work::HandsBar && LiftBoarding::BarInHand(attendant.Doing.Share).Weight >= 0.999f;
                handed += holds && !holding;
                holding = holds;
                if (!holds)
                    continue;
                ++held;
                GuestCrowd::Proxy body;
                body.Position = attendant.Position;
                body.Yaw = attendant.Yaw;
                body.Ground = attendant.Snow;
                body.Upright = 1.0f;
                const auto pose = clips.At("AttendantBar", attendant.Doing.Share);
                const glm::vec3 fist = GuestCrowd::BodyPoint(body, glm::vec3(pose[fists] * glm::vec4(kFist, 1.0f)));
                f32 nearest = 1.0e9f;
                for (const auto& [grip, end] : before)
                    nearest = std::min(nearest, glm::distance(end, fist));
                worst = std::max(worst, nearest);
                furthest = std::max(furthest, glm::distance(fist, attendant.Position));
                ASSERT_LT(nearest, 0.02f) << i / 60.0 << " s, " << attendant.Doing.Share << " of the clip";
            }
            std::cout << "[hand on the bar] " << (slope ? "slope" : "level") << ": " << handed << " bars, " << held << " frames, at most " << 1000.0f * worst << " mm off, the bar turned by at most "
                      << glm::degrees(std::asin(bent)) << " degrees\n";
            EXPECT_GE(handed, 4u);
            EXPECT_GT(held, handed * 18u) << "a third of a second each";
            EXPECT_GT(furthest, 1.5f) << "control: it reaches up for it";
            EXPECT_LT(bent, 0.10f) << "the bar is held, not torn aside";
        }
    }

    // Acceptance (#2175): two side by side keep their arms to themselves, in the queue, on the mark, getting on
    // and riding up. A quarter of a second apart nobody's sleeve, forearm or glove is in somebody else's.
    TEST_F(KestrelLiftTool, NobodysArmsAreInANeighbours)
    {
        const Clips clips(ProjectDirectory() / "Assets/Models/People/LodenLOD0.gltf");
        for (const std::string_view type : { "kestrel.lift.t_bar", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            constexpr u32 count = 24;
            const auto built = OpenWithQueue(*m_Scene, type, count);
            Watched watch{ *m_Scene, built.Segment, count };
            f32 closest = 1.0e9f;
            std::string who;
            u32 pairs = 0, deep = 0;
            std::map<std::string, u32> seen;
            for (u32 i = 0; i < 55 * 10; ++i)
            {
                const auto now = watch.At(i / 10.0);
                // The lift has handed them back: each on the way to a place of its own, past the other.
                const auto settles = [&](u64 id)
                {
                    const auto& riders = watch.View.Cableways.Riders;
                    const auto rider = riders.find(Lifts::kGuestRiderBit | id);
                    return rider != riders.end() && rider->second.Delivery < static_cast<f64>(kNineOClock) + i / 10.0;
                };
                std::map<u64, std::array<std::array<Limb, 3>, 2>> arms;
                for (const auto& [id, proxy] : now)
                    arms[id] = { ArmOf(clips, proxy, true), ArmOf(clips, proxy, false) };
                for (auto a = now.begin(); a != now.end(); ++a)
                {
                    for (auto b = std::next(a); b != now.end(); ++b)
                    {
                        if (glm::distance(a->second.Position, b->second.Position) > 1.6f || settles(a->first) || settles(b->first))
                            continue;
                        ++pairs;
                        f32 air = 1.0e9f;
                        for (const auto& mine : arms.at(a->first))
                            for (const auto& theirs : arms.at(b->first))
                                for (const Limb& one : mine)
                                    for (const Limb& other : theirs)
                                        air = std::min(air, Between(one, other));
                        const auto say = [](const GuestCrowd::Proxy& proxy)
                        { return std::format("{} {:.2f}", GuestMotion::ClipNames()[static_cast<sizet>(proxy.Pose)], proxy.Hold); };
                        if (air < closest)
                        {
                            closest = air;
                            who = std::format("{} s: {} beside {}", i / 10.0, say(a->second), say(b->second));
                        }
                        // Two gloves on one stem touch.
                        if (air < -0.01f && ++deep <= 12)
                            ADD_FAILURE() << i / 10.0 << " s: guest " << a->first << " (" << say(a->second) << ") and guest " << b->first << " (" << say(b->second) << "), " << -100.0f * air << " cm deep";
                        ++seen[std::string(GuestMotion::ClipNames()[static_cast<sizet>(a->second.Pose)])];
                    }
                }
            }
            std::cout << "[arms] " << type << ": " << pairs << " pairs, " << deep << " in each other, the closest " << 100.0f * closest << " cm at " << who << '\n';
            EXPECT_GT(pairs, 2'000u);
            EXPECT_GT(seen["Queue"] + seen["AtEase"], 200u) << "control: some stand";
            EXPECT_GT(seen[type == "kestrel.lift.t_bar" ? "BoardBar" : "BoardChair"], 50u) << "control: some get on";
        }
    }

    // The game turns the wheel of a station's model. It is cut out by where it is,
    // so it must be there, whole, and alone.
    TEST_F(KestrelLiftTool, TheStationsWheelsAreWhereTheirTypesCarryTheRopeAndComeOutWhole)
    {
        struct Case
        {
            const char* File;
            std::string_view Type;
            f32 HalfGauge;
        };
        for (const auto& [file, type, radius] : { Case{ "TBar/TBarValleyStation.gltf", "kestrel.lift.t_bar", 1.5f },
                                                  Case{ "TBar/TBarTopStation.gltf", "kestrel.lift.t_bar", 1.5f },
                                                  Case{ "SingleChair/SingleChairValleyStation.gltf", "kestrel.lift.single_chair", 1.2f },
                                                  Case{ "SingleChair/SingleChairTopStation.gltf", "kestrel.lift.single_chair", 1.2f },
                                                  Case{ "DoubleChair/DoubleChairValleyStation.gltf", "kestrel.lift.double_chair", 2.1f },
                                                  Case{ "DoubleChair/DoubleChairTopStation.gltf", "kestrel.lift.double_chair", 2.1f },
                                                  Case{ "RopeTow/RopeTowDrive.gltf", "kestrel.lift.rope_tow", 0.9f },
                                                  Case{ "RopeTow/RopeTowReturn.gltf", "kestrel.lift.rope_tow", 0.9f } })
        {
            SCOPED_TRACE(file);
            const auto rope = static_cast<f32>(GeometryFor(type).StationRopeHeight);
            const auto result = MeshImporterRegistry::Get().Import(ProjectDirectory() / "Assets/Models/Lifts" / file);
            ASSERT_TRUE(result.Succeeded()) << result.Error;
            const auto& vertices = result.Source->GetVertices();
            const auto& indices = result.Source->GetIndices();
            const glm::mat4 toWheel = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -rope, 0.0f)); // it lies level
            const auto inside = [&](u32 index)
            {
                const auto at = glm::vec3(toWheel * glm::vec4(vertices[static_cast<i32>(index)].Position, 1.0f));
                return std::abs(at.y) <= 0.25f && std::hypot(at.x, at.z) <= radius + 0.09f;
            };
            u32 rim = 0, torn = 0;
            for (i32 i = 0; i + 2 < indices.Num(); i += 3)
            {
                glm::vec3 middle(0.0f);
                for (i32 corner = 0; corner < 3; ++corner)
                    middle += vertices[static_cast<i32>(indices[i + corner])].Position / 3.0f;
                const auto at = glm::vec3(toWheel * glm::vec4(middle, 1.0f));
                if (std::abs(at.y) > 0.21f || std::hypot(at.x, at.z) > radius + 0.05f)
                    continue;
                rim += std::hypot(at.x, at.z) > radius - 0.10f;
                // Near the axle the cut goes through the shaft, which is round.
                if (std::hypot(at.x, at.z) > 0.5f)
                    torn += !inside(indices[i]) || !inside(indices[i + 1]) || !inside(indices[i + 2]);
            }
            EXPECT_GT(rim, 100u) << "a rim where the rope runs";
            EXPECT_EQ(torn, 0u) << "a part that turns reaches into one that does not";
        }
    }

    // Acceptance: over a synthetic ridge, the towers keep the rope's clearance
    // above the type's minimum, for every type that can climb the ridge. The
    // prediction is checked too: a tower stands near the crest because the rope
    // would hit the ridge without it.
    TEST_F(KestrelLiftTool, TowersKeepTheRopeClearOverARidge)
    {
        StartSite(*m_Scene, true);
        f32 x = 40.0f;
        for (const std::string_view type : { "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            const LL::Geometry geometry = GeometryFor(type);
            const auto command = Line(*m_Scene, type, { { x, 10.0f }, { x, 246.0f } });
            const auto quote = C::QuotePlacement(*m_Scene, command);
            ASSERT_TRUE(quote.Line.has_value()) << quote.Verdict.Reason;
            // The engineered line has it; the record does not keep it.
            EXPECT_GE(quote.Line->LeastClearance, geometry.MinClearance - 1.0e-3) << "what the tool shows is the line, not its low stations";
            const auto built = Build(*m_Scene, command);
            ASSERT_NE(built.Record, 0u) << "the build must succeed";
            const auto line = C::LiftLineOf(*m_Scene, built.Record);
            ASSERT_TRUE(line.has_value());
            ASSERT_GE(line->TowerCount(), 1u);
            for (i32 i = 1; i < line->Supports.Num(); ++i)
            {
                const f64 span = line->Supports[i].Distance - line->Supports[i - 1].Distance;
                EXPECT_LE(span, geometry.MaxSpan + 1.0e-3);
                EXPECT_GE(span, geometry.MinSpan - 1.0e-3);
                if (i + 1 < line->Supports.Num())
                {
                    EXPECT_GE(line->Supports[i].Height, geometry.MinTowerHeight - 1.0e-3);
                    EXPECT_LE(line->Supports[i].Height, geometry.MaxTowerHeight + 1.0e-3);
                }
            }
            f64 at = 0.0;
            const f64 least = LeastSpare(*m_Scene, *line, geometry, at);
            EXPECT_GE(least, -0.01) << "the rope is " << -least << " m too low " << at << " m along";
            // The empty rope never rises past the type's highest rope.
            for (f64 distance = 0.25; distance < line->Horizontal; distance += 0.25)
            {
                const auto ground = C::GroundHeight(*m_Scene, glm::vec2(line->PointAt(distance)));
                EXPECT_LE(LL::RopeHeightAt(*line, geometry, distance, false) - ground.value_or(0.0f), geometry.MaxClearance + 0.01);
            }

            // The negative control: without its tower nearest the crest the rope passes below
            // the minimum clearance over the ridge.
            LL::Layout without = *line;
            i32 crest = 1;
            for (i32 i = 2; i + 1 < without.Supports.Num(); ++i)
            {
                if (std::abs(without.Supports[i].Distance - 100.0) < std::abs(without.Supports[crest].Distance - 100.0))
                    crest = i;
            }
            without.Supports.RemoveAt(crest);
            f64 lowAt = 0.0;
            const f64 low = LeastSpare(*m_Scene, without, geometry, lowAt);
            EXPECT_LT(low, 0.0) << "the rope would clear the ridge anyway: the ridge proves nothing";
            EXPECT_NEAR(lowAt, 100.0, 30.0) << "and it fails at the ridge (its crest is 100 m along)";
            x += 20.0f;
        }
    }

    // Acceptance: an impossible line shows why and cannot be confirmed, for every
    // kind of refusal: gradient, span, clearance, crossing, cost and land.
    TEST_F(KestrelLiftTool, EveryImpossibleLineSaysWhy)
    {
        StartSite(*m_Scene, true);
        // Gradient: the ridge's 56 % flank is too steep for a rope tow (40 %), and a
        // lift never runs downhill.
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.rope_tow", { { 20, 10 }, { 20, 246 } }), LL::Refusal::Gradient, "% steep");
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 30, 246 }, { 30, 10 } }), LL::Refusal::Gradient,
                      "lies lower than the bottom one");
        // Clearance: a single chair across the pit. Its towers cannot reach down
        // into it without the rope cutting its rim, and spanning it leaves the
        // rope more than 30 m above its floor.
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.single_chair", { { 200, 10 }, { 200, 246 } }), LL::Refusal::Clearance,
                      "single chairlift");
        // Clearance: the towers cannot be raised past the type's tallest.
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 10 }, { 60, 246 } }, 15.0f), LL::Refusal::Clearance,
                      "cannot be raised");
        // Span: under a T-bar's line no tower may stand, so a chair along it has
        // 236 m of line and nowhere for a tower within its 200 m span.
        Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 100, 10 }, { 100, 246 } }));
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.single_chair", { { 102, 10 }, { 102, 246 } }), LL::Refusal::Span,
                      "No tower can stand");
        // Crossing: two surface lifts never cross.
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 80, 60 }, { 118, 70 } }), LL::Refusal::Crossing,
                      "stand on the snow");
        // Land: off the parcel, and through a building.
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 40, 10 }, { 40, 300 } }), LL::Refusal::Land,
                      "over the edge");
        auto hut = Request(140.0f, "kestrel.building.hut");
        hut.QuotedCost = C::QuotePlacement(*m_Scene, hut).Cost;
        Apply(*m_Scene, C::kPlace, hut);
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 140, 10 }, { 140, 200 } }), LL::Refusal::Land,
                      "A building already stands here");
        // The line itself: a pinned tower off the line between the stations.
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 10 }, { 65, 100 }, { 60, 246 } }), LL::Refusal::Shape,
                      "beside the line");

        // Cost: a double chair costs more than a small resort has once it has paid
        // for the 45,000 of lift research.
        auto poor = Scene::Create();
        poor->SetRenderingEnabled(false);
        poor->PinGameContent();
        StartSite(*poor, false, 80'000);
        const auto dear = Line(*poor, "kestrel.lift.double_chair", { { 40, 20 }, { 40, 230 } });
        ExpectRefusal(*poor, dear, LL::Refusal::Cost, "not enough money");
        // It says how much is missing, in whole money.
        const auto quote = C::QuotePlacement(*poor, dear);
        const auto* book = Ledger::FindBook(*Ledger::Find(*poor), C::kBook);
        ASSERT_NE(book, nullptr);
        const Ledger::Money missing = quote.Cost - Ledger::Balance(*book, Ledger::Account::Cash);
        ASSERT_GT(missing, 0);
        std::string text = quote.Verdict.Reason;
        std::erase(text, ',');
        EXPECT_NE(text.find(std::format(": {} missing", (missing + Ledger::kMinorUnitsPerWhole - 1) / Ledger::kMinorUnitsPerWhole)), std::string::npos)
            << quote.Verdict.Reason;
    }

    // Acceptance (AUD-23): a crossing is allowed when the 3D clearance check
    // passes and refused, with the reason, when it does not. A chair that crosses
    // a T-bar just outside its own station, where its rope is still low, is refused;
    // a longer line with a tower pinned beside the crossing and every tower raised
    // 8 m (C-03's fine-tuning) passes over it, and the built line keeps the gap it was checked for.
    TEST_F(KestrelLiftTool, ACrossingNeedsTheClearanceCheckToPass)
    {
        StartSite(*m_Scene, false);
        const auto tBar = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 128, 20 }, { 128, 236 } }));
        ASSERT_NE(tBar.Record, 0u) << "the build must succeed";
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.single_chair", { { 116, 60 }, { 246, 60 } }), LL::Refusal::Crossing,
                      "needs 3.0 m");

        const auto chair = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.single_chair", { { 10, 60 }, { 118, 60 }, { 246, 60 } }, 8.0f));
        ASSERT_NE(chair.Record, 0u) << "the build must succeed";
        const auto upper = C::LiftLineOf(*m_Scene, chair.Record);
        const auto lower = C::LiftLineOf(*m_Scene, tBar.Record);
        ASSERT_TRUE(upper && lower);
        const LL::Geometry chairType = GeometryFor("kestrel.lift.single_chair");
        const LL::Geometry tBarType = GeometryFor("kestrel.lift.t_bar");
        EXPECT_TRUE(std::ranges::any_of(upper->Supports, [](const LL::Support& support)
                                        { return std::abs(support.Distance - 108.0) < 1.5; }))
            << "the pinned tower stands where the player put it";
        // Where the lines cross (x = 128 on the chair, z = 60 on the T-bar): the
        // chair's lowest carrier and the T-bar's rope or riders, on flat ground.
        const LL::Envelope above = LL::EnvelopeAt(*upper, chairType, 118.0, 0.0);
        const LL::Envelope below = LL::EnvelopeAt(*lower, tBarType, 40.0, 0.0);
        EXPECT_GE(above.Bottom - below.Top, 3.0) << "the built crossing keeps the gap the check asked for";
        EXPECT_FLOAT_EQ(C::Find(*m_Scene)->Records.Last().TargetHeight, 8.0f) << "the record keeps the raise";
        LiftVisuals::World view;
        LiftVisuals::Present(*m_Scene, view, 0, false);
        ASSERT_EQ(view.Lines.size(), 2u);
        const auto& rope = view.Lines.at(chair.Record).Rope;
        const auto pin = std::ranges::find_if(rope.Points(), [](const auto& point)
                                              { return std::abs(point.Position.x - 118.0) < 1e-3; });
        ASSERT_NE(pin, rope.Points().end());
        EXPECT_NEAR(pin->Position.y, LL::RopeHeightAt(*upper, chairType, 108.0, true), 1e-4);
    }

    // Acceptance: a built lift goes through the construction lifecycle with its
    // refund rules (#1850): red when built, a full refund on undo before opening,
    // a re-quote on redo, a paid test run, green once opened, no undo after
    // opening, and paid demolition. The operated lift follows its record.
    TEST_F(KestrelLiftTool, ABuiltLiftFollowsTheLifecycleAndItsRefundRules)
    {
        auto& site = StartSite(*m_Scene, false);
        const Ledger::Money opening = Cash(*m_Scene);
        const auto command = Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 20 }, { 60, 220 } });
        const auto quote = C::QuotePlacement(*m_Scene, command);
        ASSERT_TRUE(quote.Line.has_value());
        // The preview's stats: 200 m on the flat parcel, no rise, towers at most 80 m apart.
        EXPECT_NEAR(quote.Line->Length, 200.0, 1.0e-3);
        EXPECT_NEAR(quote.Line->Rise, 0.0, 1.0e-3);
        EXPECT_EQ(quote.Line->TowerCount(), 2u);
        EXPECT_EQ(quote.Cost, ContentInteger("kestrel.lift.t_bar", "BaseCost") + 200 * ContentInteger("kestrel.lift.t_bar", "CostPerMetre") +
                                  2 * ContentInteger("kestrel.lift.t_bar", "CostPerTower") + quote.Clearing);
        EXPECT_GT(quote.Clearing, 0) << "the trees at both stations";

        const auto built = Build(*m_Scene, command);
        ASSERT_NE(built.Record, 0u) << "the build must succeed";
        EXPECT_EQ(Cash(*m_Scene), opening - quote.Cost);
        EXPECT_EQ(C::QueryAvailability(*m_Scene, built.Record)->Status, C::Lifecycle::Red);
        EXPECT_EQ(LiftCause(*m_Scene, built.Segment), static_cast<u32>(Lifts::StopCause::UnderConstruction));
        EXPECT_EQ(Lifts::FindLift(*Lifts::Find(*m_Scene), built.Segment)->LengthMetres, 200u);

        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ built.Record });
        EXPECT_EQ(Cash(*m_Scene), opening) << "the 100 % pre-opening refund";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, built.Record));
        EXPECT_EQ(LiftCause(*m_Scene, built.Segment), static_cast<u32>(Lifts::StopCause::NotBuilt));
        EXPECT_FALSE(C::LiftLineOf(*m_Scene, built.Record)) << "an undone lift has no supports";

        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_EQ(Cash(*m_Scene), opening - quote.Cost) << "redone at the current price";
        ASSERT_TRUE(C::LiftLineOf(*m_Scene, built.Record));
        EXPECT_EQ(C::LiftLineOf(*m_Scene, built.Record)->TowerCount(), 2u);

        Apply(*m_Scene, C::kTest, C::ObjectCommand{ built.Record });
        EXPECT_EQ(Cash(*m_Scene), opening - quote.Cost - Ledger::ToMinorUnits(site.TestCost));
        EXPECT_EQ(LiftCause(*m_Scene, built.Segment), static_cast<u32>(Lifts::StopCause::TestRun));
        AdvanceTo(*m_Scene, site.TestDurationSeconds);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ built.Record });
        EXPECT_NE(LiftCause(*m_Scene, built.Segment), static_cast<u32>(Lifts::StopCause::TestRun));
        EXPECT_NE(LiftCause(*m_Scene, built.Segment), static_cast<u32>(Lifts::StopCause::UnderConstruction));
        ExpectRefusal(*m_Scene, C::kUndo, built.Record, "has been open");

        const glm::vec3 middle(60.0f, 0.0f, 120.0f);
        const GuestFlow::Reading picture = GuestFlow::Read(*m_Scene);
        EXPECT_EQ(GuestFlow::LiftAt(*m_Scene, picture, middle), built.Segment);
        EXPECT_NE(GuestFlow::DescribeAt(*m_Scene, picture, middle), "");
        const Ledger::Money beforeDemolition = Cash(*m_Scene);
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ built.Record });
        EXPECT_EQ(Cash(*m_Scene), beforeDemolition - Ledger::ToMinorUnits(site.DemolitionCost)) << "no recovery at the default 0 %";
        EXPECT_EQ(LiftCause(*m_Scene, built.Segment), static_cast<u32>(Lifts::StopCause::NotBuilt));
        // It keeps its row, but the Guests overlay's pointer finds it neither in the picture that
        // still shows it nor in the next one (#1861).
        const GuestFlow::Reading next = GuestFlow::Read(*m_Scene);
        ASSERT_EQ(next.Lifts.Num(), 1);
        for (const GuestFlow::Reading* shown : { &picture, &next })
        {
            EXPECT_EQ(GuestFlow::LiftAt(*m_Scene, *shown, middle), 0u);
            EXPECT_EQ(GuestFlow::DescribeAt(*m_Scene, *shown, middle), "");
        }
    }

    // A plain aerial type for the engineering's own tests.
    LL::Geometry PlainChair()
    {
        LL::Geometry chair;
        chair.Aerial = true;
        chair.MaxGradient = 1.0;
        chair.MinSpan = 20.0;
        chair.MaxSpan = 200.0;
        chair.StationRopeHeight = 5.0;
        chair.MinTowerHeight = 6.0;
        chair.MaxTowerHeight = 18.0;
        chair.MinClearance = 4.5;
        chair.MaxClearance = 30.0;
        chair.Catenary = 900.0;
        chair.MaxTowerSlope = 0.7;
        chair.CorridorHalfWidth = 3.0;
        chair.Name = OloEngine::FString("Test chair");
        return chair;
    }

    std::optional<f64> Flat(glm::dvec2)
    {
        return 50.0;
    }

    // Ground that bends between every two samples: flat at each 2.5 m sample,
    // crests 1.25 m high halfway between them. The midpoint reading sees each
    // crest, so a line whose rope clears the samples by 5 m but the crests by only
    // 3.75 m is refused; flat ground under the same line is a control.
    TEST(KestrelLiftLine, GroundBendingBetweenSamplesIsBounded)
    {
        const LL::Geometry chair = PlainChair();
        const TerrainProfile::HeightQuery crests = [](glm::dvec2 point) -> std::optional<f64>
        {
            const f64 phase = std::fmod(point.y, LL::kProfileStep) / LL::kProfileStep;
            return 50.0 + 1.25 * (1.0 - std::abs(2.0 * phase - 1.0));
        };
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 20.0f) };
        const auto refused = LL::Engineer(chair, points, 0.0, crests, {});
        EXPECT_EQ(refused.Kind, LL::Refusal::Clearance) << refused.Reason;
        EXPECT_TRUE(LL::Engineer(chair, points, 0.0, Flat, {}).Accepted()) << "flat ground under the same line is buildable";
    }

    // A chair that comes in low to its stations keeps only its carriers off the ground
    // there, and its line's whole clearance everywhere else.
    TEST(KestrelLiftLine, ALowStationsApproachOnlyKeepsTheCarriersOffTheGround)
    {
        LL::Geometry chair = PlainChair();
        chair.StationRopeHeight = 3.2;
        chair.CarrierDrop = 2.5;
        EXPECT_DOUBLE_EQ(LL::NeededClearance(chair, 0.0, 100.0), 2.8);
        EXPECT_DOUBLE_EQ(LL::NeededClearance(chair, 19.9, 100.0), 2.8);
        EXPECT_DOUBLE_EQ(LL::NeededClearance(chair, 20.0, 100.0), 4.5);
        EXPECT_DOUBLE_EQ(LL::NeededClearance(chair, 80.0, 100.0), 4.5);
        EXPECT_DOUBLE_EQ(LL::NeededClearance(chair, 80.1, 100.0), 2.8);
        EXPECT_DOUBLE_EQ(LL::NeededClearance(PlainChair(), 0.0, 100.0), 4.5) << "a station as high as the line asks nothing new";

        const auto line = [&](f32 length, const TerrainProfile::HeightQuery& ground)
        {
            const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, length) };
            return LL::Engineer(chair, points, 0.0, ground, {});
        };
        // As long as two approaches it needs no tower; longer, it does, and what the
        // tool shows as its clearance is the line's, not its stations'.
        EXPECT_EQ(line(40.0f, Flat).Line.TowerCount(), 0u);
        const auto longer = line(100.0f, Flat);
        ASSERT_TRUE(longer.Accepted()) << longer.Reason;
        EXPECT_GE(longer.Line.TowerCount(), 1u);
        EXPECT_GE(longer.Line.LeastClearance, 4.5 - 1e-3);
        // One metre longer than two approaches: that metre needs the whole clearance, though
        // no sample 2.5 m apart lies in it.
        const auto metre = line(41.0f, Flat);
        ASSERT_TRUE(metre.Accepted()) << metre.Reason;
        EXPECT_EQ(metre.Line.TowerCount(), 1u);
        for (f64 at = 0.1; at < 41.0; at += 0.1)
            EXPECT_GE(LL::RopeHeightAt(metre.Line, chair, at, true) - 50.0, LL::NeededClearance(chair, at, 41.0) - 1e-6) << at;
        // A bump of 0.8 m ten metres out of the station would brush the skis, and
        // a line this short has no place for a tower.
        const auto bump = line(30.0f, [](glm::dvec2 point) -> std::optional<f64>
                               { return 50.0 + 0.8 * std::max(0.0, 1.0 - std::abs(point.y - 10.0) / 2.5); });
        EXPECT_EQ(bump.Kind, LL::Refusal::Clearance);
        EXPECT_NE(bump.Reason.find("needs 2.8 m"), std::string::npos) << bump.Reason;
    }

    // A span with no ground sample between its supports is still checked: a
    // slack rope over a 2.5 m flat span sags 0.08 m from its stations' 1 m, below
    // a 0.95 m minimum; a taut one sags under a millimetre and keeps it.
    TEST(KestrelLiftLine, ASpanWithoutInteriorSamplesIsChecked)
    {
        LL::Geometry tow = PlainChair();
        tow.Aerial = false;
        tow.MinSpan = 2.0;
        tow.StationRopeHeight = 1.0;
        tow.MinClearance = 0.95;
        tow.MaxClearance = 3.0;
        tow.MinTowerHeight = 1.0;
        tow.MaxTowerHeight = 2.0;
        tow.Catenary = 10.0;
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 2.5f) };
        EXPECT_EQ(LL::Engineer(tow, points, 0.0, Flat, {}).Kind, LL::Refusal::Clearance) << "a slack rope dips below 0.95 m at mid-span";
        tow.Catenary = 1'000.0;
        EXPECT_TRUE(LL::Engineer(tow, points, 0.0, Flat, {}).Accepted()) << "a taut rope keeps the clearance";
    }

    // A pinned tower on a line too short for a profile sample between its
    // stations still gets its own sample.
    TEST(KestrelLiftLine, APinOnAShortLineStandsOnItsOwnSample)
    {
        LL::Geometry tow = PlainChair();
        tow.MinSpan = 1.0;
        tow.Catenary = 100'000.0;
        const std::array<glm::vec2, 3> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, 2.0f) };
        const auto result = LL::Engineer(tow, points, 0.0, Flat, {});
        ASSERT_TRUE(result.Accepted()) << result.Reason;
        ASSERT_EQ(result.Line.TowerCount(), 1u);
        EXPECT_NEAR(result.Line.Supports[1].Distance, 1.0, 1.0e-9);
    }

    // A pin a hair short of a station is refused for the spacing the player asked
    // for, not moved onto another sample.
    TEST(KestrelLiftLine, APinTooCloseToAStationIsRefused)
    {
        LL::Geometry tow = PlainChair();
        tow.MinSpan = 1.0;
        const std::array<glm::vec2, 3> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 7.499999523162842f), glm::vec2(0.0f, 7.5f) };
        const auto result = LL::Engineer(tow, points, 0.0, Flat, {});
        EXPECT_EQ(result.Kind, LL::Refusal::Shape);
        EXPECT_NE(result.Reason.find("stand at least"), std::string::npos) << result.Reason;
    }

    // Where the next span needs a taller tower than the lowest that reaches a
    // position, the search grows it: a pin at 20 m, then nowhere to stand until
    // the top station 180 m on, which only a pin about 13 m tall can carry.
    TEST(KestrelLiftLine, TheSearchTriesTallerTowersForTheNextSpan)
    {
        const LL::Geometry chair = PlainChair();
        const LL::Blocked noTowers = [](glm::dvec2 point)
        { return point.y > 21.0 && point.y < 199.0; };
        const std::array<glm::vec2, 3> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 20.0f), glm::vec2(0.0f, 200.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, Flat, noTowers);
        ASSERT_TRUE(result.Accepted()) << result.Reason;
        ASSERT_EQ(result.Line.TowerCount(), 1u);
        EXPECT_GT(result.Line.Supports[1].Height, chair.MinTowerHeight + 1.0) << "the pinned tower grew to carry the long span";
    }

    // The raise applies to towers: a line that needs none is not refused for it.
    TEST(KestrelLiftLine, ARaiseALineDoesNotNeedIsNoRefusal)
    {
        LL::Geometry tow = PlainChair();
        tow.MaxTowerHeight = 7.0; // 6 + 2 m raise is above it
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 30.0f) };
        const auto direct = LL::Engineer(tow, points, 2.0, Flat, {});
        EXPECT_TRUE(direct.Accepted()) << direct.Reason;
        EXPECT_EQ(direct.Line.TowerCount(), 0u);
        const std::array<glm::vec2, 2> longer{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 300.0f) };
        const auto raised = LL::Engineer(tow, longer, 2.0, Flat, {});
        EXPECT_EQ(raised.Kind, LL::Refusal::Clearance) << "a line that needs a tower cannot raise it past the tallest";
        EXPECT_NE(raised.Reason.find("cannot be raised"), std::string::npos) << raised.Reason;
    }

    // The greedy layout's dead end is not the last word: with spans of 20 to
    // 25 m, a 62.5 m line has no room after a first 25 m span, but 20 + 20 + 22.5
    // works.
    TEST(KestrelLiftLine, TheSearchBacktracksFromTheGreedyDeadEnd)
    {
        LL::Geometry tow = PlainChair();
        tow.MaxSpan = 25.0;
        tow.Catenary = 100'000.0;
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 62.5f) };
        const auto result = LL::Engineer(tow, points, 0.0, Flat, {});
        ASSERT_TRUE(result.Accepted()) << result.Reason;
        for (i32 i = 1; i < result.Line.Supports.Num(); ++i)
        {
            const f64 span = result.Line.Supports[i].Distance - result.Line.Supports[i - 1].Distance;
            EXPECT_GE(span, 20.0 - 1.0e-9);
            EXPECT_LE(span, 25.0 + 1.0e-9);
        }
    }

    // A line within the map's 20 km but longer than 20 km on the ground cannot
    // be registered as a lift: the engineering refuses it first.
    TEST(KestrelLiftLine, TheLengthOnTheGroundIsLimited)
    {
        LL::Geometry chair = PlainChair();
        chair.MaxGradient = 3.0;
        const TerrainProfile::HeightQuery ramp = [](glm::dvec2 point) -> std::optional<f64>
        { return 700.0 * point.y / 19'990.0; };
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 19'990.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, ramp, {});
        EXPECT_EQ(result.Kind, LL::Refusal::Shape);
        EXPECT_NE(result.Reason.find("at most 20 km"), std::string::npos) << result.Reason;
    }

    // Bands that come within reach where no crossing sample lands: the gap
    // cannot be measured, so the crossing is refused, not waved through.
    TEST(KestrelLiftLine, ACrossingTheCheckCannotMeasureIsRefused)
    {
        LL::Geometry narrow = PlainChair();
        narrow.CorridorHalfWidth = 0.05;
        narrow.CarrierDrop = 0.0;
        narrow.SwingRadians = 0.0;
        const auto layout = [](glm::dvec2 bottom, glm::dvec2 top)
        {
            LL::Layout line;
            line.Bottom = bottom;
            line.Top = top;
            line.Horizontal = glm::length(top - bottom);
            line.Length = line.Horizontal;
            line.Supports.Add({ 0.0, 50.0, 40.0, false });
            line.Supports.Add({ line.Horizontal, 50.0, 40.0, false });
            return line;
        };
        // A runs along z through x = 0, its intervals 0.5 m from z = -100 read at
        // their ends and midpoints (every 0.25 m); B runs along x at z = 0.125, so
        // no point of A lies within the 0.1 m reach of B's line.
        const LL::Layout a = layout({ 0.0, -100.0 }, { 0.0, 100.0 });
        const LL::Layout b = layout({ -100.0, 0.125 }, { 100.0, 0.125 });
        const auto reason = LL::CheckCrossing({ &a, &narrow, 0.05 }, { &b, &narrow, 0.05 }, "the other", Flat);
        ASSERT_TRUE(reason.has_value());
        EXPECT_NE(reason->find("too closely"), std::string::npos) << *reason;
    }

    // Under a surface lift's riders the crossing check reads the ground on every
    // cell of the height field: a 5 m peak between x = 0 and 0.2, where the cell
    // lines are, lies wholly inside one 0.5 m interval and is missed by reading
    // that interval's ends and midpoint alone.
    TEST(KestrelLiftLine, ACrossingReadsTheGroundOnEveryCell)
    {
        LL::Geometry chair = PlainChair();
        chair.CorridorHalfWidth = 0.3;
        chair.CrossingClearance = 1.5;
        LL::Geometry tow = chair;
        tow.Aerial = false;
        tow.CarrierDrop = 1.0;
        const auto layout = [](glm::dvec2 bottom, glm::dvec2 top, f64 height)
        {
            LL::Layout line;
            line.Bottom = bottom;
            line.Top = top;
            line.Horizontal = glm::length(top - bottom);
            line.Length = line.Horizontal;
            line.Supports.Add({ 0.0, 0.0, height, false });
            line.Supports.Add({ line.Horizontal, 0.0, height, false });
            return line;
        };
        // The chair runs along z through x = 0.1, its loaded rope about 6.4 m up
        // there; the tow runs along x, its empty rope 2 m up.
        const LL::Layout chairLine = layout({ 0.1, -100.0 }, { 0.1, 100.0 }, 12.0);
        const LL::Layout towLine = layout({ -100.0, 0.0 }, { 100.0, 0.0 }, 2.0);
        const TerrainProfile::HeightQuery peak = [](glm::dvec2 point) -> std::optional<f64>
        { return 5.0 * std::max(0.0, 1.0 - std::abs(point.x - 0.1) / 0.1); };
        const LL::Breaks cells = [](glm::dvec2 from, glm::dvec2 to, OloEngine::TArray<f64>& distances)
        {
            if (std::abs(to.x - from.x) < 1.0)
                return;
            for (const f64 x : { 0.0, 0.1, 0.2 })
                distances.Add(x - from.x);
        };
        const LL::CrossingLine chairCrossing{ &chairLine, &chair, 0.3 };
        const LL::CrossingLine towCrossing{ &towLine, &tow, 0.3 };
        // The control: ground reported with no cell lines hides the peak, and the
        // riders seem to pass 4.4 m under the chair.
        const LL::Breaks noCells = [](glm::dvec2, glm::dvec2, OloEngine::TArray<f64>&) {};
        EXPECT_FALSE(LL::CheckCrossing(chairCrossing, towCrossing, "the tow", peak, noCells).has_value());
        // With no cell lines at all the riders' ground cannot be bounded: refused.
        const auto unbounded = LL::CheckCrossing(chairCrossing, towCrossing, "the tow", peak);
        ASSERT_TRUE(unbounded.has_value());
        EXPECT_NE(unbounded->find("cannot be measured"), std::string::npos) << *unbounded;
        // With them the riders stand 6 m up at the peak, 0.4 m under the chair.
        const auto reason = LL::CheckCrossing(chairCrossing, towCrossing, "the tow", peak, cells);
        ASSERT_TRUE(reason.has_value());
        EXPECT_NE(reason->find("the tow"), std::string::npos) << *reason;
    }

    // The tower height search keeps a downhill span within an aerial lift's
    // gradient: there a taller end tower makes the span flatter, so the lowest
    // tower that keeps the clearance is not always the one to stand.
    // The crossing check agrees with a dense reading of the overlap: two
    // perpendicular 102.5 m chairs, the lower one's empty rope climbing 10 %
    // through the crossing, the upper one level with its rope sagging there.
    // The gap read every 0.1 mm over the bands is set 1 cm short of the 3 m a
    // crossing needs (refused), then 15 cm over it (allowed).
    TEST(KestrelLiftLine, ACrossingAgreesWithADenseReadingOfTheOverlap)
    {
        LL::Geometry chair = PlainChair();
        chair.CorridorHalfWidth = 1.0;
        chair.CarrierDrop = 2.5;
        chair.SwingRadians = 0.0;
        chair.CrossingClearance = 3.0;
        const f64 half = 51.25;
        const auto layout = [&](glm::dvec2 bottom, glm::dvec2 top, f64 bottomHeight, f64 topHeight)
        {
            LL::Layout line;
            line.Bottom = bottom;
            line.Top = top;
            line.Horizontal = glm::length(top - bottom);
            line.Length = line.Horizontal;
            line.Supports.Add({ 0.0, 0.0, bottomHeight, false });
            line.Supports.Add({ line.Horizontal, 0.0, topHeight, false });
            return line;
        };
        const LL::Layout lower = layout({ -half, 0.0 }, { half, 0.0 }, 5.0, 5.0 + 0.1 * 2.0 * half);
        const f64 reach = 2.0 * LL::SweptHalfWidth(chair, 1.0);
        const auto denseGap = [&](const LL::Layout& upper)
        {
            f64 lowestCarrier = std::numeric_limits<f64>::infinity();
            f64 highestRope = -std::numeric_limits<f64>::infinity();
            for (f64 offset = -reach + 1.0e-4; offset < reach; offset += 1.0e-4)
            {
                lowestCarrier = std::min(lowestCarrier, LL::RopeHeightAt(upper, chair, half + offset, true) - chair.CarrierDrop);
                highestRope = std::max(highestRope, LL::RopeHeightAt(lower, chair, half + offset, false));
            }
            return lowestCarrier - highestRope;
        };
        const auto flatGround = [](glm::dvec2) -> std::optional<f64>
        { return 0.0; };
        const LL::Breaks noCells = [](glm::dvec2, glm::dvec2, OloEngine::TArray<f64>&) {};
        const LL::CrossingLine below{ &lower, &chair, 1.0 };
        const f64 trial = denseGap(layout({ 0.0, -half }, { 0.0, half }, 12.0, 12.0));
        for (const f64 target : { 2.99, 3.15 })
        {
            const f64 height = 12.0 + (target - trial);
            const LL::Layout upper = layout({ 0.0, -half }, { 0.0, half }, height, height);
            ASSERT_NEAR(denseGap(upper), target, 1.0e-6);
            const auto reason = LL::CheckCrossing({ &upper, &chair, 1.0 }, below, "the lower chair", flatGround, noCells);
            EXPECT_EQ(reason.has_value(), target < chair.CrossingClearance) << target << ": " << reason.value_or("allowed");
        }
    }

    // An unpinned tower grows when the next span needs it: a 20 m line whose
    // spans are exactly 10 m has one place for a tower, and a 1.5 m ridge at
    // 15 m that a 5 m tower's rope would pass 3.5 m above.
    TEST(KestrelLiftLine, AnUnpinnedTowerGrowsForTheNextSpan)
    {
        LL::Geometry chair = PlainChair();
        chair.MinSpan = 10.0;
        chair.MaxSpan = 10.0;
        chair.StationRopeHeight = 5.0;
        chair.MinTowerHeight = 5.0;
        chair.MinClearance = 4.0;
        chair.Catenary = 1'000.0;
        const TerrainProfile::HeightQuery ridge = [](glm::dvec2 point) -> std::optional<f64>
        { return 50.0 + 1.5 * std::max(0.0, 1.0 - std::abs(point.y - 15.0) / 2.0); };
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 20.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, ridge, {});
        ASSERT_TRUE(result.Accepted()) << result.Reason;
        ASSERT_EQ(result.Line.TowerCount(), 1u);
        EXPECT_NEAR(result.Line.Supports[1].Distance, 10.0, 1.0e-6);
        EXPECT_GE(result.Line.Supports[1].Height, 6.0) << "the tower grew to carry the rope over the ridge";
    }

    // The interval bound falls as a tower grows (its sag allowance widens), so a
    // tall tower failing it says nothing of a short one: a 4 m line with a pin
    // at 2 m and 2 m spans, its bound 4.9995 m with a 5 m tower and 4.9967 m with
    // an 18 m one, against 4.999 m, is built with the 5 m tower.
    TEST(KestrelLiftLine, AShortTowerIsNotRefusedForATallOnesBound)
    {
        LL::Geometry chair = PlainChair();
        chair.MinSpan = 2.0;
        chair.MaxSpan = 2.0;
        chair.StationRopeHeight = 5.0;
        chair.MinTowerHeight = 5.0;
        chair.MaxTowerHeight = 18.0;
        chair.Catenary = 1'000.0;
        chair.MinClearance = 4.999;
        chair.MaxClearance = 30.0;
        const std::array<glm::vec2, 3> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 2.0f), glm::vec2(0.0f, 4.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, Flat, {});
        ASSERT_TRUE(result.Accepted()) << result.Reason;
        ASSERT_EQ(result.Line.TowerCount(), 1u);
        EXPECT_NEAR(result.Line.Supports[1].Height, 5.0, 1.0e-6);
    }

    // A pin stands on its own sample, not on a cell crossing half a micrometre
    // past it: with the spans exactly fitting the pin, the crossing's sample
    // would make the first too long.
    TEST(KestrelLiftLine, APinKeepsItsOwnSampleBesideACellCrossing)
    {
        const f32 pin = 3.0000007152557373f;
        LL::Geometry chair = PlainChair();
        chair.MaxSpan = static_cast<f64>(pin);
        chair.MinSpan = 6.0 - static_cast<f64>(pin);
        const LL::Breaks crossing = [](glm::dvec2, glm::dvec2, OloEngine::TArray<f64>& distances)
        { distances.Add(3.0000012); };
        const std::array<glm::vec2, 3> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, pin), glm::vec2(0.0f, 6.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, Flat, {}, crossing);
        ASSERT_TRUE(result.Accepted()) << result.Reason;
        ASSERT_EQ(result.Line.TowerCount(), 1u);
        EXPECT_NEAR(result.Line.Supports[1].Distance, static_cast<f64>(pin), 1.0e-12);
    }

    // Tower heights are offered only where they stay inside the type's limits
    // once stored: a 5.0000003 m tower is 5.0000005 m in f32, above a 5.0000003 m
    // tallest, so a line that needs a tower is refused; a hair more room builds it.
    TEST(KestrelLiftLine, TowerHeightsStayInTheirLimitsAsStored)
    {
        LL::Geometry chair = PlainChair();
        chair.MinSpan = 10.0;
        chair.MaxSpan = 10.0;
        chair.StationRopeHeight = 5.0;
        chair.MinTowerHeight = 5.0000003;
        chair.MaxTowerHeight = 5.0000003;
        chair.MinClearance = 1.0;
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 20.0f) };
        const auto refused = LL::Engineer(chair, points, 0.0, Flat, {});
        EXPECT_EQ(refused.Kind, LL::Refusal::Clearance) << refused.Reason;
        EXPECT_NE(refused.Reason.find("needs none"), std::string::npos) << refused.Reason;
        chair.MaxTowerHeight = 5.000001;
        const auto built = LL::Engineer(chair, points, 0.0, Flat, {});
        ASSERT_TRUE(built.Accepted()) << built.Reason;
        ASSERT_EQ(built.Line.TowerCount(), 1u);
        EXPECT_LE(built.Line.Supports[1].Height, chair.MaxTowerHeight);
        EXPECT_GE(built.Line.Supports[1].Height, chair.MinTowerHeight);
    }

    // Span lengths are checked as stored: a diagonal 1.41421356 m line rounds to
    // 1.41421354 m in f32, below a 1.41421355 m shortest span.
    TEST(KestrelLiftLine, SpanLengthsAreCheckedAsStored)
    {
        LL::Geometry chair = PlainChair();
        chair.MinSpan = 1.41421355;
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(1.0f, 1.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, Flat, {});
        EXPECT_EQ(result.Kind, LL::Refusal::Shape) << result.Reason;
    }

    // The supports are checked as the record stores them (f32): a rope exactly
    // at the type's highest clearance in f64 rounds above it, and is refused;
    // with a hair more allowed it is built.
    TEST(KestrelLiftLine, TheLineIsCheckedAtTheRecordsPrecision)
    {
        LL::Geometry tow = PlainChair();
        tow.MinSpan = 10.0;
        tow.MaxSpan = 30.0;
        tow.StationRopeHeight = 5.0000003;
        tow.MinClearance = 4.0;
        tow.MaxClearance = 5.0000003;
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 20.0f) };
        const auto rounded = LL::Engineer(tow, points, 0.0, Flat, {});
        EXPECT_EQ(rounded.Kind, LL::Refusal::Clearance) << rounded.Reason;
        EXPECT_NE(rounded.Reason.find("hang"), std::string::npos) << rounded.Reason;
        tow.MaxClearance = 5.000001;
        const auto room = LL::Engineer(tow, points, 0.0, Flat, {});
        EXPECT_TRUE(room.Accepted()) << room.Reason;
    }

    TEST(KestrelLiftLine, ATallerTowerKeepsADescendingSpanWithinItsGradient)
    {
        LL::Geometry chair;
        chair.Aerial = true;
        chair.MaxGradient = 0.5;
        chair.MinSpan = 20.0;
        chair.MaxSpan = 60.0;
        chair.StationRopeHeight = 5.0;
        chair.MinTowerHeight = 5.0;
        chair.MaxTowerHeight = 40.0;
        chair.MinClearance = 4.0;
        chair.MaxClearance = 60.0;
        chair.Catenary = 2'000.0;
        chair.MaxTowerSlope = 10.0;
        chair.CorridorHalfWidth = 3.0;
        chair.Name = OloEngine::FString("Test chair");
        // Flat, then down 60 m at 100 %, then back up to the start's height at 43 %.
        const TerrainProfile::HeightQuery ground = [](glm::dvec2 point) -> std::optional<f64>
        {
            const f64 z = point.y;
            if (z < 100.0)
                return 0.0;
            if (z < 160.0)
                return -(z - 100.0);
            return -60.0 + 60.0 * (z - 160.0) / 140.0;
        };
        const std::array<glm::vec2, 2> points{ glm::vec2(0.0f, 0.0f), glm::vec2(0.0f, 300.0f) };
        const auto result = LL::Engineer(chair, points, 0.0, ground, {});
        ASSERT_TRUE(result.Accepted()) << LL::RefusalName(result.Kind) << ": " << result.Reason;
        bool tallerThanTheLowest = false;
        for (i32 i = 1; i < result.Line.Supports.Num(); ++i)
        {
            const LL::Support& from = result.Line.Supports[i - 1];
            const LL::Support& to = result.Line.Supports[i];
            EXPECT_LE(std::abs(to.Ground + to.Height - from.Ground - from.Height) / (to.Distance - from.Distance), chair.MaxGradient + 1.0e-9);
            tallerThanTheLowest = tallerThanTheLowest || (i + 1 < result.Line.Supports.Num() && to.Height > 20.0);
        }
        EXPECT_TRUE(tallerThanTheLowest) << "a tower in the dip stands tall to flatten the span into it";
    }

    // A lift the tool built keeps its stations where its line ends: a paid
    // replacement that would move the line is refused with the reason, even
    // once the operated lift is removed (demolish and build anew instead).
    TEST_F(KestrelLiftTool, ALiftWithNetworkStationsIsNotReplacedUnderThem)
    {
        auto& site = StartSite(*m_Scene, false);
        const auto built = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 20 }, { 60, 220 } }));
        ASSERT_NE(built.Record, 0u) << "the build must succeed";
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(*m_Scene, site.TestDurationSeconds);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ built.Record });
        Apply(*m_Scene, Lifts::kRemoveCommand, Lifts::RemoveLiftCommand{ built.Segment });
        auto moved = Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 20 }, { 60, 240 } });
        moved.Object = built.Record;
        moved.QuotedCost = C::QuotePlacement(*m_Scene, moved).Cost;
        const auto before = StateDigest::Compute(*m_Scene);
        const auto receipt = Submit(*m_Scene, C::kModify, moved);
        EXPECT_FALSE(receipt.Accepted);
        EXPECT_NE(receipt.Reason.find("A lift cannot be moved"), std::string::npos) << receipt.Reason;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
    }

    // An operated lift keeps its ID after its segment leaves the network: the next
    // line the tool builds takes an ID neither has, instead of failing for ever.
    TEST_F(KestrelLiftTool, ANewLineAvoidsARetainedLiftsId)
    {
        StartSite(*m_Scene, false);
        const auto first = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 20 }, { 60, 220 } }));
        ASSERT_NE(first.Record, 0u) << "the first lift must be built before its segment is removed";
        Apply(*m_Scene, N::kRemove, N::Removal{ first.Segment, N::ElementKind::Segment });
        ASSERT_NE(Lifts::FindLift(*Lifts::Find(*m_Scene), first.Segment), nullptr) << "the operated lift stays";
        const auto second = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 160, 20 }, { 160, 220 } }));
        ASSERT_NE(second.Record, 0u) << "the build must succeed";
        EXPECT_GT(second.Segment, first.Segment);
        EXPECT_NE(Lifts::FindLift(*Lifts::Find(*m_Scene), second.Segment), nullptr);
    }

    // Acceptance: the stations appear as nodes in the piste network, bound to the
    // lift's record with its segment, and follow its lifecycle. A refused build
    // adds nothing to the network.
    TEST_F(KestrelLiftTool, TheStationsAreNodesOfThePisteNetwork)
    {
        auto& site = StartSite(*m_Scene, false);
        const auto built = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 60.25f, 20.5f }, { 60.25f, 220.5f } }));
        ASSERT_NE(built.Record, 0u) << "the build must succeed";
        const auto* network = N::Find(*m_Scene);
        ASSERT_NE(network, nullptr);
        const N::Node& bottom = network->GetNodes().at(built.Bottom);
        const N::Node& top = network->GetNodes().at(built.Top);
        EXPECT_EQ(bottom.Kind, N::NodeKind::LiftStation);
        EXPECT_EQ(top.Kind, N::NodeKind::LiftStation);
        EXPECT_EQ(bottom.Position, (N::Point{ 6'025, 2'050 }));
        EXPECT_EQ(top.Position, (N::Point{ 6'025, 22'050 }));
        EXPECT_EQ(bottom.ConstructionObject, built.Record);
        EXPECT_EQ(top.ConstructionObject, built.Record);
        const N::Segment& segment = network->GetGraph().Segments.at(built.Segment);
        EXPECT_EQ(segment.Kind, N::SegmentKind::Lift);
        EXPECT_EQ(segment.From, built.Bottom);
        EXPECT_EQ(segment.To, built.Top);
        EXPECT_EQ(segment.ConstructionObject, built.Record);
        EXPECT_GT(segment.TravelSeconds, 0u);
        EXPECT_GT(segment.Capacity, 0u);

        const auto state = [&](N::ElementKind kind, N::Id id)
        { return N::MakeAvailabilitySnapshot(*m_Scene, *N::Find(*m_Scene))(kind, id).State; };
        EXPECT_EQ(state(N::ElementKind::Node, built.Bottom), N::Availability::Closed) << "red closes the stations";
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ built.Record });
        EXPECT_EQ(state(N::ElementKind::Segment, built.Segment), N::Availability::TestRun);
        AdvanceTo(*m_Scene, site.TestDurationSeconds);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ built.Record });
        EXPECT_EQ(state(N::ElementKind::Node, built.Top), N::Availability::Open);
        EXPECT_EQ(state(N::ElementKind::Segment, built.Segment), N::Availability::Open);

        // A second lift takes the next free IDs; a refused one adds nothing.
        const auto second = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 160, 20 }, { 160, 220 } }));
        ASSERT_NE(second.Record, 0u) << "the build must succeed";
        EXPECT_EQ(second.Bottom, built.Top + 1);
        EXPECT_EQ(second.Segment, built.Segment + 1);
        const auto nodes = network->GetNodes().size();
        ExpectRefusal(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 100, 20 }, { 100, 400 } }), LL::Refusal::Land,
                      "over the edge");
        EXPECT_EQ(N::Find(*m_Scene)->GetNodes().size(), nodes);
    }

    // The tower layout is authoritative state: saved, restored and digested, and a
    // restored world quotes a crossing against the same towers.
    TEST_F(KestrelLiftTool, TheEngineeredLineIsSavedAndRestored)
    {
        StartSite(*m_Scene, true);
        const auto built = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.single_chair", { { 40, 10 }, { 40, 246 } }, 2.0f));
        ASSERT_NE(built.Record, 0u) << "the build must succeed";
        const auto before = C::LiftLineOf(*m_Scene, built.Record);
        ASSERT_TRUE(before.has_value());
        const auto digest = StateDigest::Compute(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        EXPECT_EQ(StateDigest::Compute(*restored), digest);
        const auto after = C::LiftLineOf(*restored, built.Record);
        ASSERT_TRUE(after.has_value());
        ASSERT_EQ(after->Supports.Num(), before->Supports.Num());
        for (i32 i = 0; i < after->Supports.Num(); ++i)
        {
            EXPECT_DOUBLE_EQ(after->Supports[i].Distance, before->Supports[i].Distance);
            EXPECT_DOUBLE_EQ(after->Supports[i].Height, before->Supports[i].Height);
        }
        EXPECT_FLOAT_EQ(C::Find(*restored)->Records.Last().TargetHeight, 2.0f);
        EXPECT_TRUE(LiftTool::FindBuilt(*restored, built.Record).has_value());
    }

    // The preview runs the command's whole validation, engineering included. A 3 km
    // double chair on an 8 km flat parcel, quoted as the tool does: the time is
    // recorded as evidence (the tool re-quotes only when its line changes), not
    // asserted.
    TEST_F(KestrelLiftTool, APreviewQuoteOfALongLineIsRecorded)
    {
        StartSite(*m_Scene, false, 5'000'000, 8192.0f);
        const auto command = Line(*m_Scene, "kestrel.lift.double_chair", { { 100, 100 }, { 100, 3100 } });
        constexpr int kQuotes = 5;
        const auto start = std::chrono::steady_clock::now();
        u32 towers = 0;
        for (int i = 0; i < kQuotes; ++i)
        {
            const auto quote = C::QuotePlacement(*m_Scene, command);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            towers = quote.Line->TowerCount();
        }
        const f64 milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count() / kQuotes;
        EXPECT_GE(towers, 3000u / 220u) << "a tower at most every 220 m";
        RecordProperty("quote_ms_3km_double_chair", std::format("{:.2f}", milliseconds));
        std::cout << "[KestrelLiftTool] Quote of a 3 km double chair with " << towers << " towers: " << milliseconds << " ms\n";
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    using KestrelLiftToolScript = KestrelScriptTest;
    // The C# build tool previews a line through the native quote and submits
    // Kestrel.BuildLift; it never writes state itself (#1731).
    TEST_F(KestrelLiftToolScript, TheManagedToolPreviewsAndSubmitsTheCommand)
    {
        StartSite(*m_Scene, false);
        ScriptClass checks("Kestrel", "BuildModeChecks");
        MonoMethod* method = checks.GetMethod("SubmitLift", 0);
        ASSERT_NE(method, nullptr);
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
        ASSERT_FALSE(threw);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u) << "the valid line only: the invalid one was never sent";
        EXPECT_TRUE(C::Find(*m_Scene)->Records.IsEmpty()) << "the tool submits; only the command point builds";
        RunFrames(1, 0.0f);
        ASSERT_EQ(C::Find(*m_Scene)->Records.Num(), 1);
        const auto& record = C::Find(*m_Scene)->Records.Last();
        EXPECT_EQ(record.Kind, C::Kind::Lift);
        EXPECT_TRUE(LiftTool::FindBuilt(*m_Scene, record.Id).has_value());
        EXPECT_EQ(Lifts::Find(*m_Scene)->Operated.Num(), 1);
    }
#endif

    TEST_F(KestrelLiftTool, NamedTrailJoinsTwoBuiltStationsAndReleasesBothOnUndo)
    {
        StartSite(*m_Scene, false);
        const auto first = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 20 }, { 60, 105 }, { 60, 120 } }));
        const auto second = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.t_bar", { { 196, 120 }, { 196, 220 } }));
        ASSERT_TRUE(first.Record && second.Record);
        const auto before = Cash(*m_Scene);
        N::TrailCommand trail;
        trail.Work = ContentRef::FromId("kestrel.work.trail");
        trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
        trail.Count = 2;
        trail.Points = { N::Point{ 6000, 12000 }, { 19600, 12000 } };
        trail.WidthsCm = { 600, 800 };
        trail.Name[0] = 'A';
        trail.From = first.Top;
        trail.To = second.Bottom;

        // Joining a station does not license a 40 m wide piste to cover
        // the pinned tower just 15 m away from that station.
        auto wide = trail;
        wide.WidthsCm[0] = 4000;
        const auto denied = C::GetTrailPreview(*m_Scene, wide);
        EXPECT_FALSE(denied.Verdict.Accepted);
        EXPECT_NE(denied.Verdict.Reason.find("tower"), std::string::npos) << denied.Verdict.Reason;
        const auto quote = C::GetTrailPreview(*m_Scene, trail);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        trail.QuotedCost = quote.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kBuildTrail, trail));
        ASSERT_EQ(N::Find(*m_Scene)->GetNodes().size(), 4u);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(first.Top).Outgoing.size(), 1u);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(second.Bottom).Incoming.size(), 1u);
        ExpectRefusal(*m_Scene, C::kUndo, first.Record, "starts or ends here");
        ExpectRefusal(*m_Scene, C::kUndo, second.Record, "starts or ends here");
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(Cash(*m_Scene), before);
        EXPECT_EQ(N::Find(*m_Scene)->GetNodes().size(), 4u);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ second.Record }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ first.Record }));
    }

    TEST_F(KestrelLiftTool, RebuiltStationWinsTheSnapOverAnUndoneLift)
    {
        StartSite(*m_Scene, false);
        const auto command = Line(*m_Scene, "kestrel.lift.t_bar", { { 60, 20 }, { 60, 120 } });
        const auto old = Build(*m_Scene, command);
        ASSERT_TRUE(old.Record);
        glm::vec3 hit{ 61.0f, 0.0f, 120.0f };
        ASSERT_EQ(N::SnapTrailPoint(*m_Scene, hit), old.Top);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ old.Record }));
        EXPECT_EQ(N::SnapTrailPoint(*m_Scene, hit), 0u);
        const auto rebuilt = Build(*m_Scene, command);
        ASSERT_TRUE(rebuilt.Record);
        ASSERT_NE(old.Top, rebuilt.Top);
        EXPECT_EQ(N::SnapTrailPoint(*m_Scene, hit), rebuilt.Top);
    }

    TEST_F(KestrelLiftTool, TrailAndChairClearanceIsIndependentOfBuildOrder)
    {
        for (const bool liftFirst : { false, true })
        {
            for (const bool raised : { false, true })
            {
                auto scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                scene->PinGameContent();
                StartSite(*scene, false);
                const auto chair = raised
                                       ? Line(*scene, "kestrel.lift.single_chair", { { 10, 60 }, { 118, 60 }, { 246, 60 } }, 8.0f)
                                       : Line(*scene, "kestrel.lift.single_chair", { { 103, 60 }, { 153, 60 } });
                const auto initial = C::QuotePlacement(*scene, chair);
                ASSERT_TRUE(initial.Line) << initial.Verdict.Reason;
                const f64 measuredGap = LL::EnvelopeAt(*initial.Line, GeometryFor("kestrel.lift.single_chair"),
                                                       raised ? 118.0 : 25.0, 0.0)
                                            .Bottom -
                                        2.0;
                EXPECT_EQ(measuredGap >= 3.0, raised) << measuredGap;
                N::TrailCommand trail;
                trail.Work = ContentRef::FromId("kestrel.work.trail");
                trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
                trail.Count = 2;
                trail.Points = { N::Point{ 12800, 2000 }, { 12800, 23600 } };
                trail.WidthsCm = { 600, 800 };
                trail.Name[0] = 'A';
                trail.QuotedCost = C::GetTrailPreview(*scene, trail).Cost;
                if (liftFirst)
                    ASSERT_TRUE(Build(*scene, chair).Record);
                else
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, N::kBuildTrail, trail));
                const auto before = StateDigest::Compute(*scene);
                const auto check = liftFirst ? C::GetTrailPreview(*scene, trail).Verdict : C::QuotePlacement(*scene, chair).Verdict;
                EXPECT_EQ(check.Accepted, raised) << check.Reason;
                if (!raised)
                {
                    const auto rejected = liftFirst ? Submit(*scene, N::kBuildTrail, trail) : Submit(*scene, LiftTool::kBuildCommand, chair);
                    EXPECT_FALSE(rejected.Accepted);
                    EXPECT_EQ(rejected.Reason, check.Reason);
                    // A rope with no room at all over a skier has no number to give.
                    EXPECT_TRUE(rejected.Reason.find("above the skiers") != std::string::npos || rejected.Reason.find("too low here to ski under") != std::string::npos)
                        << rejected.Reason;
                    EXPECT_EQ(StateDigest::Compute(*scene), before);
                    continue;
                }
                if (liftFirst)
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, N::kBuildTrail, trail));
                else
                    ASSERT_TRUE(Build(*scene, chair).Record);
                const auto line = C::LiftLineOf(*scene, liftFirst ? 1 : 2);
                ASSERT_TRUE(line);
                const auto gap = LL::EnvelopeAt(*line, GeometryFor("kestrel.lift.single_chair"), 118.0, 0.0).Bottom - 2.0;
                EXPECT_GE(gap, 3.0);
                EXPECT_EQ(N::Find(*scene)->GetPistes().size(), 1u);
                const auto& records = C::Find(*scene)->Records;
                ASSERT_EQ(records.Num(), 2);

                // Even this high crossing must fail without the terrain cell
                // boundaries needed to bound the ground between samples.
                const auto type = GeometryFor("kestrel.lift.single_chair");
                const LL::CrossingLine lift{ &*line, &type, kLiftCorridor };
                const auto missing = N::CheckTrailCrossing(records[liftFirst ? 1 : 0], lift, {}, {});
                ASSERT_TRUE(missing.Found());
                EXPECT_EQ(missing.Conflict.What, LL::TrailConflict::Kind::Unmeasured) << missing.Text;
            }
        }
    }

    TEST_F(KestrelLiftTool, BothBuildOrdersSeeARidgeBetweenTheCrossingCentrelines)
    {
        for (const bool liftFirst : { false, true })
        {
            for (const bool ridge : { false, true })
            {
                auto scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                scene->PinGameContent();
                // One metre cells. The peak is on neither centreline and
                // bilinear height at (129, 60.25) is already 32 metres.
                const auto peak = [](f32 x, f32 z)
                { return x == 129.0f && z == 61.0f ? 128.0f : 0.0f; };
                const auto flat = [](f32, f32)
                { return 0.0f; };
                StartSite(*scene, true, 5'000'000, 256.0f, ridge ? +peak : +flat);
                const auto chair = Line(*scene, "kestrel.lift.single_chair", { { 10, 60 }, { 118, 60 }, { 246, 60 } }, 8.0f);
                ASSERT_TRUE(C::QuotePlacement(*scene, chair).Verdict.Accepted);
                N::TrailCommand trail;
                trail.Work = ContentRef::FromId("kestrel.work.trail");
                trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
                trail.Count = 2;
                trail.Points = { N::Point{ 12800, 2000 }, { 12800, 23600 } };
                trail.WidthsCm = { 600, 800 };
                trail.Name[0] = 'A';
                trail.QuotedCost = C::GetTrailPreview(*scene, trail).Cost;
                if (liftFirst)
                    ASSERT_TRUE(Build(*scene, chair).Record);
                else
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, N::kBuildTrail, trail));
                const auto verdict = liftFirst ? C::GetTrailPreview(*scene, trail).Verdict : C::QuotePlacement(*scene, chair).Verdict;
                EXPECT_EQ(verdict.Accepted, !ridge) << verdict.Reason;
                if (ridge)
                {
                    EXPECT_NE(verdict.Reason.find(liftFirst ? "too low here to ski under" : "above the skiers"), std::string::npos) << verdict.Reason;
                    const auto before = StateDigest::Compute(*scene);
                    const auto rejected = liftFirst ? Submit(*scene, N::kBuildTrail, trail) : Submit(*scene, LiftTool::kBuildCommand, chair);
                    EXPECT_FALSE(rejected.Accepted);
                    EXPECT_EQ(rejected.Reason, verdict.Reason);
                    EXPECT_EQ(StateDigest::Compute(*scene), before);
                }
            }
        }
    }

    TEST_F(KestrelLiftTool, JoinedStationOnlyExemptsTheApproach)
    {
        StartSite(*m_Scene, false);
        const auto lift = Build(*m_Scene, Line(*m_Scene, "kestrel.lift.single_chair", { { 100, 100 }, { 140, 100 } }));
        ASSERT_TRUE(lift.Record);
        ASSERT_EQ(C::LiftLineOf(*m_Scene, lift.Record)->TowerCount(), 0u);
        N::TrailCommand trail;
        trail.Work = ContentRef::FromId("kestrel.work.trail");
        trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
        trail.Count = 2;
        trail.From = lift.Bottom;
        trail.Points = { N::Point{ 10000, 10000 }, { 10000, 21000 } };
        trail.WidthsCm = { 4000, 4000 };
        trail.Name[0] = 'A';
        const auto denied = C::GetTrailPreview(*m_Scene, trail);
        EXPECT_FALSE(denied.Verdict.Accepted);
        EXPECT_EQ(denied.Problem.What, N::TrailProblem::Kind::Lift) << denied.Verdict.Reason;
        EXPECT_EQ(denied.Problem.Conflict.What, LL::TrailConflict::Kind::LowRope) << denied.Verdict.Reason;
        trail.WidthsCm = { 800, 800 };
        const auto accepted = C::GetTrailPreview(*m_Scene, trail);
        ASSERT_TRUE(accepted.Verdict.Accepted) << accepted.Verdict.Reason;
        trail.QuotedCost = accepted.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kBuildTrail, trail));
    }

    TEST_F(KestrelLiftTool, NarrowEndOfATaperStopsShortOfAStationInEitherOrder)
    {
        for (const bool liftFirst : { false, true })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartSite(*scene, false);
            const auto chair = Line(*scene, "kestrel.lift.single_chair", { { 160, 128 }, { 210, 128 } });
            N::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
            trail.Count = 2;
            trail.Points = { N::Point{ 6000, 12800 }, { 15000, 12800 } };
            trail.WidthsCm = { 10000, 400 };
            trail.Name[0] = 'A';
            if (liftFirst)
                ASSERT_TRUE(Build(*scene, chair).Record);
            const auto quote = C::GetTrailPreview(*scene, trail);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            trail.QuotedCost = quote.Cost;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, N::kBuildTrail, trail));
            if (!liftFirst)
                ASSERT_TRUE(Build(*scene, chair).Record);
        }
    }

    TEST_F(KestrelLiftTool, EveryLiftTypeMovesEmptyCarriersAtRealSpeedDuringTestRun)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        // Before operating hours (08:25) and without fixture staffing: test runs still turn empty carriers.
        constexpr u64 morning = (8 * 60 + 25) * 60;
        AdvanceUnstaffedTo(scene, morning);
        for (const std::string_view type : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            const auto built = Build(scene, Line(scene, type, { { 40, 20 }, { 40, 220 } }));
            ASSERT_NE(built.Record, 0u);
            LiftVisuals::World world;
            LiftVisuals::Present(scene, world, static_cast<f64>(morning), false);
            ASSERT_EQ(world.Lines.at(built.Record).Status.State, Lifts::LiftState::Stopped);
            const auto stoppedPos = world.Lines.at(built.Record).Grips[0][3];

            Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
            LiftVisuals::Present(scene, world, static_cast<f64>(morning), false);
            ASSERT_EQ(world.Lines.at(built.Record).Status.State, Lifts::LiftState::TestRun);
            ASSERT_EQ(world.Lines.at(built.Record).Status.Cause, Lifts::StopCause::TestRun);
            const auto& line = world.Lines.at(built.Record);
            const f64 speed = line.Machine.RopeSpeedMm * 0.001;
            ASSERT_FALSE(line.Stations[0].Wheel.IsEmpty());
            const auto wheelPart = line.Stations[0].Wheel[0];
            const auto wheelEntity = scene.TryGetEntityWithUUID(UUID(wheelPart.Owner));
            ASSERT_TRUE(wheelEntity);
            const auto wheelBefore = wheelEntity->GetComponent<InstancedMeshComponent>().Instances[wheelPart.Slot].Transform;

            LiftVisuals::Present(scene, world, static_cast<f64>(morning) + 2.0, false);
            const auto& moved = world.Lines.at(built.Record);
            EXPECT_EQ(moved.Status.State, Lifts::LiftState::TestRun);
            EXPECT_TRUE(world.Riders.empty());
            EXPECT_EQ(moved.Occupied, 0u);
            EXPECT_NEAR(moved.Travel, 2.0 * speed, 1e-6);
            EXPECT_NEAR(glm::distance(moved.Grips[0][3], stoppedPos), static_cast<f32>(2.0 * speed * moved.ArcScale), 0.02f);
            // Adjacent grips keep exact spacing on the outgoing run.
            if (moved.Grips.Num() >= 2)
                EXPECT_NEAR(moved.Arcs[1] - moved.Arcs[0], speed * moved.Machine.IntervalMs * 0.001 * moved.ArcScale, 1e-5);
            // The station's wheel turns during the test run.
            const auto wheelAfter = wheelEntity->GetComponent<InstancedMeshComponent>().Instances[wheelPart.Slot].Transform;
            EXPECT_GT(glm::length(glm::vec3(wheelAfter[0]) - glm::vec3(wheelBefore[0])), 0.1f);

            Apply(scene, C::kUndo, C::ObjectCommand{ built.Record });
            LiftVisuals::Present(scene, world, static_cast<f64>(morning) + 2.0, false);
        }
    }

    TEST_F(KestrelLiftTool, EveryStationsWheelIsOnItsRopeWithNothingStuckOnIt)
    {
        auto& scene = *m_Scene;
        auto& site = StartSite(scene, false);
        for (const std::string_view type : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            const auto built = Build(scene, Line(scene, type, { { 60, 20 }, { 60, 220 } }));
            ASSERT_NE(built.Record, 0u);
            LiftVisuals::World world;
            const auto checkState = [&](f64 t, Lifts::LiftState expectedState)
            {
                LiftVisuals::Present(scene, world, t, false);
                const auto& line = world.Lines.at(built.Record);
                ASSERT_EQ(line.Status.State, expectedState);
                const f32 halfGauge = line.Gauge * 0.5f;
                const f32 wheelRadius = halfGauge;
                const glm::vec3 wheelUp(0.0f, 1.0f, 0.0f); // every wheel lies level
                // A symbol shows when a lift needs the player. Nothing else is added to the station's model:
                // the owner saw the old signal arm as a red thing sticking out of the lift.
                for (const u64 id : world.SharedOwners)
                {
                    const auto name = scene.TryGetEntityWithUUID(UUID(id))->GetName();
                    EXPECT_TRUE(name == "Lift station" || name == "Lift station wheel" || name == "Lift tower" || name == "Lift carriers" || name == "Rope bindings") << name;
                }
                for (i32 end = 0; end < 2; ++end)
                {
                    const auto& support = end == 0 ? line.Layout.Supports[0] : line.Layout.Supports.Last();
                    const auto pt = line.Layout.PointAt(support.Distance);
                    const glm::vec3 hub(static_cast<f32>(pt.x), static_cast<f32>(support.Ground + support.Height), static_cast<f32>(pt.y));

                    // 1. Every rope point on this station's turnaround arc lies on the exact bullwheel plane and circle.
                    i32 arcSamples = 0;
                    for (const auto& ropePt : line.Rope.Points())
                    {
                        const bool onThisTurn = end == 0 ? (ropePt.Position.z < pt.y - 1e-4) : (ropePt.Position.z > pt.y + 1e-4);
                        if (!onThisTurn)
                            continue;
                        const glm::vec3 rel = glm::vec3(ropePt.Position) - hub;
                        EXPECT_NEAR(glm::dot(rel, wheelUp), 0.0f, 1e-3f);
                        EXPECT_NEAR(glm::length(rel), wheelRadius, 1e-3f);
                        ++arcSamples;
                    }
                    EXPECT_EQ(arcSamples, 23);

                    // 2. The model's wheel is in that plane, at that hub, and turns as fast as the rope on it.
                    ASSERT_FALSE(line.Stations[end].Wheel.IsEmpty());
                    for (const auto& part : line.Stations[end].Wheel)
                    {
                        const auto owner = scene.TryGetEntityWithUUID(UUID(part.Owner));
                        ASSERT_TRUE(owner);
                        const auto& wheel = owner->GetComponent<InstancedMeshComponent>().Instances[part.Slot].Transform;
                        EXPECT_LT(glm::distance(glm::vec3(wheel[3]), hub), 1e-3f);
                        EXPECT_GT(glm::dot(glm::vec3(wheel[1]), wheelUp), 0.9999f);
                        const auto angle = static_cast<f32>(-line.Travel * line.ArcScale / wheelRadius);
                        const glm::vec3 across(1.0f, 0.0f, 0.0f);
                        const glm::vec3 turned = glm::mat3(glm::rotate(glm::mat4(1.0f), angle, wheelUp)) * across;
                        EXPECT_GT(glm::dot(glm::vec3(wheel[0]), turned), 0.999f);
                    }
                }
            };

            const f64 testStart = static_cast<f64>(Clock::Now(scene));
            checkState(testStart, Lifts::LiftState::Stopped);
            Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
            checkState(testStart + 1.5, Lifts::LiftState::TestRun);
            AdvanceTo(scene, Clock::Now(scene) + site.TestDurationSeconds, 0);
            Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
            Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
            const u64 openAt = (Clock::Now(scene) / 86400 + 1) * 86400 + 9 * 3600;
            AdvanceTo(scene, openAt, 0);
            checkState(static_cast<f64>(openAt) + 1.0, Lifts::LiftState::Running);
            Apply(scene, C::kDemolish, C::ObjectCommand{ built.Record });
            LiftVisuals::Present(scene, world, static_cast<f64>(openAt) + 2.0, false);
        }
    }

    namespace
    {
        // The height of the drawn rope on one side at a place along a line that runs up the z
        // axis from `start`, between its samples.
        f64 DrawnRopeHeight(const LiftVisuals::Line& line, f64 start, f64 along, bool outgoing)
        {
            const auto& points = line.Rope.Points();
            for (i32 i = 1; i < points.Num(); ++i)
            {
                const auto& a = points[i - 1];
                const auto& b = points[i];
                if (outgoing ? b.Arc > line.Rope.Outgoing() + 1e-6 : a.Arc < line.Rope.ReturnFrom() - 1e-6 || b.Arc > line.Rope.ReturnTo() + 1e-6)
                    continue;
                const f64 from = a.Position.z - start, to = b.Position.z - start;
                if (along >= std::min(from, to) - 1e-6 && along <= std::max(from, to) + 1e-6)
                    return glm::mix(a.Position.y, b.Position.y, (along - from) / (to - from));
            }
            ADD_FAILURE() << "no rope at " << along;
            return 0.0;
        }
    } // namespace

    // The rope leaves a station's wheel level and climbs only after the guide wheels, which
    // stand where the models have them (#2147); the rope tow's return climbs from there to its
    // place high on the first post. A carrier there is level with the wheel.
    TEST_F(KestrelLiftTool, TheRopeRunsLevelFromEveryWheelToItsGuideWheels)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        struct Case
        {
            std::string_view Type;
            f64 Valley, Top; // metres from the axle, Assets/Models/Lifts/README.md
        };
        for (const auto& [type, valley, top] : { Case{ "kestrel.lift.rope_tow", 1.35, 1.35 }, Case{ "kestrel.lift.t_bar", 2.05, 2.05 },
                                                 Case{ "kestrel.lift.single_chair", 1.42, 1.77 }, Case{ "kestrel.lift.double_chair", 2.70, 2.70 } })
        {
            SCOPED_TRACE(type);
            const auto built = Build(scene, Line(scene, type, { { 60, 20 }, { 60, 220 } }));
            ASSERT_NE(built.Record, 0u);
            LiftVisuals::World world;
            LiftVisuals::Present(scene, world, 0.0, false);
            const auto& line = world.Lines.at(built.Record);
            const auto& supports = line.Layout.Supports;
            ASSERT_GE(supports.Num(), 3);
            const f64 wheel = supports[0].Ground + supports[0].Height;
            const auto height = [&](f64 along, bool outgoing)
            { return DrawnRopeHeight(line, 20.0, along, outgoing); };
            for (const bool outgoing : { true, false })
            {
                for (const f64 along : { 0.01, 0.5 * valley, valley, 200.0 - top, 200.0 - 0.5 * top, 199.99 })
                    EXPECT_NEAR(height(along, outgoing), wheel, 1e-4) << along << (outgoing ? " going up" : " coming back");
                // Beyond them it climbs, to the post.
                for (const auto& [guide, post] : { std::pair{ valley, supports[1] }, std::pair{ 200.0 - top, supports[supports.Num() - 2] } })
                {
                    const f64 raised = line.Tow && !outgoing ? 1.25 : 0.0;
                    EXPECT_NEAR(height(post.Distance, outgoing), post.Ground + post.Height + raised, 1e-3);
                    // Half-way it hangs below the straight line by its sag. The tow's return is drawn that much higher.
                    const f64 span = post.Distance - guide;
                    const f64 straight = 0.5 * (wheel + post.Ground + post.Height + raised);
                    EXPECT_NEAR(height(guide + 0.5 * span, outgoing), straight - span * span / (8.0 * GeometryFor(type).Catenary), 0.05);
                }
            }
            if (line.Tow)
                EXPECT_NEAR(height(glm::mix(valley, supports[1].Distance, 0.5), false) - height(glm::mix(valley, supports[1].Distance, 0.5), true), 0.625, 0.02)
                    << "straight from the guide wheels to the post";
            Apply(scene, C::kUndo, C::ObjectCommand{ built.Record });
        }
    }

    // The level piece from the wheel to the guide wheels hangs over the level ground of the station
    // (#2157), however steep the line is there, and from the guide wheels on the chairs stay as high
    // as the engineering checked. Where the ground is too near all the same, the rope skips that piece.
    TEST_F(KestrelLiftTool, TheDrawnRopeKeepsTheChairsOffTheGroundAtASteepStation)
    {
        struct Case
        {
            const char* Name;
            f32 (*Ground)(f32, f32);
            f32 Start = 40.0f;
        };
        for (const auto& [name, ground, start] : { Case{ "10 %", [](f32, f32 z)
                                                         { return 5.0f + 0.10f * z; } },
                                                   Case{ "45 %", [](f32, f32 z)
                                                         { return 5.0f + 0.45f * std::min(z, 180.0f); } },
                                                   // The uphill rope runs over higher ground than the middle of the line.
                                                   Case{ "25 % and 26 % across", [](f32 x, f32 z)
                                                         { return 5.0f + 0.25f * std::min(z, 120.0f) + 0.26f * x; } },
                                                   // A crest a metre in front of the wheel, between two readings a quarter apart.
                                                   Case{ "a crest", [](f32, f32 z)
                                                         { return 20.0f + (z < 43.0f ? 0.44f * std::max(0.0f, 1.0f - std::abs(z - 42.0f)) : 0.10f * (z - 43.0f)); },
                                                         40.88f } })
        {
            for (const std::string_view type : { "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
            {
                SCOPED_TRACE(std::format("{} on {}", type, name));
                m_Scene = Scene::Create();
                m_Scene->SetRenderingEnabled(false);
                m_Scene->PinGameContent();
                auto& scene = *m_Scene;
                StartSite(scene, true, 5'000'000, 256.0f, ground);
                constexpr f32 length = 60.0f;
                const auto built = Build(scene, Line(scene, type, { { 128.0f, start }, { 128.0f, start + length } }));
                ASSERT_NE(built.Record, 0u);
                LiftVisuals::World world;
                LiftVisuals::Present(scene, world, 0.0, false);
                const auto& line = world.Lines.at(built.Record);
                const auto geometry = GeometryFor(type);
                const f64 wheel = line.Layout.Supports[0].Ground + line.Layout.Supports[0].Height;
                for (const bool outgoing : { true, false })
                {
                    for (f64 along = 0.1; along < length - 0.05; along += 0.1)
                    {
                        // Under this rope, not under the middle of the line.
                        const auto snow = C::GroundHeight(scene, glm::vec2(line.Layout.PointAt(along)) + glm::vec2((outgoing ? 0.5f : -0.5f) * line.Gauge, 0.0f));
                        ASSERT_TRUE(snow);
                        const f64 drawn = DrawnRopeHeight(line, start, along, outgoing) - *snow;
                        const f64 checked = LL::RopeHeightAt(line.Layout, geometry, along, true) - *snow;
                        EXPECT_GT(drawn, geometry.CarrierDrop) << along << (outgoing ? " going up" : " coming back");
                        EXPECT_GE(drawn, std::min(geometry.CarrierDrop + LL::kCarrierGap, checked) - 0.01) << along << (outgoing ? " going up" : " coming back");
                    }
                    // Where the slope runs across the line too, the bank under the double chair's wide gauge
                    // is too near for the level piece: there the rope climbs from the wheel, as checked.
                    const f64 guide = DrawnRopeHeight(line, start, 1.4, outgoing);
                    if (std::string_view(name).contains("across") && type.contains("double"))
                        EXPECT_GT(guide, wheel + 0.1) << "it climbs from the wheel";
                    else
                        EXPECT_NEAR(guide, wheel, 1e-4) << "it leaves the wheel level";
                }
            }
        }
    }

    // On a slope the ground levelled for the top station reaches out under the rope that climbs to
    // it (#2157), and there a chair hangs a hand's width over the snow. A tower in front of the
    // station holds the rope up, so only a line too short for one is refused.
    TEST_F(KestrelLiftTool, LevelGroundRefusesNoChairliftThatHasRoomForATower)
    {
        static f32 s_Grade = 0.0f;
        for (const std::string_view type : { "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            const auto geometry = GeometryFor(type);
            const auto quote = [&](f32 length)
            {
                m_Scene = Scene::Create();
                m_Scene->SetRenderingEnabled(false);
                m_Scene->PinGameContent();
                StartSite(*m_Scene, true, 50'000'000, 256.0f, [](f32, f32 z)
                          { return 10.0f + s_Grade * z; });
                return C::QuotePlacement(*m_Scene, Line(*m_Scene, type, { { 128.0f, 30.0f }, { 128.0f, 30.0f + length } }));
            };
            const auto shortest = static_cast<f32>(2.0 * geometry.MinSpan);
            for (const f32 grade : { 0.02f, 0.05f, 0.10f, 0.15f, 0.20f, 0.30f, 0.45f })
            {
                s_Grade = grade;
                for (const f32 length : { shortest, shortest + 5.0f, 60.0f, 100.0f, 200.0f })
                {
                    const auto result = quote(length);
                    EXPECT_TRUE(result.Verdict.Accepted) << type << ", " << length << " m on " << 100.0f * grade << " %: " << result.Verdict.Reason;
                }
            }
            s_Grade = 0.20f; // on 10 % the double chair's rope, 0.4 m higher, still has room
            const auto refused = quote(30.0f);
            EXPECT_FALSE(refused.Verdict.Accepted) << type;
            EXPECT_TRUE(refused.Verdict.Reason.contains("Make the line at least")) << refused.Verdict.Reason;
        }
    }

    // A queue longer than the ground that is read at first stands on the snow to its end.
    // At an empty lift the next carrier is the guest's own (#2191), and who has only just come out of
    // a building may have to be on its way to the mark at once: from beside it, never first out of
    // the station and back in.
    TEST_F(KestrelLiftTool, WhoComesLateToAnEmptyChairliftIsOnTheWayToItsChair)
    {
        for (const std::string_view type : { "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(type);
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->PinGameContent();
            const auto built = OpenWithQueue(*m_Scene, type, 1);
            GuestCrowd::ProxyWorld world;
            world.Watching = true;
            const auto present = [&](f64 now)
            {
                LiftVisuals::Present(*m_Scene, world.Cableways, now, false);
                GuestCrowd::Refresh(*m_Scene, world);
            };
            present(static_cast<f64>(kNineOClock));
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | 1;
            guest.Act = Guests::Activity::WithLift;
            guest.Where = built.Segment;
            GuestCrowd::Passage passage;
            passage.From = LookAhead::Came::Other;
            u32 late = 0, tooLate = 0;
            for (u64 second = 0; second < 8; ++second)
            {
                guest.Since = kNineOClock + second;
                const f64 since = static_cast<f64>(guest.Since);
                present(since);
                const auto& leaving = world.Cableways.Lines.at(built.Record).Leaving;
                if (leaving.IsEmpty() || leaving[0].Leave > since || leaving[0].Pass < since + 1.0)
                    continue;
                ++late;
                tooLate += leaving[0].Pass < since + 5.0;
                const f64 pass = leaving[0].Pass;
                const glm::vec4 hut = world.Cableways.Lines.at(built.Record).Bottom.Footprint;
                const auto inside = [&](const glm::vec3& at, f32 room)
                {
                    const glm::vec3 offset = at - world.Cableways.Lines.at(built.Record).Stations[0].Origin;
                    return offset.x > hut.x - room && offset.x < hut.z + room && offset.z > hut.y - room && offset.z < hut.w + room;
                };
                bool entered = false;
                GuestCrowd::Proxy proxy, last;
                for (u32 i = 0; since + i / 60.0 < pass; ++i)
                {
                    present(since + i / 60.0);
                    ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, since + i / 60.0, 0.0f, proxy, passage));
                    if (i > 0)
                        ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.12f) << i / 60.0 << " s after it came, in second " << second;
                    ASSERT_FALSE(entered && !inside(proxy.Position, 0.5f)) << "out of the station again after " << i / 60.0 << " s, in second " << second;
                    entered |= inside(proxy.Position, 0.0f);
                    last = proxy;
                }
            }
            EXPECT_GT(late, 0u) << "control: somebody came when it was time to go to the mark";
            EXPECT_GT(tooLate, 0u) << "control: and somebody with no time for the way round";
        }
    }

    // Films showed guests flying over the hut to the back of a queue that stands on a hillside.
    TEST_F(KestrelLiftTool, TheWayToTheBackOfAQueueIsOverTheSnow)
    {
        auto& scene = *m_Scene;
        // Level at the station; 20 m behind it a hill begins.
        auto& site = StartSite(scene, true, 5'000'000, 256.0f, [](f32, f32 z)
                               { return 20.0f + 0.4f * std::max(100.0f - z, 0.0f); });
        const auto built = Build(scene, Line(scene, "kestrel.lift.single_chair", { { 128, 120 }, { 128, 180 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        AdvanceUnstaffedTo(scene, kNineOClock);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        constexpr u32 count = 130;
        for (u32 i = 0; i < count; ++i)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, Lifts::kGuestRiderBit | (i + 1), Lifts::Skill::Expert));
        GuestCrowd::ProxyWorld world;
        world.Watching = true;
        const auto present = [&](f64 now)
        {
            LiftVisuals::Present(scene, world.Cableways, now, false);
            GuestCrowd::Refresh(scene, world);
        };
        present(static_cast<f64>(kNineOClock)); // the stations are known from the first picture on
        const auto& line = world.Cableways.Lines.at(built.Record);
        const f32 hill = 20.0f + 0.4f * 20.0f;
        for (u64 id = count - 20; id <= count; id += 5)
        {
            SCOPED_TRACE(id);
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | id;
            guest.Act = Guests::Activity::WithLift;
            guest.Where = built.Segment;
            guest.Since = kNineOClock;
            GuestCrowd::Passage passage;
            passage.From = LookAhead::Came::Other;
            GuestCrowd::Proxy proxy, last;
            bool steps = false;
            f32 highest = 0.0f;
            for (u32 i = 0; i < 30 * 30; ++i)
            {
                const f64 now = static_cast<f64>(kNineOClock) + i / 30.0;
                present(now);
                ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, now, 0.0f, proxy, passage));
                const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { proxy.Position.x, proxy.Position.z });
                ASSERT_TRUE(snow);
                ASSERT_NEAR(proxy.Position.y, *snow, 0.25f) << i / 30.0 << " s";
                const glm::vec3 offset = proxy.Position - line.Stations[0].Origin;
                const glm::vec4 hut = line.Bottom.Footprint;
                ASSERT_FALSE(offset.x > hut.x && offset.x < hut.z && offset.z > hut.y && offset.z < hut.w) << "through the station after " << i / 30.0 << " s";
                if (i > 0)
                    ASSERT_LT(glm::distance(proxy.Position, last.Position), 0.3f) << i / 30.0 << " s";
                steps |= proxy.Pose == GuestCrowd::Clip::Shuffle;
                highest = std::max(highest, proxy.Position.y);
                last = proxy;
            }
            EXPECT_TRUE(steps);
            EXPECT_GT(highest, hill) << "control: its place is up on the hill";
        }
    }

    TEST_F(KestrelLiftTool, ALongQueueStandsOnTheSnowToItsEnd)
    {
        auto& scene = *m_Scene;
        // Room is made for some 250 people (kQueueRoom). Far more than that, as nobody ever waits, go straight on however
        // far that is, and here off the land.
        // It falls all the way to the edge of the land, 201 m behind the station: past the
        // 128 m that are read at first, and not on the two-metre grid.
        auto& site = StartSite(scene, true, 5'000'000, 256.0f, [](f32, f32 z)
                               { return 20.0f + 0.10f * z; });
        const auto built = Build(scene, Line(scene, "kestrel.lift.t_bar", { { 128, 201 }, { 128, 241 } }));
        ASSERT_NE(built.Record, 0u);
        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        AdvanceTo(scene, site.TestDurationSeconds);
        Apply(scene, C::kOpen, C::ObjectCommand{ built.Record });
        AdvanceUnstaffedTo(scene, kNineOClock);
        Apply(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
        constexpr u32 count = 700; // the last of them off the land
        for (u32 i = 0; i < count; ++i)
            ASSERT_TRUE(Lifts::Join(scene, built.Segment, Lifts::kGuestRiderBit | (i + 1), Lifts::Skill::Expert));
        Watched watch{ scene, built.Segment, count };
        watch.Near = false; // near it they are put on the ground itself, which would hide a wrong reading
        const auto people = watch.At(0.0);
        ASSERT_EQ(people.size(), count);
        u32 beyond = 0, off = 0;
        for (const auto& [id, proxy] : people)
        {
            const auto snow = C::ReadDrawnHeight(scene, *C::Find(scene), { proxy.Position.x, proxy.Position.z });
            if (!snow)
            {
                ++off;
                EXPECT_NEAR(proxy.Position.y, 20.0f, 0.06f) << "guest " << id << ": past the edge of the land it goes on level";
                continue;
            }
            beyond += proxy.Position.z < 70.0f;
            // A cell at the edge of the station's levelled ground is folded along its diagonal as it is
            // drawn, and the readings half a metre apart round the fold off.
            EXPECT_NEAR(proxy.Position.y, *snow, proxy.Position.z > 185.0f ? 0.12f : 0.06f) << "guest " << id << " at " << proxy.Position.z;
        }
        EXPECT_GT(beyond, 50u) << "control: the queue is longer than 128 m";
        EXPECT_GT(off, 10u);
    }

    // The symbol over a valley station (#2207), with the view's size and the text's.
    TEST_F(KestrelLiftTool, AClosedLiftHasOneSymbolThatGoesWhenItIsTestedAndSurvivesARebase)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        const auto built = Build(scene, Line(scene, "kestrel.lift.rope_tow", { { 40, 20 }, { 40, 120 } }));
        ASSERT_NE(built.Record, 0u);
        LiftVisuals::World world;
        LiftVisuals::Present(scene, world, 0.0, true);
        ASSERT_TRUE(world.Lines.contains(built.Record));
        const u64 id = world.Lines.at(built.Record).Symbol;
        const auto entity = scene.TryGetEntityWithUUID(UUID(id));
        ASSERT_TRUE(entity);
        ASSERT_TRUE(entity->HasComponent<UIWorldAnchorComponent>());
        ASSERT_TRUE(entity->HasComponent<UIPanelComponent>());
        ASSERT_TRUE(entity->HasComponent<UIImageComponent>());
        EXPECT_FALSE(entity->HasComponent<UITextComponent>()) << "no block of text over a lift";
        const auto& canvas = entity->GetComponent<UICanvasComponent>();
        EXPECT_EQ(canvas.m_RenderMode, UICanvasRenderMode::ScreenSpaceOverlay);
        EXPECT_LT(canvas.m_SortOrder, 0) << "under the HUD";
        // Built and not opened yet: closed, and a barred disc says so.
        EXPECT_EQ(entity->GetComponent<UIImageComponent>().m_IconName, "no");
        EXPECT_GT(entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a, 0.5f);
        EXPECT_EQ(entity->GetComponent<UIWorldAnchorComponent>().m_TargetEntity, entity->GetUUID());
        EXPECT_GE(entity->GetComponent<UIRectTransformComponent>().m_SizeDelta.x, 24.0f);

        const glm::vec3 beforePos = entity->GetComponent<TransformComponent>().Translation;
        const glm::vec3 shift(-120.0f, 5.0f, 340.0f);
        scene.RebaseOrigin(shift);
        EXPECT_LT(glm::distance(entity->GetComponent<TransformComponent>().Translation, beforePos + shift), 1e-4f);

        Apply(scene, C::kTest, C::ObjectCommand{ built.Record });
        LiftVisuals::Present(scene, world, 1.0, true);
        ASSERT_EQ(world.Lines.at(built.Record).Symbol, id);
        EXPECT_TRUE(entity->GetComponent<UIImageComponent>().m_IconName.empty()) << "a lift being tested needs nobody";
        EXPECT_LE(entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a, 1e-4f);

        Apply(scene, C::kUndo, C::ObjectCommand{ built.Record });
        LiftVisuals::Present(scene, world, 2.0, true);
        EXPECT_FALSE(scene.TryGetEntityWithUUID(UUID(id)));
    }

    TEST_F(KestrelLiftTool, SymbolsNeverOverlapKeepTheirShareOfTheViewAndAreFoundUnderThePointer)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        std::array<u64, 6> records{};
        for (i32 i = 0; i < 6; ++i)
        {
            const f32 z = 20.0f + 22.0f * static_cast<f32>(i);
            const auto built = Build(scene, Line(scene, "kestrel.lift.double_chair", { { 40, z }, { 200, z } }));
            ASSERT_NE(built.Record, 0u);
            records[static_cast<sizet>(i)] = built.Record;
        }

        // Looking along the row of valley stations, so far symbols lie behind nearer ones.
        Entity camEntity = scene.CreateEntity("Camera");
        auto& camComp = camEntity.AddComponent<CameraComponent>();
        camComp.Primary = true;
        camComp.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
        camComp.Camera.SetPerspectiveVerticalFOV(glm::radians(45.0f));
        camComp.Camera.SetPerspectiveNearClip(0.2f);
        camComp.Camera.SetPerspectiveFarClip(1600.0f);
        camComp.Camera.SetViewportSize(1920, 1080);
        auto& camXform = camEntity.GetComponent<TransformComponent>();
        const auto aimCamera = [&](glm::vec3 eye, glm::vec3 target)
        {
            const glm::mat4 look = glm::inverse(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)));
            camXform.Translation = eye;
            camXform.SetRotationEuler(glm::eulerAngles(glm::quat_cast(look)));
        };

        LiftVisuals::World world;
        const auto check = [&](u32 width, u32 height, u64 nearest)
        {
            scene.OnViewportResize(width, height);
            LiftVisuals::Present(scene, world, 0.0, true);
            const glm::mat4 vp = camComp.Camera.GetProjection() * glm::inverse(scene.GetWorldTransform(static_cast<entt::entity>(camEntity)));
            UILayoutSystem::ResolveLayout(scene, width, height, vp);
            ASSERT_GT(world.PlacedSymbols.Num(), 0);
            EXPECT_LT(world.PlacedSymbols.Num(), world.SymbolCandidates.Num()) << "symbols behind others wait";
            bool nearestShown = false;
            for (i32 a = 0; a < world.PlacedSymbols.Num(); ++a)
            {
                const auto& slot = world.PlacedSymbols[a];
                nearestShown |= slot.Record == nearest;
                const auto entity = scene.TryGetEntityWithUUID(UUID(slot.Entity));
                ASSERT_TRUE(entity && entity->HasComponent<UIResolvedRectComponent>());
                const auto& rect = entity->GetComponent<UIResolvedRectComponent>();
                // Where it is drawn is where the pointer finds it.
                EXPECT_LT(glm::distance(rect.m_Position, slot.Min), 1.5f);
                EXPECT_NEAR(rect.m_Size.y / static_cast<f32>(height), 28.0f / 1080.0f, 0.002f);
                EXPECT_EQ(LiftVisuals::SymbolAt(world, rect.m_Position + rect.m_Size * 0.5f), slot.Record);
                for (i32 b = 0; b < a; ++b)
                {
                    const auto& other = world.PlacedSymbols[b];
                    EXPECT_FALSE(slot.Min.x < other.Max.x && other.Min.x < slot.Max.x && slot.Min.y < other.Max.y && other.Min.y < slot.Max.y);
                }
            }
            EXPECT_TRUE(nearestShown) << "of lifts that need the same, the nearest keeps its symbol";
            EXPECT_EQ(LiftVisuals::SymbolAt(world, glm::vec2(1.0f)), 0u);
        };
        aimCamera({ 36.0f, 16.0f, 150.0f }, { 40.0f, 11.0f, 20.0f });
        ASSERT_NO_FATAL_FAILURE(check(1920, 1080, records[5]));
        ASSERT_NO_FATAL_FAILURE(check(3840, 2160, records[5]));
        // From the other end of the row the far station's symbol is back.
        aimCamera({ 36.0f, 16.0f, 0.0f }, { 40.0f, 11.0f, 130.0f });
        ASSERT_NO_FATAL_FAILURE(check(1920, 1080, records[0]));
    }

    TEST_F(KestrelLiftTool, BuildingPreviewUsesRealModelTransparentMaterialAndExactPlacement)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        BuildPreview::ClearCache(scene);

        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* office = content->Database->Find("kestrel.building.ticket_office");
        ASSERT_NE(office, nullptr);
        const u64 bareHandle = BuildPreview::ParseMeshHandle(*office, "Mesh");
        const u64 snowHandle = BuildPreview::ParseMeshHandle(*office, "SnowMesh");
        EXPECT_NE(bareHandle, 0u);
        EXPECT_NE(snowHandle, 0u);
        EXPECT_NE(bareHandle, snowHandle);

        const glm::vec3 base{ 80.0f, 50.0f, 80.0f };
        const auto plan = BuildPreview::PlanBuilding(scene, ContentRef::FromId("kestrel.building.ticket_office"), base, 0.25f);
        EXPECT_EQ(plan.ModelHandle, plan.RoofSnow ? snowHandle : bareHandle);
        EXPECT_NEAR(plan.Translation.x, scene.AbsoluteToRebased(base).x, 1e-4f);
        EXPECT_NEAR(plan.Translation.y, scene.AbsoluteToRebased(base).y, 1e-4f);
        EXPECT_NEAR(plan.Translation.z, scene.AbsoluteToRebased(base).z, 1e-4f);
        EXPECT_NEAR(plan.Heading, 0.25f, 1e-4f);
        EXPECT_NEAR(plan.Scale.x, 1.0f, 1e-4f);

        const auto previewEntities = [&]()
        {
            std::vector<Entity> out;
            for (const auto handle : scene.GetAllEntitiesWith<TagComponent, MeshComponent>())
            {
                Entity e{ handle, &scene };
                if (e.GetComponent<TagComponent>().Tag == "Placement preview")
                    out.push_back(e);
            }
            return out;
        };

        // Model not loaded yet: no entity spawned (outline only), digest unchanged.
        const auto digestBefore = StateDigest::Compute(scene);
        EXPECT_FALSE(BuildPreview::ShowBuilding(scene, ContentRef::FromId("kestrel.building.ticket_office"), base, 0.0f, true));
        EXPECT_TRUE(previewEntities().empty());

        // Once the model is ready, the preview spawns two runtime-owned transparent grey entities
        // (depth-tested primary + depth-test-off faint covered pass), casts no shadow, carries no
        // physics collider, and reuses the same entities on updates.
        auto dummyMesh = Ref<MeshSource>::Create();
        BuildPreview::CacheModelForTest(scene, plan.ModelHandle, dummyMesh);
        EXPECT_TRUE(BuildPreview::ShowBuilding(scene, ContentRef::FromId("kestrel.building.ticket_office"), base, 0.25f, true));
        const auto spawned = previewEntities();
        ASSERT_EQ(spawned.size(), 2u);
        u64 primaryId = 0;
        u64 coveredId = 0;
        for (Entity e : spawned)
        {
            EXPECT_TRUE(scene.IsRuntimeOwned(e));
            EXPECT_FALSE(e.HasComponent<BoxCollider3DComponent>());
            EXPECT_FALSE(e.HasComponent<MeshCollider3DComponent>());
            EXPECT_EQ(e.GetComponent<MeshComponent>().m_MeshSource, dummyMesh);
            const auto& mat = e.GetComponent<MaterialComponent>().m_Material;
            EXPECT_EQ(mat.GetAlphaMode(), AlphaMode::Blend);
            EXPECT_TRUE(mat.GetFlag(MaterialFlag::Blend));
            EXPECT_TRUE(mat.GetFlag(MaterialFlag::DisableShadowCasting));
            if (mat.GetFlag(MaterialFlag::DepthTest))
            {
                primaryId = static_cast<u64>(e.GetUUID());
                EXPECT_NEAR(mat.GetBaseColorFactor().r, BuildPreview::kValidColor.r, 1e-4f);
                EXPECT_NEAR(mat.GetBaseColorFactor().a, BuildPreview::kValidColor.a, 1e-4f);
            }
            else
            {
                coveredId = static_cast<u64>(e.GetUUID());
                EXPECT_NEAR(mat.GetBaseColorFactor().a, BuildPreview::kValidCoveredColor.a, 1e-4f);
            }
        }
        ASSERT_NE(primaryId, 0u);
        ASSERT_NE(coveredId, 0u);

        // Moving and switching to invalid updates the same entities in place to transparent red.
        const glm::vec3 moved{ 92.0f, 51.5f, 84.0f };
        EXPECT_TRUE(BuildPreview::ShowBuilding(scene, ContentRef::FromId("kestrel.building.ticket_office"), moved, 0.5f, false));
        const auto updated = previewEntities();
        ASSERT_EQ(updated.size(), 2u);
        for (Entity e : updated)
        {
            const u64 id = static_cast<u64>(e.GetUUID());
            EXPECT_TRUE(id == primaryId || id == coveredId);
            EXPECT_NEAR(e.GetComponent<TransformComponent>().Translation.x, scene.AbsoluteToRebased(moved).x, 1e-4f);
            EXPECT_NEAR(e.GetComponent<TransformComponent>().Translation.y, scene.AbsoluteToRebased(moved).y, 1e-4f);
            const auto& mat = e.GetComponent<MaterialComponent>().m_Material;
            const auto expected = mat.GetFlag(MaterialFlag::DepthTest) ? BuildPreview::kInvalidColor : BuildPreview::kInvalidCoveredColor;
            EXPECT_NEAR(mat.GetBaseColorFactor().r, expected.r, 1e-4f);
            EXPECT_NEAR(mat.GetBaseColorFactor().a, expected.a, 1e-4f);
        }

        // Authoritative digest is untouched by presentation preview.
        EXPECT_EQ(StateDigest::Compute(scene), digestBefore);

        // Closing the tool removes both preview entities completely.
        BuildPreview::Hide(scene);
        EXPECT_TRUE(previewEntities().empty());
        BuildPreview::ClearCache(scene);
    }

    TEST_F(KestrelLiftTool, LiftPreviewUsesSharedStationAndTowerModelsTransparentMaterialAndRope)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        BuildPreview::ClearCache(scene);

        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* ropeTow = content->Database->Find("kestrel.lift.rope_tow");
        ASSERT_NE(ropeTow, nullptr);
        const auto machine = Lifts::MachineOf(*ropeTow);
        ASSERT_TRUE(machine.has_value());
        const auto parts = LiftVisuals::SupportPartsFor(*machine);
        EXPECT_NE(parts.StationAsset[0], 0u);
        EXPECT_NE(parts.StationAsset[1], 0u);
        EXPECT_NE(parts.TowerAsset, 0u);

        const std::array<BuildPreview::LiftSupport, 3> supports{ {
            { { 60.0f, 50.0f, 40.0f }, 1.0f, 0.0f },
            { { 60.0f, 55.0f, 80.0f }, 2.0f, 0.0f },
            { { 60.0f, 60.0f, 120.0f }, 1.0f, 0.0f },
        } };
        const auto digestBefore = StateDigest::Compute(scene);
        const auto liftPreviewEntities = [&]()
        {
            std::vector<Entity> out;
            for (const auto handle : scene.GetAllEntitiesWith<TagComponent, MeshComponent>())
            {
                Entity e{ handle, &scene };
                if (e.GetComponent<TagComponent>().Tag == "Lift preview")
                    out.push_back(e);
            }
            return out;
        };

        // Before models load, only the 2 rope segments exist (no station/tower meshes yet).
        EXPECT_EQ(BuildPreview::ShowLift(scene, ContentRef::FromId("kestrel.lift.rope_tow"), supports, true), 3);
        EXPECT_EQ(liftPreviewEntities().size(), 2u);

        // Inject station and tower meshes; 3 supports x 2 passes + 2 rope segments = 8 entities.
        auto bottomMesh = Ref<MeshSource>::Create();
        auto topMesh = Ref<MeshSource>::Create();
        auto towerMesh = Ref<MeshSource>::Create();
        BuildPreview::CacheModelForTest(scene, parts.StationAsset[0], bottomMesh);
        BuildPreview::CacheModelForTest(scene, parts.StationAsset[1], topMesh);
        BuildPreview::CacheModelForTest(scene, parts.TowerAsset, towerMesh);

        EXPECT_EQ(BuildPreview::ShowLift(scene, ContentRef::FromId("kestrel.lift.rope_tow"), supports, true), 3);
        const auto entities = liftPreviewEntities();
        ASSERT_EQ(entities.size(), 8u);
        Entity bottom;
        for (Entity e : entities)
        {
            EXPECT_TRUE(scene.IsRuntimeOwned(e));
            const auto& mat = e.GetComponent<MaterialComponent>().m_Material;
            EXPECT_EQ(mat.GetAlphaMode(), AlphaMode::Blend);
            EXPECT_TRUE(mat.GetFlag(MaterialFlag::Blend));
            EXPECT_TRUE(mat.GetFlag(MaterialFlag::DisableShadowCasting));
            EXPECT_NEAR(mat.GetBaseColorFactor().r, BuildPreview::kValidColor.r, 1e-4f);
            if (e.GetComponent<MeshComponent>().m_MeshSource == bottomMesh && mat.GetFlag(MaterialFlag::DepthTest))
                bottom = e;
        }
        ASSERT_TRUE(bottom);
        EXPECT_NEAR(bottom.GetComponent<TransformComponent>().Translation.y, scene.AbsoluteToRebased(supports[0].Pivot).y, 1e-4f);
        const u64 bottomId = static_cast<u64>(bottom.GetUUID());

        // Switching to invalid reuses the same entities and paints them transparent red.
        EXPECT_EQ(BuildPreview::ShowLift(scene, ContentRef::FromId("kestrel.lift.rope_tow"), supports, false), 3);
        const auto redEntities = liftPreviewEntities();
        ASSERT_EQ(redEntities.size(), 8u);
        bool foundBottom = false;
        for (Entity e : redEntities)
        {
            const auto& mat = e.GetComponent<MaterialComponent>().m_Material;
            const auto expected = mat.GetFlag(MaterialFlag::DepthTest) ? BuildPreview::kInvalidColor : BuildPreview::kInvalidCoveredColor;
            EXPECT_NEAR(mat.GetBaseColorFactor().r, expected.r, 1e-4f);
            if (static_cast<u64>(e.GetUUID()) == bottomId)
                foundBottom = true;
        }
        EXPECT_TRUE(foundBottom);
        EXPECT_EQ(StateDigest::Compute(scene), digestBefore);

        // Hiding removes stations, towers, and rope.
        BuildPreview::HideLift(scene);
        EXPECT_TRUE(liftPreviewEntities().empty());
        BuildPreview::ClearCache(scene);
    }

    TEST_F(KestrelLiftTool, LiftPreviewTowerCacheQuantizesBoundsAndDropsOnHide)
    {
        auto& scene = *m_Scene;
        StartSite(scene, false);
        BuildPreview::ClearCache(scene);

        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* ropeTow = content->Database->Find("kestrel.lift.rope_tow");
        ASSERT_NE(ropeTow, nullptr);
        const auto machine = Lifts::MachineOf(*ropeTow);
        ASSERT_TRUE(machine.has_value());
        const auto parts = LiftVisuals::SupportPartsFor(*machine);

        // A minimal non-empty mesh so BuildFittedTowerMesh runs and populates FittedTowers.
        TArray<Vertex> verts;
        verts.Add(Vertex{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } });
        verts.Add(Vertex{ { 0.5f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } });
        verts.Add(Vertex{ { 0.0f, 1.0f, 0.5f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } });
        TArray<u32> idx{ 0u, 1u, 2u };
        auto towerMesh = Ref<MeshSource>::Create(std::move(verts), std::move(idx));
        Submesh sub;
        sub.m_VertexCount = 3;
        sub.m_IndexCount = 3;
        towerMesh->AddSubmesh(sub);
        BuildPreview::CacheModelForTest(scene, parts.TowerAsset, towerMesh);

        // Heights within the same 0.25 m bucket share one cached mesh.
        const auto showAtHeight = [&](f32 h)
        {
            const std::array<BuildPreview::LiftSupport, 3> s{ {
                { { 60.0f, 50.0f, 40.0f }, 1.0f, 0.0f },
                { { 60.0f, 55.0f, 80.0f }, h, 0.0f },
                { { 60.0f, 60.0f, 120.0f }, 1.0f, 0.0f },
            } };
            BuildPreview::ShowLift(scene, ContentRef::FromId("kestrel.lift.rope_tow"), s, true);
        };
        showAtHeight(5.04f);
        EXPECT_EQ(BuildPreview::FittedTowerCacheSize(scene), 1u);
        showAtHeight(5.11f); // both round to 5.00 m
        EXPECT_EQ(BuildPreview::FittedTowerCacheSize(scene), 1u);

        // Dragging through >64 distinct 0.25 m heights prunes unused entries so cache never grows unbounded.
        for (i32 step = 0; step < 80; ++step)
            showAtHeight(3.0f + static_cast<f32>(step) * 0.25f);
        EXPECT_LE(BuildPreview::FittedTowerCacheSize(scene), BuildPreview::kMaxCachedTowers);

        // HideLift drops the fitted-tower cache completely.
        BuildPreview::HideLift(scene);
        EXPECT_EQ(BuildPreview::FittedTowerCacheSize(scene), 0u);
    }

    TEST(KestrelBuildPreviewLifetime, PreviewStateLivesOnSceneAndReleasesRefsWhenSceneCloses)
    {
        auto dummyMesh = Ref<MeshSource>::Create();
        const u32 baselineRefs = dummyMesh->GetRefCount();
        u64 firstEntityId = 0;
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            StartSite(*scene, false);
            const auto content = GameModuleHost::GetActiveContent();
            ASSERT_TRUE(content && content->Database);
            const auto* office = content->Database->Find("kestrel.building.ticket_office");
            ASSERT_NE(office, nullptr);
            const u64 handle = BuildPreview::ParseMeshHandle(*office, "Mesh");
            BuildPreview::CacheModelForTest(*scene, handle, dummyMesh);
            EXPECT_TRUE(BuildPreview::ShowBuilding(*scene, ContentRef::FromId("kestrel.building.ticket_office"), { 80.0f, 50.0f, 80.0f }, 0.0f, true));
            EXPECT_GT(dummyMesh->GetRefCount(), baselineRefs);
            Entity e = scene->FindEntityByName("Placement preview");
            ASSERT_TRUE(e);
            firstEntityId = static_cast<u64>(e.GetUUID());
        }
        // Scene closed: every Ref<MeshSource> held by BuildPreview must be released.
        EXPECT_EQ(dummyMesh->GetRefCount(), baselineRefs);

        // A fresh Scene starts with empty preview state and does not reuse old entity IDs.
        auto fresh = Scene::Create();
        fresh->SetRenderingEnabled(false);
        StartSite(*fresh, false);
        EXPECT_FALSE(fresh->TryGetEntityWithUUID(UUID(firstEntityId)));
        EXPECT_FALSE(BuildPreview::ShowBuilding(*fresh, ContentRef::FromId("kestrel.building.ticket_office"), { 80.0f, 50.0f, 80.0f }, 0.0f, true));
    }

    TEST(KestrelBuildPreviewOverlayRoute, OnlyMaterialsOptingIntoDrawAfterFoliageRouteToDebugOverlayOnForward)
    {
        // Ordinary transparent meshes (DrawAfterFoliage == false) stay on their original
        // Forward / Forward+ ScenePass route (no change to fog, order, or sorting).
        EXPECT_FALSE(ShouldRouteAfterFoliageOverlay({
            .Deferred = false,
            .Blended = true,
            .DrawAfterFoliage = false,
            .HasDebugOverlayPass = true,
            .HasForwardShader = true,
        }));
        // Preview materials opt in via MaterialFlag::DrawAfterFoliage and route into
        // DebugOverlayPass (after FoliagePass) on Forward / Forward+.
        EXPECT_TRUE(ShouldRouteAfterFoliageOverlay({
            .Deferred = false,
            .Blended = true,
            .DrawAfterFoliage = true,
            .HasDebugOverlayPass = true,
            .HasForwardShader = true,
        }));
        // Deferred already runs Foliage in G-Buffer before ForwardOverlayPass.
        EXPECT_FALSE(ShouldRouteAfterFoliageOverlay({
            .Deferred = true,
            .Blended = true,
            .DrawAfterFoliage = true,
            .HasDebugOverlayPass = true,
            .HasForwardShader = true,
        }));
        Material mat;
        EXPECT_FALSE(mat.GetFlag(MaterialFlag::DrawAfterFoliage));
        BuildPreview::ConfigureMaterial(mat, true, false);
        EXPECT_TRUE(mat.GetFlag(MaterialFlag::DrawAfterFoliage));
    }

    TEST(KestrelBuildPreviewRebase, OriginRebaseMovesPreviewOnceWithoutUndoingSceneShift)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartSite(*scene, false);
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* office = content->Database->Find("kestrel.building.ticket_office");
        ASSERT_NE(office, nullptr);
        auto dummyMesh = Ref<MeshSource>::Create();
        BuildPreview::CacheModelForTest(*scene, BuildPreview::ParseMeshHandle(*office, "Mesh"), dummyMesh);

        const glm::vec3 absBase{ 80.0f, 50.0f, 80.0f };
        ASSERT_TRUE(BuildPreview::ShowBuilding(*scene, ContentRef::FromId("kestrel.building.ticket_office"), absBase, 0.25f, true));
        Entity preview = scene->FindEntityByName("Placement preview");
        ASSERT_TRUE(preview);
        EXPECT_NEAR(preview.GetComponent<TransformComponent>().Translation.x, scene->AbsoluteToRebased(absBase).x, 1e-3f);

        // Real origin rebase: Scene::RebaseOrigin shifts root entities directly; BuildPreview must not undo it.
        const glm::vec3 newOrigin{ 50.0f, 0.0f, -30.0f };
        scene->RebaseOrigin(newOrigin);
        const glm::vec3 expected = scene->AbsoluteToRebased(absBase);
        const glm::vec3 actual = preview.GetComponent<TransformComponent>().Translation;
        EXPECT_NEAR(actual.x, expected.x, 1e-3f);
        EXPECT_NEAR(actual.y, expected.y, 1e-3f);
        EXPECT_NEAR(actual.z, expected.z, 1e-3f);
        BuildPreview::Hide(*scene);
    }

    TEST(KestrelBuildPreviewDeferredQueue, ScriptQueuedPreviewAppliesOnlyOnPresentFrame)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        StartSite(*scene, false);
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* office = content->Database->Find("kestrel.building.ticket_office");
        ASSERT_NE(office, nullptr);
        auto dummyMesh = Ref<MeshSource>::Create();
        BuildPreview::CacheModelForTest(*scene, BuildPreview::ParseMeshHandle(*office, "Mesh"), dummyMesh);

        // Queueing a building preview must NOT create any entity inline.
        EXPECT_TRUE(BuildPreview::QueueBuilding(*scene, ContentRef::FromId("kestrel.building.ticket_office"), { 80.0f, 50.0f, 80.0f }, 0.0f, true));
        EXPECT_FALSE(scene->FindEntityByName("Placement preview"));

        // PresentFrame drains the queue outside script iteration and spawns the preview.
        BuildPreview::PresentFrame(*scene);
        EXPECT_TRUE(scene->FindEntityByName("Placement preview"));

        // Queueing hide must NOT destroy inline until PresentFrame runs.
        BuildPreview::QueueHideBuilding(*scene);
        EXPECT_TRUE(scene->FindEntityByName("Placement preview"));
        BuildPreview::PresentFrame(*scene);
        EXPECT_FALSE(scene->FindEntityByName("Placement preview"));
    }
} // namespace Kestrel::Tests
