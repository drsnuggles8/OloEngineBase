// OLO_TEST_LAYER: Functional
//
// Drawing a piste with a few clicks (#2206, Network/KestrelTrailFit.h): from station to station for every
// lift type, on many slopes and in every direction, the game finds a line that the command accepts, or
// says once, in plain words, why there is none. Smooth pistes are new; a piste built before them stays as it was.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailFit.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Research/KestrelResearch.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <numbers>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace N = PisteNetwork;
    using KestrelTrailFit = KestrelSceneTest;

    namespace
    {
        constexpr f32 kParcel = 512.0f;
        constexpr i32 kSamples = 257; // one every two metres
        constexpr f32 kHeightScale = 256.0f;
        const glm::vec2 kSummit(kParcel * 0.5f);

        using Height = std::function<f32(glm::vec2)>;

        // A round mountain, so a lift can run up it in every direction: `fall` metres down for each metre out, with
        // waves in the ground that never turn the way down into a way up.
        Height Mountain(f32 fall, f32 wave, f32 length, i32 ribs)
        {
            constexpr f32 kTau = 2.0f * std::numbers::pi_v<f32>;
            const f32 most = std::min(0.8f * fall, 0.37f - fall) * length / kTau;
            const f32 height = std::min(wave, std::max(most, 0.0f));
            return [=](glm::vec2 at)
            {
                const glm::vec2 out = at - kSummit;
                const f32 r = std::max(glm::length(out), 1.0f);
                return 130.0f - fall * r + height * std::sin(kTau * r / length) * std::cos(static_cast<f32>(ribs) * std::atan2(out.y, out.x));
            };
        }

        std::filesystem::path WriteHeights(const Height& height)
        {
            const auto path = FreshTempDir("TrailFitMountain") / "height.pgm";
            std::vector<char> bytes;
            bytes.reserve(static_cast<sizet>(kSamples) * kSamples * 2);
            for (i32 z = 0; z < kSamples; ++z)
            {
                for (i32 x = 0; x < kSamples; ++x)
                {
                    const f32 metres = height(glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) * (kParcel / static_cast<f32>(kSamples - 1)));
                    const auto value = static_cast<u16>(std::lround(std::clamp(metres / kHeightScale, 0.0f, 1.0f) * 65535.0f));
                    bytes.push_back(static_cast<char>(value >> 8));
                    bytes.push_back(static_cast<char>(value & 0xFF));
                }
            }
            std::ofstream file(path, std::ios::binary);
            file << "P5\n"
                 << kSamples << ' ' << kSamples << "\n65535\n";
            file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            return path;
        }

        // A new game in 1960 on that mountain, with every lift type of the 1950s researched.
        KestrelConstructionComponent& StartOn(Scene& scene, const Height& height)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = surface.m_WorldSizeZ = kParcel;
            surface.m_HeightmapPath = WriteHeights(height).string();
            surface.m_HeightScale = kHeightScale;
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 5'000'000;
            Clock::Ensure(scene).StartYear = 1960;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto content = GameModuleHost::GetActiveContent();
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
            {
                const auto* node = content && content->Database ? content->Database->Find(tech) : nullptr;
                Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), node ? node->GetInteger("ResearchCost").value_or(0) : 0 });
            }
            return site;
        }

        C::PlacementCommand LiftLine(const Scene& scene, std::string_view type, glm::vec2 bottom, glm::vec2 top)
        {
            const std::array<glm::vec2, 2> line{ bottom, top };
            auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(type), 0, line, kLiftCorridor);
            const auto quote = C::QuotePlacement(scene, command);
            command.QuotedCost = quote.Verdict.Accepted ? quote.Cost : 0;
            command.Uses = quote.Required;
            return command;
        }

        LiftTool::Built BuildLift(Scene& scene, const C::PlacementCommand& command)
        {
            Apply(scene, LiftTool::kBuildCommand, command);
            const auto built = LiftTool::FindBuilt(scene, C::Find(scene)->Records.Last().Id);
            EXPECT_TRUE(built);
            return built.value_or(LiftTool::Built{});
        }

        // Clicks, as the tool sends them: the difficulty is left to the game and the line is smooth.
        N::TrailCommand Drawn(std::span<const glm::vec2> clicks, u32 widthCm = 1'200, N::Id from = 0, N::Id to = 0)
        {
            N::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
            trail.Flags = N::kSmoothTrail | N::kChooseRating;
            trail.From = from;
            trail.To = to;
            trail.Count = static_cast<u32>(clicks.size());
            for (sizet i = 0; i < clicks.size(); ++i)
                trail.Points[i] = { static_cast<i32>(std::lround(clicks[i].x * 100.0f)), static_cast<i32>(std::lround(clicks[i].y * 100.0f)) };
            std::fill_n(trail.WidthsCm.begin(), trail.Count, widthCm);
            std::ranges::copy(std::string_view("Larch Meadow"), trail.Name.begin());
            return trail;
        }

        glm::vec2 PlaceOf(const Scene& scene, N::Id node)
        {
            const auto& at = N::Find(scene)->GetNodes().at(node).Position;
            return { static_cast<f32>(at.X) * 0.01f, static_cast<f32>(at.Z) * 0.01f };
        }

        // Words of the code. A player never reads one of them in a refusal.
        constexpr std::array kInternalWords{ "span", "clearance", "corridor", "segment", "node", "junction", "snap", "footprint", "parcel", "network", "ledger",
                                             "transaction", "profile", "sample", "payload", "definition", "quote", "mask", "graph", "record", "gradient", "trail" };

        // The first internal word in `text`, or an empty string.
        std::string InternalWordIn(std::string_view text)
        {
            std::string word;
            for (sizet i = 0; i <= text.size(); ++i)
            {
                if (i < text.size() && std::isalpha(static_cast<unsigned char>(text[i])))
                {
                    word += static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
                    continue;
                }
                const bool plural = word.size() > 1 && word.back() == 's';
                for (const std::string_view internal : kInternalWords)
                {
                    if (word == internal || (plural && std::string_view(word).substr(0, word.size() - 1) == internal))
                        return word;
                }
                word.clear();
            }
            return {};
        }

        sizet SentencesIn(std::string_view text)
        {
            sizet count = 0;
            for (sizet i = 0; i < text.size(); ++i)
                count += (text[i] == '.' || text[i] == '?') && (i + 1 == text.size() || text[i + 1] == ' ') ? 1 : 0;
            return count;
        }

        // One refusal the player can use: short, in plain words, with what to do.
        void ExpectPlain(std::string_view text)
        {
            EXPECT_EQ(InternalWordIn(text), "") << text;
            EXPECT_EQ(text.find("Fault:"), std::string_view::npos) << text;
            EXPECT_GE(SentencesIn(text), 2u) << "what is wrong, and what to do: " << text;
            EXPECT_LE(SentencesIn(text), 3u) << text;
        }

        // The piste a fit found joins both ends, and the command itself takes it.
        void ExpectBuildable(const Scene& scene, const N::TrailFit& fit, const LiftTool::Built& lift)
        {
            EXPECT_EQ(fit.Sketch.From, lift.Top);
            EXPECT_EQ(fit.Sketch.To, lift.Bottom);
            EXPECT_EQ(fit.Sketch.Flags, static_cast<u32>(N::kSmoothTrail)) << "the command never carries the fit's own flag";
            const auto check = C::GetTrailPreview(scene, fit.Sketch);
            EXPECT_TRUE(check.Verdict.Accepted) << check.Verdict.Reason;
            EXPECT_EQ(check.Cost, fit.Sketch.QuotedCost);
        }
    } // namespace

    // Acceptance (#2206): top station, two clicks down the mountain, bottom station.
    TEST_F(KestrelTrailFit, AFewClicksLeadFromStationToStationOnEverySlopeAndInEveryDirection)
    {
        constexpr i32 kSlopes = 20, kDirections = 8;
        constexpr std::array kTypes{ "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair", "kestrel.lift.double_chair" };
        constexpr std::array kFalls{ 0.06f, 0.1f, 0.15f, 0.2f, 0.25f, 0.3f, 0.34f, 0.37f };
        constexpr std::array kWaves{ 0.0f, 1.5f, 3.0f, 0.0f, 4.0f };
        constexpr std::array kLengths{ 60.0f, 90.0f, 140.0f };
        // Room for a wide curve round the lower station: the mountain ends 256 m from its summit.
        // How far beside the lift the two clicks lie: on its line, close to it, on either side, far out.
        constexpr std::array kAsides{ 0.0f, 4.0f, -4.0f, 15.0f, -30.0f, 60.0f };
        i32 cases = 0, pistes = 0, noLift = 0;
        for (i32 slope = 0; slope < kSlopes; ++slope)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartOn(*scene, Mountain(kFalls[static_cast<sizet>(slope) % kFalls.size()], kWaves[static_cast<sizet>(slope) % kWaves.size()],
                                     kLengths[static_cast<sizet>(slope) % kLengths.size()], 2 + slope % 4));
            for (sizet type = 0; type < kTypes.size(); ++type)
            {
                for (i32 direction = 0; direction < kDirections; ++direction)
                {
                    const f32 angle = 2.0f * std::numbers::pi_v<f32> * static_cast<f32>(direction) / kDirections + 0.13f * static_cast<f32>(slope);
                    const glm::vec2 down(std::cos(angle), std::sin(angle)), beside(-down.y, down.x);
                    const auto command = LiftLine(*scene, kTypes[type], kSummit + down * 205.0f, kSummit + down * (50.0f + 20.0f * static_cast<f32>(direction % 4)));
                    if (!C::QuotePlacement(*scene, command).Verdict.Accepted)
                    {
                        ++noLift;
                        continue;
                    }
                    const auto lift = BuildLift(*scene, command);
                    ASSERT_NE(lift.Record, 0u);
                    const glm::vec2 top = PlaceOf(*scene, lift.Top), bottom = PlaceOf(*scene, lift.Bottom);
                    const f32 aside = kAsides[static_cast<sizet>(slope + direction) % kAsides.size()];
                    const std::array<glm::vec2, 4> clicks{ top, top + (bottom - top) * 0.34f + beside * aside, top + (bottom - top) * 0.67f + beside * aside * 1.2f, bottom };
                    const auto fit = N::FitTrail(*scene, Drawn(clicks, direction % 2 ? 2'400u : 1'200u, lift.Top, lift.Bottom));
                    SCOPED_TRACE(std::format("slope {}, {}, direction {}, {} m beside the lift", slope, kTypes[type], direction, aside));
                    ++cases;
                    if (fit.Quote.Verdict.Accepted)
                    {
                        ++pistes;
                        ExpectBuildable(*scene, fit, lift);
                    }
                    else
                    {
                        ExpectPlain(fit.Quote.Verdict.Reason);
                        EXPECT_TRUE(fit.Quote.Problem.At) << "a refusal has its place: " << fit.Quote.Verdict.Reason;
                        std::cout << "[Fit] slope " << slope << " " << kTypes[type] << " direction " << direction << ": " << fit.Quote.Verdict.Reason << '\n';
                    }
                    // One of them is built, so the command and the fit agree to the end.
                    if (fit.Quote.Verdict.Accepted && direction == slope % kDirections)
                    {
                        ASSERT_NO_FATAL_FAILURE(Apply(*scene, N::kBuildTrail, fit.Sketch));
                        EXPECT_EQ(C::Find(*scene)->Records.Last().Trail.ToOwner, lift.Record);
                        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{ C::Find(*scene)->Records.Last().Id }));
                    }
                    ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{ lift.Record }));
                }
            }
        }
        std::cout << "[Fit] " << pistes << " of " << cases << " drawings became a piste; " << noLift << " lifts could not be built\n";
        EXPECT_GT(cases, 500) << "most of the 640 lifts stand on these slopes";
        // The prototype of the fitter found one for every drawing of this kind.
        EXPECT_GE(pistes, cases * 97 / 100);
    }

    TEST_F(KestrelTrailFit, TwoClicksAreEnough)
    {
        StartOn(*m_Scene, Mountain(0.22f, 0.0f, 90.0f, 2));
        const auto lift = BuildLift(*m_Scene, LiftLine(*m_Scene, "kestrel.lift.t_bar", kSummit + glm::vec2(210, 0), kSummit + glm::vec2(70, 0)));
        const std::array<glm::vec2, 2> clicks{ PlaceOf(*m_Scene, lift.Top), PlaceOf(*m_Scene, lift.Bottom) };
        const auto drawn = Drawn(clicks, 1'200, lift.Top, lift.Bottom);
        const auto fit = N::FitTrail(*m_Scene, drawn);
        ASSERT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
        ExpectBuildable(*m_Scene, fit, lift);
        EXPECT_GT(fit.Sketch.Count, 2u) << "the game leads it away from the lift and back";
        EXPECT_EQ(fit.PointOf[0], 0);
        EXPECT_EQ(fit.PointOf[1], static_cast<i32>(fit.Sketch.Count) - 1);
        EXPECT_GT(fit.Quote.Length, 140.0) << "longer than the lift";
        EXPECT_NEAR(fit.Quote.Drop, 0.22 * 140.0, 1.5);
        // Reading a sketch changes nothing.
        const auto before = StateDigest::Compute(*m_Scene);
        (void)N::FitTrail(*m_Scene, drawn);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);

        // The second piste from the same station takes another way.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kBuildTrail, fit.Sketch));
        const glm::vec2 side = fit.Sketch.Points[1].Z > drawn.Points[0].Z ? glm::vec2(0, -60) : glm::vec2(0, 60);
        const std::array<glm::vec2, 3> other{ clicks[0], (clicks[0] + clicks[1]) * 0.5f + side, clicks[1] };
        const auto second = N::FitTrail(*m_Scene, Drawn(other, 1'200, lift.Top, lift.Bottom));
        EXPECT_TRUE(second.Quote.Verdict.Accepted) << second.Quote.Verdict.Reason;
    }

    TEST_F(KestrelTrailFit, ALineDrawnUphillRunsDown)
    {
        StartOn(*m_Scene, Mountain(0.22f, 0.0f, 90.0f, 2));
        const auto lift = BuildLift(*m_Scene, LiftLine(*m_Scene, "kestrel.lift.single_chair", kSummit + glm::vec2(210, 0), kSummit + glm::vec2(70, 0)));
        const glm::vec2 top = PlaceOf(*m_Scene, lift.Top), bottom = PlaceOf(*m_Scene, lift.Bottom);
        const std::array<glm::vec2, 3> clicks{ bottom, (top + bottom) * 0.5f + glm::vec2(0, 45), top };
        const auto fit = N::FitTrail(*m_Scene, Drawn(clicks, 1'200, lift.Bottom, lift.Top));
        ASSERT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
        EXPECT_TRUE(fit.Reversed);
        ExpectBuildable(*m_Scene, fit, lift);
        EXPECT_EQ(fit.PointOf[0], static_cast<i32>(fit.Sketch.Count) - 1) << "the first click is the piste's end";
        EXPECT_EQ(fit.PointOf[2], 0);
        EXPECT_GT(fit.PointOf[1], 0);
        EXPECT_GT(fit.Quote.Drop, 0.0);
    }

    TEST_F(KestrelTrailFit, FinishLeadsToTheBottomOfTheLiftThePisteStartedFrom)
    {
        StartOn(*m_Scene, Mountain(0.22f, 0.0f, 90.0f, 2));
        const auto lift = BuildLift(*m_Scene, LiftLine(*m_Scene, "kestrel.lift.t_bar", kSummit + glm::vec2(210, 0), kSummit + glm::vec2(70, 0)));
        const auto other = BuildLift(*m_Scene, LiftLine(*m_Scene, "kestrel.lift.t_bar", kSummit + glm::vec2(0, 210), kSummit + glm::vec2(0, 70)));
        const auto at = [&](glm::vec2 place)
        { return glm::vec3(place.x, C::GroundHeight(*m_Scene, place).value_or(0.0f), place.y); };
        const glm::vec3 nearOther = at(kSummit + glm::vec2(20, 150));
        EXPECT_EQ(N::FindTrailFinish(*m_Scene, lift.Top, nearOther), lift.Bottom) << "its own lift, wherever the line is";
        EXPECT_EQ(N::FindTrailFinish(*m_Scene, 0, nearOther), other.Bottom) << "from open snow, the nearest one below";
        EXPECT_EQ(N::FindTrailFinish(*m_Scene, 0, at(kSummit + glm::vec2(240, 0))), 0u) << "none lies below the valley floor";
    }

    TEST_F(KestrelTrailFit, ABuildingInTheWayIsPassed)
    {
        StartOn(*m_Scene, Mountain(0.12f, 0.0f, 90.0f, 2));
        const glm::vec2 place = kSummit + glm::vec2(150, 0);
        auto hut = Request(place.x);
        hut.Points[0].y = place.y;
        hut.QuotedCost = C::QuotePlacement(*m_Scene, hut).Cost; // with the ground it levels (#2157)
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, hut));
        const std::array<glm::vec2, 2> clicks{ kSummit + glm::vec2(80, 0), kSummit + glm::vec2(220, 0) };
        const auto fit = N::FitTrail(*m_Scene, Drawn(clicks));
        ASSERT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
        EXPECT_GT(fit.Sketch.Count, 2u);
        f32 nearest = std::numeric_limits<f32>::max();
        for (i32 i = 1; i < fit.Line.Knots.Num(); ++i)
            nearest = std::min(nearest, static_cast<f32>(CorridorMask::DistanceToEdge(glm::dvec2(place), fit.Line.Knots[i - 1], fit.Line.Knots[i])));
        EXPECT_GT(nearest, 0.0f) << "its edge stays outside the hut's middle";
    }

    TEST_F(KestrelTrailFit, WhatNoBendRepairsIsSaidOnceWithItsPlace)
    {
        // A cliff right round the mountain.
        StartOn(*m_Scene, [](glm::vec2 at)
                { return glm::length(at - kSummit) < 150.0f ? 200.0f : 60.0f; });
        const std::array<glm::vec2, 3> clicks{ kSummit + glm::vec2(100, 0), kSummit + glm::vec2(130, 10), kSummit + glm::vec2(220, 0) };
        const auto fit = N::FitTrail(*m_Scene, Drawn(clicks));
        ASSERT_FALSE(fit.Quote.Verdict.Accepted);
        ExpectPlain(fit.Quote.Verdict.Reason);
        EXPECT_EQ(fit.Quote.Problem.What, N::TrailProblem::Kind::Steep);
        ASSERT_TRUE(fit.Quote.Problem.At);
        EXPECT_NEAR(glm::length(*fit.Quote.Problem.At - glm::dvec2(kSummit)), 150.0, 6.0) << "at the cliff";
        EXPECT_GT(fit.Line.Knots.Num(), 2) << "the line is still there to be shown";
        const auto refused = C::GetTrailPreview(*m_Scene, fit.Sketch);
        EXPECT_FALSE(refused.Verdict.Accepted) << "the fit is never stricter than the command";

        const std::array<glm::vec2, 2> outside{ kSummit + glm::vec2(100, 0), glm::vec2(700.0f, 256.0f) };
        ExpectPlain(N::FitTrail(*m_Scene, Drawn(outside)).Quote.Verdict.Reason);
        const std::array<glm::vec2, 2> twice{ kSummit, kSummit };
        ExpectPlain(N::FitTrail(*m_Scene, Drawn(twice)).Quote.Verdict.Reason);
    }

    // D-6: no save format changed. A piste built before curves has 0 in the field that now says how its sections run.
    TEST_F(KestrelTrailFit, AnOldPisteStaysStraightAndASmoothOneSurvivesSaveUndoAndRedo)
    {
        auto& site = StartOn(*m_Scene, Mountain(0.15f, 0.0f, 90.0f, 2));
        const std::array<glm::vec2, 4> clicks{ kSummit + glm::vec2(60, 20), kSummit + glm::vec2(110, 60), kSummit + glm::vec2(160, 20), kSummit + glm::vec2(220, 50) };
        auto old = Drawn(clicks);
        old.Flags = 0;
        old.QuotedCost = C::GetTrailPreview(*m_Scene, old).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kBuildTrail, old));
        const auto& straight = site.Records.Last();
        EXPECT_FLOAT_EQ(straight.TargetHeight, C::kStraightSections);
        EXPECT_EQ(C::TraceTrail(straight).Knots.Num(), 4) << "a knot for each point and none between";
        for (u32 i = 0; i + 1 < old.Count; ++i)
        {
            const glm::dvec2 from(old.Points[i].X, old.Points[i].Z), to(old.Points[i + 1].X, old.Points[i + 1].Z);
            for (const auto& sample : N::Find(*m_Scene)->GetCorridors().at(straight.Trail.FirstSegment + i).Samples)
            {
                const glm::dvec2 at = glm::dvec2(sample.Position.X, sample.Position.Z) - from, along = glm::normalize(to - from);
                EXPECT_LT(std::abs(at.x * along.y - at.y * along.x), 1.0) << "on the straight line between its points, to the centimetre";
            }
        }

        auto smooth = Drawn(clicks);
        for (u32 i = 0; i < smooth.Count; ++i)
            smooth.Points[i].Z -= 13'000;
        const auto fit = N::FitTrail(*m_Scene, smooth);
        ASSERT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kBuildTrail, fit.Sketch));
        EXPECT_FLOAT_EQ(site.Records.Last().TargetHeight, C::kSmoothSections);
        EXPECT_GT(C::TraceTrail(site.Records.Last()).Knots.Num(), 8);

        const auto digest = StateDigest::Compute(*m_Scene);
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        EXPECT_EQ(StateDigest::Compute(*copy), digest);
        for (auto scene : { m_Scene, copy })
        {
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{}));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kRedo, C::ObjectCommand{}));
            EXPECT_FLOAT_EQ(C::Find(*scene)->Records.Last().TargetHeight, C::kSmoothSections);
        }
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));
    }

    // Every sentence the building code can refuse with, read from the source: the ones no test provokes, too.
    // A sentence for the player starts with a capital and ends with a full stop; what Fault() takes does neither.
    TEST(KestrelRefusals, EverySentenceIsInPlainWords)
    {
        const auto source = ProjectDirectory() / "Source" / "Kestrel";
        i32 sentences = 0;
        for (const std::string_view name : { "Construction/KestrelConstruction.cpp", "Construction/KestrelConstructionGround.cpp", "Lifts/KestrelLiftLine.cpp",
                                             "Lifts/KestrelLiftTool.cpp", "Network/KestrelTrailTool.cpp", "Network/KestrelTrailFit.cpp" })
        {
            std::ifstream file(source / name);
            ASSERT_TRUE(file) << name;
            std::stringstream buffer;
            buffer << file.rdbuf();
            const std::string text = buffer.str();
            std::string literal;
            // Reads the C++ just far enough: comments are skipped, literals beside each other are one.
            for (sizet i = 0; i < text.size(); ++i)
            {
                const char next = text[i];
                if (next == '/' && i + 1 < text.size() && text[i + 1] == '/')
                {
                    i = std::min(text.find('\n', i), text.size() - 1);
                    continue;
                }
                if (next == '\'')
                {
                    i += i + 1 < text.size() && text[i + 1] == '\\' ? 3 : 2;
                    continue;
                }
                if (next == '"')
                {
                    for (++i; i < text.size() && text[i] != '"'; ++i)
                    {
                        if (text[i] == '\\' && i + 1 < text.size())
                            ++i;
                        literal += text[i];
                    }
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(next)) || literal.empty())
                    continue;
                if ((std::isupper(static_cast<unsigned char>(literal[0])) || literal[0] == '{') && literal.back() == '.' && literal.find(' ') != std::string::npos)
                {
                    ++sentences;
                    EXPECT_EQ(InternalWordIn(literal), "") << name << ": " << literal;
                    EXPECT_LE(SentencesIn(literal), 3u) << name << ": " << literal;
                }
                literal.clear();
            }
        }
        EXPECT_GT(sentences, 100) << "the scan found almost nothing";
    }
} // namespace Kestrel::Tests
