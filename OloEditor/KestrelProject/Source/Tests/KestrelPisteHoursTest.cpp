// OLO_TEST_LAYER: Functional
//
// The opening hours of single pistes (#2294): what the command takes and refuses, the words and hints,
// the save, and what becomes of the hours when a piste is edited, split, joined, undone or removed.
// What guests do with them is in KestrelGuestsTest.cpp, the problem rows in KestrelProblemsTest.cpp.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"

#include "Kestrel/KestrelModule.h"
#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Network/KestrelPisteNetworkComponent.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Time/KestrelCalendar.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace H = PisteHours;
    namespace N = PisteNetwork;

    namespace
    {
        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return static_cast<u64>(hour) * 3'600 + static_cast<u64>(minute) * 60;
        }

        N::TrailCommand Trail(const Scene& scene, std::string_view name, std::initializer_list<glm::vec2> metres, N::Id from = 0, N::Id to = 0)
        {
            N::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
            trail.From = from;
            trail.To = to;
            for (const glm::vec2 point : metres)
            {
                trail.Points[trail.Count] = { static_cast<i32>(std::lround(100.0f * point.x)), static_cast<i32>(std::lround(100.0f * point.y)) };
                trail.WidthsCm[trail.Count++] = 800;
            }
            std::ranges::copy(name, trail.Name.begin());
            trail.QuotedCost = C::GetTrailPreview(scene, trail).Cost;
            return trail;
        }

        N::TrailCommand Main(const Scene& scene)
        {
            return Trail(scene, "East Ridge", { { 40, 100 }, { 90, 100 }, { 170, 100 }, { 220, 100 } });
        }

        // A piste beside the main one that leaves and joins it between two of its points.
        N::TrailCommand Loop(const Scene& scene)
        {
            glm::vec3 start{ 110.0f, 0.0f, 101.0f }, end{ 150.0f, 0.0f, 99.0f };
            const N::Id from = N::SnapTrailPoint(scene, start), to = N::SnapTrailPoint(scene, end);
            return Trail(scene, "Loop", { { start.x, start.z }, { 130, 140 }, { end.x, end.z } }, from, to);
        }

        H::SetCommand Hours(u64 record, u32 opens, u32 closes)
        {
            return { record, opens, closes };
        }

        // The segments of a piste that are shut at `at`, by their place in it.
        std::vector<i32> ShutParts(const Scene& scene, N::Id piste, u64 at)
        {
            const auto& network = *N::Find(scene);
            const auto windows = H::WindowsAt(scene, network, at, N::MakeAvailabilitySnapshot(scene, network));
            const auto& parts = network.GetPistes().at(piste).Segments;
            std::vector<i32> shut;
            for (i32 i = 0; i < parts.Num(); ++i)
            {
                const auto window = windows.find(parts[i]);
                if (window != windows.end() && !window->second.Open)
                    shut.push_back(i);
            }
            return shut;
        }
    } // namespace

    using KestrelPisteHours = KestrelSceneTest;

    TEST(KestrelPisteHoursWords, ADayHasThreeStates)
    {
        const H::Day day{ 9 * 3'600, 15 * 3'600, true, true };
        EXPECT_EQ(H::StateAt(day, At(8, 59)), H::State::OpensLater);
        EXPECT_EQ(H::StateAt(day, At(9)), H::State::Open);
        EXPECT_EQ(H::StateAt(day, At(15) - 1), H::State::Open);
        EXPECT_EQ(H::StateAt(day, At(15)), H::State::ClosedForToday);
        EXPECT_EQ(H::StateAt(day, 3 * kSecondsPerDay + At(8)), H::State::OpensLater) << "every day anew";
        EXPECT_EQ(H::TimeText(545), "09:05");
    }

    TEST(KestrelPisteHoursWords, HoursWithoutALiftOrInTheDarkGetAHint)
    {
        const CalendarConfig lifts; // 08:30 to 16:30
        const H::Daylight light{ 7 * 60, 16 * 60 + 50 };
        const auto hint = [&](u32 opens, u32 closes, bool ownOpens = true, bool ownCloses = true)
        { return H::HintFor({ opens * 60, closes * 60, ownOpens, ownCloses }, lifts, light); };
        EXPECT_EQ(hint(9 * 60, 15 * 60), "");
        EXPECT_EQ(hint(510, 990), "");
        EXPECT_EQ(hint(8 * 60, 15 * 60), "The lifts start only at 08:30.");
        EXPECT_EQ(hint(9 * 60, 16 * 60 + 45), "The lifts stop at 16:30 already.");
        EXPECT_EQ(hint(9 * 60, 18 * 60), "The lifts stop at 16:30 already. It gets dark at 16:50.");
        EXPECT_EQ(hint(6 * 60, 18 * 60), "The lifts run only from 08:30 to 16:30. It is dark until 07:00. It gets dark at 16:50.");
        EXPECT_EQ(hint(6 * 60, 18 * 60, false, false), "") << "what follows the lifts is not the player's choice";
        EXPECT_EQ(H::HintFor({ At(9), At(18), true, true }, lifts, std::nullopt), "The lifts stop at 16:30 already.") << "a place without a sun";
    }

    TEST_F(KestrelPisteHours, APisteFollowsTheLiftsUntilItGetsHoursOfItsOwn)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        const u64 run = site.Records[0].Id;
        const H::Day lifts = H::DayOf(scene, run);
        EXPECT_EQ(lifts.Opens, At(8, 30));
        EXPECT_EQ(lifts.Closes, At(16, 30));
        EXPECT_FALSE(lifts.OwnOpens || lifts.OwnCloses);
        EXPECT_EQ(H::Describe(scene, run, At(7)), "Opens at 08:30.");
        EXPECT_EQ(H::Describe(scene, run, At(12)), "");
        EXPECT_EQ(H::Describe(scene, run, At(17)), "Closed for today.");
        // It follows them without being shut by them: who is up there when the lifts close skis home.
        EXPECT_TRUE(ShutParts(scene, site.Records[0].Trail.Piste, At(17)).empty());
        EXPECT_EQ(H::KeyAt(scene, At(12)), 0u);
        const auto before = StateDigest::Compute(scene);

        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, 9 * 60, 15 * 60)));
        EXPECT_NE(StateDigest::Compute(scene), before);
        EXPECT_EQ(H::Describe(scene, run, At(8, 45)), "Opens at 09:00.");
        EXPECT_EQ(H::Describe(scene, run, At(9)), "");
        EXPECT_EQ(H::Describe(scene, run, At(15)), "Closed for today.");
        EXPECT_NE(H::KeyAt(scene, At(8)), H::KeyAt(scene, At(9)));
        EXPECT_EQ(H::KeyAt(scene, At(8), 3'600), H::KeyAt(scene, At(9))) << "looking an hour ahead";
        EXPECT_EQ(H::NextChange(scene, At(8)), At(9));
        EXPECT_EQ(H::NextChange(scene, At(9)), At(15));
        EXPECT_EQ(H::NextChange(scene, At(15)), kSecondsPerDay) << "at midnight it opens later again";

        // An end at the lifts' own hour goes with them from then on; with both there is nothing left to keep.
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, 510, 15 * 60)));
        ASSERT_EQ(H::RowsOf(scene).Num(), 1);
        EXPECT_EQ(H::RowsOf(scene)[0], (H::Row{ run, H::kFollowsLifts, 15 * 60 }));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, H::kFollowsLifts, 990)));
        EXPECT_TRUE(H::RowsOf(scene).IsEmpty());
    }

    TEST_F(KestrelPisteHours, HoursThatMakeNoSenseAreRefused)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kPlace, Request(30.0f)));
        const u64 run = site.Records[0].Id, hut = site.Records[1].Id;
        const auto refuses = [&](const H::SetCommand& hours, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, H::kSetCommand, hours);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_EQ(receipt.Reason, reason);
            EXPECT_EQ(StateDigest::Compute(scene), before);
        };
        refuses(Hours(999, 9 * 60, 15 * 60), "This piste is gone. Select something else.");
        refuses(Hours(hut, 9 * 60, 15 * 60), "This piste is gone. Select something else.");
        refuses(Hours(run, 9 * 60 + 10, 15 * 60), "Choose a time in steps of 15 minutes.");
        refuses(Hours(run, 9 * 60, 25 * 60), "Choose a time in steps of 15 minutes.");
        refuses(Hours(run, 15 * 60, 9 * 60), "A piste has to open before it closes.");
        refuses(Hours(run, 12 * 60, 12 * 60), "A piste has to open before it closes.");
        refuses(Hours(run, 17 * 60, H::kFollowsLifts), "A piste has to open before it closes.");
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, 0, 24 * 60)));
        EXPECT_EQ(H::Describe(scene, run, At(23, 59)), "");
    }

    TEST_F(KestrelPisteHours, ASaveKeepsTheHours)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        const u64 run = site.Records[0].Id;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, 9 * 60, H::kFollowsLifts)));
        const auto saved = SaveGameSerializer::CaptureSceneState(scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        ASSERT_EQ(H::RowsOf(*copy).Num(), 1);
        EXPECT_EQ(H::RowsOf(*copy)[0], (H::Row{ run, 9 * 60, H::kFollowsLifts }));
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(scene));
    }

    // Saves 27 and 28 have the network's own block alone: their pistes follow the lifts. This goes with that reading.
    TEST_F(KestrelPisteHours, AnOlderSaveHasPistesThatFollowTheLifts)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(site.Records[0].Id, 9 * 60, 15 * 60)));
        const auto* info = GameModuleHost::FindActiveComponent("KestrelPisteNetworkComponent");
        ASSERT_TRUE(info && info->SerializeSaveGame);
        KestrelPisteNetworkComponent written;
        written.State = *N::Find(scene);
        written.Hours = H::RowsOf(scene);
        ASSERT_EQ(written.Hours.Num(), 1);
        std::vector<u8> block;
        FMemoryWriter writer(block);
        writer.ArIsSaveGame = true;
        info->SerializeSaveGame(writer, &written);
        ASSERT_FALSE(writer.IsError());
        // Without the hours in front: format, count and one row.
        constexpr sizet kHours = 2 * sizeof(u32) + sizeof(u64) + 2 * sizeof(u32);
        ASSERT_GT(block.size(), kHours + sizeof(u32));
        const std::vector<u8> older(block.begin() + static_cast<std::ptrdiff_t>(kHours), block.end());
        u32 format = 0;
        std::memcpy(&format, older.data(), sizeof(format));
        ASSERT_EQ(format, 2u);

        KestrelPisteNetworkComponent loaded;
        loaded.Hours = written.Hours; // what the world had before the load
        FMemoryReader reader(older);
        reader.ArIsSaveGame = true;
        info->SerializeSaveGame(reader, &loaded);
        EXPECT_FALSE(reader.IsError());
        EXPECT_TRUE(loaded.Hours.IsEmpty());
        EXPECT_EQ(loaded.State.GetGraph(), written.State.GetGraph());
        EXPECT_EQ(loaded.State.GetPistes().size(), 1u);
        EXPECT_EQ(kOldestSaveVersion, 27u) << "saves with such a block are let in";
    }

    // A piste keeps its hours while it is edited, and takes them along when it is undone and built again.
    TEST_F(KestrelPisteHours, EditingUndoingAndDemolishingAPiste)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        const u64 run = site.Records[0].Id;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, 9 * 60, 15 * 60)));
        auto edit = Main(scene);
        edit.Edit = run;
        edit.Points[1].Z += 1'000;
        edit.QuotedCost = C::GetTrailPreview(scene, edit).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, edit));
        EXPECT_EQ(H::DayOf(scene, run).Opens, At(9));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kUndo, C::ObjectCommand{}));
        const auto gone = Submit(scene, H::kSetCommand, Hours(run, 10 * 60, 15 * 60));
        EXPECT_FALSE(gone.Accepted);
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kRedo, C::ObjectCommand{}));
        EXPECT_EQ(H::DayOf(scene, run).Opens, At(9));

        // A demolished one leaves nothing behind that could shut another piste.
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ run }));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kDemolish, C::ObjectCommand{ run }));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        const auto& network = *N::Find(scene);
        EXPECT_TRUE(H::WindowsAt(scene, network, At(16), {}).empty());
        EXPECT_FALSE(H::DayOf(scene, site.Records.Last().Id).OwnOpens);
    }

    // Another piste leaves and joins it in the middle (#2427, #2438). The older one is in five parts then and keeps its
    // hours; the new one follows the lifts.
    TEST_F(KestrelPisteHours, APisteThatIsSplitKeepsItsHoursAndStaysOpenBelowAnotherOne)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Main(scene)));
        const u64 run = site.Records[0].Id;
        const N::Id piste = site.Records[0].Trail.Piste;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ run }));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, H::kFollowsLifts, 12 * 60)));
        EXPECT_EQ(ShutParts(scene, piste, At(13)), (std::vector<i32>{ 0, 1, 2 }));

        ASSERT_NO_FATAL_FAILURE(Apply(scene, N::kBuildTrail, Loop(scene)));
        const u64 loop = site.Records.Last().Id;
        const N::Id loopPiste = site.Records.Last().Trail.Piste;
        ASSERT_EQ(N::Find(scene)->GetPistes().at(piste).Segments.Num(), 5);
        EXPECT_EQ(H::DayOf(scene, run).Closes, At(12));
        EXPECT_FALSE(H::DayOf(scene, loop).OwnCloses);
        EXPECT_EQ(ShutParts(scene, piste, At(13)), (std::vector<i32>{ 0, 1, 2, 3, 4 })) << "the new one is not open yet";

        // Who comes from the open one skis the last part of the older one, as everybody has to.
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ loop }));
        EXPECT_EQ(ShutParts(scene, piste, At(13)), (std::vector<i32>{ 0, 1, 2 }));
        EXPECT_TRUE(ShutParts(scene, piste, At(11)).empty());

        // Until that one closes as well.
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(loop, H::kFollowsLifts, 14 * 60)));
        EXPECT_EQ(ShutParts(scene, piste, At(13)), (std::vector<i32>{ 0, 1, 2 }));
        EXPECT_EQ(ShutParts(scene, piste, At(14)), (std::vector<i32>{ 0, 1, 2, 3, 4 }));
        EXPECT_EQ(ShutParts(scene, loopPiste, At(14)).size(), 2u);

        // The other way round the older piste keeps none of the younger one open.
        ASSERT_NO_FATAL_FAILURE(Apply(scene, H::kSetCommand, Hours(run, H::kFollowsLifts, H::kFollowsLifts)));
        EXPECT_TRUE(ShutParts(scene, piste, At(15)).empty());
        EXPECT_EQ(ShutParts(scene, loopPiste, At(15)).size(), 2u);
    }
} // namespace Kestrel::Tests
