// Level ground under buildings and lift stations (#2157): the pad, its price and its
// limits, what it does to its neighbours, and that the renderer's field, physics and
// a restored save stand on the same ground.
//
// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Physics3D/SceneQueries.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainHeightSampling.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace Trails = PisteNetwork;
    using KestrelLevelGround = KestrelSceneTest;

    namespace
    {
        constexpr f32 kParcel = 256.0f;
        constexpr f32 kHeightScale = 128.0f;
        // One post a metre, and posts 8 m apart: near the real mountain's 9.8 m, where
        // a whole building stands inside a cell or two.
        constexpr i32 kFine = 257;
        constexpr i32 kCoarse = 33;

        using Profile = std::function<f32(f32 x, f32 z)>;

        Profile Slope(f32 alongX, f32 alongZ)
        {
            return [=](f32 x, f32 z)
            { return 30.0f + alongX * x + alongZ * z; };
        }

        // A site on a height map of `resolution` posts a side, with every early lift
        // researched and a full till.
        KestrelConstructionComponent& StartSlope(Scene& scene, const Profile& profile, i32 resolution, bool collides = false)
        {
            const auto path = FreshTempDir("LevelGround") / "height.pgm";
            std::ofstream file(path, std::ios::binary);
            file << "P5\n"
                 << resolution << ' ' << resolution << "\n65535\n";
            const f32 pitch = kParcel / static_cast<f32>(resolution - 1);
            for (i32 z = 0; z < resolution; ++z)
            {
                for (i32 x = 0; x < resolution; ++x)
                {
                    const auto value = static_cast<u16>(std::lround(profile(static_cast<f32>(x) * pitch, static_cast<f32>(z) * pitch) / kHeightScale * 65535.0f));
                    file.put(static_cast<char>(value >> 8));
                    file.put(static_cast<char>(value & 0xFF));
                }
            }
            file.close();
            auto& surface = scene.CreateEntityWithUUID(UUID(kTerrainId), "Slope").AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = kParcel;
            surface.m_WorldSizeZ = kParcel;
            surface.m_HeightScale = kHeightScale;
            surface.m_HeightmapPath = path.string();
            surface.m_CollisionEnabled = collides;
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 5'000'000;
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
            const auto content = GameModuleHost::GetActiveContent();
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
                Apply(scene, Research::kResearchCommand,
                      Research::ResearchCommand{ ContentRef::FromId(tech), content->Database->Find(tech)->GetInteger("ResearchCost").value() });
            return site;
        }

        const ContentDefinition& Definition(std::string_view id)
        {
            return *GameModuleHost::GetActiveContent()->Database->Find(id);
        }

        // Priced and sourced by the module's own quote, as the build tools send it.
        C::PlacementCommand Quoted(const Scene& scene, C::PlacementCommand command)
        {
            const auto quote = C::QuotePlacement(scene, command);
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            return command;
        }

        C::PlacementCommand Building(const Scene& scene, std::string_view id, f32 x, f32 z)
        {
            return Quoted(scene, C::BuildingAt(ContentRef::FromId(id), 0, x, z));
        }

        C::PlacementCommand Lift(const Scene& scene, std::string_view id, glm::vec2 bottom, glm::vec2 top)
        {
            const std::array line{ bottom, top };
            return Quoted(scene, C::ShapeAt(C::Kind::Lift, ContentRef::FromId(id), 0, line, kLiftCorridor));
        }

        f32 Height(const Scene& scene, glm::vec2 point)
        {
            return C::GroundHeight(scene, point).value_or(std::numeric_limits<f32>::quiet_NaN());
        }

        struct Relief
        {
            f32 Low = std::numeric_limits<f32>::max();
            f32 High = std::numeric_limits<f32>::lowest();
        };

        // The ground's lowest and highest point in a rectangle, read every quarter metre.
        Relief ReliefIn(const Scene& scene, glm::vec2 center, glm::vec2 size)
        {
            Relief relief;
            const glm::vec2 half = size * 0.5f;
            for (f32 z = -half.y; z <= half.y; z += 0.25f)
            {
                for (f32 x = -half.x; x <= half.x; x += 0.25f)
                {
                    const f32 height = Height(scene, center + glm::vec2(x, z));
                    relief.Low = std::min(relief.Low, height);
                    relief.High = std::max(relief.High, height);
                }
            }
            return relief;
        }

        // The whole parcel's ground, bit by bit.
        u64 GroundOf(const Scene& scene)
        {
            return C::ReadHeightFingerprint(scene, *C::Find(scene));
        }

        // Every post of the terrain entity's own field agrees with the construction's ground.
        void ExpectDrawnGroundIsBuiltGround(Scene& scene, i32 resolution)
        {
            const auto& terrain = scene.TryGetEntityWithUUID(UUID(kTerrainId))->GetComponent<TerrainComponent>();
            ASSERT_TRUE(terrain.m_TerrainData);
            ASSERT_EQ(terrain.m_TerrainData->GetResolution(), static_cast<u32>(resolution));
            const f32 pitch = kParcel / static_cast<f32>(resolution - 1);
            f32 worst = 0.0f;
            for (i32 z = 0; z < resolution; ++z)
            {
                for (i32 x = 0; x < resolution; ++x)
                {
                    const f32 drawn = terrain.m_TerrainData->GetHeightData()[z * resolution + x] * kHeightScale;
                    worst = std::max(worst, std::abs(drawn - Height(scene, { static_cast<f32>(x) * pitch, static_cast<f32>(z) * pitch })));
                }
            }
            EXPECT_LT(worst, 1.0e-3f);
        }

        // The trees a plain layer puts on the parcel's own height field, as the renderer
        // places them.
        std::vector<glm::vec2> TreesOn(Scene& scene)
        {
            const auto& terrain = scene.TryGetEntityWithUUID(UUID(kTerrainId))->GetComponent<TerrainComponent>();
            std::vector<glm::vec2> trees;
            if (!terrain.m_TerrainData)
                return trees;
            FoliageLayer layer;
            layer.Density = 0.25f;
            layer.MaxSlopeAngle = 80.0f;
            TArray<FoliagePlacement::Placement> placed;
            FoliagePlacement::GenerateLayer(layer, 0, terrain.m_TerrainData->GetHeightData(), terrain.m_TerrainData->GetResolution(),
                                            FoliagePlacement::SnapshotMasks(nullptr, terrain.m_TerrainData.get()), kParcel, kParcel, kHeightScale, placed);
            for (const auto& tree : placed)
                trees.emplace_back(tree.m_Row.PositionScale.x, tree.m_Row.PositionScale.z);
            return trees;
        }

        Trails::TrailCommand Piste(const Scene& scene, std::string_view rating, std::initializer_list<glm::vec2> points, u32 flags = 0)
        {
            Trails::TrailCommand trail;
            trail.Flags = flags;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId(rating);
            for (const glm::vec2 point : points)
            {
                trail.Points[trail.Count] = { static_cast<i32>(point.x * 100.0f), static_cast<i32>(point.y * 100.0f) };
                trail.WidthsCm[trail.Count++] = 800;
            }
            std::ranges::copy(std::string_view("Larch Meadow"), trail.Name.begin());
            const auto quote = C::GetTrailPreview(scene, trail);
            EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            trail.QuotedCost = quote.Cost;
            trail.TerrainSource = quote.Required.TerrainSource;
            trail.ForestSource = quote.Required.ForestSource;
            return trail;
        }

        u64 NetworkOf(const Scene& scene)
        {
            CanonicalHasher hash;
            Trails::Find(scene)->Digest(hash);
            return hash.Finish();
        }
    } // namespace

    TEST_F(KestrelLevelGround, ABuildingOnASlopeStandsLevelAndUndoRestoresTheGround)
    {
        std::array<Ledger::Money, 2> earthworks{};
        for (const i32 resolution : { kFine, kCoarse })
        {
            SCOPED_TRACE(resolution);
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            const auto& site = StartSlope(*scene, Slope(0.05f, 0.2f), resolution);
            const auto untouched = GroundOf(*scene);
            const auto before = StateDigest::Compute(*scene);
            const auto cash = Cash(*scene);
            const glm::vec2 at{ 101.0f, 103.0f };
            const f32 farBelow = Height(*scene, { at.x, 60.0f });
            const auto& office = Definition("kestrel.building.ticket_office");
            const auto size = glm::vec3(office.GetVec3("Size").value());
            // The hanging side and the side the slope climbs over, before levelling.
            const auto natural = ReliefIn(*scene, at, { size.x, size.z });
            ASSERT_GT(natural.High - natural.Low, 1.5f);

            const auto quote = C::QuotePlacement(*scene, Building(*scene, office.Id.ToView(), at.x, at.y));
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            ASSERT_EQ(quote.Pads.Num(), 1);
            EXPECT_GT(quote.Earthworks, 0);
            EXPECT_EQ(quote.Cost, office.GetInteger("Cost").value() + quote.Earthworks) << "the earthworks are a part of the price";
            EXPECT_EQ(GroundOf(*scene), untouched) << "a preview moves nothing";

            const auto command = Building(*scene, office.Id.ToView(), at.x, at.y);
            for (const auto stage : { C::FailureAt::Terrain, C::FailureAt::Money })
            {
                EXPECT_FALSE(C::Place(*scene, command, stage).Accepted);
                EXPECT_EQ(StateDigest::Compute(*scene), before);
                EXPECT_EQ(GroundOf(*scene), untouched);
            }
            Apply(*scene, C::kPlace, command);
            EXPECT_EQ(cash - Cash(*scene), quote.Cost) << "charged what the preview said";
            const auto& record = site.Records.Last();
            const f32 floor = record.Center.y - record.Size.y * 0.5f;
            const auto level = ReliefIn(*scene, at, { size.x + 2.0f, size.z + 2.0f });
            EXPECT_NEAR(level.Low, floor, 0.01f) << "no gap under the downhill wall";
            EXPECT_NEAR(level.High, floor, 0.01f) << "no slope over the uphill wall or door";
            EXPECT_GT(floor, natural.Low);
            EXPECT_LT(floor, natural.High);
            // The banks: no steeper than the content allows, and they meet the mountain.
            for (f32 z = 60.0f; z < 140.0f; z += 1.0f)
                EXPECT_LE(std::abs(Height(*scene, { at.x, z + 1.0f }) - Height(*scene, { at.x, z })), 1.01f) << "a bank at z " << z;
            EXPECT_FLOAT_EQ(Height(*scene, { at.x, 60.0f }), farBelow);

            Apply(*scene, C::kUndo, C::ObjectCommand{ record.Id });
            EXPECT_EQ(GroundOf(*scene), untouched) << "undo restores the ground exactly";
            EXPECT_EQ(Cash(*scene), cash) << "and refunds the earthworks with the building";
            Apply(*scene, C::kRedo, C::ObjectCommand{});
            EXPECT_EQ(cash - Cash(*scene), quote.Cost);
            EXPECT_NEAR(ReliefIn(*scene, at, { size.x, size.z }).High, floor, 0.01f);
            earthworks[resolution == kFine ? 0 : 1] = quote.Earthworks;
        }
        // The price is the ground the building needs moved, however far apart the
        // field's posts are.
        EXPECT_NEAR(static_cast<f64>(earthworks[0]), static_cast<f64>(earthworks[1]), 0.05 * static_cast<f64>(earthworks[0]));
    }

    TEST_F(KestrelLevelGround, FlatGroundCostsNothingAndASteeperSiteCostsMore)
    {
        // Steeper toward +x: along z = 60 it slopes 8 % at x = 0 and 27 % at x = 200.
        StartSlope(*m_Scene, [](f32 x, f32 z)
                   { return 30.0f + 0.0013f * x * z; }, kFine);
        const auto cost = [&](f32 x)
        {
            const auto quote = C::QuotePlacement(*m_Scene, Building(*m_Scene, "kestrel.building.hut", x, 60.0f));
            EXPECT_TRUE(quote.Verdict.Accepted) << x << ": " << quote.Verdict.Reason;
            return quote.Earthworks;
        };
        EXPECT_LT(cost(40.0f), cost(120.0f));
        EXPECT_LT(cost(120.0f), cost(200.0f));

        auto flat = Scene::Create();
        flat->SetRenderingEnabled(false);
        flat->PinGameContent();
        const auto& site = StartSlope(*flat, Slope(0.0f, 0.0f), kFine);
        const auto quote = C::QuotePlacement(*flat, Building(*flat, "kestrel.building.hut", 100.0f, 100.0f));
        EXPECT_EQ(quote.Earthworks, 0);
        EXPECT_EQ(quote.Pads.Num(), 1) << "the outline shows on level ground too";
        Apply(*flat, C::kPlace, Building(*flat, "kestrel.building.hut", 100.0f, 100.0f));
        EXPECT_TRUE(site.Records.Last().Terrain.IsEmpty());
    }

    TEST_F(KestrelLevelGround, TooSteepSitesAreRefusedWithTheReason)
    {
        StartSlope(*m_Scene, Slope(0.0f, 0.3f), kCoarse);
        const auto refuses = [&](const C::PlacementCommand& command, std::string_view reason)
        {
            const auto before = StateDigest::Compute(*m_Scene);
            const auto quote = C::QuotePlacement(*m_Scene, command);
            EXPECT_NE(quote.Verdict.Reason.find(reason), std::string::npos) << quote.Verdict.Reason;
            const auto receipt = Submit(*m_Scene, C::kPlace, command);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        };
        // 30 % passes the 18 degree rule. A hut fits; 26 m of car park needs 3.9 m.
        EXPECT_TRUE(C::QuotePlacement(*m_Scene, Building(*m_Scene, "kestrel.building.hut", 100, 100)).Verdict.Accepted);
        refuses(Building(*m_Scene, "kestrel.building.parking", 100, 100), "too steep to level: the building needs a 3.");

        m_Scene = Scene::Create();
        m_Scene->SetRenderingEnabled(false);
        m_Scene->PinGameContent();
        // A single chair climbs 70 %, but no station stands on it.
        StartSlope(*m_Scene, [](f32, f32 z)
                   { return 5.0f + 0.3f * std::min(z, 100.0f) + 0.7f * std::clamp(z - 100.0f, 0.0f, 100.0f); }, kFine);
        const auto top = Lift(*m_Scene, "kestrel.lift.single_chair", { 60, 40 }, { 60, 180 });
        refuses(top, "too steep for the top station: it slopes 70 %, and 60 % is the most");
        EXPECT_EQ(C::QuotePlacement(*m_Scene, top).LiftRefusal, LiftLine::Refusal::Land);
    }

    TEST_F(KestrelLevelGround, EveryLiftTypesStationsStandLevelAndItsLineKeepsItsRules)
    {
        for (const i32 resolution : { kFine, kCoarse })
        {
            for (const std::string_view id : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
            {
                SCOPED_TRACE(std::format("{} at {} posts", id, resolution));
                auto scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                scene->PinGameContent();
                const auto& site = StartSlope(*scene, Slope(0.08f, 0.25f), resolution);
                const auto untouched = GroundOf(*scene);
                const auto& type = Definition(id);
                const glm::vec2 bottom{ 61, 43 };
                const glm::vec2 top{ 61, 203 };
                const auto command = Lift(*scene, id, bottom, top);
                const auto quote = C::QuotePlacement(*scene, command);
                ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
                EXPECT_EQ(quote.Pads.Num(), 2);
                EXPECT_GT(quote.Earthworks, 0);
                const auto cash = Cash(*scene);
                Apply(*scene, LiftTool::kBuildCommand, command);
                EXPECT_EQ(cash - Cash(*scene), quote.Cost);

                const auto& record = site.Records.Last();
                const glm::vec2 pad{ type.GetNumber("StationPadWidthMetres").value(), type.GetNumber("StationPadLengthMetres").value() };
                for (const auto& [at, support] : { std::pair{ bottom, record.Supports[0] }, std::pair{ top, record.Supports.Last() } })
                {
                    const auto level = ReliefIn(*scene, at, pad + 2.0f);
                    EXPECT_NEAR(level.Low, support.Ground, 0.01f);
                    EXPECT_NEAR(level.High, support.Ground, 0.01f) << "the ground does not rise over the loading deck";
                }
                if (type.GetString("Kind") == std::optional<std::string_view>("Surface"))
                {
                    const f64 most = type.GetNumber("MaxGradientPercent").value() * 0.01;
                    for (f32 z = bottom.y; z + 10.0f <= top.y; z += 1.0f)
                        EXPECT_LE((Height(*scene, { 61, z + 10.0f }) - Height(*scene, { 61, z })) / 10.0, most + 1.0e-3) << "the track at z " << z;
                }
                Apply(*scene, C::kUndo, C::ObjectCommand{ record.Id });
                EXPECT_EQ(GroundOf(*scene), untouched);
                EXPECT_EQ(Cash(*scene), cash);
            }
        }
    }

    TEST_F(KestrelLevelGround, ALiftClearsTheTreesAtItsStationsAndChargesForThem)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.2f), kFine);
        const Ledger::Money perMetre = Definition("kestrel.work.clear").GetInteger("UnitCost").value();
        for (const std::string_view id : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            SCOPED_TRACE(id);
            const auto& type = Definition(id);
            const auto edge = [&](std::string_view name)
            { return static_cast<f32>(type.GetNumber(name).value()); };
            // Up the line is +Z here, so left of it is +X.
            const glm::vec2 bottom{ 101, 43 };
            const glm::vec2 top{ 101, 203 };
            const std::array low{ bottom - glm::vec2(edge("BottomClearRightMetres"), edge("BottomClearDownhillMetres")),
                                  top - glm::vec2(edge("TopClearRightMetres"), edge("TopClearDownhillMetres")) };
            const std::array high{ bottom + glm::vec2(edge("BottomClearLeftMetres"), edge("BottomClearUphillMetres")),
                                   top + glm::vec2(edge("TopClearLeftMetres"), edge("TopClearUphillMetres")) };
            const auto geometry = LiftLine::GeometryOf(type);
            ASSERT_TRUE(geometry.has_value());
            const f32 lineHalfWidth = static_cast<f32>(LiftLine::SweptHalfWidth(*geometry, geometry->CorridorHalfWidth));
            const glm::vec2 lineLow{ bottom.x - lineHalfWidth, bottom.y + edge("BottomClearUphillMetres") };
            const glm::vec2 lineHigh{ top.x + lineHalfWidth, top.y - edge("TopClearDownhillMetres") };
            const auto inside = [&](glm::vec2 point, f32 margin)
            {
                const bool inStation = std::ranges::any_of(std::array{ 0, 1 }, [&](int end)
                                                           { return glm::all(glm::greaterThan(point, low[end] - margin)) && glm::all(glm::lessThan(point, high[end] + margin)); });
                const bool inLine = glm::all(glm::greaterThan(point, lineLow - margin)) && glm::all(glm::lessThan(point, lineHigh + margin));
                return inStation || inLine;
            };
            const glm::vec2 pad(type.GetNumber("StationPadWidthMetres").value(), type.GetNumber("StationPadLengthMetres").value());
            EXPECT_TRUE(inside(bottom - 0.5f * pad - 0.9f, 0.0f) && inside(top + 0.5f * pad + 0.9f, 0.0f)) << "the level ground is cleared";
            f64 area = 0.0;
            for (const int end : { 0, 1 })
                area += static_cast<f64>(high[end].x - low[end].x) * (high[end].y - low[end].y);
            area += static_cast<f64>(lineHigh.x - lineLow.x) * (lineHigh.y - lineLow.y);

            const auto cash = Cash(*m_Scene);
            const auto command = Lift(*m_Scene, id, bottom, top);
            const auto quote = C::QuotePlacement(*m_Scene, command);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            EXPECT_NEAR(static_cast<f64>(quote.Clearing), area * static_cast<f64>(perMetre), static_cast<f64>(perMetre));
            EXPECT_FALSE(C::IsForestCleared(*m_Scene, bottom));
            EXPECT_FALSE(C::IsForestCleared(*m_Scene, 0.5f * (bottom + top)));
            Apply(*m_Scene, LiftTool::kBuildCommand, command);
            EXPECT_EQ(cash - Cash(*m_Scene), quote.Cost) << "the clearing is a part of the price shown before";
            EXPECT_EQ(site.Records.Last().Forest.Areas.Num(), 3);
            const auto built = TreesOn(*m_Scene);
            for (const glm::vec2 tree : built)
                ASSERT_FALSE(inside(tree, -0.01f)) << "a tree at " << tree.x << ", " << tree.y;
            for (const int end : { 0, 1 })
            {
                EXPECT_TRUE(C::IsForestCleared(*m_Scene, low[end] + 0.1f) && C::IsForestCleared(*m_Scene, high[end] - 0.1f));
                EXPECT_FALSE(C::IsForestCleared(*m_Scene, glm::vec2(low[end].x - 0.1f, 0.5f * (low[end].y + high[end].y))));
                EXPECT_FALSE(C::IsForestCleared(*m_Scene, glm::vec2(high[end].x + 0.1f, 0.5f * (low[end].y + high[end].y))));
            }
            const glm::vec2 mid = 0.5f * (bottom + top);
            EXPECT_TRUE(C::IsForestCleared(*m_Scene, mid)) << "the lift line itself is cleared";
            EXPECT_FALSE(C::IsForestCleared(*m_Scene, mid + glm::vec2(lineHalfWidth + 0.5f, 0.0f))) << "trees untouched by the line stay";
            EXPECT_FALSE(C::IsForestCleared(*m_Scene, mid - glm::vec2(lineHalfWidth + 0.5f, 0.0f))) << "trees untouched by the line stay";

            // A world that loads the save shows the same forest.
            auto loaded = Scene::Create();
            loaded->SetRenderingEnabled(false);
            SaveGameSerializer::RestoreSceneState(*loaded, SaveGameSerializer::CaptureSceneState(*m_Scene));
            loaded->OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*m_Scene));
            EXPECT_TRUE(C::IsForestCleared(*loaded, bottom));
            EXPECT_TRUE(C::IsForestCleared(*loaded, mid));

            Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id });
            EXPECT_EQ(Cash(*m_Scene), cash);
            EXPECT_FALSE(C::IsForestCleared(*m_Scene, bottom));
            EXPECT_FALSE(C::IsForestCleared(*m_Scene, mid));
            const auto restored = TreesOn(*m_Scene);
            const auto standing = [&](const std::vector<glm::vec2>& trees)
            { return std::ranges::count_if(trees, [&](glm::vec2 tree)
                                           { return inside(tree, 0.0f); }); };
            EXPECT_GT(standing(restored), 10) << "the trees come back with the undo";
            // Nothing farther out than half a strip was touched.
            const auto outside = [&](const std::vector<glm::vec2>& trees)
            { return std::ranges::count_if(trees, [&](glm::vec2 tree)
                                           { return !inside(tree, 2.0f); }); };
            EXPECT_EQ(outside(built), outside(restored));
        }
    }

    TEST_F(KestrelLevelGround, PistesAndOrderedClearingsCutTheirTreesAndUndoReturnsThem)
    {
        (void)StartSlope(*m_Scene, Slope(0.0f, 0.2f), kFine);
        // The grading only gives the terrain its own height field, far from the rest.
        Apply(*m_Scene, C::kPlace, Quoted(*m_Scene, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 230, 20, 5, 34.0f)));
        const auto before = TreesOn(*m_Scene);
        ASSERT_GT(before.size(), 10'000u);
        const auto expectAllBack = [&]()
        {
            EXPECT_TRUE(std::ranges::equal(TreesOn(*m_Scene), before, [](glm::vec2 a, glm::vec2 b)
                                           { return Math::BitwiseEqual(a, b); }));
        };
        const auto expectCut = [&](std::string_view what, const auto& distance)
        {
            // `distance`: metres from the footprint's edge, negative inside.
            const auto after = TreesOn(*m_Scene);
            const auto deep = [&](const std::vector<glm::vec2>& trees, f32 low, f32 high)
            { return std::ranges::count_if(trees, [&](glm::vec2 tree)
                                           { return distance(tree) >= low && distance(tree) < high; }); };
            constexpr f32 kFar = 1000.0f;
            EXPECT_GT(deep(before, -kFar, -2.0f), 20) << what;
            EXPECT_EQ(deep(after, -kFar, -2.0f), 0) << what << " still has trees on it";
            EXPECT_EQ(deep(after, 2.0f, kFar), deep(before, 2.0f, kFar)) << what << " cut trees beside it";
        };

        // A piste that widens from 8 to 24 m.
        auto trail = Piste(*m_Scene, "kestrel.piste_rule.eu_red", { { 60, 200 }, { 60, 60 } });
        trail.WidthsCm[1] = 2400;
        Apply(*m_Scene, Trails::kBuildTrail, trail);
        expectCut("the piste", [](glm::vec2 tree)
                  {
            const f32 down = std::clamp((200.0f - tree.y) / 140.0f, 0.0f, 1.0f);
            return glm::distance(tree, glm::vec2(60.0f, 200.0f - 140.0f * down)) - (4.0f + 8.0f * down); });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        expectAllBack();

        // A curved piste (#2206): along the curve it runs, which leaves the straight lines between its points.
        Apply(*m_Scene, Trails::kBuildTrail,
              Piste(*m_Scene, "kestrel.piste_rule.eu_red", { { 60, 200 }, { 100, 130 }, { 60, 60 } }, static_cast<u32>(Trails::kSmoothTrail)));
        const auto curve = C::TraceTrail(C::Find(*m_Scene)->Records.Last()).Knots;
        ASSERT_GT(curve.Num(), 3);
        expectCut("the curved piste", [&](glm::vec2 tree)
                  {
            f32 nearest = std::numeric_limits<f32>::max();
            for (i32 i = 1; i < curve.Num(); ++i)
            {
                const glm::vec2 from = curve[i - 1].Position, along = curve[i].Position - from;
                const f32 at = std::clamp(glm::dot(tree - from, along) / glm::dot(along, along), 0.0f, 1.0f);
                nearest = std::min(nearest, glm::distance(tree, from + along * at));
            }
            return nearest - 4.0f; });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        expectAllBack();

        // A triangle: strips have to follow slanted edges.
        const std::array corners{ glm::vec2(100, 100), glm::vec2(180, 110), glm::vec2(130, 170) };
        Apply(*m_Scene, C::kPlace, Quoted(*m_Scene, C::ShapeAt(C::Kind::Clear, ContentRef::FromId("kestrel.work.clear"), 0, corners, 0.0f)));
        expectCut("the clearing", [&](glm::vec2 tree)
                  {
            f32 outside = std::numeric_limits<f32>::lowest();
            for (int i = 0; i < 3; ++i)
            {
                const glm::vec2 edge = glm::normalize(corners[(i + 1) % 3] - corners[i]);
                outside = std::max(outside, glm::dot(tree - corners[i], glm::vec2(edge.y, -edge.x)));
            }
            return outside; });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        expectAllBack();

        const std::array lane{ glm::vec2(100, 60), glm::vec2(180, 60) };
        Apply(*m_Scene, C::kPlace, Quoted(*m_Scene, C::ShapeAt(C::Kind::Clear, ContentRef::FromId("kestrel.work.clear"), 0, lane, 6.0f)));
        expectCut("the lane", [](glm::vec2 tree)
                  { return glm::distance(tree, glm::vec2(std::clamp(tree.x, 100.0f, 180.0f), 60.0f)) - 6.0f; });
    }

    // The terrain takes all cleared ground or none, so a record whose ground is no
    // ground must not keep the trees on another's.
    TEST_F(KestrelLevelGround, OneRecordsBadGroundKeepsNoOtherRecordsTrees)
    {
        (void)StartSlope(*m_Scene, Slope(0.0f, 0.2f), kFine);
        // The grading only gives the terrain its own height field, far from the rest.
        Apply(*m_Scene, C::kPlace, Quoted(*m_Scene, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 230, 20, 5, 34.0f)));
        const auto all = TreesOn(*m_Scene);
        const std::array lane{ glm::vec2(100, 60), glm::vec2(180, 60) };
        Apply(*m_Scene, C::kPlace, Quoted(*m_Scene, C::ShapeAt(C::Kind::Clear, ContentRef::FromId("kestrel.work.clear"), 0, lane, 6.0f)));
        const auto cut = TreesOn(*m_Scene);
        ASSERT_GT(cut.size(), 10'000u);
        ASSERT_GT(all.size(), cut.size());

        KestrelConstructionComponent site = *C::Find(*m_Scene);
        const C::Record good = site.Records.Last();
        const auto project = [&](const C::Record& bad)
        {
            // Without the lane its trees are back, so the next step has to cut them.
            site.Records.Reset();
            site.EffectStamp = C::NextEffectStamp();
            C::ProjectForest(*m_Scene, site);
            EXPECT_EQ(TreesOn(*m_Scene).size(), all.size());
            site.Records.Add(bad);
            site.Records.Add(good);
            site.EffectStamp = C::NextEffectStamp();
            C::ProjectForest(*m_Scene, site);
            EXPECT_EQ(TreesOn(*m_Scene).size(), cut.size());
        };
        C::Record bad = good;
        bad.Shape.HalfWidth = 0.0f; // a polygon with two corners
        project(bad);
        bad.Shape.Points.Init(glm::vec2(140, 140), 3); // no edge has a length
        project(bad);
        bad.Shape = good.Shape;
        bad.Shape.HalfWidth = std::numeric_limits<f32>::denorm_min(); // no width is left in local metres
        bad.Shape.Points[0].x = std::numeric_limits<f32>::quiet_NaN();
        project(bad);
        bad = good;
        bad.Trail.Piste = 1; // a piste without a width per point
        project(bad);
    }

    // Ground another record cleared is no cheaper while that one can be undone for a full
    // refund: it would leave the lift's ground cleared for nothing.
    TEST_F(KestrelLevelGround, ClearingFirstAndUndoingItMakesNoLiftCheaper)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.2f), kFine);
        const auto lift = [&](f32 x)
        { return Lift(*m_Scene, "kestrel.lift.t_bar", { x, 43 }, { x, 203 }); };
        const auto alone = C::QuotePlacement(*m_Scene, lift(101));
        ASSERT_TRUE(alone.Verdict.Accepted) << alone.Verdict.Reason;
        ASSERT_GT(alone.Clearing, 0);
        const auto cash = Cash(*m_Scene);

        // A clearing along the line, beside its corridor and partly over the ground its
        // stations clear, so nothing makes the lift depend on it.
        const glm::vec2 shared{ 106.4f, 43 };
        const std::array strip{ glm::vec2(105.6f, 20), glm::vec2(116, 20), glm::vec2(116, 215), glm::vec2(105.6f, 215) };
        Apply(*m_Scene, C::kPlace, Quoted(*m_Scene, C::ShapeAt(C::Kind::Clear, ContentRef::FromId("kestrel.work.clear"), 0, strip, 0.0f))); // 1
        ASSERT_TRUE(C::IsForestCleared(*m_Scene, shared));
        const auto command = lift(101);
        EXPECT_EQ(command.Uses.ForestSource, 0u);
        EXPECT_EQ(C::QuotePlacement(*m_Scene, command).Clearing, alone.Clearing);
        Apply(*m_Scene, LiftTool::kBuildCommand, command); // 2
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        ASSERT_FALSE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(cash - Cash(*m_Scene), alone.Cost) << "the lift has paid for all the ground it keeps cleared";
        EXPECT_TRUE(C::IsForestCleared(*m_Scene, shared));

        // Once it has been open nothing is refunded in full any more, and its trees are not felled twice.
        const auto asked = [&]
        {
            f64 area = -1.0;
            const auto& areas = site.Records.Last().Forest.Areas;
            EXPECT_TRUE(C::MeasureLiftClearing(*m_Scene, site, 0, { areas.GetData(), static_cast<sizet>(areas.Num()) }, area, C::TerrainRead::Preview).Accepted);
            return area;
        };
        EXPECT_GT(asked(), 100.0);
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 2 });
        AdvanceTo(*m_Scene, 120);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 2 });
        EXPECT_NEAR(asked(), 0.0, 1e-6);
    }

    TEST_F(KestrelLevelGround, OpenSnowClearingCostsNothingAndForestedLineCostsExtra)
    {
        // Verify on the real KestrelStart.olo mountain (SliceValley.terrain.json):
        // open snow meadow costs 0 to clear and fits within OpeningCapital (10000),
        // while a T-bar into natural forest charges extra and undo refunds exact Paid.
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        m_Scene->PrepareNewGameWorld({});
        auto& clock = Clock::Ensure(*m_Scene);
        clock.Pacing.Speed = 0;
        clock.State.Now = 0;
        clock.DriveTimeOfDay = false;
        clock.StepBudgetMicroseconds = 0;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });

        auto* site = C::Find(*m_Scene);
        ASSERT_NE(site, nullptr);
        EXPECT_EQ(site->OpeningCapital, 10'000);

        // Starter rope tow on the open valley meadow: clearing costs 0.
        const auto openQuote = C::QuotePlacement(*m_Scene, Lift(*m_Scene, "kestrel.lift.rope_tow", { 322.0f, -1816.0f }, { 322.0f, -1960.0f }));
        ASSERT_TRUE(openQuote.Verdict.Accepted) << openQuote.Verdict.Reason;
        EXPECT_EQ(openQuote.Clearing, 0) << "open snow costs nothing to clear";
        EXPECT_DOUBLE_EQ(openQuote.ClearedArea, 0.0);
        EXPECT_LE(openQuote.Cost, 1'000'000) << "starter tow on open snow fits in OpeningCapital ($10,000 = 1,000,000 cents)";

        // Contribute capital & research T-bar, then place a T-bar into natural forest.
        const auto today = Calendar::DateOf(clock.State.Now, Clock::ConfigOf(clock));
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*m_Scene), C::kBook, { today.Year, today.Month }, 5'000'000),
                  Ledger::PostingError::None);
        const auto content = GameModuleHost::GetActiveContent();
        Apply(*m_Scene, Research::kResearchCommand,
              Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.t_bar"), content->Database->Find("kestrel.tech.t_bar")->GetInteger("ResearchCost").value() });

        C::PlacementCommand forestCmd;
        C::PlacementQuote forestQuote;
        bool foundForest = false;
        for (const glm::vec2 base : { glm::vec2(3526.0f, -3134.0f), glm::vec2(3580.0f, -3120.0f), glm::vec2(450.0f, -1900.0f), glm::vec2(200.0f, -1900.0f) })
        {
            const auto cmd = Lift(*m_Scene, "kestrel.lift.t_bar", base, base + glm::vec2(0.0f, -220.0f));
            const auto q = C::QuotePlacement(*m_Scene, cmd);
            if (q.Verdict.Accepted && q.Clearing > 0)
            {
                forestCmd = cmd;
                forestQuote = q;
                foundForest = true;
                break;
            }
        }
        ASSERT_TRUE(foundForest) << "expected a forested slope accepting a T-bar with Clearing > 0";
        EXPECT_GT(forestQuote.Clearing, 0) << "forested line costs extra";
        EXPECT_GT(forestQuote.ClearedArea, 0.0);
        const auto cashBefore = Cash(*m_Scene);
        Apply(*m_Scene, LiftTool::kBuildCommand, forestCmd);
        EXPECT_EQ(cashBefore - Cash(*m_Scene), forestQuote.Cost);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site->Records.Last().Id });
        EXPECT_EQ(Cash(*m_Scene), cashBefore);
    }

    // The real mountain's posts are 10 m apart and its slopes bend: a second tow at the least distance fits
    // beside most tows all the same, without moving along the slope.
    TEST_F(KestrelLevelGround, ASecondTowFitsBesideMostTowsOnTheRealMountain)
    {
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        m_Scene->PrepareNewGameWorld({});
        auto& clock = Clock::Ensure(*m_Scene);
        clock.Pacing.Speed = 0;
        clock.State.Now = 0;
        clock.DriveTimeOfDay = false;
        clock.StepBudgetMicroseconds = 0;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto* site = C::Find(*m_Scene);
        ASSERT_NE(site, nullptr);
        const auto today = Calendar::DateOf(clock.State.Now, Clock::ConfigOf(clock));
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*m_Scene), C::kBook, { today.Year, today.Month }, 5'000'000),
                  Ledger::PostingError::None);

        constexpr std::string_view kTow = "kestrel.lift.rope_tow";
        const auto geometry = LiftLine::GeometryOf(Definition(kTow));
        ASSERT_TRUE(geometry.has_value());
        const f32 half = static_cast<f32>(geometry->CorridorHalfWidth);
        const f32 spacing = static_cast<f32>(std::max({ 2.0 * LiftLine::SweptHalfWidth(*geometry, half) + LiftLine::kSideBySideMargin,
                                                        geometry->BottomStation.Left + geometry->BottomStation.Right,
                                                        geometry->TopStation.Left + geometry->TopStation.Right })) +
                            0.05f;
        const auto accepted = [&](glm::vec2 bottom, glm::vec2 top)
        {
            const std::array line{ bottom, top };
            return C::QuotePlacement(*m_Scene, C::ShapeAt(C::Kind::Lift, ContentRef::FromId(kTow), 0, line, half)).Verdict.Accepted;
        };
        i32 asked = 0, fitting = 0;
        for (i32 place = 0; place < 9 * 8; ++place)
        {
            const f32 angle = static_cast<f32>(place % 8) * std::numbers::pi_v<f32> / 4.0f;
            const glm::vec2 along(std::sin(angle), std::cos(angle)), across(-along.y, along.x);
            const glm::vec2 bottom = glm::vec2(322.0f, -1816.0f) + glm::vec2(static_cast<f32>(place / 8 % 3 - 1) * 53.0f, static_cast<f32>(place / 24 - 1) * 61.0f);
            const glm::vec2 top = bottom + along * 140.0f;
            if (!accepted(bottom, top))
                continue;
            Apply(*m_Scene, LiftTool::kBuildCommand, Lift(*m_Scene, kTow, bottom, top));
            for (const f32 side : { -spacing, spacing })
            {
                ++asked;
                fitting += accepted(bottom + across * side, top + across * side) ? 1 : 0;
            }
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site->Records.Last().Id });
        }
        EXPECT_GE(asked, 20);
        EXPECT_GT(2 * fitting, asked) << fitting << " of " << asked;
    }

    // A command may ask what a record's ground moves before anything else has read the
    // height field: the first one after a load does.
    TEST_F(KestrelLevelGround, TheFirstQuestionAfterALoadFindsTheSameMovedGround)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.12f), kCoarse);
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.restaurant", 114.5f, 120)); // 1
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        // Drawn over the restaurant's terrace, far from the parcel's first row of posts.
        Apply(*m_Scene, Trails::kBuildTrail, Piste(*m_Scene, "kestrel.piste_rule.eu_red", { { 100, 200 }, { 100, 40 } })); // 2
        ASSERT_EQ(site.Records.Num(), 2);
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        const auto load = [&]
        {
            auto loaded = Scene::Create();
            loaded->SetRenderingEnabled(false);
            EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, saved));
            return loaded;
        };
        const auto movedIn = [](const Scene& scene)
        {
            const auto& construction = *C::Find(scene);
            TArray<u32> samples;
            const auto verdict = C::MovedSamples(scene, construction, construction.Records[0].Terrain, samples);
            EXPECT_TRUE(verdict.Accepted) << verdict.Reason;
            return std::vector<u32>(samples.begin(), samples.end());
        };
        const auto moved = movedIn(*m_Scene);
        ASSERT_FALSE(moved.empty());
        ASSERT_GT(moved.front(), static_cast<u32>(kCoarse)) << "none of them on the parcel's first row";
        const auto fresh = load();
        EXPECT_EQ(movedIn(*fresh), moved);

        const auto demolished = [&](Scene& scene)
        {
            Apply(scene, C::kDemolish, C::ObjectCommand{ 1 });
            return NetworkOf(scene);
        };
        const auto drawn = NetworkOf(*m_Scene);
        const auto expected = demolished(*m_Scene);
        ASSERT_NE(expected, drawn) << "the piste is measured again on the returned ground";

        auto loaded = load();
        EXPECT_EQ(demolished(*loaded), expected);
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelLevelGround, ANeighbourJoinsTheLevelGroundAndHoldsIt)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.1f), kCoarse);
        const auto untouched = GroundOf(*m_Scene);
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.hut", 100, 100)); // 1
        const f32 level = site.Records[0].Center.y - site.Records[0].Size.y * 0.5f;
        // Beside it, on posts the two share: one terrace.
        const auto beside = Building(*m_Scene, "kestrel.building.hut", 112, 102);
        ASSERT_TRUE(C::QuotePlacement(*m_Scene, beside).Verdict.Accepted) << C::QuotePlacement(*m_Scene, beside).Verdict.Reason;
        Apply(*m_Scene, C::kPlace, beside); // 2
        EXPECT_NEAR(site.Records[1].Center.y - site.Records[1].Size.y * 0.5f, level, 0.01f);
        EXPECT_TRUE(site.Records[1].GroundSources.Contains(1));
        // Far up the slope, on its own ground.
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.hut", 100, 200)); // 3
        EXPECT_TRUE(site.Records[2].GroundSources.IsEmpty());

        // Newest first, each leaves the ground as it found it.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 3 });
        const auto terrace = GroundOf(*m_Scene);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 0 }); // 2
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 0 }); // 1
        EXPECT_EQ(GroundOf(*m_Scene), untouched);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 1 });
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 2 });
        ASSERT_EQ(GroundOf(*m_Scene), terrace);

        // The older one first: it goes, and the ground its neighbour stands on stays, also in a save.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 2));
        EXPECT_EQ(GroundOf(*m_Scene), terrace);
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));
        // Something new can stand where it was, on the same level.
        const auto again = C::QuotePlacement(*m_Scene, Building(*m_Scene, "kestrel.building.hut", 100, 100));
        EXPECT_TRUE(again.Verdict.Accepted) << again.Verdict.Reason;
        EXPECT_EQ(again.Earthworks, 0) << "the terrace is still there";
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");

        // Two levels at once cannot be joined: a wide building between terraces 4 m apart.
        auto steep = Scene::Create();
        steep->SetRenderingEnabled(false);
        steep->PinGameContent();
        StartSlope(*steep, Slope(0.0f, 0.15f), kCoarse);
        Apply(*steep, C::kPlace, Building(*steep, "kestrel.building.hut", 100, 84));
        Apply(*steep, C::kPlace, Building(*steep, "kestrel.building.hut", 100, 116));
        const auto between = C::QuotePlacement(*steep, Building(*steep, "kestrel.building.restaurant", 100, 100));
        EXPECT_NE(between.Verdict.Reason.find("under another building"), std::string::npos) << between.Verdict.Reason;
    }

    TEST_F(KestrelLevelGround, ANamedPisteFollowsTheGroundAndIsRatedAgain)
    {
        StartSlope(*m_Scene, Slope(0.0f, 0.25f), kCoarse);
        Apply(*m_Scene, Trails::kBuildTrail, Piste(*m_Scene, "kestrel.piste_rule.eu_red", { { 100, 200 }, { 100, 40 } }));
        const auto drawn = NetworkOf(*m_Scene);
        const auto rating = [&]
        { return Trails::Find(*m_Scene)->GetPistes().begin()->second.Assessed.ToStdString(); };
        const auto profileMatchesGround = [&]
        {
            for (const auto& [id, corridor] : Trails::Find(*m_Scene)->GetCorridors())
            {
                for (const auto& sample : corridor.Samples)
                    EXPECT_NEAR(static_cast<f32>(sample.Height) * 0.01f, Height(*m_Scene, { sample.Position.X * 0.01f, sample.Position.Z * 0.01f }), 0.011f);
            }
        };
        EXPECT_EQ(rating(), "kestrel.piste_rule.eu_blue");

        // The terrace of a restaurant beside the piste reaches under its centre line.
        const auto restaurant = Building(*m_Scene, "kestrel.building.restaurant", 114.5f, 155);
        ASSERT_TRUE(C::QuotePlacement(*m_Scene, restaurant).Verdict.Accepted) << C::QuotePlacement(*m_Scene, restaurant).Verdict.Reason;
        Apply(*m_Scene, C::kPlace, restaurant);
        EXPECT_NE(NetworkOf(*m_Scene), drawn);
        EXPECT_EQ(rating(), "kestrel.piste_rule.eu_red") << "from the terrace down it falls more than a blue run may";
        profileMatchesGround();
        // The piste can still go first: it only stands on the ground, it did not make it.
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*other, saved));
        Apply(*other, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_TRUE(C::QueryAvailability(*other, 2));

        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 2 });
        EXPECT_EQ(NetworkOf(*m_Scene), drawn) << "the profile and rating return with the ground";
        profileMatchesGround();

        // A piste advertised as blue is not turned into a red one.
        auto blue = Scene::Create();
        blue->SetRenderingEnabled(false);
        blue->PinGameContent();
        StartSlope(*blue, Slope(0.0f, 0.25f), kCoarse);
        Apply(*blue, Trails::kBuildTrail, Piste(*blue, "kestrel.piste_rule.eu_blue", { { 100, 200 }, { 100, 40 } }));
        const auto refused = C::QuotePlacement(*blue, Building(*blue, "kestrel.building.restaurant", 114.5f, 155));
        EXPECT_NE(refused.Verdict.Reason.find("the piste Larch Meadow"), std::string::npos) << refused.Verdict.Reason;
        EXPECT_NE(refused.Verdict.Reason.find("steeper there than its grade allows"), std::string::npos) << refused.Verdict.Reason;
    }

    // A curved piste (#2206) stands on the ground along its curve: new level ground beside it measures it
    // there again, and it can still be undone.
    TEST_F(KestrelLevelGround, ACurvedPisteBesideNewLevelGroundCanStillBeUndone)
    {
        StartSlope(*m_Scene, Slope(0.0f, 0.12f), kCoarse);
        Apply(*m_Scene, Trails::kBuildTrail,
              Piste(*m_Scene, "kestrel.piste_rule.eu_red", { { 100, 200 }, { 98, 120 }, { 100, 40 } }, static_cast<u32>(Trails::kSmoothTrail))); // 1
        ASSERT_TRUE(C::IsSmoothTrail(C::Find(*m_Scene)->Records[0]));
        const auto drawn = NetworkOf(*m_Scene);
        const auto restaurant = Building(*m_Scene, "kestrel.building.restaurant", 113.5f, 120);
        ASSERT_TRUE(C::QuotePlacement(*m_Scene, restaurant).Verdict.Accepted) << C::QuotePlacement(*m_Scene, restaurant).Verdict.Reason;
        Apply(*m_Scene, C::kPlace, restaurant); // 2
        ASSERT_NE(NetworkOf(*m_Scene), drawn) << "control: the ground under the piste did move";

        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 2));
    }

    TEST_F(KestrelLevelGround, ALiftKeepsItsGroundAndClearanceBesideANewBuilding)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.2f), kCoarse);
        Apply(*m_Scene, LiftTool::kBuildCommand, Lift(*m_Scene, "kestrel.lift.t_bar", { 100, 40 }, { 100, 200 }));
        const auto supports = site.Records[0].Supports;
        // Within a cell of the track, halfway up: the riders would be pulled over a bank.
        const auto close = C::QuotePlacement(*m_Scene, Building(*m_Scene, "kestrel.building.hut", 109, 123));
        EXPECT_NE(close.Verdict.Reason.find("under another lift"), std::string::npos) << close.Verdict.Reason;
        // Level with its bottom station it fits, right beside the queue.
        const auto beside = Building(*m_Scene, "kestrel.building.hut", 112, 40);
        ASSERT_TRUE(C::QuotePlacement(*m_Scene, beside).Verdict.Accepted) << C::QuotePlacement(*m_Scene, beside).Verdict.Reason;
        Apply(*m_Scene, C::kPlace, beside);
        for (i32 i = 0; i < supports.Num(); ++i)
        {
            const f32 z = 40.0f + supports[i].Distance;
            EXPECT_NEAR(Height(*m_Scene, { 100, z }), supports[i].Ground, 0.01f) << "support " << i;
        }
    }

    TEST_F(KestrelLevelGround, AnUndoneNeighbourLeavesWithTheGroundItStoodOn)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.1f), kCoarse);
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.hut", 100, 100)); // 1
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.hut", 112, 102)); // 2, on 1's terrace
        ASSERT_TRUE(site.Records[1].GroundSources.Contains(1));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 2 });
        EXPECT_TRUE(site.Records[1].GroundSources.Contains(1)) << "it still says whose ground it needs";

        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        for (Scene* scene : { m_Scene.get(), loaded.get() })
        {
            Apply(*scene, C::kDemolish, C::ObjectCommand{ 1 });
            EXPECT_TRUE(C::Find(*scene)->Redo.IsEmpty()) << "the terrace is gone, and the hut on it with it";
            EXPECT_TRUE(C::Find(*scene)->Records.IsEmpty());
        }
    }

    TEST_F(KestrelLevelGround, TheLimitsHoldUpToTheEdgeOfTheMargin)
    {
        // A car park is 24 m along the slope and has a 1 m margin: 13 m from its middle to
        // the edge, so its limits of 3 m are reached at 23 %.
        const auto& pad = Definition("kestrel.pad.standard");
        const auto size = glm::vec3(Definition("kestrel.building.parking").GetVec3("Size").value());
        const f32 half = 0.5f * size.z + static_cast<f32>(pad.GetNumber("MarginMetres").value());
        const f32 most = static_cast<f32>(pad.GetNumber("MaxCutMetres").value()) / half;
        ASSERT_LT(most, 0.3f) << "the limits decide here, not the slope rule";
        for (const f32 slope : { most * 0.99f, most * 1.02f })
        {
            SCOPED_TRACE(slope);
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartSlope(*scene, Slope(0.0f, slope), kFine);
            const auto quote = C::QuotePlacement(*scene, Building(*scene, "kestrel.building.parking", 100, 100));
            EXPECT_EQ(quote.Verdict.Accepted, slope < most) << quote.Verdict.Reason;
            if (quote.Verdict.Accepted)
                EXPECT_NEAR(quote.Pads[0].Cut, slope * half, 0.01) << "measured at the edge";
        }
    }

    TEST_F(KestrelLevelGround, AStationsLevelGroundStaysOnTheParcel)
    {
        StartSlope(*m_Scene, Slope(0.0f, 0.2f), kFine);
        const auto& type = Definition("kestrel.lift.single_chair");
        const f32 reach = 0.5f * static_cast<f32>(type.GetNumber("StationPadLengthMetres").value()) + 1.0f;
        const auto quote = [&](f32 z)
        { return C::QuotePlacement(*m_Scene, Lift(*m_Scene, "kestrel.lift.single_chair", { 100, z }, { 100, 163 })); };
        EXPECT_NE(quote(reach - 0.25f).Verdict.Reason.find("over the edge of the resort's land"), std::string::npos)
            << quote(reach - 0.25f).Verdict.Reason;
        EXPECT_TRUE(quote(reach + 0.25f).Verdict.Accepted) << quote(reach + 0.25f).Verdict.Reason;
    }

    TEST_F(KestrelLevelGround, ADeltaOutsideTheHeightFieldIsRefusedAndNeverDrawn)
    {
        StartSlope(*m_Scene, Slope(0.05f, 0.2f), kFine);
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.hut", 100, 100));
        auto& site = const_cast<KestrelConstructionComponent&>(*C::Find(*m_Scene));
        ASSERT_EQ(site.TerrainResolution, static_cast<u32>(kFine));
        const auto* info = GameModuleHost::FindActiveComponent("KestrelConstructionComponent");
        ASSERT_NE(info, nullptr);
        const auto loads = [&](std::vector<u8> block)
        {
            FMemoryReader reader(block);
            reader.ArIsSaveGame = true;
            KestrelConstructionComponent read;
            info->SerializeSaveGame(reader, &read);
            return !reader.IsError();
        };
        // Written as if for a larger field, then the field's true size put into the bytes.
        constexpr u32 kMarker = 7919;
        for (const u32 row : { site.Records[0].Terrain[0].Z0, static_cast<u32>(kFine) })
        {
            site.Records[0].Terrain[0].Z0 = row;
            site.TerrainResolution = kMarker;
            std::vector<u8> block;
            FMemoryWriter writer(block);
            writer.ArIsSaveGame = true;
            info->SerializeSaveGame(writer, &site);
            site.TerrainResolution = static_cast<u32>(kFine);
            ASSERT_FALSE(writer.IsError());
            std::array<u8, sizeof(u32)> marker{}, truth{};
            std::memcpy(marker.data(), &kMarker, sizeof(u32));
            std::memcpy(truth.data(), &site.TerrainResolution, sizeof(u32));
            const auto found = std::ranges::search(block, marker);
            ASSERT_FALSE(found.empty());
            std::ranges::copy(truth, found.begin());
            EXPECT_EQ(loads(block), row < static_cast<u32>(kFine)) << "row " << row;
        }
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty()) << "nor is it saved";

        // Reached all the same, it is left out instead of read past the field.
        site.EffectStamp += 1'000'000;
        C::ProjectGround(*m_Scene, site);
        ExpectDrawnGroundIsBuiltGround(*m_Scene, kFine);
    }

    TEST_F(KestrelLevelGround, AReplacementLevelsAfreshAndDemolitionReturnsTheMountain)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.1f, 0.1f), kFine);
        const auto untouched = GroundOf(*m_Scene);
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.hut", 100, 100));
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        auto bigger = C::BuildingAt(ContentRef::FromId("kestrel.building.restaurant"), 0, 100, 100);
        bigger.Object = 1;
        bigger = Quoted(*m_Scene, bigger);
        Apply(*m_Scene, C::kModify, bigger);
        const f32 floor = site.Records[0].Center.y - site.Records[0].Size.y * 0.5f;
        const auto level = ReliefIn(*m_Scene, { 100, 100 }, { 22, 18 });
        EXPECT_NEAR(level.Low, floor, 0.01f);
        EXPECT_NEAR(level.High, floor, 0.01f);
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        EXPECT_EQ(GroundOf(*m_Scene), untouched);
    }

    TEST_F(KestrelLevelGround, TheRendererPhysicsAndARestoredSaveStandOnTheSameGround)
    {
        StartSlope(*m_Scene, Slope(0.05f, 0.2f), kFine, true);
        m_Scene->OnRuntimeStart();
        const glm::vec2 at{ 100, 100 };
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.restaurant", at.x, at.y));
        Apply(*m_Scene, LiftTool::kBuildCommand, Lift(*m_Scene, "kestrel.lift.single_chair", { 180, 40 }, { 180, 200 }));
        RunFrames(2);
        ExpectDrawnGroundIsBuiltGround(*m_Scene, kFine);
        const auto collides = [&](glm::vec2 point)
        {
            RayCastInfo ray;
            ray.m_Origin = { point.x, 500.0f, point.y };
            ray.m_Direction = { 0, -1, 0 };
            ray.m_MaxDistance = 1000.0f;
            SceneQueryHit hit;
            ASSERT_NE(m_Scene->GetPhysicsScene(), nullptr);
            ASSERT_TRUE(m_Scene->GetPhysicsScene()->CastRay(ray, hit) && hit.HasHit());
            EXPECT_NEAR(hit.m_Position.y, Height(*m_Scene, point), 0.05f) << point.x << ", " << point.y;
        };
        for (const glm::vec2 point : { at, at + glm::vec2(9, 7), at - glm::vec2(9, 7), at + glm::vec2(0, 11), glm::vec2(180, 40), glm::vec2(180, 200) })
            collides(point);

        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, saved));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        EXPECT_EQ(GroundOf(*restored), GroundOf(*m_Scene));
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        ExpectDrawnGroundIsBuiltGround(*restored, kFine);

        // Undone, the renderer and physics get the mountain back.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        RunFrames(2);
        ExpectDrawnGroundIsBuiltGround(*m_Scene, kFine);
        EXPECT_NEAR(Height(*m_Scene, at), Slope(0.05f, 0.2f)(at.x, at.y), 0.01f);
        collides(at);

        // Negative control: one offset of a pad moves the digest, and a pad on a
        // record that cannot have one is a malformed save.
        auto& site = const_cast<KestrelConstructionComponent&>(*C::Find(*m_Scene));
        const auto digest = StateDigest::Compute(*m_Scene);
        C::Record& lift = site.Records.Last();
        ASSERT_EQ(lift.Terrain.Num(), 2);
        lift.Terrain[1].Offsets[0] += 0.01f;
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest);
        lift.Terrain[1].Offsets[0] -= 0.01f;
        lift.GroundSources.Add(lift.Id);
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty()) << "no record stands on its own pad";
        lift.GroundSources.Reset();
        m_Scene->OnRuntimeStop();
    }

    // The order of a real game: the origin has moved with the camera before the first lift is built, and does not
    // move again. The build tools find the ground with a ray, so it must still be there after each building.
    TEST_F(KestrelLevelGround, TheGroundStillAnswersARayAfterALiftIsBuiltAwayFromTheOrigin)
    {
        const auto slope = Slope(0.05f, 0.2f);
        StartSlope(*m_Scene, slope, kFine, true);
        m_Scene->OnRuntimeStart();
        const glm::vec3 shift{ -3072.0f, 0.0f, 2048.0f };
        m_Scene->RebaseOrigin(shift);
        RunFrames(2);
        const auto groundAnswers = [&](std::string_view when)
        {
            for (const glm::vec2 point : { glm::vec2(180, 40), glm::vec2(180, 200), glm::vec2(100, 100), glm::vec2(40, 220) })
            {
                RayCastInfo ray;
                ray.m_Origin = glm::vec3(point.x, 500.0f, point.y) + shift;
                ray.m_Direction = { 0, -1, 0 };
                ray.m_MaxDistance = 1000.0f;
                SceneQueryHit hit;
                ASSERT_TRUE(m_Scene->GetPhysicsScene()->CastRay(ray, hit) && hit.HasHit()) << when << ": no ground at " << point.x << ", " << point.y;
                EXPECT_NEAR(hit.m_Position.y, Height(*m_Scene, point), 0.05f) << when << ": " << point.x << ", " << point.y;
            }
        };
        ASSERT_NO_FATAL_FAILURE(groundAnswers("before"));
        Apply(*m_Scene, LiftTool::kBuildCommand, Lift(*m_Scene, "kestrel.lift.rope_tow", { 180, 40 }, { 180, 200 }));
        RunFrames(2);
        ASSERT_GT(std::abs(Height(*m_Scene, { 180, 37 }) - slope(180, 37)), 0.1f) << "the lift levelled no ground, so this proves nothing";
        ASSERT_NO_FATAL_FAILURE(groundAnswers("after the lift"));
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.restaurant", 100, 100));
        RunFrames(2);
        ASSERT_NO_FATAL_FAILURE(groundAnswers("after the restaurant"));
        m_Scene->OnRuntimeStop();
    }

    namespace
    {
        // Rising gently, and north of z 136 every cell of posts 8 m apart twisted: a ridge or a
        // hollow along the line between two of its corners.
        f32 Twisted(f32 x, f32 z)
        {
            const bool high = std::lround((x + z) / 8.0f) % 2 != 0;
            return 60.0f + 0.05f * z + (z >= 135.0f && high ? 1.5f : 0.0f);
        }

        // On the triangles the renderer makes of the terrain's own field.
        f32 OnTheDrawnTriangles(Scene& scene, glm::vec2 point)
        {
            const auto& field = *scene.TryGetEntityWithUUID(UUID(kTerrainId))->GetComponent<TerrainComponent>().m_TerrainData;
            const auto across = static_cast<i32>(field.GetResolution());
            const glm::vec2 at = point / (kParcel / static_cast<f32>(across - 1));
            const glm::ivec2 cell = glm::min(glm::ivec2(at), across - 2);
            const auto post = [&](i32 x, i32 z)
            { return field.GetHeightData()[(cell.y + z) * across + cell.x + x]; };
            return kHeightScale * DrawnTerrainCellHeight(post(0, 0), post(1, 0), post(0, 1), post(1, 1), at.x - static_cast<f32>(cell.x), at.y - static_cast<f32>(cell.y));
        }
    } // namespace

    // #2241: what is placed for the picture reads the two triangles, on levelled ground and after the
    // world's origin has moved; the rules go on reading the bent cell.
    TEST_F(KestrelLevelGround, TheDrawnHeightIsTheRenderersTrianglesAndTheRulesKeepTheirs)
    {
        StartSlope(*m_Scene, Twisted, kCoarse);
        const f32 before = Height(*m_Scene, { 100, 92 });
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.restaurant", 100, 100));
        ASSERT_GT(std::abs(Height(*m_Scene, { 100, 92 }) - before), 0.02f) << "the restaurant levelled no ground, so this proves less";
        const auto agrees = [&](std::string_view when)
        {
            f32 worst = 0.0f, apart = 0.0f, onPosts = 0.0f;
            for (f32 z = 0.0f; z <= kParcel; z += 1.0f)
            {
                for (f32 x = 0.0f; x <= kParcel; x += 1.0f)
                {
                    const auto drawn = C::ReadDrawnHeight(*m_Scene, *C::Find(*m_Scene), { x, z });
                    ASSERT_TRUE(drawn) << when;
                    worst = std::max(worst, std::abs(*drawn - OnTheDrawnTriangles(*m_Scene, { x, z })));
                    const f32 bent = std::abs(*drawn - Height(*m_Scene, { x, z }));
                    apart = std::max(apart, bent);
                    if (static_cast<i32>(x) % 8 == 0 && static_cast<i32>(z) % 8 == 0)
                        onPosts = std::max(onPosts, bent);
                }
            }
            EXPECT_LT(worst, 1.0e-3f) << when;
            EXPECT_LT(onPosts, 1.0e-3f) << when;
            EXPECT_NEAR(apart, 0.75f, 0.01f) << when << ": the rules' height in the middle of a cell";
        };
        ASSERT_NO_FATAL_FAILURE(agrees("at first"));
        m_Scene->RebaseOrigin({ -3072.0f, 0.0f, 2048.0f });
        ASSERT_NO_FATAL_FAILURE(agrees("after the origin moved"));
        EXPECT_FALSE(C::ReadDrawnHeight(*m_Scene, *C::Find(*m_Scene), { -1.0f, 100.0f })) << "off the land";
    }

    // #2241: on the way to the lift everybody's skis vanished in the snow for 0.3 s. The crowd stood on
    // the bent cell, which on a ridge lies under the two triangles that are drawn.
    TEST_F(KestrelLevelGround, PeopleStandOnTheGroundAsItIsDrawn)
    {
        StartSlope(*m_Scene, Twisted, kCoarse);
        // The terrain has a field of its own once something is built.
        Apply(*m_Scene, C::kPlace, Building(*m_Scene, "kestrel.building.restaurant", 100, 100));
        ASSERT_TRUE(m_Scene->TryGetEntityWithUUID(UUID(kTerrainId))->GetComponent<TerrainComponent>().m_TerrainData);
        auto& guests = Guests::Ensure(*m_Scene);
        guests.Present.Reset();
        GuestCrowd::ProxyWorld world;
        struct Place
        {
            glm::vec2 Middle;
            f32 Over; // how far the triangles are over the bent cell
        };
        constexpr std::array<Place, 2> places{ { { { 100, 164 }, 0.75f }, { { 108, 164 }, -0.75f } } };
        for (u64 i = 0; i < places.size(); ++i)
        {
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | (i + 1);
            guest.Act = Guests::Activity::Deciding;
            guest.Where = i + 1;
            guests.Present.Add(guest);
            // Its node is where that guest waits right in the middle of the cell.
            const glm::vec2 node = places[i].Middle - LiftBoarding::PlaceBeside(guest.Id, {}, {}).Offset;
            const f32 bent = Height(*m_Scene, places[i].Middle);
            ASSERT_NEAR(OnTheDrawnTriangles(*m_Scene, places[i].Middle) - bent, places[i].Over, 0.01f) << "control: the cell is twisted";
            world.Nodes.emplace(guest.Where, glm::vec3(node.x, bent, node.y));
        }
        std::array<GuestCrowd::BodyClips, GuestCrowd::kMaxBodies> clips{};
        for (auto& body : clips)
            body.Duration.fill(1.0f);
        const auto stand = [&](std::string_view when)
        {
            GuestCrowd::Frame frame;
            ASSERT_EQ(GuestCrowd::BuildMembers(*m_Scene, world, 0.0, 0.0f, clips, {}, frame), 2u) << when;
            u32 found = 0;
            for (const auto& members : frame.Members)
            {
                for (const InstanceData& member : members)
                {
                    if (member.StableID == 0 || member.StableID > places.size())
                        continue;
                    ++found;
                    const auto& place = places[member.StableID - 1];
                    const glm::vec3 boots = m_Scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    ASSERT_LT(glm::distance(glm::vec2(boots.x, boots.z), place.Middle), 0.01f) << when;
                    const f32 over = boots.y - OnTheDrawnTriangles(*m_Scene, place.Middle);
                    if (place.Over > 0.0f)
                        EXPECT_NEAR(over, 0.0f, 0.01f) << when << ": on the ridge";
                    else
                    {
                        // The skis bridge the hollow, as they do any other.
                        EXPECT_GT(over, -0.01f) << when << ": in the hollow";
                        EXPECT_LT(over, LiftVisuals::kBootsMost + 0.01f) << when << ": in the hollow";
                    }
                }
            }
            EXPECT_EQ(found, 2u) << when;
        };
        ASSERT_NO_FATAL_FAILURE(stand("at first"));
        m_Scene->RebaseOrigin({ -3072.0f, 0.0f, 2048.0f });
        ASSERT_NO_FATAL_FAILURE(stand("after the origin moved"));
    }

    TEST_F(KestrelLevelGround, TwoLiftsCanStandSideBySideAtMinimumEnvelopeDistance)
    {
        for (const u32 resolution : { kCoarse, kFine })
        {
            for (const std::string_view id : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
            {
                SCOPED_TRACE(std::format("{} res={}", id, resolution));
                auto scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                scene->PinGameContent();
                StartSlope(*scene, Slope(0.05f, 0.18f), resolution);

                const auto& type = Definition(id);
                const auto geometry = LiftLine::GeometryOf(type);
                ASSERT_TRUE(geometry.has_value());
                const f32 halfWidth = static_cast<f32>(geometry->CorridorHalfWidth);
                const f32 band = static_cast<f32>(LiftLine::SweptHalfWidth(*geometry, halfWidth));
                const f32 lineSpacing = 2.0f * band + static_cast<f32>(LiftLine::kSideBySideMargin);
                const f32 stationSpacing = static_cast<f32>(std::max(
                    geometry->BottomStation.Left + geometry->BottomStation.Right,
                    geometry->TopStation.Left + geometry->TopStation.Right));
                const f32 minSpacing = std::max(lineSpacing, stationSpacing);
                const auto liftCmd = [&](glm::vec2 b, glm::vec2 t)
                {
                    const std::array line{ b, t };
                    return Quoted(*scene, C::ShapeAt(C::Kind::Lift, ContentRef::FromId(id), 0, line, halfWidth));
                };

                const glm::vec2 bottom1{ 100.0f, 40.0f };
                const glm::vec2 top1{ 100.0f, 200.0f };
                Apply(*scene, LiftTool::kBuildCommand, liftCmd(bottom1, top1));

                // Side by side at minimum people-safe spacing: must be accepted.
                const glm::vec2 bottom2{ 100.0f + minSpacing + 0.05f, 40.0f };
                const glm::vec2 top2{ 100.0f + minSpacing + 0.05f, 200.0f };
                const auto sideBySide = C::QuotePlacement(*scene, liftCmd(bottom2, top2));
                EXPECT_TRUE(sideBySide.Verdict.Accepted) << "minSpacing=" << minSpacing << " reason=" << sideBySide.Verdict.Reason;
                if (sideBySide.Verdict.Accepted)
                    Apply(*scene, LiftTool::kBuildCommand, liftCmd(bottom2, top2));

                // Closer than minimum people-safe spacing: must be refused and state the needed distance in metres.
                const glm::vec2 bottomTooClose{ 100.0f - (minSpacing - 0.5f), 40.0f };
                const glm::vec2 topTooClose{ 100.0f - (minSpacing - 0.5f), 200.0f };
                const auto tooClose = C::QuotePlacement(*scene, liftCmd(bottomTooClose, topTooClose));
                EXPECT_FALSE(tooClose.Verdict.Accepted);
                EXPECT_NE(tooClose.Verdict.Reason.find(" m"), std::string::npos) << "Refusal must state needed distance in metres: " << tooClose.Verdict.Reason;
                // And what it says is enough.
                constexpr std::string_view kSays = "at least ";
                const auto says = tooClose.Verdict.Reason.find(kSays);
                ASSERT_NE(says, std::string::npos) << tooClose.Verdict.Reason;
                const f32 enough = std::stof(tooClose.Verdict.Reason.substr(says + kSays.size()));
                const auto moved = C::QuotePlacement(*scene, liftCmd({ 100.0f - enough, 40.0f }, { 100.0f - enough, 200.0f }));
                EXPECT_TRUE(moved.Verdict.Accepted) << enough << " m: " << moved.Verdict.Reason;
            }
        }
    }

    // The last of three lifts took away what the second had put under the first. Without the second, only what the last one did is left.
    TEST_F(KestrelLevelGround, ALiftBetweenTwoCanBeTakenBackAndLeavesTheGroundTheFirstNeeds)
    {
        constexpr std::string_view id = "kestrel.lift.rope_tow";
        constexpr u32 kColumn = 15; // the posts at x = 120, eight metres apart
        for (const f32 metres : { 0.1f, 3.0f })
        {
            SCOPED_TRACE(metres);
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            auto& site = StartSlope(*scene, Slope(0.0f, 0.15f), kCoarse);
            for (const f32 x : { 120.0f, 150.0f, 90.0f })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, Lift(*scene, id, { x, 40 }, { x, 180 })));
            const u64 second = site.Records[1].Id;
            // A hand's breadth beside a tower of the first, three metres where it has none.
            const auto toSupport = [&](u32 post)
            {
                f64 nearest = 1.0e3;
                for (const auto& support : site.Records[0].Supports)
                    nearest = std::min(nearest, std::abs(40.0 + support.Distance - 8.0 * post));
                return nearest;
            };
            u32 row = 9;
            for (u32 post = 9; post < 19; ++post)
            {
                if (metres < 1.0f ? toSupport(post) < toSupport(row) : toSupport(post) > toSupport(row))
                    row = post;
            }
            ASSERT_TRUE(metres < 1.0f ? toSupport(row) < 7.0 : toSupport(row) > 8.0) << toSupport(row);
            const f32 offset = metres / kHeightScale;
            site.Records[1].Terrain.Add({ kColumn, row, 1, 1, { -offset } });
            site.Records[2].Terrain.Add({ kColumn, row, 1, 1, { offset } });
            site.EffectStamp = C::NextEffectStamp();
            const glm::vec2 post(8.0f * kColumn, 8.0f * static_cast<f32>(row));
            const f32 before = Height(*scene, post);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{ second }));
            EXPECT_FALSE(C::QueryAvailability(*scene, second)) << "it is gone";
            // Without the second one's ground the last one's would stand three metres under the first lift's line.
            if (metres > 1.0f)
                EXPECT_NEAR(Height(*scene, post), before, 0.01f) << "the ground stays";
        }
    }

    // The distance or the move a refusal names is enough, for stations beside the other end and for lines at a small angle.
    TEST_F(KestrelLevelGround, WhatIsAskedOfAStaggeredOrASplayedLineIsEnough)
    {
        for (const std::string_view id : { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" })
        {
            const auto type = LiftLine::GeometryOf(Definition(id));
            ASSERT_TRUE(type.has_value());
            const auto lineAt = [](glm::dvec2 bottom, f64 degrees)
            {
                LiftLine::Layout line;
                line.Bottom = bottom;
                line.Horizontal = 200.0;
                line.Top = bottom + 200.0 * glm::dvec2(std::sin(glm::radians(degrees)), std::cos(glm::radians(degrees)));
                return line;
            };
            const auto old = lineAt({ 0.0, 0.0 }, 0.0);
            i32 named = 0;
            const auto check = [&](const LiftLine::Layout& line)
            {
                return LiftLine::CheckCrossing({ &line, &*type, type->CorridorHalfWidth }, { &old, &*type, type->CorridorHalfWidth }, "the other", [](glm::dvec2) -> std::optional<f64>
                                               { return 0.0; }, {});
            };
            for (const f64 side : { -1.0, 1.0 })
            {
                for (const f64 along : { 0.0, 200.0, -200.0, 12.0, 193.0 })
                {
                    for (const f64 degrees : { 0.0, 15.0, -15.0, 180.0, 170.0 })
                    {
                        SCOPED_TRACE(std::format("{} side {} along {} turned {}", id, side, along, degrees));
                        const auto text = check(lineAt({ side * 5.0, along }, degrees));
                        if (!text || text->find("queues and crews") == std::string::npos)
                            continue;
                        constexpr std::string_view kSays = "at least ";
                        const auto says = text->find(kSays);
                        // To the side it is on where they meet, which for a splayed line can be the other one.
                        const auto clearAt = [&](f64 metres)
                        { return !check(lineAt({ side * 5.0 + metres, along }, degrees)) || !check(lineAt({ side * 5.0 - metres, along }, degrees)); };
                        if (says == std::string::npos)
                            continue; // across it far up the line, where no small move helps
                        ++named;
                        const f64 metres = std::stod(text->substr(says + kSays.size()));
                        if (text->find("farther aside") != std::string::npos)
                            EXPECT_TRUE(clearAt(metres)) << *text;
                        else
                            EXPECT_FALSE(check(lineAt({ side * metres, along }, degrees)).has_value()) << *text;
                    }
                }
            }
            EXPECT_GT(named, 10) << id;
        }
    }

    // Grass follows the forest and grows at every height, and two kinds of tree leave a gap between them.
    TEST_F(KestrelLevelGround, OnlyGroundWhereATreeCanGrowIsPaidFor)
    {
        StartSlope(*m_Scene, Slope(0.0f, 0.2f), kFine); // 11 degrees, from 30 m up to 81 m
        auto& layers = m_Scene->GetEntityByUUID(UUID(kTerrainId)).AddComponent<FoliageComponent>().m_Layers;
        const auto tree = [&](f32 lowest, f32 highest, f32 steepest)
        {
            FoliageLayer layer;
            layer.Name = "Tree";
            layer.UseAltitudeBand = true;
            layer.MinAltitude = lowest;
            layer.MaxAltitude = highest;
            layer.AltitudeFeather = 10.0f;
            layer.MaxSlopeAngle = steepest;
            layers.Add(layer);
        };
        const auto area = [&](f32 from, f32 to)
        {
            const auto quote = C::QuotePlacement(*m_Scene, Lift(*m_Scene, "kestrel.lift.t_bar", { 101, from }, { 101, to }));
            EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            return quote.ClearedArea;
        };
        FoliageLayer grass;
        grass.CoverRadius = 26.0f;
        layers.Add(grass);
        tree(0.0f, 52.0f, 45.0f);
        EXPECT_DOUBLE_EQ(area(130, 230), 0.0) << "above the trees, whatever the grass does";
        EXPECT_GT(area(43, 143), 100.0);
        tree(90.0f, 200.0f, 45.0f);
        EXPECT_DOUBLE_EQ(area(130, 230), 0.0) << "between the heights of two kinds";
        tree(0.0f, 200.0f, 5.0f);
        EXPECT_DOUBLE_EQ(area(130, 230), 0.0) << "too steep for the kind that grows at this height";
        tree(50.0f, 200.0f, 45.0f);
        EXPECT_GT(area(130, 230), 100.0);
    }

    TEST_F(KestrelLevelGround, ARotatedBuildingLevelsGroundRotatesVisualAndSurvivesSaveAndUndo)
    {
        const auto& site = StartSlope(*m_Scene, Slope(0.0f, 0.12f), kFine);
        const auto untouched = GroundOf(*m_Scene);
        const auto cash = Cash(*m_Scene);
        const f32 heading = static_cast<f32>(std::numbers::pi_v<f64> / 2.0); // 90 degrees

        auto cmd = C::BuildingAt(ContentRef::FromId("kestrel.building.ticket_office"), 0, 120.0f, 120.0f, heading);
        const auto quote = C::QuotePlacement(*m_Scene, cmd);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        EXPECT_GT(quote.Earthworks, 0);
        cmd.QuotedCost = quote.Cost;
        cmd.Uses = quote.Required;

        Apply(*m_Scene, C::kPlace, cmd);
        ASSERT_EQ(site.Records.Num(), 1);
        const auto& rec = site.Records[0];
        EXPECT_NEAR(rec.TargetHeight, heading, 1e-5f);
        // Ticket office is 10x8: rotated 90 degrees, its footprint spans 8 m in X and 10 m in Z.
        glm::vec2 low{ 0.0f }, high{ 0.0f };
        C::Shape::Bounds(rec.Shape, low, high);
        EXPECT_NEAR(high.x - low.x, 8.0f, 0.05f);
        EXPECT_NEAR(high.y - low.y, 10.0f, 0.05f);

        // Ground under the rotated 8x10 footprint is level.
        const auto relief = ReliefIn(*m_Scene, { 120.0f, 120.0f }, { 8.0f, 10.0f });
        EXPECT_NEAR(relief.High - relief.Low, 0.0f, 0.02f);

        // Drawn visual entity carries the rotated yaw.
        C::DrawBuildings(*m_Scene);
        bool foundVisual = false;
        for (const auto handle : m_Scene->GetAllEntitiesWith<TransformComponent>())
        {
            Entity entity(handle, m_Scene.get());
            if (entity.GetName() == "Ticket office")
            {
                EXPECT_NEAR(entity.GetComponent<TransformComponent>().GetRotationEuler().y, heading, 1e-4f);
                foundVisual = true;
            }
        }
        EXPECT_TRUE(foundVisual);
        const auto published = m_Scene->GetGameState().Views.GetColumn<f32>(C::kRecordsView, "Heading");
        ASSERT_EQ(published.size(), 1u) << "what a click picks it by, and what its replacement keeps";
        EXPECT_NEAR(published[0], heading, 1e-5f);

        // Save/load preserves heading and digest.
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        SaveGameSerializer::RestoreSceneState(*loaded, SaveGameSerializer::CaptureSceneState(*m_Scene));
        loaded->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*m_Scene));
        EXPECT_NEAR(C::Find(*loaded)->Records[0].TargetHeight, heading, 1e-5f);

        // Undo restores ground and cash; Redo restores heading.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ rec.Id });
        EXPECT_EQ(Cash(*m_Scene), cash);
        EXPECT_EQ(GroundOf(*m_Scene), untouched);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 });
        EXPECT_NEAR(site.Records[0].TargetHeight, heading, 1e-5f);
    }
} // namespace Kestrel::Tests
