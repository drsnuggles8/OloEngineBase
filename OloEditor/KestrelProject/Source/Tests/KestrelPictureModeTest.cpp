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
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <random>
#include <string>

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

        void Run(Scene& scene, const u32 frames)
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
                Run(*scene, 1);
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
        Run(*scene, 600);
        Run(*twin, 600);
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
            Run(*target, 1);
        }
        P::Mode mode;
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureRuns")));
        ASSERT_TRUE(mode.CanRun());
        mode.SetRunning(true);
        EXPECT_FALSE(scene->IsPaused());
        ASSERT_TRUE(speed(*twin, mode.RunsAtWatchSpeed() ? Clock::kMaxSpeed + 1 : 1));
        for (u32 i = 0; i < 300; ++i)
        {
            Run(*scene, 1);
            Run(*twin, 1);
            mode.Update({ .Move = { 0.2f, 0.1f, 1.0f } }, kFrame);
        }
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin)) << "looking at it changes nothing";
        mode.Leave();
        ASSERT_TRUE(speed(*twin, 3));
        Run(*scene, 1);
        Run(*twin, 1);
        EXPECT_EQ(Clock::Find(*scene)->Pacing.Speed, 3u);
        EXPECT_EQ(Clock::Find(*scene)->Pacing.LastRunningSpeed, 3u) << "Space resumes at the player's own speed";
        Run(*scene, 60);
        Run(*twin, 60);
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin));

        // An advance to a time the player chose is not cancelled for a picture.
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*scene) + 86'400, 0, 1 }).Accepted);
        Run(*scene, 1);
        ASSERT_TRUE(Clock::Find(*scene)->Pacing.Advancing);
        ASSERT_TRUE(mode.Enter(*scene, TestFolders("PictureAdvance")));
        EXPECT_FALSE(mode.CanRun());
        mode.SetRunning(true);
        EXPECT_FALSE(mode.IsRunning());
        mode.Leave();
        EXPECT_TRUE(Clock::Find(*scene)->Pacing.Advancing);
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
                Run(*scene, 1);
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
        mode.Choices().Follow = P::Subject::Groomer;
        EXPECT_FALSE(mode.StartFollowing());
        EXPECT_FALSE(mode.LastMessage().Text.empty()) << "it says that no groomer can be seen";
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

        std::ofstream(folders.Places, std::ios::trunc) << "{ broken";
        ASSERT_TRUE(mode.Enter(*scene, folders));
        EXPECT_EQ(mode.PlaceCount(), 0);
        EXPECT_TRUE(mode.LastMessage().Caution);
        ASSERT_TRUE(mode.SavePlace());
        mode.Leave();
        std::ifstream kept(folders.Places.parent_path() / "PictureMode.unreadable.json");
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(kept), {}), "{ broken");
    }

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
