// OLO_TEST_LAYER: Functional
//
// Building as the playtest of 1 January 2027 wanted it: a lift right beside another one, pistes that wind down a
// steep slope, and demolishing that just works. On the real mountain, on the layout the player had.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelOwnersResort.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteGrade.h"
#include "Kestrel/Network/KestrelTrailFit.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Research/KestrelResearchComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace N = PisteNetwork;
    using KestrelBuildSideBySide = KestrelSceneTest;

    namespace
    {
        constexpr std::array kLiftTypes{ std::string_view("kestrel.lift.rope_tow"), std::string_view("kestrel.lift.t_bar"),
                                         std::string_view("kestrel.lift.single_chair"), std::string_view("kestrel.lift.double_chair") };

        void Endow(Scene& scene)
        {
            const auto& clock = Clock::Ensure(scene);
            const auto today = Calendar::DateOf(clock.State.Now, Clock::ConfigOf(clock));
            ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(scene), C::kBook, { today.Year, today.Month }, 100'000'000), Ledger::PostingError::None);
        }

        C::PlacementQuote QuoteLift(const Scene& scene, std::string_view type, glm::vec2 bottom, glm::vec2 top)
        {
            const auto content = Content::ForScene(scene);
            const auto half = static_cast<f32>(content->Find(type)->GetNumber("CorridorHalfWidthMetres").value());
            const std::array line{ bottom, top };
            return C::QuotePlacement(scene, C::ShapeAt(C::Kind::Lift, ContentRef::FromId(type), 0, line, half));
        }

        // As if everything were researched, and in a year that knows the double chair.
        void UnlockEveryLift(Scene& scene)
        {
            auto& research = Research::Ensure(scene);
            for (const std::string_view tech : { "kestrel.tech.chairlift", "kestrel.tech.double_chairlift", "kestrel.tech.t_bar" })
            {
                if (std::ranges::none_of(research.Researched, [&](const auto& row)
                                         { return row.Node.ToView() == tech; }))
                    research.Researched.Add({ FString(tech), 0, 0 });
            }
            std::ranges::sort(research.Researched, {}, [](const auto& row)
                              { return row.Node.ToView(); });
            ++research.Revision;
            Clock::Ensure(scene).State.Now += 6ull * 365 * 86'400;
        }

        // Every present lift, each side of it and each type: what the tool offers a player who points there.
        struct Beside
        {
            u64 Lift = 0;
            f32 Side = 0.0f;
            std::string_view Type;
            glm::vec2 Bottom{ 0.0f }, Top{ 0.0f };
        };
        std::vector<Beside> PlacesOffered(const Scene& scene)
        {
            std::vector<Beside> places;
            for (const auto& record : C::Find(scene)->Records)
            {
                if (!record.Present || record.Kind != C::Kind::Lift)
                    continue;
                const glm::vec2 bottom = record.Shape.Points[0], top = record.Shape.Points.Last();
                const glm::vec2 along = glm::normalize(top - bottom), across(-along.y, along.x);
                for (const std::string_view type : kLiftTypes)
                {
                    for (const f32 side : { -1.0f, 1.0f })
                    {
                        const auto snap = Kestrel::LiftTool::SnapStation(scene, ContentRef::FromId(type), bottom + across * side * 12.0f);
                        if (snap && snap->Top && snap->Beside == record.Id && QuoteLift(scene, type, snap->At, *snap->Top).Verdict.Accepted)
                            places.push_back({ record.Id, side, type, snap->At, *snap->Top });
                    }
                }
            }
            return places;
        }

        // A square kilometre that falls evenly along X.
        void StartEvenSlope(Scene& scene, f32 percent)
        {
            constexpr f32 kSide = 1'024.0f;
            const auto dir = FreshTempDir("EvenSlope");
            std::filesystem::create_directories(dir);
            const auto path = dir / "slope.pgm";
            std::ofstream(path, std::ios::binary) << "P5\n2 2\n255\n"
                                                  << '\xff' << '\0' << '\xff' << '\0';
            auto& site = CreateConstructionSite(scene);
            site.OpeningCapital = 10'000'000;
            auto& terrain = scene.TryGetEntityWithUUID(UUID(kTerrainId))->GetComponent<TerrainComponent>();
            terrain.m_WorldSizeX = terrain.m_WorldSizeZ = kSide;
            terrain.m_HeightmapPath = path.string();
            terrain.m_HeightScale = percent / 100.0f * kSide;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        N::TrailFit Draw(const Scene& scene, const std::vector<glm::vec2>& clicks, f32 width)
        {
            N::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
            trail.Flags = N::kSmoothTrail | N::kChooseRating;
            trail.Count = static_cast<u32>(clicks.size());
            for (sizet i = 0; i < clicks.size(); ++i)
                trail.Points[i] = { static_cast<i32>(std::lround(clicks[i].x * 100.0f)), static_cast<i32>(std::lround(clicks[i].y * 100.0f)) };
            std::fill_n(trail.WidthsCm.begin(), trail.Count, static_cast<u32>(width * 100.0f));
            std::ranges::copy(std::string_view("Zigzag"), trail.Name.begin());
            return N::FitTrail(scene, trail);
        }

        // Legs across the slope, each falling `along` percent, on ground that falls `slope` percent along X.
        std::vector<glm::vec2> Zigzag(f32 slope, f32 along, f32 leg, i32 legs)
        {
            glm::vec2 at(200.0f, 400.0f);
            std::vector<glm::vec2> clicks{ at };
            const f32 down = along / slope;
            for (i32 i = 0; i < legs; ++i)
            {
                at += glm::vec2(down, (i % 2 ? -1.0f : 1.0f) * std::sqrt(1.0f - down * down)) * leg;
                clicks.push_back(at);
            }
            return clicks;
        }
    } // namespace

    // #24: what makes a piste steep is how steep it is to ski, along its own line, not the ground it crosses.
    TEST_F(KestrelBuildSideBySide, AZigzagDownASteepSlopeIsBlueAndAStraightRunIsNot)
    {
        for (const auto& [slope, straight] : { std::pair{ 35.0f, "Red" }, std::pair{ 45.0f, "Black" }, std::pair{ 60.0f, "Black" } })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartEvenSlope(*scene, slope);
            for (const f32 width : { 8.0f, 12.0f, 20.0f })
            {
                SCOPED_TRACE(std::format("{} % ground, {} m wide", slope, width));
                const auto control = Draw(*scene, { { 200, 400 }, { 500, 400 } }, width);
                EXPECT_TRUE(control.Quote.Verdict.Accepted) << control.Quote.Verdict.Reason;
                EXPECT_EQ(control.Quote.Assessed, straight);
                EXPECT_NEAR(control.Quote.Gradient, slope, 0.5);

                const auto fit = Draw(*scene, Zigzag(slope, 20.0f, 100.0f, 5), width);
                // The steeper the ground, the closer the legs of a zigzag lie: this wide they overlap at the bend.
                if (slope > 50.0f && width > 15.0f)
                {
                    EXPECT_NE(fit.Quote.Verdict.Reason.find("runs into itself"), std::string::npos) << fit.Quote.Verdict.Reason;
                    continue;
                }
                EXPECT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
                EXPECT_EQ(fit.Quote.Assessed, "Blue") << fit.Quote.Gradient << " % at " << fit.Quote.SteepestAt.x << ", " << fit.Quote.SteepestAt.y;
                std::cout << std::format("{:.0f} % ground, {:.0f} m wide: zigzag {} at {:.1f} %, straight {}\n", slope, width, fit.Quote.Assessed, fit.Quote.Gradient, control.Quote.Assessed);
            }
            // Legs that are themselves steeper than blue allows stay red.
            const auto steeper = Draw(*scene, Zigzag(slope, 32.0f, 100.0f, 5), 12.0f);
            EXPECT_EQ(steeper.Quote.Assessed, "Red");
        }
    }

    // #24, the other side: a short drop may be steeper than the limit, but not by any amount.
    TEST_F(KestrelBuildSideBySide, ATrulySteepDropIsNotBlueHoweverShort)
    {
        const auto blue = Content::ForScene(*m_Scene)->Find("kestrel.piste_rule.eu_blue");
        ASSERT_TRUE(blue);
        // A run that falls by 15 %, with `drop` metres of `percent` in the middle.
        const auto fits = [&](f64 drop, f64 percent)
        {
            std::vector<N::GradePoint> run;
            f64 height = 1'000.0;
            for (i32 along = 0; along <= 400; ++along)
            {
                run.push_back({ .Along = static_cast<f64>(along), .Height = height });
                height -= (along >= 200 && along < 200 + drop ? percent : 15.0) / 100.0;
            }
            return N::ReadGrade(*blue, run).Fits;
        };
        EXPECT_TRUE(fits(0.0, 0.0));
        EXPECT_TRUE(fits(10.0, 45.0)) << "the bend of a zigzag";
        EXPECT_FALSE(fits(20.0, 50.0)) << "a pitch";
        EXPECT_FALSE(fits(15.0, 60.0)) << "a short wall";
        EXPECT_FALSE(fits(60.0, 35.0)) << "too long for an exception";
    }

    // #2 on the owner's own resort: pistes end at his lifts, and another lift fits beside most of them all the same.
    TEST_F(KestrelBuildSideBySide, AnotherLiftFitsBesideTheOwnersLifts)
    {
        LoadOwnersResort(*m_Scene);
        if (HasFatalFailure())
            return;
        Clock::Ensure(*m_Scene).Pacing.Speed = 0;
        const auto pistes = N::Find(*m_Scene)->GetPistes().size();
        Endow(*m_Scene);
        UnlockEveryLift(*m_Scene);
        // While last month is being closed everything is refused, and that is forgotten when it is over.
        auto& state = Clock::Ensure(*m_Scene).State;
        const u64 cursor = state.CalendarCursor;
        const auto today = Calendar::DateOf(state.Now, Clock::ConfigOf(Clock::Ensure(*m_Scene)));
        state.CalendarCursor = state.Now - (today.Day - 1) * 86'400ull - today.SecondOfDay - 1; // the last second of last month
        ASSERT_NE(Clock::PendingMonthEnd(state, Clock::ConfigOf(Clock::Ensure(*m_Scene))), Clock::kNever);
        EXPECT_TRUE(PlacesOffered(*m_Scene).empty());
        state.CalendarCursor = cursor;
        const auto places = PlacesOffered(*m_Scene);
        // The same as with nothing remembered.
        const_cast<KestrelConstructionComponent*>(C::Find(*m_Scene))->EffectStamp = C::NextEffectStamp();
        const auto fresh = PlacesOffered(*m_Scene);
        EXPECT_TRUE(std::ranges::equal(places, fresh, [](const Beside& a, const Beside& b)
                                       { return a.Lift == b.Lift && a.Type == b.Type && a.Side * b.Side > 0.0f && glm::length(a.Bottom - b.Bottom) < 0.01f && glm::length(a.Top - b.Top) < 0.01f; }))
            << places.size() << " places, " << fresh.size() << " without what was remembered";
        std::cout << places.size() << " places beside 6 lifts\n";
        EXPECT_GE(places.size(), 20u);
        i32 madeRoom = 0, built = 0;
        for (const Beside& place : places)
        {
            SCOPED_TRACE(std::format("lift {} side {:+.0f} {}", place.Lift, place.Side, place.Type));
            const auto before = C::Find(*m_Scene)->Records;
            const auto pistesBefore = N::Find(*m_Scene)->GetPistes();
            const auto content = Content::ForScene(*m_Scene);
            const auto rank = [&](const N::NamedPiste& piste)
            {
                const auto* rule = content->Find(piste.Assessed.ToView());
                return rule ? rule->GetInteger("Rank").value_or(-1) : -1;
            };
            const std::array line{ place.Bottom, place.Top };
            auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(place.Type), 0, line, static_cast<f32>(content->Find(place.Type)->GetNumber("CorridorHalfWidthMetres").value()));
            const auto quote = C::QuotePlacement(*m_Scene, command);
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            // A piste that made room for an earlier one of these may be in the way of this one now.
            if (!quote.Verdict.Accepted)
                continue;
            ++built;
            const auto receipt = Submit(*m_Scene, Kestrel::LiftTool::kBuildCommand, command);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
            const u64 id = C::Find(*m_Scene)->Records.Last().Id;
            ASSERT_EQ(C::Find(*m_Scene)->Records.Last().Kind, C::Kind::Lift);
            const auto& network = *N::Find(*m_Scene);
            EXPECT_EQ(network.GetPistes().size(), pistes);
            for (const auto& [key, piste] : network.GetPistes())
            {
                EXPECT_TRUE(network.ValidatePiste(key, N::kTrailMinimumWidthCm, *content).IsEmpty()) << piste.Name.ToView();
                const auto was = pistesBefore.find(key);
                ASSERT_TRUE(was != pistesBefore.end()) << key;
                ASSERT_GT(rank(was->second), 0) << was->second.Assessed.ToView();
                EXPECT_GT(rank(piste), 0) << piste.Assessed.ToView();
                EXPECT_LE(rank(piste), rank(was->second)) << piste.Name.ToView() << " became harder";
            }
            const auto lift = C::LiftLineOf(*m_Scene, id);
            for (const auto& record : before)
            {
                if (!record.Present || !record.Trail.Piste)
                    continue;
                const auto& records = C::Find(*m_Scene)->Records;
                const auto found = std::ranges::find(records, record.Id, &C::Record::Id);
                ASSERT_TRUE(found != records.end() && found->Present) << record.Id;
                const auto& now = *found;
                if (now.Shape.Points == record.Shape.Points)
                    continue;
                ++madeRoom;
                EXPECT_EQ(now.Shape.Points[0], record.Shape.Points[0]) << "it still starts where it did";
                EXPECT_EQ(now.Shape.Points.Last(), record.Shape.Points.Last()) << "and ends there";
                EXPECT_EQ(now.Trail.From, record.Trail.From);
                EXPECT_EQ(now.Trail.To, record.Trail.To);
                // Nobody skis through the new stations.
                for (const auto& knot : C::TraceTrail(now).Knots)
                {
                    EXPECT_GT(glm::length(glm::dvec2(knot.Position) - lift->Bottom), 5.0);
                    EXPECT_GT(glm::length(glm::dvec2(knot.Position) - lift->Top), 5.0);
                }
            }
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{ id });
        }
        EXPECT_GE(built, 15);
        EXPECT_GT(madeRoom, 0);
    }

    // Every place beside every lift of a player's saves, for the table in the pull request:
    // OLO_KESTREL_OWNER_SAVES names a folder with copies of them.
    TEST_F(KestrelBuildSideBySide, ProbeOfAPlayersSaves)
    {
        const auto folder = Env::Get("OLO_KESTREL_OWNER_SAVES");
        if (!folder || folder->empty())
            GTEST_SKIP() << "set OLO_KESTREL_OWNER_SAVES to a folder with copies of a player's saves";
        std::map<std::string, i32> all;
        i32 places = 0, possible = 0, withStagger = 0;
        for (const auto& entry : std::filesystem::directory_iterator(*folder))
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            if (const auto result = SaveGameManager::LoadFile(*scene, entry.path()); result != SaveLoadResult::Success)
            {
                std::cout << entry.path().filename().string() << " does not load: " << SaveGameManager::GetLastLoadFailure().Message << '\n';
                continue;
            }
            Clock::Ensure(*scene).Pacing.Speed = 0;
            Endow(*scene);
            const auto content = Content::ForScene(*scene);
            UnlockEveryLift(*scene);
            std::cout << "== " << entry.path().filename().string() << '\n';
            const auto& site = *C::Find(*scene);
            for (const auto& record : site.Records)
            {
                std::string points;
                for (const glm::vec2 at : record.Shape.Points)
                    points += std::format(" ({:.2f}, {:.2f})", at.x, at.y);
                std::cout << std::format("record {} {} {} open {} target {} from {} to {} width {}{}\n", record.Id, C::KindName(record.Kind), record.Definition.ToStdString(),
                                         record.Status == C::Lifecycle::Green, record.TargetHeight, record.Trail.From, record.Trail.To,
                                         record.Trail.WidthsCm.IsEmpty() ? 0u : record.Trail.WidthsCm[0], points);
            }
            for (const auto& record : site.Records)
            {
                if (!record.Present || record.Kind != C::Kind::Lift)
                    continue;
                const glm::vec2 bottom = record.Shape.Points[0], top = record.Shape.Points.Last();
                const glm::vec2 along = glm::normalize(top - bottom), across(-along.y, along.x);
                for (const std::string_view type : kLiftTypes)
                {
                    for (const f32 side : { -1.0f, 1.0f })
                    {
                        std::string fits;
                        std::map<std::string, std::string> reasons;
                        bool any = false;
                        for (f32 aside = 7.0f; aside <= 20.0f; aside += 0.5f)
                        {
                            const auto quote = QuoteLift(*scene, type, bottom + across * side * aside, top + across * side * aside);
                            const std::string& reason = quote.Verdict.Reason;
                            if (quote.Verdict.Accepted)
                                any = true, fits += std::format(" {:.1f}", aside);
                            else if (reason.find("queues and crews") == std::string::npos)
                            {
                                auto& at = reasons[reason.substr(0, 46)];
                                at = at.empty() ? std::format("{:.1f}: {}", aside, reason) : at + std::format(" {:.1f}", aside);
                            }
                        }
                        // What the tool offers a player who points beside that lift's bottom station.
                        std::string staggered;
                        if (const auto snap = Kestrel::LiftTool::SnapStation(*scene, ContentRef::FromId(type), bottom + across * side * 12.0f); snap && snap->Top)
                        {
                            const auto quote = QuoteLift(*scene, type, snap->At, *snap->Top);
                            if (quote.Verdict.Accepted && snap->Beside == record.Id)
                                staggered = std::format("aside {:.1f}, bottom {:.0f} and top {:.0f} m up the line", std::abs(glm::dot(snap->At - bottom, across)), glm::dot(snap->At - bottom, along), glm::dot(*snap->Top - top, along));
                        }
                        withStagger += staggered.empty() ? 0 : 1;
                        std::cout << std::format("stagger {} {:+.0f} {}: {}\n", record.Id, side, type, staggered.empty() ? "none" : staggered);
                        ++places;
                        possible += any ? 1 : 0;
                        std::cout << std::format("lift {} side {:+.0f} {} fits at{}\n", record.Id, side, type, fits.empty() ? " none" : fits);
                        for (const auto& [key, text] : reasons)
                            std::cout << "    " << text << '\n';
                        if (!any)
                        {
                            for (const auto& [key, text] : reasons)
                                ++all[key];
                        }
                    }
                }
            }
            for (const auto& record : site.Records)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, record.EverOpened ? C::kDemolish : C::kUndo, C::ObjectCommand{ record.Id });
                std::cout << std::format("take away {} {}: {}\n", record.Id, C::KindName(record.Kind), receipt.Accepted ? std::string("yes") : receipt.Reason);
            }
        }
        std::cout << "places " << places << ", possible " << possible << ", staggered " << withStagger << '\n';
        for (const auto& [reason, count] : all)
            std::cout << count << " x " << reason << '\n';
    }

    // A zigzag drawn with clicks down the real mountain, each leg about 20 % steep, for the same table.
    TEST_F(KestrelBuildSideBySide, ProbeOfZigzags)
    {
        if (const auto folder = Env::Get("OLO_KESTREL_OWNER_SAVES"); !folder || folder->empty())
            GTEST_SKIP() << "runs with the other probe";
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        m_Scene->PrepareNewGameWorld({});
        Clock::Ensure(*m_Scene).Pacing.Speed = 0;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        Endow(*m_Scene);
        const auto ground = [&](glm::vec2 at)
        { return C::GroundHeight(*m_Scene, at); };
        for (f32 z = -3600.0f; z <= -1500.0f; z += 300.0f)
        {
            for (f32 x = -300.0f; x <= 3900.0f; x += 300.0f)
            {
                glm::vec2 at(x, z);
                const auto fall = [&](glm::vec2 p) -> glm::vec2
                {
                    const auto a = ground(p + glm::vec2(15, 0)), b = ground(p - glm::vec2(15, 0)), c = ground(p + glm::vec2(0, 15)), d = ground(p - glm::vec2(0, 15));
                    return a && b && c && d ? glm::vec2(*b - *a, *d - *c) / 30.0f : glm::vec2(0.0f);
                };
                const f32 steep = glm::length(fall(at));
                if (steep < 0.3f || steep > 0.8f)
                    continue;
                constexpr f32 kLeg = 70.0f;
                std::vector<glm::vec2> clicks{ at };
                for (i32 leg = 0; leg < 6; ++leg)
                {
                    const glm::vec2 down = fall(at);
                    const f32 g = glm::length(down);
                    if (g < 0.01f)
                        break;
                    const glm::vec2 d = down / g, side = glm::vec2(-d.y, d.x) * (leg % 2 ? -1.0f : 1.0f);
                    const f32 s = std::min(0.2f / g, 1.0f);
                    at += (d * s + side * std::sqrt(1.0f - s * s)) * kLeg;
                    clicks.push_back(at);
                }
                N::TrailCommand trail;
                trail.Work = ContentRef::FromId("kestrel.work.trail");
                trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
                trail.Flags = N::kSmoothTrail | N::kChooseRating;
                trail.Count = static_cast<u32>(clicks.size());
                for (sizet i = 0; i < clicks.size(); ++i)
                    trail.Points[i] = { static_cast<i32>(std::lround(clicks[i].x * 100.0f)), static_cast<i32>(std::lround(clicks[i].y * 100.0f)) };
                std::fill_n(trail.WidthsCm.begin(), trail.Count, 1'200u);
                std::ranges::copy(std::string_view("Zigzag"), trail.Name.begin());
                const auto fit = N::FitTrail(*m_Scene, trail);
                std::cout << std::format("({:.0f}, {:.0f}) slope {:.0f} %: {} at {:.1f} %, mean {:.1f} %, {:.0f} m | {}\n", x, z, steep * 100.0f, fit.Quote.Assessed, fit.Quote.Gradient,
                                         100.0 * fit.Quote.Drop / std::max(1.0, fit.Quote.Length), fit.Quote.Length, fit.Quote.Verdict.Accepted ? std::string() : fit.Quote.Verdict.Reason);
                // The steepest mean over stretches of each length, along the curve it runs.
                C::Record row;
                row.Kind = C::Kind::Trail;
                row.TargetHeight = C::kSmoothSections;
                for (u32 i = 0; i < fit.Sketch.Count; ++i)
                {
                    row.Shape.Points.Add({ static_cast<f32>(fit.Sketch.Points[i].X / 100.0), static_cast<f32>(fit.Sketch.Points[i].Z / 100.0) });
                    row.Trail.WidthsCm.Add(fit.Sketch.WidthsCm[i]);
                }
                row.Shape.HalfWidth = 6.0f;
                const auto line = C::TraceTrail(row);
                std::vector<std::pair<f64, f64>> run; // metres along, height
                f64 along = 0.0;
                for (i32 knot = 1; knot < line.Knots.Num(); ++knot)
                {
                    const glm::vec2 a = line.Knots[knot - 1].Position, b = line.Knots[knot].Position;
                    const i32 pieces = std::max(1, static_cast<i32>(std::ceil(glm::length(b - a) / 2.5f)));
                    for (i32 k = knot == 1 ? 0 : 1; k <= pieces; ++k)
                    {
                        const glm::vec2 p = glm::mix(a, b, static_cast<f32>(k) / pieces);
                        run.emplace_back(along + glm::length(p - a), ground(p).value_or(0.0f));
                    }
                    along += glm::length(b - a);
                }
                std::cout << "    steepest mean over";
                for (const f64 window : { 5.0, 10.0, 20.0, 30.0, 50.0, 75.0, 100.0, 150.0 })
                {
                    f64 worst = 0.0;
                    for (sizet i = 0, j = 0; j < run.size(); ++j)
                    {
                        while (run[j].first - run[i].first > window)
                            ++i;
                        if (const f64 d = run[j].first - run[i].first; d > window - 3.0)
                            worst = std::max(worst, 100.0 * std::abs(run[j].second - run[i].second) / d);
                    }
                    std::cout << std::format("  {:.0f} m {:.0f} %", window, worst);
                }
                std::cout << "\n";
            }
        }
    }
} // namespace Kestrel::Tests
