// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/KestrelModule.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <format>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace
    {
        using namespace ConstructionFixture;

        void WinterMountain(Scene& scene, i32 year)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Mountain");
            terrain.AddComponent<TerrainComponent>();
            terrain.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 800.0f, 180.0f, true, {} });
            terrain.AddComponent<KestrelWeatherComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 100'000;
            auto& clock = Clock::Ensure(scene);
            clock.StartYear = year;
            scene.PrepareNewGameWorld({});
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            clock.DriveTimeOfDay = false;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NE(Snow::Find(scene), nullptr);
        }

        Snow::Field& Mountain(Scene& scene)
        {
            return Simulation::WorldEntity(scene).GetComponent<KestrelSnowpackComponent>().Mountain;
        }

        void Cover(Scene& scene, const Snowpack::Column& snow)
        {
            auto& field = Mountain(scene);
            for (i32 i = 0; i < field.Grid.Size(); ++i)
                field.Grid[i].Snow = snow;
            ++field.Revision;
        }

        void Piste(Scene& scene, u64 id, f32 x)
        {
            Apply(scene, C::kPlace, Shaped(scene, C::Kind::Trail, "kestrel.work.trail", { { x, 30 }, { x, 60 } }, 3.0f));
            Apply(scene, C::kOpen, C::ObjectCommand{ id });
        }

        // Weather that neither adds snow nor takes any.
        void Still(Scene& scene, f32 temperature)
        {
            auto& day = Weather::Find(scene)->Today;
            day.Station = day.Summit = { temperature, 0.0f, 0.0f, 0.8f, 0.9f, 0, 0.0f };
        }

        Snow::Surface At(Scene& scene, f32 x, f32 z)
        {
            const auto surface = Snow::SurfaceAt(scene, { x, z });
            EXPECT_TRUE(surface);
            return surface.value_or(Snow::Surface{});
        }
    } // namespace

    using KestrelSnowWhereRidden = KestrelSceneTest;

    // The owner's winter of 1952: a mild afternoon left the snow moist, the crew refused the whole night, and the
    // guests of the next day skied on what froze.
    TEST_F(KestrelSnowWhereRidden, AMildAfternoonIsGroomedBeforeTheNextOpening)
    {
        ASSERT_NO_FATAL_FAILURE(WinterMountain(*m_Scene, 1950));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Piste(scene, 1, 30));
        const u64 day = Clock::Now(scene) / kSecondsPerDay * kSecondsPerDay;
        AdvanceTo(scene, day + 16 * 3600);
        Cover(scene, { .Old = 120'000, .Liquid = 1'200, .Crust = 900, .OldDensity = 270 });
        ASSERT_EQ(Snow::Classify(At(scene, 30, 31).Snow, 0), Snow::Quality::Wet);
        AdvanceTo(scene, day + 17 * 3600);
        EXPECT_NE(Mountain(scene).Operations[0].Result, Snow::Outcome::Packed) << "the crew works before the lifts open";
        Still(scene, -6.0f);
        AdvanceTo(scene, day + kSecondsPerDay + 8 * 3600);
        EXPECT_EQ(Snow::Classify(At(scene, 30, 31).Snow, 0), Snow::Quality::Ice) << "the night froze it";
        AdvanceTo(scene, day + kSecondsPerDay + 8 * 3600 + 1800);
        const auto& night = Mountain(scene).Operations[0];
        EXPECT_TRUE(Snow::WasGroomed(night)) << Snow::Describe(night.Result);
        EXPECT_EQ(Snow::Classify(At(scene, 30, 31).Snow, 0), Snow::Quality::Packed);
    }

    TEST_F(KestrelSnowWhereRidden, SlushWaitsAndSaysSo)
    {
        ASSERT_NO_FATAL_FAILURE(WinterMountain(*m_Scene, 1950));
        auto& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Piste(scene, 1, 30));
        Cover(scene, { .Old = 120'000, .Liquid = 6'000, .OldDensity = 320 });
        Snow::Groom(scene, Mountain(scene), CalendarConfig{}, Clock::Now(scene));
        EXPECT_EQ(Mountain(scene).Operations[0].Result, Snow::Outcome::Soaked);
        EXPECT_EQ(Mountain(scene).Operations[0].Cost, 0);
        EXPECT_FALSE(Snow::Describe(Snow::Outcome::Soaked).empty());
    }

    TEST_F(KestrelSnowWhereRidden, ASurfaceLiftHasATroddenTrackAndAChairliftHasNone)
    {
        ASSERT_NO_FATAL_FAILURE(WinterMountain(*m_Scene, 1950));
        auto& scene = *m_Scene;
        auto& field = Mountain(scene);
        Construction::Record tow;
        tow.Id = 7;
        tow.Asset = 70;
        tow.Kind = C::Kind::Lift;
        tow.Present = true;
        tow.Status = Construction::Lifecycle::Green;
        tow.Definition = FString("kestrel.lift.rope_tow");
        tow.Shape.Points = { glm::vec2(40, 30), glm::vec2(40, 120) };
        auto chair = tow;
        chair.Id = 8;
        chair.Asset = 80;
        chair.Definition = FString("kestrel.lift.double_chair");
        KestrelConstructionComponent site;
        site.Records = { tow, chair };
        const auto tread = [&](bool running) -> Snow::Operation
        {
            Snow::TreadTracks(field, site, *Weather::Find(scene)->Microclimate, running);
            return *std::ranges::find(field.Operations, 7u, &Snow::Operation::Id);
        };
        Cover(scene, { .Old = 90'000, .OldDensity = 270 });
        EXPECT_NE(tread(false).Result, Snow::Outcome::Packed) << "nobody treads it while the lift stands";
        const auto trodden = tread(true);
        EXPECT_EQ(trodden.Kind, Snow::Service::Track);
        EXPECT_EQ(trodden.Result, Snow::Outcome::Packed);
        EXPECT_EQ(trodden.Units, 90) << "metres";
        EXPECT_EQ(tread(false).Result, Snow::Outcome::Packed) << "it stays firm overnight";
        Cover(scene, { .Fresh = 9'000, .Old = 90'000, .OldDensity = 270 });
        EXPECT_EQ(tread(false).Result, Snow::Outcome::Waiting) << "the night's snow buries it";
        EXPECT_EQ(tread(true).Result, Snow::Outcome::Packed) << "and it is trodden again for the day";
        Cover(scene, {});
        EXPECT_EQ(tread(true).Result, Snow::Outcome::NoSnow);
        const auto other = std::ranges::find(field.Operations, 8u, &Snow::Operation::Id);
        EXPECT_TRUE(other == field.Operations.end() || other->Kind == Snow::Service::None);
        site.Records[0].Present = false;
        Snow::TreadTracks(field, site, *Weather::Find(scene)->Microclimate, true);
        EXPECT_EQ(std::ranges::find(field.Operations, 7u, &Snow::Operation::Id), field.Operations.end()) << "demolished, the only one there was";
    }

    TEST(KestrelSnowOverlay, APlaceSaysWhatItNeeds)
    {
        using Overlays::Need;
        const Snowpack::Column firm{ .Old = 120'000, .OldDensity = 330 };
        EXPECT_EQ(Overlays::NeedAt(firm, 0, 0), Need::Nothing);
        EXPECT_EQ(Overlays::NeedAt(firm, 300, 0), Need::Grooming) << "bumps";
        EXPECT_EQ(Overlays::NeedAt({ .Fresh = 9'000, .Old = 120'000, .OldDensity = 330 }, 0, 0), Need::Grooming) << "new snow";
        EXPECT_EQ(Overlays::NeedAt({ .Old = 120'000, .Crust = 2'000, .OldDensity = 330 }, 0, 0), Need::Ice);
        EXPECT_EQ(Overlays::NeedAt({ .Old = 120'000, .Liquid = 6'000, .OldDensity = 330 }, 0, 0), Need::Wet);
        EXPECT_EQ(Overlays::NeedAt({ .Old = 40'000, .OldDensity = 330 }, 0, 0), Need::Nothing) << "12 cm on an open run";
        EXPECT_EQ(Overlays::NeedAt({ .Old = 40'000, .OldDensity = 330 }, 0, 200), Need::Snow) << "12 cm on one that waits for 20";
        EXPECT_EQ(Overlays::NeedAt({}, 0, 0), Need::Snow);
    }

    // The owner saw the whole mountain violet, houses and lifts included (#2311).
    TEST_F(KestrelSnowWhereRidden, TheQualityMapCoversThePistesAndNothingElse)
    {
        ASSERT_NO_FATAL_FAILURE(WinterMountain(*m_Scene, 1950));
        auto& scene = *m_Scene;
        PisteNetwork::TrailCommand run;
        run.Work = ContentRef::FromId("kestrel.work.trail");
        run.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        run.Name = { 'R', 'i', 'd', 'g', 'e' };
        run.Count = 2;
        run.Points = { PisteNetwork::Point{ 4000, 3000 }, { 4000, 9000 } };
        run.WidthsCm = { 1200, 1200 };
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        Cover(scene, { .Old = 120'000, .Crust = 2'000, .OldDensity = 330 });
        TerrainOverlayField map;
        u64 id = 0;
        std::string reason;
        ASSERT_TRUE(Overlays::BuildField(scene, Overlays::Kind::SnowQuality, map, id, reason)) << reason;
        const auto covered = std::ranges::count_if(map.Classes, [](u8 c)
                                                   { return c != kTerrainOverlayNoData; });
        EXPECT_GT(covered, 0);
        EXPECT_LT(covered, static_cast<std::ptrdiff_t>(map.Classes.Num()) / 4) << "the mountain beside the piste stays as it is";
        const auto uv = Weather::TerrainUV(*Weather::Find(scene)->Microclimate, { 40, 60 });
        ASSERT_TRUE(uv);
        EXPECT_EQ(map.At(static_cast<u32>(uv->x * static_cast<f32>(map.Width)), static_cast<u32>(uv->y * static_cast<f32>(map.Height))), static_cast<u8>(Overlays::Need::Ice));
        const std::string said = Overlays::DescribeSnowAt(scene, { 40, 0, 60 });
        EXPECT_TRUE(said.contains("Ridge")) << said;
        EXPECT_TRUE(said.contains("froze")) << said;
        EXPECT_EQ(Overlays::DescribeSnowAt(scene, { 90, 0, 60 }), "");
        Cover(scene, { .Old = 120'000, .Crust = 100, .OldDensity = 330 });
        auto& field = Mountain(scene);
        for (auto& wear : field.Wear)
            wear = 900;
        EXPECT_TRUE(Overlays::DescribeSnowAt(scene, { 40, 0, 60 }).contains("scraped")) << "a thin crust is not why it is ice";

        // A tow across the piste: the piste is drawn over its track, and the words are the piste's too.
        auto& site = scene.GetAllEntitiesWith<KestrelConstructionComponent>().get<KestrelConstructionComponent>(*scene.GetAllEntitiesWith<KestrelConstructionComponent>().begin());
        Construction::Record tow;
        tow.Id = 7;
        tow.Asset = 70;
        tow.Kind = C::Kind::Lift;
        tow.Present = true;
        tow.Status = Construction::Lifecycle::Green;
        tow.Definition = FString("kestrel.lift.rope_tow");
        tow.Shape.Points = { glm::vec2(20, 60), glm::vec2(90, 60) };
        site.Records.Add(tow);
        field.Operations.Add({ .Id = 7, .Kind = Snow::Service::Track, .Result = Snow::Outcome::Packed, .Units = 70 });
        ASSERT_TRUE(Overlays::BuildField(scene, Overlays::Kind::SnowQuality, map, id, reason)) << reason;
        EXPECT_EQ(map.At(static_cast<u32>(uv->x * static_cast<f32>(map.Width)), static_cast<u32>(uv->y * static_cast<f32>(map.Height))), static_cast<u8>(Overlays::Need::Ice));
        EXPECT_TRUE(Overlays::DescribeSnowAt(scene, { 40, 0, 60 }).contains("Ridge"));
        EXPECT_TRUE(Overlays::DescribeSnowAt(scene, { 70, 0, 60 }).contains("trodden firm"));
        field.Operations.Last().Result = Snow::Outcome::NoSnow;
        EXPECT_TRUE(Overlays::DescribeSnowAt(scene, { 70, 0, 60 }).contains("Too little snow")) << "bare somewhere on its way";
        field.Operations.Last().Result = Snow::Outcome::Waiting;
        EXPECT_TRUE(Overlays::DescribeSnowAt(scene, { 70, 0, 60 }).contains("Not trodden yet"));
        Cover(scene, { .Fresh = 20'000, .Old = 120'000, .OldDensity = 330 });
        EXPECT_TRUE(Overlays::DescribeSnowAt(scene, { 70, 0, 60 }).contains("New snow"));
        // Closed, its track needs nothing.
        site.Records.Last().Status = Construction::Lifecycle::Red;
        EXPECT_EQ(Overlays::DescribeSnowAt(scene, { 70, 0, 60 }), "");

        // Each place of the map says what its colour says, also where the snow changes in the middle of a piste.
        site.Records.RemoveAt(site.Records.Num() - 1);
        field.Operations.RemoveAt(field.Operations.Num() - 1);
        for (auto& wear : field.Wear)
            wear = 0;
        const auto edge = Weather::TerrainUV(*Weather::Find(scene)->Microclimate, { 40, 55 });
        ASSERT_TRUE(edge);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            if (static_cast<f32>(field.Grid[i].Z) >= edge->y * static_cast<f32>(Snow::kResolution))
                field.Grid[i].Snow = {};
        ASSERT_TRUE(Overlays::BuildField(scene, Overlays::Kind::SnowQuality, map, id, reason)) << reason;
        for (const f32 z : { 36.0f, 45.0f, 50.0f, 52.0f, 53.0f, 54.0f, 56.0f, 57.0f, 58.0f, 65.0f, 80.0f })
        {
            const auto place = Weather::TerrainUV(*Weather::Find(scene)->Microclimate, { 40, z });
            ASSERT_TRUE(place);
            const u8 color = map.At(static_cast<u32>(place->x * static_cast<f32>(map.Width)), static_cast<u32>(place->y * static_cast<f32>(map.Height)));
            const bool thin = color == static_cast<u8>(Overlays::Need::Snow);
            EXPECT_EQ(Overlays::DescribeSnowAt(scene, { 40, 0, z }).contains("Too thin"), thin) << z;
            if (std::abs(z - 55.0f) > 5.0f)
                EXPECT_EQ(thin, z > 55.0f) << z;
        }

        // The terrain moved in a paused game: the pistes did not, so the map is drawn again.
        const u64 before = Overlays::Revision(scene, Overlays::Kind::SnowQuality);
        auto terrain = scene.TryGetEntityWithUUID(UUID(site.Parcel));
        ASSERT_TRUE(terrain);
        terrain->GetComponent<TransformComponent>().Translation.x += 10.0f;
        scene.OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_NE(Overlays::Revision(scene, Overlays::Kind::SnowQuality), before);
    }
} // namespace Kestrel::Tests
