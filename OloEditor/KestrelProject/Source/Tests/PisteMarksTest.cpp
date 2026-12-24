// OLO_TEST_LAYER: Functional
//
// The marks of built pistes (#2206, Presentation/PisteMarks.h): derived from the network and the
// construction records, one clean outline round a junction, readable from every distance the
// camera has, and never part of the simulation. The pictures are KestrelPisteVisualEvidence.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PisteMarks.h"

#include "OloEngine/Content/ContentDatabase.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace Trails = PisteNetwork;
    using KestrelPisteMarks = KestrelSceneTest;

    namespace
    {
        void Build(Scene& scene, std::string_view name, std::string_view rating, std::initializer_list<Trails::Point> points, u32 width,
                   Trails::Id from = 0, Trails::Id to = 0)
        {
            Trails::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId(rating);
            trail.From = from;
            trail.To = to;
            trail.Count = static_cast<u32>(points.size());
            std::ranges::copy(points, trail.Points.begin());
            std::fill_n(trail.WidthsCm.begin(), trail.Count, width);
            std::ranges::copy(name, trail.Name.begin());
            trail.QuotedCost = C::GetTrailPreview(scene, trail).Cost;
            Apply(scene, Trails::kBuildTrail, trail);
        }

        // A run of three stretches on the test parcel, and a shortcut from its second point to its third.
        void BuildRunAndShortcut(Scene& scene)
        {
            ASSERT_NO_FATAL_FAILURE(Build(scene, "East Ridge", "kestrel.piste_rule.eu_red", { { 4000, 10000 }, { 9000, 10000 }, { 17000, 10000 }, { 22000, 10000 } }, 1000));
            ASSERT_NO_FATAL_FAILURE(Build(scene, "Shortcut", "kestrel.piste_rule.eu_black", { { 9000, 10000 }, { 13000, 15000 }, { 17000, 10000 } }, 800, 2, 3));
        }

        f32 Coverage(const GroundMarkImage& image, glm::vec2 place)
        {
            const glm::vec2 offset = place - image.Centre;
            const glm::vec2 uv(glm::dot(offset, image.Axis) / image.Size.x + 0.5f, glm::dot(offset, glm::vec2(-image.Axis.y, image.Axis.x)) / image.Size.y + 0.5f);
            if (uv.x < 0.0f || uv.y < 0.0f || uv.x >= 1.0f || uv.y >= 1.0f)
                return 0.0f;
            const auto x = static_cast<i32>(uv.x * static_cast<f32>(image.Pixels.Width)), y = static_cast<i32>(uv.y * static_cast<f32>(image.Pixels.Height));
            return static_cast<f32>(image.Pixels.Rgba[(y * static_cast<i32>(image.Pixels.Width) + x) * 4 + 3]) / 255.0f;
        }

        // The red of what a mark lays on the snow, linear: 0.45 and more is prepared snow and its passes, a blue
        // run's line has 0.10. How much is covered does not tell them apart: a pass covers two thirds. 1 where nothing is.
        f32 RedOf(const GroundMarkImage& image, glm::vec2 place)
        {
            const f32 cover = Coverage(image, place);
            if (cover < 0.15f)
                return 1.0f;
            const glm::vec2 offset = place - image.Centre;
            const auto texel = [](f32 along, f32 size, u32 count)
            { return static_cast<i32>((along / size + 0.5f) * static_cast<f32>(count)); };
            const i32 x = texel(glm::dot(offset, image.Axis), image.Size.x, image.Pixels.Width);
            const i32 y = texel(glm::dot(offset, glm::vec2(-image.Axis.y, image.Axis.x)), image.Size.y, image.Pixels.Height);
            // A dye is stored with its colour multiplied by its cover, as sRGB.
            const f32 stored = static_cast<f32>(image.Pixels.Rgba[(y * static_cast<i32>(image.Pixels.Width) + x) * 4]) / 255.0f;
            return (stored <= 0.04045f ? stored / 12.92f : std::pow((stored + 0.055f) / 1.055f, 2.4f)) / cover;
        }
    } // namespace

    TEST_F(KestrelPisteMarks, EveryStretchHasItsPlaceItsColourAndItsState)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(BuildRunAndShortcut(*m_Scene));
        auto bands = PisteMarks::BuildBands(*m_Scene);
        ASSERT_EQ(bands.Num(), 5) << "three stretches of the run and two of the shortcut";
        EXPECT_FLOAT_EQ(bands[0].Start, 0.0f);
        EXPECT_NEAR(bands[1].Start, 50.0f, 0.01f) << "arrows and dashes run on from stretch to stretch";
        EXPECT_NEAR(bands[2].Start, 130.0f, 0.01f);
        EXPECT_FLOAT_EQ(bands[3].Start, 0.0f);
        const auto content = Content::ForScene(*m_Scene);
        ASSERT_TRUE(content);
        const auto red = content->Find("kestrel.piste_rule.eu_red")->GetVec4("Color");
        ASSERT_TRUE(red);
        EXPECT_FLOAT_EQ(bands[0].Color.r, red->r);
        EXPECT_FLOAT_EQ(bands[0].Color.b, red->b);
        EXPECT_EQ(bands[0].Difficulty, 2u);
        EXPECT_EQ(bands[3].Difficulty, 3u) << "the advertised grade, as the signs say it";
        for (const auto& band : bands)
            EXPECT_FALSE(band.Open) << "built, not opened";

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[0].Id }));
        bands = PisteMarks::BuildBands(*m_Scene);
        EXPECT_TRUE(bands[0].Open && bands[1].Open && bands[2].Open);
        EXPECT_FALSE(bands[3].Open || bands[4].Open);

        const auto open = PisteMarks::StyleOf(bands[0], 0), closed = PisteMarks::StyleOf(bands[3], 0);
        EXPECT_GT(open.Fill.a, 0.2f) << "a prepared surface, a shade off the snow beside it";
        EXPECT_FLOAT_EQ(open.EdgeGap, 0.0f);
        EXPECT_FLOAT_EQ(closed.Fill.a, 0.0f);
        EXPECT_GT(closed.EdgeGap, 0.0f) << "broken lines, so closed does not depend on colour";
        EXPECT_EQ(PisteMarks::StyleOf(bands[0], 2).ArrowCount, 2u);
    }

    // Where stretches and pistes meet, each place is painted by exactly one of them.
    TEST_F(KestrelPisteMarks, AJunctionIsPaintedOnce)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(BuildRunAndShortcut(*m_Scene));
        for (const auto& record : site.Records)
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ record.Id }));
        const auto bands = PisteMarks::BuildBands(*m_Scene);
        ASSERT_EQ(bands.Num(), 5);
        for (i32 i = 0; i < bands.Num(); ++i)
            for (const i32 other : bands[i].Neighbours)
                EXPECT_TRUE(std::ranges::find(bands[other].Neighbours, i) != bands[other].Neighbours.end()) << i << " and " << other;
        std::vector<GroundMarkImage> images;
        for (i32 i = 0; i < bands.Num(); ++i)
            images.push_back(PisteMarks::Bake(bands, i, 0));
        // Round the junction at (90, 100), where the run's first two stretches and the shortcut meet.
        i32 painted = 0;
        for (f32 x = 78.0f; x < 102.0f; x += 0.37f)
        {
            for (f32 z = 92.0f; z < 112.0f; z += 0.37f)
            {
                f32 sum = 0.0f, most = 0.0f;
                for (const auto& image : images)
                {
                    const f32 cover = Coverage(image, { x, z });
                    sum += cover;
                    most = std::max(most, cover);
                }
                painted += most > 0.2f;
                // Along a border two of them share a texel.
                ASSERT_LT(sum - most, 0.45f) << "painted twice at " << x << ", " << z;
            }
        }
        EXPECT_GT(painted, 900);
        // The middle of the joint has the fill and no line across it.
        EXPECT_LT(Coverage(images[0], { 89.5f, 100.0f }) + Coverage(images[1], { 89.5f, 100.0f }) + Coverage(images[3], { 89.5f, 100.0f }), 0.6f);
    }

    // A run from a lift's top station to its valley one: its ground reaches both, and its lines open towards
    // them. They used to close in a ring round every station.
    TEST_F(KestrelPisteMarks, ARunsLinesOpenTowardsTheLiftAtBothEnds)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const glm::vec2 bottom(200.0f, 150.0f), top(60.0f, 150.0f);
        const std::array<glm::vec2, 2> rope{ bottom, top };
        auto tow = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, rope, 3.0f);
        const auto quote = C::QuotePlacement(*m_Scene, tow);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        tow.QuotedCost = quote.Cost;
        tow.Uses = quote.Required;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, LiftTool::kBuildCommand, tow));
        const auto lift = LiftTool::FindBuilt(*m_Scene, site.Records.Last().Id);
        ASSERT_TRUE(lift);
        ASSERT_NO_FATAL_FAILURE(Build(*m_Scene, "Larch Meadow", "kestrel.piste_rule.eu_blue", { { 6000, 15000 }, { 6000, 10000 }, { 20000, 10000 }, { 20000, 15000 } }, 1000,
                                      lift->Top, lift->Bottom));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records.Last().Id }));
        const auto bands = PisteMarks::BuildBands(*m_Scene);
        ASSERT_GE(bands.Num(), 1);
        // The two distances at which the run's ground is snow; from afar all of it has the run's colour.
        for (const u32 detail : { 0u, 1u })
        {
            SCOPED_TRACE(detail);
            std::vector<GroundMarkImage> images;
            for (i32 i = 0; i < bands.Num(); ++i)
                images.push_back(PisteMarks::Bake(bands, i, detail));
            const auto red = [&](glm::vec2 place)
            {
                f32 least = 1.0f;
                for (const auto& image : images)
                    least = std::min(least, RedOf(image, place));
                return least;
            };
            for (const glm::vec2 station : { bottom, top })
            {
                f32 line = 1.0f, ground = 1.0f;
                for (f32 turn = 0.0f; turn < 6.28f; turn += 0.1f)
                {
                    const glm::vec2 way(std::cos(turn), std::sin(turn));
                    line = std::min(line, red(station + 4.75f * way));
                    f32 cover = 0.0f;
                    for (const auto& image : images)
                        cover = std::max(cover, Coverage(image, station + 3.0f * way));
                    ground = std::min(ground, cover);
                }
                EXPECT_GT(line, 0.4f) << "a line round the station at " << station.x;
                EXPECT_GT(ground, 0.2f) << "the prepared snow reaches it";
            }
            EXPECT_LT(red({ 130.0f, 95.25f }), 0.25f) << "control: the line along the run";
            EXPECT_LT(red({ 130.0f, 104.75f }), 0.25f);
        }
    }

    // The kept images are the marks' whole cost: one stretch 300 m long stays small in every detail.
    TEST_F(KestrelPisteMarks, EveryDetailIsWideEnoughToSeeAndSmallEnoughToKeep)
    {
        PisteMarks::Band band;
        band.Open = true;
        band.Line = { { { 0.0f, 0.0f }, 6.0f }, { { 300.0f, 0.0f }, 6.0f } };
        TArray<PisteMarks::Band> bands;
        bands.Add(band);
        u64 bytes = 0;
        for (u32 detail = 0; detail < PisteMarks::kDetails; ++detail)
        {
            const auto image = PisteMarks::Bake(bands, 0, detail);
            ASSERT_FALSE(image.IsEmpty());
            bytes += static_cast<u64>(image.Pixels.Rgba.Num());
        }
        EXPECT_LT(bytes, 512u * 1024u);

        // The start scene's camera has a 45 degree view. From close by to across the valley the line
        // along the edge is at least a pixel wide on a 1080p screen.
        f32 before = 1.0f;
        for (f32 distance = 20.0f; distance < 4'000.0f; distance += 20.0f)
        {
            const auto strengths = PisteMarks::Strengths(distance);
            EXPECT_NEAR(strengths[0] + strengths[1] + strengths[2], 1.0f, 1e-4f);
            EXPECT_LE(strengths[0], before + 1e-5f) << "the near detail only fades out with distance";
            before = strengths[0];
            const f32 pixel = 2.0f * distance * std::tan(glm::radians(22.5f)) / 1080.0f;
            f32 width = 0.0f;
            for (u32 detail = 0; detail < PisteMarks::kDetails; ++detail)
                width += strengths[detail] * PisteMarks::StyleOf(band, detail).EdgeWidth;
            EXPECT_GT(width, pixel) << "at " << distance << " m";
        }
    }

    // Building, opening and undoing change what is marked; marking changes nothing in the world (G-17).
    TEST_F(KestrelPisteMarks, TheMarksFollowTheWorldAndNeverTouchIt)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const auto present = [&]() -> const PisteMarks::World&
        {
            GuestCrowd::Present(*m_Scene, 0.0f, false);
            return *GuestCrowd::MarkFrame(*m_Scene);
        };
        EXPECT_TRUE(present().Bands.IsEmpty());
        ASSERT_NO_FATAL_FAILURE(BuildRunAndShortcut(*m_Scene));
        const auto before = StateDigest::Compute(*m_Scene);
        const auto& world = present();
        ASSERT_EQ(world.Bands.Num(), 5);
        EXPECT_EQ(world.BySegment.size(), 5u);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);

        const u64 first = world.Bands[0].Segment, last = world.Bands[4].Segment;
        const u64 firstKey = world.BySegment.at(first).Key, lastKey = world.BySegment.at(last).Key;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[1].Id }));
        (void)present();
        EXPECT_NE(world.BySegment.at(last).Key, lastKey) << "opened, so its mark changes";
        EXPECT_EQ(world.BySegment.at(first).Key, firstKey) << "and the ones it does not touch are kept";

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ site.Records[1].Id }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ site.Records[1].Id }));
        (void)present();
        EXPECT_EQ(world.Bands.Num(), 3);
        EXPECT_FALSE(world.BySegment.contains(last)) << "a piste that is gone keeps no mark";
    }
} // namespace Kestrel::Tests
