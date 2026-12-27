// OLO_TEST_LAYER: Functional

// Picture mode (issue #2183) without a window: the camera stays on the map and above the ground
// whatever the player does, a flight, a turn and following keep their subject, the files say
// nothing about the player, and a long use of everything changes nothing the state digest or a
// save holds. What it looks like is KestrelPictureVisualEvidenceTest's.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Picture/PictureCamera.h"
#include "Kestrel/Picture/PictureFiles.h"
#include "Kestrel/Picture/PictureMode.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Presentation/ShownView.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#ifdef OLO_PLATFORM_WINDOWS
#include "Kestrel/Playtest/MenuGamepad.h"
#include "Kestrel/Playtest/PictureScreen.h"
#include "Kestrel/Playtest/StyledMenu.h"
#endif

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"
#include "OloEngine/UI/UIDataLayer.h"
#include "OloEngine/Terrain/GroundMark.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace P = Picture;

    namespace
    {
        constexpr f32 kFrame = 1.0f / 60.0f;

        // A map 2 km across with ridges, a cliff and holes to fall into; nothing beyond it.
        std::optional<f32> Mountain(const f32 x, const f32 z)
        {
            if (std::abs(x) > 1'000.0f || std::abs(z) > 1'000.0f)
                return std::nullopt;
            const f32 cliff = x > 300.0f ? 250.0f : 0.0f;
            return 500.0f + 120.0f * std::sin(x * 0.02f) * std::cos(z * 0.017f) + cliff;
        }

        void ExpectOnTheMountain(const P::PictureCamera& camera)
        {
            const auto& at = camera.Get().At.Position;
            const auto ground = Mountain(at.x, at.z);
            ASSERT_TRUE(ground) << at.x << ", " << at.z << " is off the map";
            EXPECT_GE(at.y, *ground + P::PictureCamera::kClearanceMetres - 0.05f);
            EXPECT_LE(at.y, P::PictureCamera::kCeilingMetres + 0.05f);
        }

        CameraPath::Point Looking(const glm::vec3& from, const glm::vec3& at)
        {
            CameraPath::Point point;
            point.At = CameraPath::LookingAt(from, at);
            return point;
        }

        nlohmann::json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return nlohmann::json::parse(input);
        }

        void AddCamera(Scene& scene, const glm::vec3& from)
        {
            Entity eye = scene.CreateEntityWithUUID(UUID(21839001), "Eye");
            eye.GetComponent<TransformComponent>().Translation = from;
            eye.GetComponent<TransformComponent>().SetRotationEuler({ glm::radians(-30.0f), 0.0f, 0.0f });
            auto& camera = eye.AddComponent<CameraComponent>();
            camera.Primary = true;
            camera.Camera.SetPerspective(glm::radians(45.0f), 0.5f, 50'000.0f);
            scene.OnViewportResize(1920, 1080);
        }

        // The guests' fixture with its smallest crowd, at half past ten in the morning.
        Ref<Scene> BusyResort()
        {
            auto scene = PrepareGameFixtureScene(LoadDocument("cp1-guests.json"), LoadDocument("cp1-guests-ladder.json").at("configurations").at(0), 42);
            AddCamera(*scene, { 0.0f, 400.0f, 0.0f });
            // How far a step gets must not depend on how busy this computer is.
            Clock::Find(*scene)->StepBudgetMicroseconds = 0;
            while (Clock::Now(*scene) < 10 * 3'600 + 1'800)
                scene->OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
            return scene;
        }

        // The film's valley (scripts/film/plans/kestrel-picture-flight.json): the start scene with
        // its first lift, guests queueing at it, and everything the game draws over it each frame.
        Ref<Scene> PresentedValley()
        {
            nlohmann::json configuration;
            for (const auto& entry : LoadDocument("cp1-first-descent-speeds.json").at("configurations"))
                if (entry.value("id", "") == "first-descent-speed1")
                    configuration = entry;
            EXPECT_FALSE(configuration.is_null()) << "first-descent-speed1 is not in the fixture";
            auto scene = PrepareGameFixtureScene(LoadDocument("cp1-first-descent.json"), configuration, 42);
            scene->OnViewportResize(1920, 1080);
            Clock::Find(*scene)->StepBudgetMicroseconds = 0;
            const auto* module = GameModuleHost::GetActive();
            EXPECT_NE(module, nullptr);
            // As a film presents it: without a window, by the step.
            const GameModuleHost::ScopedFixedHostTime fixedTime;
            for (u32 i = 0; i < 360; ++i)
            {
                scene->OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
                if (module)
                    module->PresentFrame(*scene, kFrame);
            }
            // With the models, as a window shows it: the lifts' signs come with them.
            GuestCrowd::Present(*scene, kFrame, true);
            return scene;
        }

        // Not "Run": inside a TEST that is testing::Test's own.
        void Play(Scene& scene, const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
                scene.OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
        }

        P::Mode::Folders TestFolders(const char* name)
        {
            const auto root = FreshTempDir(name);
            return { root / "Pictures", root / "PictureMode.json" };
        }
    } // namespace

    TEST(KestrelPictureCamera, NoInputTakesItUnderTheGroundOrOffTheMap)
    {
        for (const u32 seed : { 1u, 2u, 3u })
        {
            SCOPED_TRACE(seed);
            std::mt19937 random(seed);
            std::uniform_real_distribution<f32> unit(-1.0f, 1.0f);
            P::PictureCamera camera(&Mountain);
            camera.Place(Looking({ 0, 900, 0 }, { 200, 500, -300 }));
            P::CameraInput input;
            for (u32 i = 0; i < 20'000; ++i)
            {
                if (i % 40 == 0)
                {
                    // Held keys mostly push down and forward, fast: the worst for a hillside.
                    input.Move = { unit(random), unit(random) - 0.5f, unit(random) + 0.5f };
                    input.Fast = unit(random) > 0.0f;
                    if (unit(random) > 0.8f)
                        camera.Hold(camera.Get().At.Position + 60.0f * glm::vec3(unit(random), unit(random), unit(random)));
                    else if (unit(random) > 0.5f)
                        camera.Release();
                    camera.SetTurning(90.0f * unit(random));
                }
                input.LookDegrees = { 5.0f * unit(random), 5.0f * unit(random) };
                input.LensNotches = unit(random);
                camera.Step(input, i % 97 == 0 ? 0.1f : kFrame);
                ExpectOnTheMountain(camera);
                if (HasFailure())
                    return;
                EXPECT_GE(camera.Get().FovDegrees, P::PictureCamera::kMinFov - 0.01f);
                EXPECT_LE(camera.Get().FovDegrees, P::PictureCamera::kMaxFov + 0.01f);
            }
        }
    }

    TEST(KestrelPictureCamera, AFlightAlongTheMapsEdgeStaysOnTheMap)
    {
        const glm::vec3 middle{ 0, 600, 50 };
        const std::array views{ Looking({ 900, 1'200, 0 }, middle), Looking({ 1'000, 1'200, 0 }, middle), Looking({ 1'000, 1'200, 100 }, middle),
                                Looking({ 900, 1'200, 100 }, middle) };
        EXPECT_GT(CameraPath::Flight(views).At(0.5f).At.Position.x, 1'005.0f) << "the control: the curve through them leaves it";
        const CameraPath::Flight flight(views, &Mountain, P::PictureCamera::kClearanceMetres);
        P::PictureCamera camera(&Mountain);
        camera.Place(views[0]);
        for (i32 i = 0; i <= 2'000; ++i)
        {
            const auto wanted = flight.At(static_cast<f32>(i) / 2'000.0f);
            camera.Put(wanted);
            ExpectOnTheMountain(camera);
            EXPECT_LT(glm::distance(camera.Get().At.Position, wanted.At.Position), 0.5f) << "the path itself stays on it";
            if (HasFailure())
                return;
        }
        // A pose off the map all the same leaves the camera on its edge.
        camera.Put(Looking({ 1'100, 1'200, 50 }, middle));
        ExpectOnTheMountain(camera);
    }

    TEST(KestrelPictureCamera, FromOutsideTheMapItComesInAlongItsView)
    {
        P::PictureCamera camera(&Mountain);
        // The strategy camera's far views stand beyond the map's edge and above the ceiling.
        const auto outside = Looking({ -9'000, 9'000, 0 }, { 100, 500, 40 });
        camera.Place(outside);
        ExpectOnTheMountain(camera);
        const glm::vec3 way = CameraPath::Forward(outside.At.YawDegrees, outside.At.PitchDegrees);
        const glm::vec3 moved = camera.Get().At.Position - outside.At.Position;
        EXPECT_LT(glm::length(moved - way * glm::dot(moved, way)), 5.0f) << "what was in the middle still is";
        EXPECT_NEAR(camera.Get().At.YawDegrees, outside.At.YawDegrees, 1.0e-3f);

        camera.Place(Looking({ 0, -200, 0 }, { 10, -300, 0 }));
        ExpectOnTheMountain(camera);

        // Beyond the map with its back to it, high and low: the nearest edge.
        for (const f32 height : { 9'000.0f, 700.0f, -50.0f })
        {
            const auto away = Looking({ -3'000, height, 200 }, { -4'000, height, 200 });
            camera.Place(away);
            ExpectOnTheMountain(camera);
            EXPECT_LT(camera.Get().At.Position.x, -800.0f);
            EXPECT_NEAR(camera.Get().At.YawDegrees, away.At.YawDegrees, 1.0e-3f) << "it still looks where it looked";
        }
    }

    TEST(KestrelPictureCamera, TurningKeepsItsCentreInTheMiddleAndGoesAllTheWayRound)
    {
        P::PictureCamera camera(&Mountain);
        const glm::vec3 centre{ 0, 520, 0 };
        camera.Place(Looking({ 0, 800, 400 }, centre));
        const glm::vec3 from = camera.Get().At.Position;
        camera.Hold(centre);
        EXPECT_LT(glm::distance(camera.Get().At.Position, from), 0.05f) << "it starts where it was";
        camera.SetTurning(30.0f);
        for (u32 i = 0; i < 12 * 60; ++i)
        {
            camera.Step({}, kFrame);
            const auto& at = camera.Get().At;
            EXPECT_LT(glm::distance(CameraPath::Forward(at.YawDegrees, at.PitchDegrees), glm::normalize(centre - at.Position)), 1.0e-3f);
        }
        EXPECT_LT(glm::distance(camera.Get().At.Position, from), 1.0f) << "twelve seconds at 30 degrees a second";
        EXPECT_NEAR(camera.Get().FocusMetres, glm::distance(camera.Get().At.Position, centre), 0.1f) << "the centre is in focus";
    }

    TEST(KestrelPictureCamera, FindsTheGroundInTheMiddleOfTheView)
    {
        P::PictureCamera camera(&Mountain);
        camera.Place(Looking({ 0, 1'500, 0 }, { 150, 500, 150 }));
        const auto& at = camera.Get().At;
        const glm::vec3 way = CameraPath::Forward(at.YawDegrees, at.PitchDegrees);
        const auto distance = camera.DistanceToGround(way);
        ASSERT_TRUE(distance);
        const glm::vec3 hit = at.Position + way * *distance;
        EXPECT_NEAR(hit.y, *Mountain(hit.x, hit.z), 0.1f);
        EXPECT_FALSE(camera.DistanceToGround({ 0, 1, 0 })) << "the sky has no ground";
    }

    TEST(KestrelPictureFiles, PicturesAreNumberedAndNameNobody)
    {
        const auto folder = FreshTempDir("PictureNumbers");
        EXPECT_EQ(P::NextPictureFile(folder / "not there yet").filename().string(), "KESTREL-0001.png");
        for (const char* name : { "KESTREL-0001.png", "KESTREL-0041.png", "KESTREL-9.txt", "KESTREL-.png", "KESTREL-77b.png", "holiday.png" })
            std::ofstream(folder / name) << "x";
        EXPECT_EQ(P::NextPictureFile(folder).filename().string(), "KESTREL-0042.png");
        std::ofstream(folder / "KESTREL-12345.png") << "x";
        EXPECT_EQ(P::NextPictureFile(folder).filename().string(), "KESTREL-12346.png");

        // To Windows a name in other letters is the same file, and a picture replaces the file it
        // is given.
        const auto renamed = FreshTempDir("PictureNumbersInOtherLetters");
        std::ofstream(renamed / "KESTREL-0001.PNG") << "x";
        EXPECT_EQ(P::NextPictureFile(renamed).filename().string(), "KESTREL-0002.png");
        std::ofstream(renamed / "kestrel-0007.Png") << "x";
        EXPECT_EQ(P::NextPictureFile(renamed).filename().string(), "KESTREL-0008.png");
        EXPECT_FALSE(std::filesystem::exists(P::NextPictureFile(renamed)));
    }

    TEST(KestrelPictureFiles, APictureNeverReplacesOneAnotherKestrelJustTook)
    {
        const auto folder = FreshTempDir("PictureTwoGames");
        // Both games chose the number 1 while the folder was empty; the other one was faster.
        auto file = P::NextPictureFile(folder);
        std::ofstream(file) << "the other game's picture";
        const std::array<u8, 12> pixels{ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        std::string reason;
        ASSERT_TRUE(P::WriteNewPicture(file, 2, 2, pixels, reason)) << reason;
        EXPECT_EQ(file.filename().string(), "KESTREL-0002.png") << "and the player is told this name";
        std::ifstream first(folder / "KESTREL-0001.png");
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(first), {}), "the other game's picture");
        EXPECT_GT(std::filesystem::file_size(file), 12u);
        // A folder that cannot be written is no other game: it gives up with a reason.
        file = folder / "KESTREL-0001.png" / "KESTREL-0001.png";
        EXPECT_FALSE(P::WriteNewPicture(file, 2, 2, pixels, reason));
        EXPECT_FALSE(reason.empty());
    }

    TEST(KestrelPictureFiles, PlacesComeBackAsTheyWereAndWhatIsNoPlaceIsLeftOut)
    {
        TArray<P::SavedPlace> places;
        P::SavedPlace place;
        place.Map = 0xFEDC'BA98'7654'3210ull; // more than a JSON number holds
        place.View.At = { { 123.25f, 900.5f, -77.125f }, -170.5f, 12.25f, -8.0f };
        place.View.FovDegrees = 33.5f;
        place.View.FocusMetres = 140.0f;
        places.Add(place);
        place.Map = 7;
        places.Add(place);
        TArray<P::SavedPlace> read;
        u32 skipped = 9;
        ASSERT_TRUE(P::ReadPlaces(P::WritePlaces(places), read, skipped));
        ASSERT_EQ(read.Num(), 2);
        EXPECT_EQ(skipped, 0u);
        EXPECT_EQ(read[0].Map, places[0].Map);
        EXPECT_LT(glm::distance(read[0].View.At.Position, places[0].View.At.Position), 1.0e-4f);
        EXPECT_NEAR(read[0].View.At.RollDegrees, -8.0f, 1.0e-4f);
        EXPECT_NEAR(read[0].View.FocusMetres, 140.0f, 1.0e-3f);

        auto document = nlohmann::json::parse(P::WritePlaces(places));
        auto& list = document["places"];
        list.push_back(list[0]);
        list[2]["x"] = 1.0e9;
        list.push_back(list[0]);
        list[3].erase("yaw");
        list.push_back(list[0]);
        list[4]["map"] = "seven";
        list.push_back("no place");
        ASSERT_TRUE(P::ReadPlaces(document.dump(), read, skipped));
        EXPECT_EQ(read.Num(), 2);
        EXPECT_EQ(skipped, 4u);
        for (const char* text : { "", "[]", "{", "{\"schemaVersion\": 2, \"places\": []}", "{\"schemaVersion\": 1}" })
            EXPECT_FALSE(P::ReadPlaces(text, read, skipped)) << text;
    }

    // Everything the panel offers, for a good while, against a twin that nobody took pictures of.
    TEST(KestrelPictureMode, ALongUseOfEverythingChangesNoStateAndNoSave)
    {
        auto scene = BusyResort();
        auto twin = BusyResort();
        ASSERT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin));
        GuestCrowd::Present(*scene, kFrame, false);
        const auto digest = StateDigest::Compute(*scene);
        const auto saved = SaveGameSerializer::CaptureSceneState(*scene);

        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureLongUse")));
        EXPECT_TRUE(scene->IsPaused());
        std::mt19937 random(2183);
        std::uniform_real_distribution<f32> unit(-1.0f, 1.0f);
        const auto frames = [&](const u32 count)
        {
            for (u32 i = 0; i < count; ++i)
            {
                P::CameraInput input;
                input.Move = { unit(random), unit(random), unit(random) };
                input.LookDegrees = { 3.0f * unit(random), 2.0f * unit(random) };
                input.LensNotches = unit(random);
                Play(*scene, 1);
                P::Mode::PresentFrame(*scene);
                mode.Update(input, kFrame);
                if (mode.NeedsBetweenFrames())
                    mode.BetweenFrames();
            }
        };
        auto& choices = mode.Choices();
        for (u32 round = 0; round < static_cast<u32>(P::Weather::Count); ++round)
        {
            choices.Sky = static_cast<P::Weather>(round);
            choices.OwnTime = round % 2 == 0;
            choices.QuarterHour = static_cast<i32>(round * 13 % 96);
            choices.Brightness = static_cast<i32>(round) - 3;
            choices.Blur = round % 2 == 1;
            mode.FocusOnMiddle();
            frames(30);
            EXPECT_TRUE(mode.AddFlightPoint());
            EXPECT_TRUE(mode.SavePlace());
        }
        choices.FlightSeconds = 5;
        ASSERT_TRUE(mode.StartFlight());
        frames(static_cast<u32>((5.0f + 2.0f * P::Mode::kHoldSeconds) * 60.0f) + 5);
        EXPECT_EQ(mode.CurrentShot(), P::Shot::None) << "a flight ends by itself";
        mode.GoToPlace(2);
        frames(10);
        if (mode.StartTurn())
            frames(300);
        mode.StopShot();
        for (const P::Subject subject : { P::Subject::Skier, P::Subject::Chair })
        {
            choices.Follow = subject;
            EXPECT_TRUE(mode.StartFollowing()) << P::SubjectLabel(subject);
            frames(60);
            EXPECT_TRUE(mode.StartFollowing(/*next=*/true));
            frames(60);
        }
        mode.TakePicture();
        frames(3);
        EXPECT_FALSE(mode.IsTakingPicture()) << "nothing is drawn here, so no picture can be taken";
        EXPECT_TRUE(mode.LastMessage().Caution) << "and the player is told";
        mode.DeletePlace(0);
        mode.Leave();

        EXPECT_FALSE(scene->IsPaused()) << "the game ran before and runs on";
        EXPECT_EQ(scene->GetPresentationOverride(), nullptr);
        EXPECT_EQ(StateDigest::Compute(*scene), digest);
        EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*scene), saved) << "a save made now is the save made before";

        // And the game goes on as the twin's does.
        Play(*scene, 600);
        Play(*twin, 600);
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin));
        EXPECT_NE(StateDigest::Compute(*scene), digest) << "the control: these 600 steps change the state";
    }

    TEST(KestrelPictureMode, ARunningMountainIsTheGameAtThatSpeedAndThePlayersSpeedComesBack)
    {
        auto scene = BusyResort();
        auto twin = BusyResort();
        const auto speed = [](Scene& target, const u32 level)
        {
            return target.GetGameState().Commands.Submit(target, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ level, 0 }).Accepted;
        };
        for (Scene* target : { scene.get(), twin.get() })
        {
            ASSERT_TRUE(speed(*target, 3));
            Play(*target, 1);
        }
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureRuns")));
        ASSERT_TRUE(mode.CanRun());
        mode.SetRunning(true);
        EXPECT_FALSE(scene->IsPaused());
        ASSERT_TRUE(speed(*twin, Clock::kWatchSpeed));
        for (u32 i = 0; i < 300; ++i)
        {
            Play(*scene, 1);
            Play(*twin, 1);
            mode.Update({ .Move = { 0.2f, 0.1f, 1.0f } }, kFrame);
        }
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin)) << "looking at it changes nothing";
        mode.Leave();
        ASSERT_TRUE(speed(*twin, 3));
        Play(*scene, 1);
        Play(*twin, 1);
        EXPECT_EQ(Clock::Find(*scene)->Pacing.Speed, 3u);
        EXPECT_EQ(Clock::Find(*scene)->Pacing.LastRunningSpeed, 3u) << "Space resumes at the player's own speed";
        Play(*scene, 60);
        Play(*twin, 60);
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin));

        // An advance to a time the player chose is not cancelled for a picture.
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*scene) + 86'400, 0, 1 }).Accepted);
        Play(*scene, 1);
        ASSERT_TRUE(Clock::Find(*scene)->Pacing.Advancing);
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureAdvance")));
        EXPECT_FALSE(mode.CanRun());
        mode.SetRunning(true);
        EXPECT_FALSE(mode.IsRunning());
        mode.Leave();
        EXPECT_TRUE(Clock::Find(*scene)->Pacing.Advancing);
    }

    // A clock that never ran has no speed to resume at, and still has none after the picture.
    TEST(KestrelPictureMode, AClockThatNeverRanStaysOneThatNeverRan)
    {
        auto scene = BusyResort();
        auto& pacing = Clock::Find(*scene)->Pacing;
        pacing.Speed = 0;
        pacing.LastRunningSpeed = 0;
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureNeverRan")));
        mode.SetRunning(true);
        Play(*scene, 5);
        EXPECT_EQ(pacing.Speed, Clock::kWatchSpeed) << "the control: it runs for the picture";
        EXPECT_EQ(pacing.LastRunningSpeed, 0u) << "a save made now resumes at the player's speed too";
        mode.Leave();
        Play(*scene, 1);
        EXPECT_EQ(pacing.Speed, 0u);
        EXPECT_EQ(pacing.LastRunningSpeed, 0u);
    }

    // The clock can stop by itself while the mountain runs for the picture. Leaving must not hide
    // that, nor run the game past it.
    TEST(KestrelPictureMode, AStopDuringThePictureIsStillThereAfterwards)
    {
        auto scene = BusyResort();
        P::Mode mode;
        ClockStopReport stop;
        stop.Reason = ClockStopReason::Event;
        stop.EventClass = ClockEventClass::SkiSeasonClose;
        for (const u32 before : { 0u, 3u })
        {
            SCOPED_TRACE(before);
            auto& pacing = Clock::Find(*scene)->Pacing;
            pacing.Speed = before;
            pacing.LastRunningSpeed = 3;
            pacing.LastStop = {};
            ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureStop")));
            mode.SetRunning(true);
            Play(*scene, 1);
            ASSERT_EQ(pacing.Speed, Clock::kWatchSpeed);
            stop.At = Clock::Now(*scene);
            pacing.Speed = 0;
            pacing.LastStop = stop;
            mode.Leave();
            Play(*scene, 1);
            EXPECT_EQ(pacing.Speed, 0u) << "the game stands where the clock stopped";
            EXPECT_EQ(pacing.LastStop, stop) << "and still knows why";
            EXPECT_EQ(pacing.LastRunningSpeed, 3u);
        }

        // An older stop does not keep the speed from coming back, also when the player leaves
        // before the clock has made a step.
        auto& pacing = Clock::Find(*scene)->Pacing;
        ASSERT_EQ(pacing.LastStop, stop);
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureOldStop")));
        mode.SetRunning(true);
        mode.Leave();
        Play(*scene, 1);
        EXPECT_EQ(pacing.Speed, 0u) << "not the watch speed";
    }

    // At five frames a second a film takes as long as the player set, and the keys still move the
    // camera no further in one frame than a tenth of a second would.
    TEST(KestrelPictureMode, AFilmTakesItsTimeHoweverSlowTheFramesAre)
    {
        auto scene = BusyResort();
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureSlowFrames")));
        constexpr f32 kSlow = 0.2f;
        ASSERT_TRUE(mode.AddFlightPoint());
        const glm::vec3 at = mode.View().Get().At.Position;
        mode.View().Place(Looking(at + glm::vec3(80, 20, 0), at));
        ASSERT_TRUE(mode.AddFlightPoint());
        mode.Choices().FlightSeconds = 5;
        ASSERT_TRUE(mode.StartFlight());
        f32 seconds = 0.0f;
        for (; mode.CurrentShot() == P::Shot::Flight && seconds < 60.0f; seconds += kSlow)
            mode.Update({}, kSlow);
        EXPECT_NEAR(seconds, 5.0f + 2.0f * P::Mode::kHoldSeconds, 2.0f * kSlow);

        // Round the middle of the map: at its edge the camera would slide along that instead.
        glm::vec2 sum(0.0f);
        u32 found = 0;
        for (f32 x = -4'000.0f; x <= 4'000.0f; x += 20.0f)
        {
            for (f32 z = -4'000.0f; z <= 4'000.0f; z += 20.0f)
            {
                if (mode.View().Ground(x, z))
                {
                    sum += glm::vec2(x, z);
                    ++found;
                }
            }
        }
        ASSERT_GT(found, 25u);
        const glm::vec2 middle = sum / static_cast<f32>(found);
        const glm::vec3 from(middle.x, *mode.View().Ground(middle.x, middle.y) + 30.0f, middle.y);
        mode.View().Place(Looking(from, from + glm::vec3(1, -1, 0)));
        mode.Choices().TurnSeconds = 20;
        ASSERT_TRUE(mode.StartTurn());
        for (f32 t = 0.0f; t < P::Mode::kHoldSeconds + 3.0f; t += kSlow)
            mode.Update({}, kSlow);
        const f32 yaw = mode.View().Get().At.YawDegrees;
        for (u32 i = 0; i < 10; ++i)
            mode.Update({}, kSlow);
        EXPECT_NEAR(std::abs(std::remainder(mode.View().Get().At.YawDegrees - yaw, 360.0f)), 36.0f, 1.0f) << "two of twenty seconds";
        mode.StopShot();

        const auto moved = [&mode](const f32 frame)
        {
            mode.View().Release(); // from standing still
            const glm::vec3 before = mode.View().Get().At.Position;
            mode.Update({ .Move = { 0, 1, 0 } }, frame);
            return glm::distance(mode.View().Get().At.Position, before);
        };
        const f32 tenth = moved(P::Mode::kLongestMove);
        EXPECT_GT(tenth, 0.0f);
        EXPECT_LT(moved(5.0f), 1.5f * tenth);
        mode.Leave();
    }

    TEST(KestrelPictureMode, FollowingKeepsTheOneChosenInTheMiddle)
    {
        auto scene = BusyResort();
        GuestCrowd::Present(*scene, kFrame, false);
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureFollow")));
        mode.SetRunning(true);
        for (const P::Subject subject : { P::Subject::Skier, P::Subject::Chair })
        {
            SCOPED_TRACE(P::SubjectLabel(subject));
            ASSERT_FALSE(P::FindTargets(*scene, subject).IsEmpty());
            mode.Choices().Follow = subject;
            ASSERT_TRUE(mode.StartFollowing());
            u32 followed = 0;
            for (u32 i = 0; i < 120 && mode.CurrentShot() == P::Shot::Follow; ++i, ++followed)
            {
                Play(*scene, 1);
                GuestCrowd::Present(*scene, kFrame, false);
                P::Mode::PresentFrame(*scene);
                if (mode.CurrentShot() != P::Shot::Follow)
                    break;
                // Drawn with this frame's place, not the last one's.
                const auto look = mode.Look();
                const glm::vec3 forward = look.Orientation * glm::vec3(0, 0, -1);
                f32 nearest = 180.0f;
                for (const auto& target : P::FindTargets(*scene, subject))
                    nearest = std::min(nearest, glm::degrees(std::acos(std::clamp(glm::dot(forward, glm::normalize(target.At - look.Position)), -1.0f, 1.0f))));
                EXPECT_LT(nearest, 0.2f) << "frame " << i;
                mode.Update({}, kFrame);
            }
            EXPECT_GT(followed, 0u);
            mode.StopShot();
        }
        mode.Leave();
    }

    // Signs are drawn, and people move at a station, by how near the eye is: the picture's eye.
    TEST(KestrelPictureMode, WhatIsDrawnByDistanceIsDrawnForThePicturesCamera)
    {
        auto scene = BusyResort();
        const auto eyes = [&scene]
        {
            GuestCrowd::Present(*scene, kFrame, false);
            const auto* lifts = GuestCrowd::LiftFrame(*scene);
            const auto shown = ShownView::Eye(*scene);
            return std::pair{ lifts ? lifts->Eye : std::nullopt, shown };
        };
        const glm::vec3 own = scene->RebasedToAbsolute(scene->GetPrimaryCameraEntity().GetComponent<TransformComponent>().Translation);
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureEye")));
        const glm::vec3 away = mode.View().Get().At.Position + glm::vec3(900.0f, 300.0f, 700.0f);
        mode.View().Place(Looking(away, away + glm::vec3(10, -5, 0)));
        mode.Update({}, kFrame);
        const glm::vec3 picture = mode.Look().Position;
        ASSERT_GT(glm::distance(picture, own), 500.0f);
        const auto [lift, shown] = eyes();
        ASSERT_TRUE(lift && shown);
        EXPECT_LT(glm::distance(*lift, picture), 0.01f);
        EXPECT_LT(glm::distance(*shown, picture), 0.01f);
        mode.Leave();
        Play(*scene, 1);
        const auto [liftAfter, shownAfter] = eyes();
        ASSERT_TRUE(liftAfter && shownAfter);
        EXPECT_LT(glm::distance(*liftAfter, own), 20.0f) << "the game's own camera again";
        EXPECT_LT(glm::distance(*shownAfter, own), 0.01f);
    }

    // A tool's drawing is a scene entity, so the picture leaves it out by name. A new tool's box
    // that nobody added to the list would stand in every picture.
    TEST(KestrelPictureMode, NothingABuildToolDrawsIsInAPicture)
    {
        auto scene = BusyResort();
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureTools")));
        const auto hidden = mode.Look().HiddenEntities;
        const auto isHidden = [&hidden](const std::string_view name)
        { return hidden.ContainsByPredicate([name](const FString& entry)
                                            { return entry.ToView() == name; }); };
        EXPECT_TRUE(isHidden(kScriptGroundMarkName)) << "the piste tool's drawing";
        EXPECT_TRUE(isHidden(kTerrainOverlayEntityName));
        EXPECT_FALSE(isHidden(kGroundMarkName));
        EXPECT_FALSE(isHidden(Kestrel::PisteMarks::kMarkName)) << "a built piste's marks are the mountain's";
        // ...unless the player turns them off for the picture.
        mode.Choices().PisteLines = false;
        EXPECT_TRUE(mode.Look().HiddenEntities.ContainsByPredicate([](const FString& entry)
                                                                   { return entry.ToView() == Kestrel::PisteMarks::kMarkName; }));
        mode.Choices().PisteLines = true;
        const std::regex box("CreateBuildBox\\(\\s*(\"([^\"]*)\")?");
        u32 found = 0;
        for (const auto& file : std::filesystem::recursive_directory_iterator(ProjectDirectory() / "Assets" / "Scripts" / "Source"))
        {
            if (file.path().extension() != ".cs")
                continue;
            std::ifstream input(file.path());
            const std::string text{ std::istreambuf_iterator<char>(input), {} };
            for (std::sregex_iterator match(text.begin(), text.end(), box), end; match != end; ++match, ++found)
                EXPECT_TRUE((*match)[1].matched && isHidden((*match)[2].str())) << file.path().filename().string() << ": " << match->str();
        }
        EXPECT_GE(found, 4u) << "the control: the build tools' boxes were found at all";
        mode.Leave();
    }

    // No sign of the game is in a picture: every kind of entity in a busy resort is either the
    // mountain's, or left out of the picture. A kind added later is in neither list and fails
    // here until someone decides which it is. The piste lines alone are the player's choice.
    TEST(KestrelPictureMode, NoSignOfTheGameIsInAPicture)
    {
        auto scene = PresentedValley();
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureSigns")));
        const auto look = mode.Look();
        ASSERT_TRUE(look.HideUI) << "the scene's own interface draws the signs over lifts, the names and the panels";
        const auto hidden = [&look](const std::string_view name)
        { return look.HiddenEntities.ContainsByPredicate([name](const FString& entry)
                                                         { return entry.ToView() == name; }); };
        // What a picture may show, by the names its entities have (or begin with): the mountain,
        // what is built on it and who is on it. The piste signs and poles are the player's, put up
        // on the mountain as a resort puts them up. Then what draws nothing: the game's state, the
        // camera, the sun, scripts and resources.
        constexpr std::array<std::string_view, 21> kTheMountains{
            "Prototype Massif", "Lift carriers", "Lift rope", "Lift station", "Lift tower", "Rope bindings",
            "Kestrel Guest Crowd", "Piste markers", "Signposts", "Signpost boards", "Sign texts",
            "KESTREL Simulation", "Resort Economy", "Construction Site", "Strategy Camera", "Sun", "Startup Smoke", "UI Materials",
            "Coach stop", "Valley ", "Village yard"
        };
        const auto mountains = [&kTheMountains](const std::string_view name)
        { return std::ranges::any_of(kTheMountains, [name](const std::string_view kind)
                                     { return name.starts_with(kind); }); };

        u32 signs = 0;
        std::set<std::string> unknown;
        for (const auto entity : scene->GetAllEntitiesWith<TagComponent>())
        {
            const Entity e{ entity, scene.Raw() };
            const std::string& name = e.GetComponent<TagComponent>().Tag;
            // Interface: none of it is drawn while the mode is on.
            if (e.HasComponent<UICanvasComponent>() || e.HasComponent<UIRectTransformComponent>() || e.HasComponent<UIWorldAnchorComponent>())
            {
                signs += e.HasComponent<UIWorldAnchorComponent>() ? 1u : 0u;
                continue;
            }
            if (!hidden(name) && !mountains(name) && name != Kestrel::PisteMarks::kMarkName)
                unknown.insert(name);
        }
        for (const auto& name : unknown)
            ADD_FAILURE() << "'" << name << "' is in no list: is it the mountain's, or a sign of the game to leave out of a picture?";
        EXPECT_GE(signs, 1u) << "the control: the lifts' signs over their stations were found at all";

        // A recording of the running game (F10, #2347) shows nothing that a picture leaves out, and no piste lines.
        const auto recorded = HiddenInterface::Look();
        const auto unrecorded = [&recorded](const std::string_view name)
        { return recorded.HiddenEntities.ContainsByPredicate([name](const FString& entry)
                                                             { return entry.ToView() == name; }); };
        EXPECT_TRUE(recorded.HideUI);
        for (const auto& name : look.HiddenEntities)
            EXPECT_TRUE(unrecorded(name.ToView())) << name.ToView();
        EXPECT_TRUE(unrecorded(Kestrel::PisteMarks::kMarkName));

        // And the interface is off for every picture the mode draws.
        {
            ScopedScenePresentation presenting(*scene, look, 1080);
            EXPECT_FALSE(scene->GetUIData().Enabled);
        }
        EXPECT_TRUE(scene->GetUIData().Enabled) << "the game's interface comes back between pictures";
        mode.Leave();
    }

    TEST(KestrelPictureMode, APictureHasWhatThePlayerSetInTheFrameItWasAskedFor)
    {
        auto scene = BusyResort();
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureSameFrame")));
        auto& choices = mode.Choices();
        choices.Blur = true;
        choices.OwnTime = true;
        choices.QuarterHour = 16 * 4;
        mode.Update({}, kFrame);
        ASSERT_NE(scene->GetPresentationOverride(), nullptr);
        ASSERT_TRUE(scene->GetPresentationOverride()->DepthOfField);

        choices.Blur = false;
        choices.OwnTime = false;
        choices.Brightness = 6;
        mode.TakePicture();
        mode.Update({}, kFrame);
        ASSERT_TRUE(mode.NeedsBetweenFrames());
        mode.BetweenFrames();
        // What the capture draws: nothing is drawn here, so it goes no further.
        const auto* shown = scene->GetPresentationOverride();
        ASSERT_NE(shown, nullptr);
        EXPECT_FALSE(shown->DepthOfField);
        EXPECT_FALSE(shown->TimeOfDayHours);
        EXPECT_NEAR(shown->ExposureStops, 2.0f, 1.0e-5f);
        mode.Leave();
    }

    TEST(KestrelPictureMode, FocusingOnTheSkyBlursNothing)
    {
        auto scene = BusyResort();
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureFocus")));
        const glm::vec3 at = mode.View().Get().At.Position;
        mode.View().Place(Looking(at, at + glm::vec3(1, -10, 0)));
        mode.FocusOnMiddle();
        ASSERT_TRUE(mode.Look().DepthOfField) << "the ground is in the middle";
        mode.View().Place(Looking(at, at + glm::vec3(1, 10, 0)));
        mode.FocusOnMiddle();
        EXPECT_FALSE(mode.Look().DepthOfField) << "with the ground's focus everything far away would be blurred";
        EXPECT_FALSE(mode.LastMessage().Text.IsEmpty());
        mode.Leave();
    }

    TEST(KestrelPictureMode, PlacesOutliveTheVisitAndAFileItCannotReadIsKept)
    {
        auto scene = BusyResort();
        const auto folders = TestFolders("PicturePlaces");
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, folders));
        EXPECT_FALSE(P::Mode().Enter(*scene, folders)) << "one at a time";
        mode.View().SetFov(20.0f);
        ASSERT_TRUE(mode.SavePlace());
        const auto place = mode.View().Get().At.Position;
        mode.Choices().Sky = P::Weather::Storm;
        mode.Leave();

        ASSERT_TRUE(mode.Enter(*scene, folders));
        EXPECT_EQ(mode.Choices().Sky, P::Weather::AsItIs) << "the picture's weather ended with the visit";
        ASSERT_EQ(mode.PlaceCount(), 1);
        mode.GoToPlace(0);
        EXPECT_LT(glm::distance(mode.View().Get().At.Position, place), 0.05f);
        EXPECT_NEAR(mode.View().Get().FovDegrees, 20.0f, 1.0e-3f);
        mode.Leave();

        // Twice: the second one does not replace what was kept of the first.
        for (const char* broken : { "{ broken", "{ broken again" })
        {
            std::ofstream(folders.Places, std::ios::trunc) << broken;
            ASSERT_TRUE(mode.Enter(*scene, folders));
            EXPECT_EQ(mode.PlaceCount(), 0);
            EXPECT_TRUE(mode.LastMessage().Caution);
            ASSERT_TRUE(mode.SavePlace());
            mode.Leave();
        }
        const auto kept = [&folders](const char* name)
        {
            std::ifstream file(folders.Places.parent_path() / name);
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        EXPECT_EQ(kept("PictureMode.unreadable.json"), "{ broken");
        EXPECT_EQ(kept("PictureMode.unreadable-2.json"), "{ broken again");
    }

    TEST(KestrelPictureMode, PlacesThatCouldNotBeWrittenAreKeptUntilTheyCan)
    {
        auto scene = BusyResort();
        const auto root = FreshTempDir("PicturePlacesLater");
        // Where the folder should be there is a file, so nothing can be written.
        std::ofstream(root / "KESTREL") << "x";
        const P::Mode::Folders folders{ root / "Pictures", root / "KESTREL" / "PictureMode.json" };
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, folders));
        ASSERT_TRUE(mode.SavePlace());
        ASSERT_TRUE(mode.LastMessage().Caution) << "the player is told that it is not in the file";
        mode.View().SetFov(20.0f);
        ASSERT_TRUE(mode.SavePlace());
        mode.DeletePlace(0);
        mode.Leave();

        // Another profile's file has nothing to do with them.
        ASSERT_TRUE(mode.Enter(*scene, { root / "Pictures", root / "Other" / "PictureMode.json" }));
        EXPECT_EQ(mode.PlaceCount(), 0);
        mode.Leave();
        ASSERT_TRUE(mode.Enter(*scene, folders));
        EXPECT_EQ(mode.PlaceCount(), 0) << "and going there gave them up";
        ASSERT_TRUE(mode.SavePlace());
        mode.View().SetFov(30.0f);
        ASSERT_TRUE(mode.SavePlace());
        mode.DeletePlace(0);
        mode.Leave();

        ASSERT_TRUE(mode.Enter(*scene, folders));
        ASSERT_EQ(mode.PlaceCount(), 1) << "kept until KESTREL closes, as it said";
        mode.GoToPlace(0);
        EXPECT_NEAR(mode.View().Get().FovDegrees, 30.0f, 1.0e-3f);
        std::filesystem::remove(root / "KESTREL");
        ASSERT_TRUE(mode.SavePlace());
        mode.Leave();
        P::Mode later;
        ASSERT_TRUE(later.Enter(*scene, folders));
        EXPECT_EQ(later.PlaceCount(), 2) << "the next one that can be written takes them along";
        later.Leave();
    }

    TEST(KestrelPictureMode, PlacesAnotherKestrelSavedMeanwhileStay)
    {
        auto scene = BusyResort();
        const auto folders = TestFolders("PicturePlacesTwoGames");
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, folders));
        for (const f32 fov : { 20.0f, 30.0f })
        {
            mode.View().SetFov(fov);
            ASSERT_TRUE(mode.SavePlace());
        }
        const auto inFile = [&folders]
        {
            std::ifstream file(folders.Places);
            TArray<P::SavedPlace> places;
            u32 skipped = 0;
            EXPECT_TRUE(P::ReadPlaces(std::string(std::istreambuf_iterator<char>(file), {}), places, skipped));
            return places;
        };
        // The other game deletes the first place and saves one of another mountain.
        auto theirs = inFile();
        ASSERT_EQ(theirs.Num(), 2);
        theirs.RemoveAt(0);
        theirs.Add({ 7, theirs[0].View });
        std::ofstream(folders.Places, std::ios::trunc) << P::WritePlaces(theirs);

        mode.View().SetFov(40.0f);
        ASSERT_TRUE(mode.SavePlace());
        auto now = inFile();
        ASSERT_EQ(now.Num(), 3) << "the deleted one is not back, and theirs is not gone";
        EXPECT_NEAR(now[0].View.FovDegrees, 30.0f, 1.0e-3f);
        EXPECT_EQ(now[1].Map, 7u);
        EXPECT_NEAR(now[2].View.FovDegrees, 40.0f, 1.0e-3f);
        ASSERT_EQ(mode.PlaceCount(), 2) << "the panel shows what the file has";
        mode.DeletePlace(0);
        now = inFile();
        ASSERT_EQ(now.Num(), 2);
        EXPECT_EQ(now[0].Map, 7u);

        // How much room there is, is the file's to say as well, both ways.
        const auto view = now[0].View;
        while (now.Num() < static_cast<i32>(P::kMaxSavedPlaces))
            now.Add({ 7, view });
        std::ofstream(folders.Places, std::ios::trunc) << P::WritePlaces(now);
        EXPECT_FALSE(mode.SavePlace());
        EXPECT_TRUE(mode.LastMessage().Caution);
        EXPECT_EQ(inFile().Num(), static_cast<i32>(P::kMaxSavedPlaces));
        now.Pop();
        std::ofstream(folders.Places, std::ios::trunc) << P::WritePlaces(now);
        EXPECT_TRUE(mode.SavePlace());
        EXPECT_EQ(mode.PlaceCount(), 2) << "the refused one did not come along";
        mode.Leave();
    }

    // The host drops the scene it runs before it says that another one does.
    TEST(KestrelPictureMode, ASceneTheHostHasDroppedIsStillThereToLeave)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        AddCamera(*scene, { 0, 10, 0 });
        (void)ConstructionFixture::SetupConstructionSite(*scene);
        const auto test = scene;
        const u32 before = test->GetRefCount();
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, {}));
        scene.Reset(); // the host's
        EXPECT_EQ(test->GetRefCount(), before) << "the mode holds it instead";
        mode.Leave();
        EXPECT_EQ(test->GetRefCount(), before - 1) << "and lets it go";
        EXPECT_FALSE(mode.IsActive());
        EXPECT_FALSE(mode.View().Ground(0.0f, 0.0f)) << "nor does the camera ask it for its ground any more";
    }

#ifdef OLO_PLATFORM_WINDOWS // the shell and its screens are built only there
    // With the panel hidden no screen has controls, and a gamepad's B is still the way back.
    TEST(KestrelPictureMode, AGamepadGetsOutOfAHiddenPanelAndOutOfAFilm)
    {
        auto scene = BusyResort();
        Menu::Ui ui;
        PictureScreen screen;
        ASSERT_TRUE(screen.Enter(*scene, TestFolders("PictureGamepad")));
        Menu::PadKeys pad;
        const auto back = [&]
        {
            // As the shell does it, with what is on the screen then.
            if (Menu::PadKeys::HasListener({ .Controls = screen.ShowsPanel(), .PictureMode = screen.IsActive(), .Focused = true }))
            {
                for (const KeyCode key : pad.Press({ .Back = true }, 0.016))
                    screen.KeyPressed(key, ui);
            }
            (void)pad.Press({}, 0.016);
        };
        screen.KeyPressed(Key::H, ui);
        ASSERT_FALSE(screen.ShowsPanel());
        back();
        EXPECT_TRUE(screen.ShowsPanel());
        const glm::vec3 at = screen.Mode().View().Get().At.Position;
        screen.Mode().View().Place(Looking(at, at + glm::vec3(1, -10, 0)));
        ASSERT_TRUE(screen.Mode().StartTurn());
        ASSERT_FALSE(screen.ShowsPanel());
        back();
        EXPECT_EQ(screen.Mode().CurrentShot(), P::Shot::None);
        EXPECT_TRUE(screen.ShowsPanel());
        back();
        EXPECT_FALSE(screen.IsActive());
        EXPECT_FALSE(Menu::PadKeys::HasListener({ .Focused = true })) << "in the game itself the keys are not the menus'";
        EXPECT_TRUE(Menu::PadKeys::HasListener({ .HiddenInterface = true, .Focused = true }));
        EXPECT_FALSE(Menu::PadKeys::HasListener({ .PictureMode = true, .Focused = false }));
        EXPECT_FALSE(Menu::PadKeys::HasListener({ .PictureMode = true, .Feedback = true, .Focused = true }));
    }
#endif

    TEST(KestrelPictureMode, NeedsACameraAndAMountain)
    {
        auto empty = Scene::Create();
        empty->SetRenderingEnabled(false);
        empty->PinGameContent();
        P::Mode mode;
        EXPECT_FALSE(mode.Enter(*empty, {}));
        EXPECT_FALSE(mode.IsActive());
        AddCamera(*empty, { 0, 10, 0 });
        EXPECT_FALSE(mode.Enter(*empty, {}));
        (void)ConstructionFixture::SetupConstructionSite(*empty);
        ASSERT_TRUE(mode.Enter(*empty, {}));
        // The scene goes while the mode is on: nothing of it is touched afterwards.
        mode.SceneEnded();
        empty.Reset();
        EXPECT_FALSE(mode.IsActive());
        mode.Leave();
    }
} // namespace Kestrel::Tests
