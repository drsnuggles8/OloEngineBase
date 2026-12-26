#pragma once

// KESTREL's picture mode (issue #2183): the mountain stands still or runs, every panel is gone,
// and the player looks for a picture or a film with a free camera and the picture's own light.
//
// Presentation only (G-17). It draws through the engine's ScenePresentationOverride, which
// reaches no simulation state, save or digest and ends with the mode. The only command it
// submits is the player's own choice of speed (Kestrel.SetSimulationSpeed) while the mountain
// runs, and leaving puts the speed back.
//
// This class is the mode without a window: PictureScreen draws its panel and the playtest shell
// (PlaytestShell.cpp) gives it the keys and the mouse. Game thread only.

#include "Kestrel/Picture/PictureCamera.h"
#include "Kestrel/Picture/PictureFiles.h"
#include "Kestrel/Time/KestrelClockComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Scene/ScenePictureCapture.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"
#include "OloEngine/Task/Task.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::Picture
{
    // The picture's weather. AsItIs is the valley's own.
    enum class Weather : u8
    {
        AsItIs,
        Clear,
        Overcast,
        Snowfall,
        Rain,
        Storm,
        Fog,
        Count
    };
    [[nodiscard]] const char* WeatherLabel(Weather weather);

    enum class Subject : u8
    {
        Skier,
        Chair,
        // A groomer belongs here once one drives on the slopes: grooming has no vehicle yet
        // (KestrelSnowOperations), so there is nothing to follow.
        Count
    };
    [[nodiscard]] const char* SubjectLabel(Subject subject);

    // The names of what the game draws on the mountain to work with: the map overlay and the build
    // tools' marks. No picture shows them, and nothing does while the interface is hidden (#2347).
    [[nodiscard]] std::span<const std::string_view> WorkingMarks();

    // Someone or something the camera can follow, as it is drawn this frame.
    struct Target
    {
        u64 Id = 0;           // the guest's or the lift's
        u32 Place = 0;        // a chair's number on its lift
        glm::vec3 At{ 0.0f }; // absolute metres, its middle
    };
    // Everyone of a kind that is drawn now, in one order from frame to frame.
    [[nodiscard]] OloEngine::TArray<Target> FindTargets(const OloEngine::Scene& scene, Subject subject);

    // What the player sets for the picture; the camera has its own.
    struct Settings
    {
        i32 Brightness = 0; // -10 to 10, a third of a stop each
        bool Blur = false;
        i32 BlurStrength = 4;   // 1 to 10
        bool PisteLines = true; // the built pistes' marks on the snow
        bool OwnTime = false;
        i32 QuarterHour = 48; // of the day, 0 to 95
        Weather Sky = Weather::AsItIs;
        u32 Scale = 1; // the picture's size over the screen's: 1, 2 or 4
        // The film.
        i32 FlightSeconds = 20; // 5 to 60
        i32 TurnSeconds = 60;   // for a whole turn, 20 to 180
        bool TurnLeft = false;
        Subject Follow = Subject::Skier;
    };

    enum class Shot : u8
    {
        None,
        Flight,
        Turn,
        Follow
    };

    class Mode
    {
      public:
        // The picture stands still this long before a flight or a turn starts and after a flight
        // ends, so a recording has a clean beginning and end.
        static constexpr f32 kHoldSeconds = 3.0f;
        static constexpr i32 kMaxFlightPoints = 32;
        // A frame longer than this (a window dragged, a view created) moves the camera no further.
        static constexpr f32 kLongestMove = 0.1f;

        struct Folders
        {
            std::filesystem::path Pictures;
            std::filesystem::path Places; // the file
        };

        Mode();
        ~Mode();
        Mode(const Mode&) = delete;
        Mode& operator=(const Mode&) = delete;

        // Starts from what the game shows. False when the scene has no camera or no mountain.
        bool Enter(OloEngine::Scene& scene, Folders folders);
        // Everything as it was: the camera, the light, the speed, and a game that ran runs on.
        // Between frames, or while no picture is being taken.
        void Leave();
        // The scene is going away or was replaced: nothing of it is touched any more.
        void SceneEnded();
        [[nodiscard]] bool IsActive() const
        {
            return m_Scene != nullptr;
        }

        // Once after every drawn frame, with the real seconds since the last one. A film goes by
        // them, however slowly the frames come; what the player moves goes by kLongestMove at most.
        void Update(const CameraInput& input, f32 seconds);
        // The frame hook (GuestCrowd's), after the skiers and chairs of this frame are placed and
        // before it is drawn: a camera that follows one is exactly at it.
        static void PresentFrame(OloEngine::Scene& scene);

        // ── The picture ─────────────────────────────────────────────────
        void TakePicture();
        // From the click until the scene runs on as before.
        [[nodiscard]] bool IsTakingPicture() const
        {
            return m_Wanted || m_Taking;
        }
        // Creating and releasing the picture's view happens between frames: the host calls
        // BetweenFrames from a game-thread task while this answers true.
        [[nodiscard]] bool NeedsBetweenFrames() const
        {
            return m_Wanted || m_Release;
        }
        void BetweenFrames();
        [[nodiscard]] glm::uvec2 PictureSize() const;
        [[nodiscard]] f32 PictureProgress() const
        {
            return m_Capture.Progress();
        }
        // Waits until the last picture is on the disk.
        void FinishWriting();

        // ── The film ────────────────────────────────────────────────────
        bool AddFlightPoint();
        void RemoveFlightPoint();
        void ClearFlight();
        [[nodiscard]] i32 FlightPoints() const
        {
            return m_Flight.Num();
        }
        [[nodiscard]] bool StartFlight();
        // Round what is in the middle of the view.
        [[nodiscard]] bool StartTurn();
        // The one nearest to the middle of the view, or the next one of its kind.
        [[nodiscard]] bool StartFollowing(bool next = false);
        void StopShot();
        [[nodiscard]] Shot CurrentShot() const
        {
            return m_Shot;
        }

        // ── Places ──────────────────────────────────────────────────────
        bool SavePlace();
        [[nodiscard]] i32 PlaceCount() const;
        void GoToPlace(i32 index);
        void DeletePlace(i32 index);

        // ── What the panel sets ─────────────────────────────────────────
        [[nodiscard]] Settings& Choices()
        {
            return m_Choices;
        }
        [[nodiscard]] PictureCamera& View()
        {
            return m_Camera;
        }
        void FocusOnMiddle();
        // Whether the mountain runs, at the watch speed (#2182), while the picture is looked for.
        [[nodiscard]] bool IsRunning() const
        {
            return m_Running;
        }
        // The clock is on its way to a time the player chose: running it now at another speed
        // would cancel that.
        [[nodiscard]] bool CanRun() const;
        void SetRunning(bool run);
        [[nodiscard]] bool HasWeather() const;

        // ── What the player is told ─────────────────────────────────────
        struct Message
        {
            OloEngine::FString Text;
            bool Caution = false;
        };
        [[nodiscard]] const Message& LastMessage() const
        {
            return m_Message;
        }
        [[nodiscard]] const Folders& Where() const
        {
            return m_Folders;
        }
        // The override the next frame is drawn with, for the panel's checks and the tests.
        [[nodiscard]] OloEngine::ScenePresentationOverride Look() const;

      private:
        struct Writing
        {
            std::atomic<bool> Done = false;
            std::atomic<bool> Failed = false;
            OloEngine::FString Name;
            bool Reduced = false;
        };

        void LetSceneGo();
        void Say(std::string_view text, bool caution = false);
        // Draws the next frames as the camera and the choices are now. False when that cannot be
        // drawn; the last view then stays.
        bool Show();
        void FollowTarget();
        void WriteFinishedPicture();
        void PollWriting();
        [[nodiscard]] bool BorrowSpeed(u32 speed) const;
        void RestoreSpeed();
        // The places in the file. False when there are none: no file, or one that cannot be read,
        // which is set aside.
        [[nodiscard]] bool ReadPlacesFile(OloEngine::TArray<SavedPlace>& out, u32& outSkipped);
        // False when a new place found no room.
        bool EditPlaces(const PlaceEdit& edit);
        [[nodiscard]] OloEngine::TArray<i32> PlacesOfThisMap() const;

        OloEngine::Scene* m_Scene = nullptr;
        // The host drops a scene before it says that another one runs: until then it is still ours.
        OloEngine::Ref<OloEngine::Scene> m_Held;
        Folders m_Folders;
        PictureCamera m_Camera;
        Settings m_Choices;
        Message m_Message;
        u64 m_Map = 0;
        f32 m_NearClip = 0.5f;
        f32 m_FarClip = 50'000.0f;

        // What Leave puts back.
        bool m_WasPaused = false;
        bool m_Running = false;
        bool m_SpeedChanged = false;
        u32 m_SpeedBefore = 0;
        ClockStopReport m_StopBefore; // the clock's last stop when the speed was borrowed

        Shot m_Shot = Shot::None;
        f32 m_ShotSeconds = 0.0f;
        OloEngine::CameraPath::Flight m_Path;
        OloEngine::TArray<OloEngine::CameraPath::Point> m_Flight;
        OloEngine::CameraPath::Point m_BeforeShot;
        Subject m_FollowedKind = Subject::Skier;
        Target m_Followed;

        bool m_Wanted = false;  // a picture was asked for and its view is not there yet
        bool m_Taking = false;  // the picture's view exists
        bool m_Release = false; // it waits to be released
        OloEngine::ScenePictureCapture m_Capture;
        std::shared_ptr<Writing> m_Writing;
        OloEngine::Tasks::TTask<void> m_WriteTask;

        OloEngine::TArray<SavedPlace> m_Places; // of every map
        // What is not in the file yet, because it could not be written, and the file it is for.
        OloEngine::TArray<PlaceEdit> m_UnwrittenEdits;
        std::filesystem::path m_UnwrittenFor;
    };
} // namespace Kestrel::Picture
